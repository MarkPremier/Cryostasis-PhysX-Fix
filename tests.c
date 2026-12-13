/* x86 smoke test. Exercise the built DLL through its public loader exports. */
#include "physxloader_proxy.c"
#include <assert.h>
#include <math.h>

static BOOL IsGpu(void *f)
{
    return **(BYTE ***)((BYTE *)f + 0x14) == g_core + 0x2c3734;
}

static void Benchmark(void *fluid)
{
    LARGE_INTEGER a, b, hz;
    unsigned mode, i, j;
    QueryPerformanceFrequency(&hz);
    for (mode = 0; mode < 2; ++mode) {
        SetFloat setters[8];
        for (i = 0; i < 8; ++i) {
            Property *p = &g_props[i];
            setters[i] = mode ? (SetFloat)*Slot(fluid, p->setOff) : (SetFloat)(g_core + p->setRva);
        }
        QueryPerformanceCounter(&a);
        for (j = 0; j < 100000; ++j)
            for (i = 0; i < 8; ++i) setters[i](fluid, NULL, 0.375f);
        QueryPerformanceCounter(&b);
        printf("800k repeated valid writes (%s): %.3f ms\n", mode ? "filtered" : "original",
               1000.0 * (b.QuadPart - a.QuadPart) / hz.QuadPart);
    }
}

static void Timing(void *obj, unsigned off, float step, unsigned iter, unsigned method)
{
    float t = -1;
    unsigned i = 99, m = 99, sub;
    ((PFN_GetTiming)*Slot(obj, off))(obj, NULL, &t, &i, &m, &sub);
    if (fabsf(t - step) > 1e-6f || i != iter || m != method) {
        printf("FAIL: timing %g/%u/%u, expected %g/%u/%u\n", t, i, m, step, iter, method);
        assert(0);
    }
}

static void SceneTiming(void *scene)
{
    PFN_SetTiming set = (PFN_SetTiming)*Slot(scene, VT_SCENE_SETTIMING);
    assert((BYTE *)set != g_core + 0x139dc0);
    /* CRYO_PHYSX_STEP=60: the game's 0.04 s x1 becomes 1/60 s x3 at creation. */
    Timing(scene, VT_SCENE_GETTIMING, 1 / 60.0f, 3, NX_TIMESTEP_FIXED);
    set(scene, NULL, 1 / 30.0f, 2, NX_TIMESTEP_FIXED);
    Timing(scene, VT_SCENE_GETTIMING, 1 / 60.0f, 4, NX_TIMESTEP_FIXED);
    set(scene, NULL, 0.01f, 5, NX_TIMESTEP_FIXED);      /* already finer: unchanged */
    Timing(scene, VT_SCENE_GETTIMING, 0.01f, 5, NX_TIMESTEP_FIXED);
    set(scene, NULL, 0.04f, 2, 1);                       /* variable: unchanged */
    Timing(scene, VT_SCENE_GETTIMING, 0.04f, 2, 1);
    set(scene, NULL, 0.04f, 1, NX_TIMESTEP_FIXED);
    Timing(scene, VT_SCENE_GETTIMING, 1 / 60.0f, 3, NX_TIMESTEP_FIXED);
    puts("Passed: scene timing hook and CRYO_PHYSX_STEP rescaling");
    {
        /* simulate is hooked and still steps: 1/60 s at a 1/60 s step = 1 substep. */
        PFN_Simulate sim = (PFN_Simulate)*Slot(scene, VT_SCENE_SIMULATE);
        BOOL (__fastcall *fetch)(void *, void *, unsigned, BOOL, unsigned *) =
            (BOOL (__fastcall *)(void *, void *, unsigned, BOOL, unsigned *))*Slot(scene, 0x1f0);
        float step;
        unsigned iter, method, sub = 99, k;
        assert((BYTE *)sim != g_core + 0x13f260);
        assert((BYTE *)fetch != g_core + 0x147d00);
        for (k = 0; k < 3; ++k) {
            sim(scene, NULL, 1 / 60.0f);
            assert(fetch(scene, NULL, 1, TRUE, NULL));
            ((PFN_GetTiming)*Slot(scene, VT_SCENE_GETTIMING))(scene, NULL, &step, &iter, &method, &sub);
            assert(sub == 1);
        }
        sim(scene, NULL, 0.001f);
        assert(fetch(scene, NULL, 1, TRUE, NULL));
        ((PFN_GetTiming)*Slot(scene, VT_SCENE_GETTIMING))(scene, NULL, &step, &iter, &method, &sub);
        assert(sub == 0);
        puts("Passed: simulate hook forwards and substeps are readable");
    }
}

