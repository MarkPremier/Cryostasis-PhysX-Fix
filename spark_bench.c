/* Offline 32-bit PhysX 2.7.3.57 workload. No game files, script interpreter
 * or renderer. Compile the same routing and timing code as the RC6 proxy. */
#define CRYO_OFFLINE
#include "physxloader_proxy.c"
#include <math.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "Line %d: %s failed\n", __LINE__, #expr); exit(2); } } while (0)
#define CAPACITY 5500
#ifdef GPU_STUDY
#define MAX_BURSTS 9
#else
#define MAX_BURSTS 6
#endif
typedef struct {
    unsigned n, flags[CAPACITY], ids[CAPACITY];
    float pos[CAPACITY][3];
#ifdef REFILL_STUDY
    float vel[CAPACITY][3], remaining[CAPACITY];
#endif
} Output;
static Output out[MAX_BURSTS];
static float xyz[1000][3], velocity[1000][3], life[1000];

/* Optional offline trajectory output. Write it after timing each scene.
 * A missing ID has state 0, a live ID has state 1 plus the contact bit. */
typedef struct { float pos[3]; unsigned state; } Point;
C_ASSERT(sizeof(Point)==16);
static FILE *trace;
static unsigned solver=1, packet=32, hz=60;
static float originX;
static float speedRange; /* Optional symmetric spread for the overlap study. */
static BOOL captureIds;

static void Put(unsigned *p, unsigned offset, float value)
{
    memcpy(&p[offset/4], &value, 4);
}

/* NxActorDesc with one static NxPlaneShapeDesc. Ask the installed SDK
 * for its own plane defaults and validation before creating the actor.
 * Static fluid collisions use n dot x = d. Keep actor poses at identity. */
static void Plane(void *scene, unsigned axis, float normal, float location)
{
    unsigned plane[40] = {0}, actor[32] = {0};
    void *shape = plane;
    typedef void (__fastcall *Defaults)(void *, void *);
    typedef unsigned char (__fastcall *Valid)(void *, void *);
    CHECK(Matches(scene, 0x1c, 0x13d050, NULL));
    plane[0] = (unsigned)(g_core + 0x2b92e4);
    CHECK(Matches(plane, 4, 0x138b20, NULL) && Matches(plane, 8, 0x13b940, NULL));
    ((Defaults)*Slot(plane,4))(plane,NULL);
    CHECK(plane[0x6c/4] == 0x3f800000 && !plane[0x74/4]);
    plane[0x6c/4] = 0;
    Put(plane, 0x68 + 4*axis, normal);
    Put(plane, 0x74, normal*location);
    CHECK(((Valid)*Slot(plane,8))(plane,NULL));
    actor[0] = actor[4] = actor[8] = 0x3f800000;
    actor[0x4c/4] = 1;
    actor[0x50/4] = (unsigned)&shape;
    actor[0x54/4] = actor[0x58/4] = (unsigned)(&shape + 1);
    CHECK(((PFN_Method1)*Slot(scene,0x1c))(scene,NULL,actor));
}

static float Random(unsigned *state)
{
    *state = *state * 1664525u + 1013904223u;
    return (float)(*state >> 8) * (1.0f / 16777216.0f);
}

/* Fixed 10x10x10 positions, repeatable dispersion, no per-particle script
 * calls. Keep each simultaneous burst in a separate CPU fluid as in RC5. */
static void FillParticles(unsigned b, unsigned n, unsigned spacing, unsigned seed)
{
    unsigned i, rng = seed + 12347*b;
    for (i=0; i<n; ++i) {
        /* Permute the grid so low-count cases still span the same volume. */
        unsigned k = i * 317 % 1000;
        float dx = spacing * .001f;
        xyz[i][0] = ((k % 10) - 4.5f)*dx + originX;
        xyz[i][1] = .55f + (((k/10) % 10) - 4.5f)*dx;
        xyz[i][2] = ((k/100) - 4.5f)*dx;
        if (speedRange) {
            unsigned axis;
            for (axis=0;axis<3;++axis)
                velocity[i][axis] = (Random(&rng)-.5f)*speedRange;
        } else {
            velocity[i][0] = (Random(&rng)-.5f)*6;
            velocity[i][1] = (Random(&rng)-.5f)*6 - 1;
            velocity[i][2] = (Random(&rng)-.5f)*6;
        }
        life[i] = 3 + Random(&rng);
    }
}

