/* Standalone RC10 test. SDK scene, collision and writeback are real.
 * No game process, real render lists, live script hooks or renderer. */
#define SPARK_FIXTURE_ONLY
#define GPU_STUDY
#include "spark_bench.c"

typedef void (__fastcall *AddBatch)(void *,void *,const unsigned *);
typedef void (__fastcall *Flush)(void *,void *);
static void *handles[MAX_BURSTS];
static unsigned wave,spacing,seed,renderBusy;
static LONGLONG Now(void) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

static BOOL Inspect(SceneState *s,SparkTrace *t,SparkCheck *c) {
    unsigned b=t->gameId-101;
    CHECK(b<4 && t->fluid==handles[b] && t->counter==&out[b].n && !out[b].n);
    CHECK(!t->lost && !t->refilled && !t->changed && t->drained && !s->sparks.suspended);
    memset(c,0,sizeof(*c));
    c->id=t->gameId;
    c->object=t->owner;
    c->listed=renderBusy;
    return TRUE;
}

static void Add(unsigned b,unsigned n) {
    unsigned batch[16]={0};
    CHECK(!out[b].n && handles[b]);
    FillParticles(b,n,b<4?spacing:36,seed+7289*wave);
    batch[0]=(unsigned)&n; batch[1]=(unsigned)xyz;
    batch[2]=(unsigned)velocity; batch[3]=(unsigned)life;
    batch[8]=batch[9]=12; batch[10]=4;
    ((AddBatch)*Slot(handles[b],0x24))(handles[b],NULL,batch);
}

static void Impact(SceneState *s,void *comp,unsigned b,unsigned count,BOOL gpu) {
    unsigned owner=500+wave*4+b;
    SparkTrace *t;
    if (!wave) {
        handles[b]=Burst(s->scene,comp,b,0,spacing,seed);
        t=s->sparks.trace+b;
        t->gameId=101+b;
        t->owner=owner;
        t->ownerSeen=TRUE;
    } else {
        CHECK(RecycleSpark(s,b%2,owner,Inspect)==101+b);
        t=s->sparks.trace+s->sparks.used-1;
        CHECK(t->recycled && t->fluid==handles[b]);
    }
    CHECK(t->gpu==gpu && IsGpuFluid(handles[b])==gpu);
    Add(b,count);
}

/* Recreate the observed RC9 spacing, without running the unguarded route.
 * 152 updates / 179 steps separate #28 from #29 and #30 in the capture.
 * Positions and collision geometry use the benchmark's synthetic fixture. */
static void StaggeredTest(void *sdk) {
    unsigned i,j,err=0,peakUs=0;
    void *comp;
    SceneState *s=StartFixture(sdk,2,1,&comp);
    void *scene=s->scene;
    PFN_Simulate sim=(PFN_Simulate)*Slot(scene,VT_SCENE_SIMULATE);
    PFN_FetchResults fetch=(PFN_FetchResults)*Slot(scene,VT_SCENE_FETCHRESULTS);
    CHECK(Matches(scene,0xfc,0x139db0,NULL));
    s->gpuTrial=TRUE;
    s->sparks.thread=GetCurrentThreadId();
    for (i=4;i<7;i++) handles[i]=Burst(scene,comp,i,0,36,seed);
    /* Populate the two GPU slots and simulate the renderer clearing them. */
    Impact(s,comp,0,160,TRUE);
    Impact(s,comp,1,160,TRUE);
    for (i=0;i<800;++i) {
        LONGLONG start;
        if (i==320) {
            CHECK(s->sparks.trace[0].drained && s->sparks.trace[1].drained);
            CHECK(RecycleSpark(s,1,920,Inspect)==102);
            Add(1,785);
            for (j=4;j<7;j++) Add(j,128);
        }
        if (i==472) {
            CHECK(out[1].n && !out[0].n && !s->sparks.trace[2].drained);
            CHECK(!GpuSparkRoom(s,FALSE) && !GpuSparkRoom(s,TRUE));
            CHECK(!RecycleSpark(s,1,921,Inspect));
            handles[3]=Burst(scene,comp,3,0,36,seed);
            CHECK(!IsGpuFluid(handles[3]));
            Add(3,799);
            CHECK(!RecycleSpark(s,0,922,Inspect));
            handles[2]=Burst(scene,comp,2,0,36,seed);
            CHECK(!IsGpuFluid(handles[2]));
            Add(2,1000);
        }
        sim(scene,NULL,(i>=320 && i<347 ? 2 : 1)/60.f);
        ((Flush)*Slot(scene,0xfc))(scene,NULL);
        start=Now();
        CHECK(fetch(scene,NULL,1,TRUE,&err) && !err);
        peakUs=max(peakUs,Micros(Now()-start));
        CHECK(!s->gpuStopped && !s->failed && !s->sparkRetries && !g_poolFails);
        for (j=0;j<s->sparks.used;++j) {
            SparkTrace *t=&s->sparks.trace[j];
            if (t->passed) continue;
            if (t->peak) t->seenDraw=TRUE;
            if (t->drained) ++t->clearFrames;
        }
    }
    CHECK(s->sparks.used==5 && s->sparks.trace[2].peak==785 &&
          s->sparks.trace[3].peak==799 && s->sparks.trace[4].peak==1000);
    for (j=2;j<5;j++) CHECK(s->sparks.trace[j].drained);
    CHECK(RecycleSpark(s,0,923,Inspect)==101);
    CHECK(RecycleSpark(s,1,924,Inspect)==102);
    ((ReleaseScene)*Slot(sdk,VT_SDK_RELEASESCENE))(sdk,NULL,scene);
    fprintf(stderr,"PASS: staggered GPU reuse blocked, 785 GPU + 1799 CPU drained, pair eligible again, peak fetch %u us\n",peakUs);
}