static void Overflow(void *scene, unsigned *fd)
{
    unsigned cd[7] = {1, 0xffff0001, 0x42c80000, 8, 8, 0, 0x3f800000};
    void *comp = ((PFN_Method1)*Slot(scene, VT_SCENE_CREATECOMPARTMENT))(scene, NULL, cd);
    PFN_Method1 create = (PFN_Method1)*Slot(scene, VT_SCENE_CREATEFLUID);
    ReleaseScene drop = (ReleaseScene)*Slot(scene, 0x1a4);
    unsigned i, original[FLUIDDESC_SIZE/4];
    static void *items[70];
    static unsigned counts[70];
    static float positions[70][128][3];
    if (!comp) { puts("SKIP: no hardware compartment"); return; }
    {
        void *comps[8];
        unsigned it = 0, n = ((unsigned (__fastcall *)(void *, void *, void **, unsigned, unsigned *))
                              *Slot(scene, 0x58))(scene, NULL, comps, 8, &it);
        /* MULTIGPU=3: the CPU and three extra GPU compartments are made right after the game's. */
        assert(n >= 5 && comps[n - 5] == comp);
        puts("Passed: with extra GPU compartments on, the fix makes its compartments at load");
    }
    /* A distinctive GPU compartment timing, which the CPU overflow must copy. */
    ((PFN_SetTiming)*Slot(comp, VT_COMPARTMENT_SETTIMING))(comp, NULL, 0.01f, 2, NX_TIMESTEP_FIXED);
    fd[FLUIDDESC_FLAGS/4] |= NX_FF_HARDWARE;
    fd[FLUIDDESC_COMPARTMENT/4] = (unsigned)comp;
    for (i = 0; i < ARRAYSIZE(items); ++i) {
        fd[0xb4/4] = (unsigned)&counts[i];
        fd[0xb8/4] = (unsigned)positions[i];
        fd[0xd4/4] = 12;
        memcpy(original, fd, sizeof(original));
        items[i] = create(scene, NULL, fd);
        assert(items[i]);
        if (!i && !IsGpu(items[i])) {
            printf("SKIP: no GPU backend (vtable RVA %x)\n",
                (unsigned)(**(BYTE ***)((BYTE *)items[i]+0x14) - g_core));
            drop(scene, NULL, items[i]);
            return;
        }
        assert(IsGpu(items[i]) == (i < 64));   /* 16 in the game's compartment + 3 extra x 16 */
        assert(!memcmp(fd, original, sizeof(original)));
        if (i == 0 || i == 16 || i == 64) {
            unsigned j;
            for (j = 0; j < ARRAYSIZE(g_props); ++j) {
                Property *p = &g_props[j];
                SetFloat set = (SetFloat)*Slot(items[i], p->setOff);
                GetFloat get = (GetFloat)*Slot(items[i], p->getOff);
                set(items[i], NULL, 0.625f);
                set(items[i], NULL, 0.625f);
                assert(get(items[i], NULL) == 0.625f);
            }
        }
    }
    {
        /* getCompartmentArray(buffer, size, iterator). The fix's CPU compartment is
         * the newest one (an earlier smoke-test fluid may have made an implicit one). */
        void *comps[8] = {0};
        unsigned it = 0, k, n = ((unsigned (__fastcall *)(void *, void *, void **, unsigned, unsigned *))
                                 *Slot(scene, 0x58))(scene, NULL, comps, 8, &it);
        /* ... game's, 3 extra GPU, CPU: the 4 newest were made by the fix. */
        assert(n >= 5 && n <= 8 && comps[n - 5] == comp);
        for (k = n - 5; k < n; ++k) Timing(comps[k], VT_COMPARTMENT_GETTIMING, 0.01f, 2, NX_TIMESTEP_FIXED);
        puts("Passed: extra GPU and CPU compartments copy the game compartment's timing");
        /* The Steam game's 0.04 s x1 compartment step, set later, is rescaled too. */
        assert((BYTE *)*Slot(comp, VT_COMPARTMENT_SETTIMING) != g_core + 0x151650);
        ((PFN_SetTiming)*Slot(comp, VT_COMPARTMENT_SETTIMING))(comp, NULL, 0.04f, 1, NX_TIMESTEP_FIXED);
        Timing(comp, VT_COMPARTMENT_GETTIMING, 1 / 60.0f, 3, NX_TIMESTEP_FIXED);
        puts("Passed: the game's 0.04 s fluid step becomes 1/60 s by default");
    }
    {
        /* 11 s of 60 Hz frames with 64 GPU + 6 CPU fluids live: one timeline line. */
        PFN_Simulate sim = (PFN_Simulate)*Slot(scene, VT_SCENE_SIMULATE);
        BOOL (__fastcall *fetch)(void *, void *, unsigned, BOOL, unsigned *) =
            (BOOL (__fastcall *)(void *, void *, unsigned, BOOL, unsigned *))*Slot(scene, 0x1f0);
        DWORD until = GetTickCount() + 11000;
        while (GetTickCount() < until) {
            sim(scene, NULL, 1 / 60.0f);
            assert(fetch(scene, NULL, 1, TRUE, NULL));
            Sleep(15);
        }
    }
    drop(scene, NULL, items[4]);
    fd[0xb4/4] = (unsigned)&counts[4];
    fd[0xb8/4] = (unsigned)positions[4];
    items[4] = create(scene, NULL, fd);
    assert(items[4] && IsGpu(items[4]));
    for (i = 0; i < ARRAYSIZE(items); ++i) drop(scene, NULL, items[i]);
    puts("Passed: 64 GPU (4 compartments) + 6 CPU, descriptor integrity, GPU slot reuse");
}