static void *Burst(void *scene, void *comp, unsigned b, unsigned n, unsigned spacing, unsigned seed)
{
    unsigned fd[FLUIDDESC_SIZE/4] = {0}, i;
    static const float props[] = {20, 0, .25f, .8f, .2f, .8f, .2f, 1};
    Output *o = out+b;
    void *fluid;
    memset(o,0,sizeof(*o));
    FillParticles(b,n,spacing,seed);
    if (n) {
        fd[0] = (unsigned)&n;
        fd[1] = (unsigned)xyz;
        fd[2] = (unsigned)velocity;
        fd[3] = (unsigned)life;
        fd[8] = fd[9] = 12;
        fd[10] = 4;
    }
    /* Game's types 2 and 5 use the same capacity, 25 particles per metre,
     * rest density 1000, kernel multiplier 2 and SPH. */
    fd[0x40/4] = CAPACITY;
    Put(fd,0x48,25);
    Put(fd,0x4c,1000);
    Put(fd,0x50,2);
    Put(fd,0x54,24);
    Put(fd,0x58,2);
    fd[0x5c/4] = packet;
    Put(fd,0x60,20);
    Put(fd,0x64,6);
    fd[0x98/4] = solver;
    fd[0x9c/4] = 3;
    fd[0xb4/4] = (unsigned)&o->n;
    fd[0xb8/4] = (unsigned)o->pos;
#ifdef REFILL_STUDY
    fd[0xbc/4] = (unsigned)o->vel;
    fd[0xc0/4] = (unsigned)o->remaining;
    fd[0xd8/4] = 12;
    fd[0xdc/4] = 4;
#endif
    fd[0xcc/4] = (unsigned)o->flags;
    fd[0xd4/4] = 12;
    fd[0xe8/4] = 4;
    if (trace || captureIds) {
        fd[0xc8/4] = (unsigned)o->ids;
        fd[0xe4/4] = 4;
    }
    fd[FLUIDDESC_FLAGS/4] = 0x3d;
    fd[FLUIDDESC_COMPARTMENT/4] = (unsigned)comp;
#ifdef GPU_STUDY
    fluid = CreateRoutedFluid(scene,NULL,fd,b>=4 ? 0 : 1+(b%2));
    CHECK(fluid);
#else
    fluid = CreateRoutedFluid(scene,NULL,fd,1+(b%2));
    CHECK(fluid && !IsGpuFluid(fluid));
#endif
    for (i=0; i<ARRAYSIZE(props); ++i)
        ((SetFloat)*Slot(fluid,g_props[i].setOff))(fluid,NULL,props[i]);
    return fluid;
}

static SceneState *StartFixture(void *sdk, unsigned threads, unsigned geometry, void **compOut)
{
    unsigned sd[64] = {0};
    unsigned cd[7] = {1, NX_DC_GPU_AUTO, 0x42c80000, 8, 8, 0, 0x3f800000};
    void *scene, *comp;
    SceneState *s;
    Put(sd,4,-9.81f);
    Put(sd,0x24,1/60.0f);
    sd[0x28/4] = 8;
    sd[0x38/4] = threads == 2; /* hardware master scene variant */
    sd[0x44/4] = threads ? 0x44 : 0x40;
    sd[0x50/4] = sd[0x60/4] = 2;
    sd[0x74/4] = 5;
    sd[0x78/4] = 4;
    scene = ((PFN_Method1)*Slot(sdk,VT_SDK_CREATESCENE))(sdk,NULL,sd);
    CHECK(scene && (s=FindScene(scene)) != NULL && s->canPace);
    if (geometry) Plane(scene,1,1,0);
    if (geometry == 2) {
        Plane(scene,1,-1,1.1f);
        Plane(scene,0,1,originX-.55f);
        Plane(scene,0,-1,originX+.55f);
        Plane(scene,2,1,-.55f);
        Plane(scene,2,-1,.55f);
    }
    comp = ((PFN_Method1)*Slot(scene,VT_SCENE_CREATECOMPARTMENT))(scene,NULL,cd);
    CHECK(comp);
    ((PFN_SetTiming)*Slot(comp,VT_COMPARTMENT_SETTIMING))(comp,NULL,.04f,1,NX_TIMESTEP_FIXED);
    *compOut = comp;
    return s;
}