static void AdmissionTests(void *sdk) {
    void *comp;
    SceneState *s=StartFixture(sdk,2,0,&comp);
    unsigned b;
    CHECK(!s->gpuTrial && !GpuSparkRoom(s,FALSE));
    s->gpuTrial=TRUE;
    CHECK(!GpuSparkRoom(s,FALSE)); /* no verified script thread */
    s->sparks.thread=GetCurrentThreadId();
    CHECK(GpuSparkRoom(s,FALSE));
    for (b=4;b<9;++b) CHECK(IsGpuFluid(Burst(s->scene,comp,b,0,36,1)));
    CHECK(!GpuSparkRoom(s,FALSE) && GpuSparkRoom(s,TRUE));
    CHECK(!IsGpuFluid(Burst(s->scene,comp,0,0,36,1)));
    CHECK(s->cpuSparks[0]==1 && !s->gpuSparks[0] && s->peakGpu==5);
    ((ReleaseScene)*Slot(sdk,VT_SDK_RELEASESCENE))(sdk,NULL,s->scene);
    s=StartFixture(sdk,2,0,&comp);
    s->gpuTrial=TRUE;
    s->sparks.thread=GetCurrentThreadId();
    s->sparks.suspended=TRUE;
    CHECK(!GpuSparkRoom(s,FALSE));
    s->sparks.suspended=FALSE;
    CHECK(GpuSparkRoom(s,FALSE));
    s->sparkComp=comp;
    CheckGpuFetch(s,g_qpf.QuadPart/20,FALSE);
    CHECK(!s->gpuStopped);
    CheckGpuFetch(s,1,TRUE);
    CHECK(s->gpuStopped && !GpuSparkRoom(s,TRUE));
    CHECK(!IsGpuFluid(Burst(s->scene,comp,0,0,36,1)));
    ((ReleaseScene)*Slot(sdk,VT_SDK_RELEASESCENE))(sdk,NULL,s->scene);
}