/* The pinned-pool gauge's table, against a plain reference, with heavy churn. */
static void PoolTable(void)
{
    static void *live[20000];
    static unsigned sizes[20000];
    unsigned n = 0, i, seed = 12345, sum = 0, peak = 0;
    g_poolMap = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, POOL_SLOTS * sizeof(*g_poolMap));
    assert(g_poolMap);
    g_poolGauge = TRUE;
    for (i = 0; i < 400000; ++i) {
        seed = seed * 1103515245 + 12345;
        if (n < ARRAYSIZE(live) && (n == 0 || (seed >> 16) % 3)) {
            void *p = (void *)(0x0a000000 + ((seed >> 4) & 0x07fffff0));
            unsigned k;
            for (k = 0; k < n && live[k] != p; ++k) {}
            if (k < n) continue;                 /* address already live */
            live[n] = p;
            sizes[n] = (seed >> 8) % 65536 + 16;
            sum += sizes[n];
            PoolAdd(live[n], sizes[n]);
            ++n;
        } else {
            unsigned k = (seed >> 16) % n;
            sum -= sizes[k];
            PoolRemove(live[k]);
            live[k] = live[--n];
            sizes[k] = sizes[n];
        }
        if (sum > peak) peak = sum;
        assert(g_poolUsed == sum && g_poolCount == n && g_poolGauge);
    }
    PoolRemove((void *)0x12345670);               /* unknown pointer: ignored */
    assert(g_poolUsed == sum && g_poolPeak == peak);
    while (n) { PoolRemove(live[--n]); }
    assert(g_poolUsed == 0 && g_poolCount == 0);
    for (i = 0; i < POOL_SLOTS; ++i) assert(!g_poolMap[i].p);
    HeapFree(GetProcessHeap(), 0, g_poolMap);
    g_poolMap = NULL;
    puts("Passed: pinned-pool gauge table matches a reference over 400k operations");
}

static unsigned *g_firstCtx;