#ifndef SPARK_FIXTURE_ONLY
static void Run(void *sdk, unsigned id, unsigned threads, unsigned geometry, unsigned bursts,
                unsigned n, unsigned spacing, unsigned steps, unsigned ticks, unsigned seed)
{
    void *scene, *comp;
    SceneState *s;
    unsigned i,b;
    Point *points=NULL;
    CHECK(threads <= 2 && geometry <= 2 && bursts && bursts <= MAX_BURSTS &&
          n <= 1000 && spacing && spacing <= 90 && (steps == 1 || steps == 2) &&
          ticks && ticks <= (trace ? 252u : 168u) && ticks%steps == 0);
    if (trace) {
        CHECK(n==1000 && (solver==1 || solver==2 || solver==4) &&
              (packet==16 || packet==32 || packet==64) && (hz==60 || (hz==30 && steps==2)));
        points=(Point *)calloc((ticks/steps)*bursts*n,sizeof(Point));
        CHECK(points);
    }
    s=StartFixture(sdk,threads,geometry,&comp);
    scene=s->scene;
    for (b=0; b<bursts; ++b) Burst(scene,comp,b,n,spacing,seed);
    CHECK(s->cpu && s->created == bursts && !s->frameTimer && !s->sparkRetries && !s->fallbacks);
    if (hz!=60) {
        /* Vary only CPU fluid timing in the benchmark process. The proxy
         * normally rescales coarser steps, so use its saved SDK setter. */
        CHECK(g_origCompSetTiming && Matches(s->cpu, VT_COMPARTMENT_SETTIMING, 0x151650, Hook_CompSetTiming));
        g_origCompSetTiming(s->cpu,NULL,1.0f/hz,3,NX_TIMESTEP_FIXED);
    }
    for (i=0; i<ticks/steps; ++i) {
        unsigned error=0, hit=0, outside=0, live=0, j, iter,method,completed=UINT_MAX;
        float low=999, high=-999, timestep;
        const CostRow *r=&s->costs.rows[i%COST_ROWS];
        ((PFN_Simulate)*Slot(scene,VT_SCENE_SIMULATE))(scene,NULL,steps/60.0f);
        CHECK(((PFN_FetchResults)*Slot(scene,VT_SCENE_FETCHRESULTS))(scene,NULL,1,TRUE,&error) && !error);
        /* With asynchronous scenes getTiming immediately after dispatch can
         * describe the preceding call. Validate both clocks after completion. */
        ((PFN_GetTiming)*Slot(scene,VT_SCENE_GETTIMING))(scene,NULL,&timestep,&iter,&method,&completed);
        CHECK(r->seq == i+1 && r->end == r->seq && r->cpuSteps == steps*hz/60 && completed == steps);
        CHECK(r->polls == 1 && !(r->flags & ~(COST_ZERO_STEP|COST_UNKNOWN_CYCLES)));
        CHECK(r->fluids == bursts);
        for (b=0; b<bursts; ++b) {
            CHECK(out[b].n <= n);
            /* Record early expiry in RC7 so it disqualifies the variant. */
            if (!trace || !i) CHECK(out[b].n == n);
            live+=out[b].n;
            for (j=0; j<out[b].n; ++j) {
                float x=out[b].pos[j][0], y=out[b].pos[j][1], z=out[b].pos[j][2];
                CHECK(_finite(x) && _finite(y) && _finite(z));
                if (trace) {
                    unsigned uid=out[b].ids[j];
                    Point *p;
                    CHECK(uid<n);
                    p=points+(i*bursts+b)*n+uid;
                    CHECK(!p->state);
                    memcpy(p->pos,out[b].pos[j],sizeof(p->pos));
                    p->state=1+(out[b].flags[j]&1);
                }
                if ((geometry && y < -.001f) ||
                    (geometry == 2 && (fabsf(x)>.551f || fabsf(z)>.551f || y>1.101f))) ++outside;
                if (y<low) low=y;
                if (y>high) high=y;
                if (out[b].flags[j]&1) ++hit;
            }
        }
        CHECK(r->particles[0]+r->particles[1] == live);
        printf("%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%.4f,%.4f,%u,%u,%u\n",id,(i+1)*steps,
               r->cpuSteps,r->particles[0]+r->particles[1],r->simulateUs,r->gapUs,r->fetchUs,
               r->fetchKCycles,r->observeUs,r->flags,hit,live?low:0,live?high:0,r->sceneSteps,completed,outside);
    }
    ((ReleaseScene)*Slot(sdk,VT_SDK_RELEASESCENE))(sdk,NULL,scene);
    CHECK(!FindScene(scene));
    if (trace) {
        unsigned total=(ticks/steps)*bursts*n;
        CHECK(fwrite(points,sizeof(Point),total,trace)==total);
        free(points);
    }
    fflush(stdout);
}

int main(int argc,char **argv)
{
    unsigned sdkDesc[16]={65536,256,2048}, error=0, id,t,g,b,n,sp,k,length,seed;
    void *sdk;
    int fields;
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    CHECK(argc==1 || (argc==2 && !strcmp(argv[1],"--trace")));
    if (argc==2) {
        trace=fopen("points.bin","wbx");
        CHECK(trace);
    }
    SetEnvironmentVariableA("CRYO_PHYSX_TIMER","0");
    sdk=Proxy_NxCreatePhysicsSDK(0x02070300,NULL,NULL,sdkDesc,&error);
    CHECK(sdk && g_core && !g_sparkLayout && !g_recycle && !g_multiGpu && g_stepHz==60 && !g_capHz);
    puts("case,tick,steps,particles,simulate_us,gap_us,fetch_us,fetch_kcycles,observe_us,flags,static_hits,min_y,max_y,dispatch_steps,completed_steps,outside");
    while ((fields=scanf("%u %u %u %u %u %u %u %u %u",&id,&t,&g,&b,&n,&sp,&k,&length,&seed)) == 9) {
        if (trace) CHECK(scanf("%u %u %u",&solver,&packet,&hz)==3);
        fprintf(stderr,"case %u: mode %u geometry %u %ux%u spacing %u steps %u\n",id,t,g,b,n,sp,k);
        Run(sdk,id,t,g,b,n,sp,k,length,seed);
    }
    CHECK(fields==EOF);
    if (trace) CHECK(!fclose(trace));
    ((void (__cdecl *)(void *))g_fn[9])(sdk);
    return 0;
}
#endif