int main(void) {
    unsigned desc[16]={65536,256,2048},err=0,n,geo,waves,bursts,background,stride,trial,i,b,call;
    void *sdk,*scene,*comp;
    SceneState *s;
    PFN_Simulate simulate;
    PFN_FetchResults fetch;
    setbuf(stderr,NULL);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    SetEnvironmentVariableA("CRYO_PHYSX_TIMER","0");
    CHECK(scanf("%u%u%u%u%u%u%u%u%u",&trial,&geo,&bursts,&n,&spacing,&waves,&background,&stride,&seed)==9);
    CHECK(trial<=1 && geo<=2 && (bursts==1 || bursts==2 || bursts==4) &&
          n>=1 && n<=1000 && spacing>=4 && spacing<=40 && waves && waves<=12 &&
          background<=3 && (stride==1 || stride==2 || stride==3));
    sdk=Proxy_NxCreatePhysicsSDK(0x02070300,NULL,NULL,desc,&err);
    CHECK(sdk && g_core && !g_capHz && g_cpuIter==2 && g_stepHz==60 && !g_multiGpu && !g_sparkLayout);
    CHECK(PoolRoom(50) && !g_gpuHeapMb && !g_poolFails);
    speedRange=8;
    originX=2.56f;
    if (trial && n==64) {
        AdmissionTests(sdk);
        StaggeredTest(sdk);
    }
    s=StartFixture(sdk,2,geo,&comp);
    CHECK(!s->gpuTrial && !s->sparks.view && !g_recycle);
    scene=s->scene;
    CHECK(Matches(scene,0xfc,0x139db0,NULL));
    ((PFN_SetTiming)*Slot(scene,VT_SCENE_SETTIMING))(scene,NULL,1/60.f,2,NX_TIMESTEP_FIXED);
    simulate=(PFN_Simulate)*Slot(scene,VT_SCENE_SIMULATE);
    fetch=(PFN_FetchResults)*Slot(scene,VT_SCENE_FETCHRESULTS);
    /* Supply only the contract normally established by the verified game.
     * No fake registry or game pointers are used. */
    s->gpuTrial=trial;
    s->sparks.thread=GetCurrentThreadId();
    for (i=4;i<4+background;++i) {
        handles[i]=Burst(scene,comp,i,0,36,seed);
        CHECK(IsGpuFluid(handles[i]));
    }
    puts("wave,call,input,live,gpu_live,cpu_live,contacts,dispatch_us,fetch_us,pool_peak,fluids,gpu_fluids,flag,rms_m");
    for (wave=0;wave<waves;++wave) {
        unsigned steps=min(stride,2u),delay=16/steps,limit=delay+248/steps+65;
        unsigned peak=0;
        for (call=0;call<limit;++call) {
            unsigned live=0,gpuLive=0,hits=0,flags,iter,method,sub;
            LONGLONG a,t,end;
            float dt;
            double radius2=0;
            const CostRow *r;
            if (!call) {
                for (b=4;b<4+background;++b) Add(b,128);
                for (b=0;b<min(bursts,2u);++b) Impact(s,comp,b,n,trial);
                if (trial) {
                    ((PFN_GetTiming)*Slot(comp,VT_COMPARTMENT_GETTIMING))(comp,NULL,&dt,&iter,&method,&sub);
                    CHECK(iter==2 && method==NX_TIMESTEP_FIXED && dt==1/60.f);
                }
            }
            if (call==delay && bursts==4)
                for (b=2;b<4;++b) Impact(s,comp,b,n,FALSE);
            a=Now();
            simulate(scene,NULL,stride/60.f);
            ((Flush)*Slot(scene,0xfc))(scene,NULL);
            t=Now();
            CHECK(fetch(scene,NULL,1,TRUE,&err) && !err);
            end=Now();
            CHECK(!s->gpuStopped && !s->failed && !s->fallbacks && !s->sparkRetries && !g_poolFails);
            if (trial) {
                ((PFN_GetTiming)*Slot(comp,VT_COMPARTMENT_GETTIMING))(comp,NULL,&dt,&iter,&method,&sub);
                CHECK(sub==steps);
            }
            for (b=0;b<bursts;++b) {
                Output *o=out+b;
                SparkTrace *tr=s->sparks.trace+wave*bursts+b;
                unsigned birth=b<2?0:delay;
                if (call<birth) { CHECK(!o->n); continue; }
                CHECK(!tr->lost && !tr->refilled && !tr->passed && o->n<=n);
                CHECK((call-birth+1)*steps>=179 || o->n==n);
                if (o->n) tr->seenDraw=TRUE;
                if (tr->drained) ++tr->clearFrames;
                live+=o->n;
                if (tr->gpu) gpuLive+=o->n;
                for (i=0;i<o->n;++i) {
                    float *v=o->pos[i];
                    CHECK(_finite(v[0]) && _finite(v[1]) && _finite(v[2]));
                    radius2+=(v[0]-originX)*(v[0]-originX)+(v[1]-.55)*(v[1]-.55)+v[2]*v[2];
                    if (o->flags[i]&3) ++hits;
                }
            }
            peak=max(live,peak);
            r=s->costs.rows+(s->costs.published-1)%COST_ROWS;
            flags=r->flags;
            CHECK(r->seq==s->simCalls && r->particles[0]+r->particles[1]==live &&
                  r->gpuParticles>=gpuLive && r->bursts==s->sparks.used);
            CHECK(!(flags&(COST_UNKNOWN_GPU|COST_UNKNOWN_SPARKS|COST_MIXED_CPU)));
            CHECK(!!(flags&(COST_GPU_POSITIVE|COST_GPU_NEGATIVE))==!!gpuLive);
            printf("%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%.8g\n",wave,call,stride,live,gpuLive,
                   live-gpuLive,hits,Micros(t-a),Micros(end-t),g_poolPeak,s->created,s->peakGpu,flags,
                   live?sqrt(radius2/live):0);
        }
        CHECK(peak==n*bursts && s->created==background+bursts && s->peakGpu==background+(trial?min(bursts,2u):0));
        CHECK(((GetCount)*Slot(scene,VT_SCENE_COUNT))(scene,NULL)==s->created);
        for (b=0;b<bursts;++b) {
            SparkTrace *tr=s->sparks.trace+wave*bursts+b;
            CHECK(tr->drained && tr->clearFrames>=RENDER_HOLD && tr->peak==n && !out[b].n);
        }
        renderBusy=TRUE;
        CHECK(!RecycleSpark(s,0,5000,Inspect));
        renderBusy=FALSE;
        fflush(stdout);
    }
    if (trial) {
        CHECK(!s->gpuStopped);
        CheckGpuFetch(s,g_qpf.QuadPart/10,FALSE);
        CHECK(s->gpuStopped && !GpuSparkRoom(s,FALSE));
        CHECK(RecycleSpark(s,0,7000,Inspect)==(bursts==4?103u:0u));
    }
    ((ReleaseScene)*Slot(sdk,VT_SDK_RELEASESCENE))(sdk,NULL,scene);
    CHECK(!FindScene(scene));
    ((void (__cdecl *)(void *))g_fn[9])(sdk);
    return 0;
}