static void Smoke(void)
{
    HMODULE dll = LoadLibraryA(".\\PhysXLoader.dll");
    PFN_CreateSDK create;
    void (__cdecl *release)(void *);
    void *sdk, *scene, *fluid;
    unsigned sdkDesc[16] = {65536, 256, 2048, 0, 0}, error = 0;
    unsigned sd[64] = {0}, fd[FLUIDDESC_SIZE/4] = {0}, i;
    assert(dll);
    for (i = 0; i < 10; ++i) assert(GetProcAddress(dll, g_names[i]));
    create = (PFN_CreateSDK)GetProcAddress(dll, "NxCreatePhysicsSDK");
    release = (void (__cdecl *)(void *))GetProcAddress(dll, "NxReleasePhysicsSDK");
    if (!GetEnvironmentVariableA("CRYO_PHYSX_PROFILE", NULL, 0))
        SetEnvironmentVariableA("CRYO_PHYSX_PROFILE", "1");
    SetEnvironmentVariableA("CRYO_PHYSX_STEP", NULL);   /* default: 60 Hz fluids only */
    SetEnvironmentVariableA("CRYO_PHYSX_MULTIGPU", "3"); /* all three extra GPU compartments */
    SetEnvironmentVariableA("CRYO_PHYSX_GPUHEAP", "256"); /* tests.exe has 2 GB: force the 4 GB default */
    sdk = create(0x02070300, NULL, NULL, sdkDesc, &error);
    printf("SDK %p error %u\n", sdk, error);
    assert(sdk);
    g_core = (BYTE *)GetModuleHandleA("PhysXCore.dll");
    assert(Supported(g_core));
    assert(sdkDesc[4] == 0 && sdkDesc[5] == 0);           /* the caller's descriptor is untouched */
    {
        unsigned **mgr = *(unsigned ***)(g_core + RVA_GPU_CONTEXT), *ctx = mgr ? *mgr : NULL;
        if (ctx) {
            void *heap = (void *)ctx[0x48 / 4];
            printf("GPU pools %u / %u MB\n", ctx[0x50 / 4] >> 20, ctx[0x5c / 4] >> 20);
            assert(ctx[0x50 / 4] == 256u << 20 && ctx[0x5c / 4] == 256u << 20);
            assert((BYTE *)*Slot(heap, VT_HEAP_ALLOC) != g_core + 0x269ae0);
            assert((BYTE *)*Slot(heap, VT_HEAP_FREE) != g_core + 0x269b50);
            g_firstCtx = ctx;
            puts("Passed: CRYO_PHYSX_GPUHEAP=256 enlarges both GPU pools, pinned-pool gauge hooked");
        } else {
            puts("SKIP: no GPU pools");
        }
    }
    assert(*Slot(sdk, VT_SDK_CREATESCENE) != g_core + 0x130810);
    sd[0x24/4] = 0x3d23d70a; /* 0.04 */
    sd[0x28/4] = 1;
    sd[0x78/4] = 4;
    scene = ((PFN_Method1)*Slot(sdk, VT_SDK_CREATESCENE))(sdk, NULL, sd);
    printf("Scene %p\n", scene);
    assert(scene && *Slot(scene, VT_SCENE_CREATEFLUID) != g_core + 0x141600);
    /* By default the scene keeps the game's timing. */
    Timing(scene, VT_SCENE_GETTIMING, 0.04f, 1, NX_TIMESTEP_FIXED);
    ((PFN_SetTiming)*Slot(scene, VT_SCENE_SETTIMING))(scene, NULL, 1 / 30.0f, 2, NX_TIMESTEP_FIXED);
    Timing(scene, VT_SCENE_GETTIMING, 1 / 30.0f, 2, NX_TIMESTEP_FIXED);
    ((PFN_SetTiming)*Slot(scene, VT_SCENE_SETTIMING))(scene, NULL, 0.04f, 1, NX_TIMESTEP_FIXED);
    puts("Passed: default leaves the scene timing alone");
    fd[0x40/4] = 128;
    fd[0x48/4] = 0x41200000; /* 10 */
    fd[0x4c/4] = 0x447a0000; /* 1000 */
    fd[0x50/4] = 0x40000000; /* 2 */
    fd[0x54/4] = 0x40400000; /* 3 */
    fd[0x58/4] = 0x3e800000; /* 0.25 */
    fd[0x5c/4] = 8;
    fd[0x60/4] = 0x41a00000; /* 20 */
    fd[0x64/4] = 0x40c00000; /* 6 */
    fd[0x98/4] = 1;
    fd[0x9c/4] = 3;
    fd[FLUIDDESC_FLAGS/4] = 4;
    fluid = ((PFN_Method1)*Slot(scene, VT_SCENE_CREATEFLUID))(scene, NULL, fd);
    printf("Fluid %p\n", fluid);
    assert(fluid);
    for (i = 0; i < ARRAYSIZE(g_props); ++i) {
        Property *p = &g_props[i];
        SetFloat set = (SetFloat)*Slot(fluid, p->setOff);
        GetFloat get = (GetFloat)*Slot(fluid, p->getOff);
        assert((BYTE *)set != g_core + p->setRva);
        assert((BYTE *)get == g_core + p->getRva);
        set(fluid, NULL, 0.375f);
        set(fluid, NULL, 0.375f);
        set(fluid, NULL, -1.0f);
        assert(get(fluid, NULL) == 0.375f);
        set(fluid, NULL, 0.0f);
        assert(get(fluid, NULL) == (p->range == POSITIVE ? 0.375f : 0.0f));
    }
    /* Every value the proxy drops must be one PhysX itself ignores: call the
     * original setters directly and check that the stored value is unchanged. */
    for (i = 0; i < ARRAYSIZE(g_props); ++i) {
        Property *p = &g_props[i];
        SetFloat original = (SetFloat)(g_core + p->setRva);
        GetFloat get = (GetFloat)*Slot(fluid, p->getOff);
        float rejected[3] = {-1.0f, -0.001f, 0.0f};
        unsigned k, n = p->range == POSITIVE ? 3 : 2;
        original(fluid, NULL, 0.5f);
        assert(get(fluid, NULL) == 0.5f);
        for (k = 0; k < n; ++k) {
            original(fluid, NULL, rejected[k]);
            if (get(fluid, NULL) != 0.5f) {
                printf("FAIL: PhysX accepts %s = %g, which the proxy drops\n", p->name, rejected[k]);
                assert(0);
            }
        }
        if (p->range == UNIT_INTERVAL) {
            original(fluid, NULL, 1.001f);
            if (get(fluid, NULL) != 0.5f) {
                printf("FAIL: PhysX accepts %s = 1.001, which the proxy drops\n", p->name);
                assert(0);
            }
            original(fluid, NULL, 1.0f);
            assert(get(fluid, NULL) == 1.0f);
        }
    }
    puts("Passed: every value the proxy drops is also ignored by PhysX");
    Benchmark(fluid);
    ((ReleaseScene)*Slot(scene, 0x1a4))(scene, NULL, fluid);
    Overflow(scene, fd);
    ((ReleaseScene)*Slot(sdk, VT_SDK_RELEASESCENE))(sdk, NULL, scene);
    scene = ((PFN_Method1)*Slot(sdk, VT_SDK_CREATESCENE))(sdk, NULL, sd);
    assert(scene);
    assert(!((GetCount)*Slot(scene, VT_SCENE_COUNT))(scene, NULL));
    ((ReleaseScene)*Slot(sdk, VT_SDK_RELEASESCENE))(sdk, NULL, scene);
    {
        /* The option is read on each NxCreatePhysicsSDK call. */
        void *again, *comp;
        unsigned cd[7] = {1, 0xffff0001, 0x42c80000, 8, 8, 0, 0x3f800000};
        SetEnvironmentVariableA("CRYO_PHYSX_STEP", "60");   /* explicit: scene too */
        again = create(0x02070300, NULL, NULL, sdkDesc, &error);
        assert(again == sdk);
        scene = ((PFN_Method1)*Slot(sdk, VT_SDK_CREATESCENE))(sdk, NULL, sd);
        assert(scene);
        SceneTiming(scene);
        ((ReleaseScene)*Slot(sdk, VT_SDK_RELEASESCENE))(sdk, NULL, scene);
        release(sdk);
        SetEnvironmentVariableA("CRYO_PHYSX_STEP", "0");    /* off: game timing everywhere */
        SetEnvironmentVariableA("CRYO_PHYSX_MULTIGPU", NULL); /* default: no extra GPU compartments */
        again = create(0x02070300, NULL, NULL, sdkDesc, &error);
        assert(again == sdk);
        scene = ((PFN_Method1)*Slot(sdk, VT_SDK_CREATESCENE))(sdk, NULL, sd);
        assert(scene);
        Timing(scene, VT_SCENE_GETTIMING, 0.04f, 1, NX_TIMESTEP_FIXED);
        {
            void *comps[8];
            unsigned it = 0, before = ((unsigned (__fastcall *)(void *, void *, void **, unsigned, unsigned *))
                                      *Slot(scene, 0x58))(scene, NULL, comps, 8, &it), after;
            comp = ((PFN_Method1)*Slot(scene, VT_SCENE_CREATECOMPARTMENT))(scene, NULL, cd);
            it = 0;
            after = ((unsigned (__fastcall *)(void *, void *, void **, unsigned, unsigned *))
                     *Slot(scene, 0x58))(scene, NULL, comps, 8, &it);
            /* Default: nothing extra at load; the CPU compartment comes with the first overflow. */
            assert(!comp || after == before + 1);
            if (comp) puts("Passed: by default the fix makes no compartments at load");
        }
        if (comp) {
            static unsigned n17[33];
            static float p17[33][128][3];
            void *f17[33];
            unsigned k;
            ((PFN_SetTiming)*Slot(comp, VT_COMPARTMENT_SETTIMING))(comp, NULL, 0.04f, 1, NX_TIMESTEP_FIXED);
            Timing(comp, VT_COMPARTMENT_GETTIMING, 0.04f, 1, NX_TIMESTEP_FIXED);
            /* By default the 17th fluid goes to the CPU. */
            fd[FLUIDDESC_FLAGS/4] |= NX_FF_HARDWARE;
            fd[FLUIDDESC_COMPARTMENT/4] = (unsigned)comp;
            for (k = 0; k < 33; ++k) {
                fd[0xb4/4] = (unsigned)&n17[k];
                fd[0xb8/4] = (unsigned)p17[k];
                f17[k] = ((PFN_Method1)*Slot(scene, VT_SCENE_CREATEFLUID))(scene, NULL, fd);
                assert(f17[k] && IsGpu(f17[k]) == (k < 16));
            }
            for (k = 0; k < 33; ++k) ((ReleaseScene)*Slot(scene, 0x1a4))(scene, NULL, f17[k]);
            puts("Passed: by default the 17th fluid goes to the CPU");
        }
        ((ReleaseScene)*Slot(sdk, VT_SDK_RELEASESCENE))(sdk, NULL, scene);
        release(sdk);
        puts("Passed: CRYO_PHYSX_STEP=60 covers the scene, 0 keeps the game's timing");
    }
    release(sdk);
    {
        /* The game releases the SDK between the menu and levels. A new SDK must get
         * the larger pools and the gauge again. */
        unsigned **mgr = *(unsigned ***)(g_core + RVA_GPU_CONTEXT), *old = mgr ? *mgr : NULL, *ctx;
        void *fresh;
        printf("after release: PhysXCore %p, GPU context %p (was %p)\n", GetModuleHandleA("PhysXCore.dll"), old, g_firstCtx);
        fresh = create(0x02070300, NULL, NULL, sdkDesc, &error);
        assert(fresh);
        g_core = (BYTE *)GetModuleHandleA("PhysXCore.dll");
        mgr = *(unsigned ***)(g_core + RVA_GPU_CONTEXT);
        ctx = mgr ? *mgr : NULL;
        printf("recreated SDK %p, GPU context %p, pools %u / %u MB\n", fresh, ctx, ctx ? ctx[0x50 / 4] >> 20 : 0,
               ctx ? ctx[0x5c / 4] >> 20 : 0);
        if (ctx) {
            void *heap = (void *)ctx[0x48 / 4];
            assert(ctx[0x50 / 4] == 256u << 20 && ctx[0x5c / 4] == 256u << 20);
            assert((BYTE *)*Slot(heap, VT_HEAP_ALLOC) != g_core + 0x269ae0);
            puts(ctx != g_firstCtx ? "Passed: a recreated SDK gets 256 MB pools and the gauge again"
                                   : "Passed: SDK kept alive, pools still 256 MB");
        }
        release(fresh);
    }
    puts("Real PhysX SDK test passed");
}

int main(void)
{
    setbuf(stdout, NULL);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    PoolTable();
    Smoke();
    return 0;
}
