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
        {
            /* rc7: CPU fluids copy that 1/60 s step with at most two steps per call.
             * Any compartment the fix made will do; restore its timing afterwards. */
            void *mine = comps[n - 1];
            CopyTiming(comp, mine, 2);
            Timing(mine, VT_COMPARTMENT_GETTIMING, 1 / 60.0f, 2, NX_TIMESTEP_FIXED);
            CopyTiming(comp, mine, 0);
            Timing(mine, VT_COMPARTMENT_GETTIMING, 1 / 60.0f, 3, NX_TIMESTEP_FIXED);
            CopyTiming(comp, mine, 4);
            Timing(mine, VT_COMPARTMENT_GETTIMING, 1 / 60.0f, 3, NX_TIMESTEP_FIXED);
            CopyTiming(comp, mine, g_cpuIter);
            Timing(mine, VT_COMPARTMENT_GETTIMING, 1 / 60.0f, 2, NX_TIMESTEP_FIXED);
            ((PFN_SetTiming)*Slot(mine, VT_COMPARTMENT_SETTIMING))(mine, NULL, 0.01f, 2, NX_TIMESTEP_FIXED);
            SetEnvironmentVariableA("CRYO_PHYSX_CPU_ITER", NULL);
            assert(CpuIterSetting() == 2);
            SetEnvironmentVariableA("CRYO_PHYSX_CPU_ITER", "0");
            assert(CpuIterSetting() == 0);
            SetEnvironmentVariableA("CRYO_PHYSX_CPU_ITER", "3");
            assert(CpuIterSetting() == 3);
            SetEnvironmentVariableA("CRYO_PHYSX_CPU_ITER", "9");
            assert(CpuIterSetting() == 2);
            SetEnvironmentVariableA("CRYO_PHYSX_CPU_ITER", NULL);
            puts("Passed: CPU fluids take at most two 60 Hz steps per call by default");
        }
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

/* rc8 recognises the game by its code in memory. Outside the game the
 * check must fail quietly: unmapped or foreign addresses read as no match. */
static void GameLayout(void)
{
    static const char sample[] = "\x89\x35\xa8\xd1\x77\x08";
    assert(GameCode((UINT_PTR)sample, sample, 6));
    assert(!GameCode((UINT_PTR)sample, "\x89\x35\xa8\xd1\x77\x09", 6));
    assert(!GameCode(0x10, sample, 6) && !GameCode(UINT_MAX - 2, sample, 6));
    assert(!GameCode((UINT_PTR)sample, sample, 17));
    assert(!SparkLayoutSupported());
    g_sparkLayout = FALSE;
    assert(!SparkRenderLayout() && !TaggedRequest());
    puts("Passed: game code check reads safely and rejects a process that isn't the game");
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

static double MeanSleepMs(void)
{
    LARGE_INTEGER hz, start, end;
    int i;
    QueryPerformanceFrequency(&hz);
    QueryPerformanceCounter(&start);
    for (i = 0; i < 40; ++i) Sleep(1);
    QueryPerformanceCounter(&end);
    return 1000.0 * (end.QuadPart - start.QuadPart) / (40 * hz.QuadPart);
}

/* A fixed amount of simulated game work followed by the engine's Sleep(1).
 * Measure the limiter itself, without assuming scheduler wake-up precision. */
static void PacingLoad(SceneState *s, unsigned workMs)
{
    LARGE_INTEGER start, now;
    unsigned i, iterations = 60;
    LONGLONG hz = g_qpf.QuadPart, work = workMs * hz / 1000;
    s->winPace = s->winWaits = 0;
    QueryPerformanceCounter(&start);
    s->simLast = start.QuadPart;
    for (i = 0; i < iterations; ++i) {
        do { QueryPerformanceCounter(&now); } while (now.QuadPart - s->simLast < work);
        Sleep(1);
        QueryPerformanceCounter(&now);
        PaceScene(s, &now);
        assert(s->frameTimer && (now.QuadPart - s->simLast) * 60 >= hz);
        s->simLast = now.QuadPart;
    }
    if (workMs >= 17) assert(!s->winWaits && !s->winPace);
    printf("Pacing: %u ms work + Sleep(1), %.2f calls/s, %u/%u waits, %.3f ms wait per call\n",
           workMs, (double)iterations * hz / (now.QuadPart - start.QuadPart), s->winWaits,
           iterations, 1000.0 * s->winPace / hz / iterations);
}

static void PacingTest(void)
{
    SceneState a = {0}, b = {0};
    double before, during, after;
    QueryPerformanceFrequency(&g_qpf);
    assert(!PacingDelay(0, 1, 10000000, 60));
    assert(!PacingDelay(2, 1, 10000000, 60));
    assert(PacingDelay(1, 1, 10000000, 60) == 166667);
    assert(PacingDelay(1, 166667, 10000000, 60) == 1);
    assert(!PacingDelay(1, 166668, 10000000, 60));
    assert(!PacingDelay(1, 50000001, 10000000, 60));
    assert(PacingDelay(1, 1, 10000000, 50) == 200000);
    assert(!PacingDelay(1, 1, 10000000, 0));
    /* Default on at 60 Hz; 0 turns it off; 30-240 sets the cap; others mean 60. */
    SetEnvironmentVariableA("CRYO_PHYSX_TIMER", NULL);
    assert(TimerSetting() == 60);
    SetEnvironmentVariableA("CRYO_PHYSX_TIMER", "0");
    assert(TimerSetting() == 0);
    SetEnvironmentVariableA("CRYO_PHYSX_TIMER", "50");
    assert(TimerSetting() == 50);
    SetEnvironmentVariableA("CRYO_PHYSX_TIMER", "20");
    assert(TimerSetting() == 60);
    SetEnvironmentVariableA("CRYO_PHYSX_TIMER", "abc");
    assert(TimerSetting() == 60);
    SetEnvironmentVariableA("CRYO_PHYSX_TIMER", NULL);
    g_capHz = 0;
    a.canPace = TRUE;
    StartSceneTimer(&a);
    assert(!a.frameTimer);
    g_capHz = 60;
    before = MeanSleepMs();
    StartSceneTimer(&b);
    assert(!b.frameTimer); /* Never enable high resolution without the cap hook. */
    b.canPace = TRUE;
    g_capHz = 50;
    StartSceneTimer(&a);
    g_capHz = 60;
    StartSceneTimer(&a);
    StartSceneTimer(&b);
    assert(a.frameTimer && b.frameTimer);
    assert(a.capHz == 50 && b.capHz == 60);
    StopSceneTimer(&a);
    StopSceneTimer(&a);
    assert(!a.frameTimer && !a.capHz && b.frameTimer && b.capHz == 60);
    during = MeanSleepMs();
    PacingLoad(&b, 7);
    PacingLoad(&b, 19);
    StopSceneTimer(&b);
    assert(!b.frameTimer);
    after = MeanSleepMs();
    printf("Passed: default timer and cap setting, overlapping scenes. Mean Sleep(1) before/during/after %.3f/%.3f/%.3f ms\n",
           before, during, after);
    g_qpf.QuadPart = 1000000;
    RecordFetch(&a, 7999);
    RecordFetch(&a, 8000);
    RecordFetch(&a, 24999);
    a.fallbacks = 1;
    RecordFetch(&a, 25000);
    RecordFetch(&a, 60000);
    assert(a.fetchCalls[0] == 3 && a.fetchSlow[0] == 2 && !a.fetchVerySlow[0] && a.fetchPeak[0] == 24999);
    assert(a.fetchCalls[1] == 2 && a.fetchSlow[1] == 2 && a.fetchVerySlow[1] == 2 && a.fetchPeak[1] == 60000);
    assert(a.winFetch == 125998 && a.winFetchMax == 60000);
    QueryPerformanceFrequency(&g_qpf);
    puts("Passed: fetch wait counters and thresholds across CPU fallback");
}

static unsigned testManager[0x70/4], testFluid[0x6c/4], testObjects[3];
static BOOL InspectFixture(SceneState *s, SparkTrace *t, SparkCheck *check)
{
    (void)s;
    return InspectSparkTable(t, check, (unsigned)testManager, (unsigned)testObjects);
}

static void RenderTest(void)
{
    SparkStudy study = {0};
    SparkFrame v = {0};
    SparkTrace *t = study.trace;
    unsigned counter = 0, i, index = 0, list[5] = {(unsigned)&index, 1, 1, 0, 2};
    SparkCheck c = {10, 0, 0, 7, 0, FALSE};
    unsigned *r = v.record[0];
    study.used = v.count = 1;
    t->owner = 7;
    t->fluid = r;
    t->counter = &counter;
    r[0x2c/4] = 2;
    r[0x34/4] = 1;
    r[0x38/4] = 1000;
    r[0x3c/4] = (unsigned)&counter;
    r[0x54/4] = (unsigned)t->fluid;
    r[0x58/4] = 10;
    r[0x64/4] = 7;
    assert(!ReadDrawList(&v, (unsigned)list, 5));
    index = 1;
    assert(!ReadDrawList(&v, (unsigned)list, 2));
    index = 0;
    assert(ReadDrawList(&v, (unsigned)list, 2));
    assert(!ReadDrawList(&v, (unsigned)list, 2)); /* duplicate */
    ObserveSpark(t, 1000, 1);
    v.seconds = 1; v.frame = 1;
    ObserveRender(&study, &v);
    assert(t->seenDraw && t->gameId == 10 && !t->clearFrames);
    for (i = 2; i <= 4; ++i) ObserveSpark(t, 0, i);
    r[0x38/4] = 0;
    v.seconds++; v.frame++;
    ObserveRender(&study, &v);
    assert(!t->clearFrames && !RenderCandidate(t, &c)); /* old draw entry */
    v.listed[0] = 0;
    v.frame++;
    ObserveRender(&study, &v);
    assert(!t->clearFrames); /* stalled render clock */
    v.seconds++; v.frame++;
    ObserveRender(&study, &v);
    ObserveRender(&study, &v);
    assert(t->clearFrames == 1);
    ObserveRender(&study, NULL);
    assert(!t->clearFrames && study.invalidFrames == 1);
    for (i = 0; i < RENDER_HOLD; ++i) {
        assert(!RenderCandidate(t, &c));
        v.seconds++; v.frame++;
        ObserveRender(&study, &v);
    }
    assert(!RenderCandidate(t, &c)); /* no positive evidence the owner existed */
    t->ownerSeen = TRUE;
    assert(RenderCandidate(t, &c));
    c.present = -1; assert(!RenderCandidate(t, &c));
    c.present = 1; assert(!RenderCandidate(t, &c));
    c.present = 0; c.listed = TRUE; assert(!RenderCandidate(t, &c));
    c.listed = FALSE; c.object = 8; assert(!RenderCandidate(t, &c));
    c.object = 7; c.id = 11; assert(!RenderCandidate(t, &c));
    c.id = 10;
    r[0x30/4] = 1;
    r[0x50/4] = 999;
    assert(!ReusableRecord(&v, t));
    r[0x50/4] = 1000;
    assert(ReusableRecord(&v, t));
    v.count = 2;
    v.record[1][0x58/4] = 9;
    assert(!ReusableRecord(&v, t));
    v.count = 1;
    r[0x4c/4] = 16777215;
    assert(!ReusableRecord(&v, t));
    v.listed[0] = 1;
    ObserveRender(&study, &v);
    assert(t->relisted && !RenderCandidate(t, &c));
    r[0x58/4] = 12;
    ObserveRender(&study, &v);
    assert(t->changed);
    memset(&study, 0, sizeof(study));
    study.used = 1;
    t->colour = 1; t->owner = 7; t->fluid = r; t->counter = &counter;
    r[0x2c/4] = list[4] = 5;
    v.listed[0] = 0;
    ObserveSpark(t, 999, 1);
    ObserveRender(&study, &v);
    assert(!t->seenDraw && !t->changed);
    assert(ReadDrawList(&v, (unsigned)list, 5));
    r[0x38/4] = 999; v.seconds++; v.frame++;
    ObserveRender(&study, &v);
    assert(t->seenDraw && !t->changed);
    puts("Passed: draw lists, owner, sorted IDs, capacity, 60 render updates, failed reads and late references");
}

static void SparkStudyTest(void)
{
    SceneState s = {0};
    SparkStudy *study = &s.sparks;
    SparkTrace *t = study->trace;
    unsigned i, handles[MAX_TRACKED + 1], ids[] = {1, 3, 7}, count = 0;
    SparkCheck check;
    TrackSpark(&s, handles, 0, 7);
    t->counter = &count;
    testManager[0x64/4] = (unsigned)testFluid;
    testManager[0x6c/4] = 1;
    testFluid[0x54/4] = (unsigned)t->fluid;
    testFluid[0x3c/4] = (unsigned)&count;
    testFluid[0x58/4] = 10;
    testFluid[0x2c/4] = 2;
    testFluid[0x64/4] = 7;
    testObjects[0] = (unsigned)ids;
    testObjects[2] = ARRAYSIZE(ids);
    assert(InspectFixture(&s, t, &check) && check.id == 10 && check.present == 1);
    assert(!SparkObjectState((unsigned)testObjects, 4));
    assert(SparkObjectState(0, 1) < 0);
    for (i = 1; i <= 5; ++i) ObserveSpark(t, 0, i);
    assert(!t->drained && !t->zeros);
    ObserveSpark(t, 1000, 6);
    ObserveSpark(t, 0, 7);
    ObserveSpark(t, 1, 8);
    ObserveSpark(t, 0, 9);
    ObserveSpark(t, 0, 10);
    assert(!t->drained);
    ObserveSpark(t, 0, 11);
    assert(t->drained == 11 && t->firstEmpty == 9 && t->peak == 1000);
    s.simCalls = 72;
    t->gameId = 10; t->ownerSeen = t->seenDraw = TRUE; t->clearFrames = RENDER_HOLD;
    assert(!RecycleSpark(&s, 0, 11, InspectFixture) && study->ownerPresent == 1);
    ids[2] = 8;
    assert(!RecycleSpark(&s, 0, 7, InspectFixture)); /* same emitter */
    assert(!RecycleSpark(&s, 1, 11, InspectFixture)); /* opposite colour */
    testFluid[0x48/4] = 1;
    assert(!RecycleSpark(&s, 0, 11, InspectFixture));
    TrackSpark(&s, handles+1, 0, 11);
    testFluid[0x48/4] = 0;
    testFluid[0x38/4] = 2;
    assert(!RecycleSpark(&s, 0, 12, InspectFixture));
    TrackSpark(&s, handles+2, 0, 12);
    testFluid[0x38/4] = 0;
    assert(study->queued == 2 && study->fresh[0] == 3);
    testFluid[0x3c/4] = 0;
    assert(!RecycleSpark(&s, 0, 13, InspectFixture));
    TrackSpark(&s, handles+3, 0, 13);
    assert(study->unknown == 1 && study->overflow[0] == 1);
    assert(!t->clearFrames);
    t->clearFrames = RENDER_HOLD;
    testFluid[0x3c/4] = (unsigned)&count;
    TrackSpark(&s, handles+4, 1, 14);
    assert(study->fresh[1] == 1 && !study->reuse[1]);
    study->suspended = TRUE;
    assert(!RecycleSpark(&s, 0, 15, InspectFixture));
    study->suspended = FALSE;
    assert(RecycleSpark(&s, 0, 15, InspectFixture) == 10);
    assert(t->passed && study->slots[0][0] == 6 && study->trace[5].recycled);
    assert(study->trace[5].fluid == handles && study->trace[5].owner == 15);
    assert(!RecycleSpark(&s, 0, 16, InspectFixture)); /* already reserved */
    TrackSpark(&s, handles+6, 0, 16);
    assert(study->reuse[0] == 1 && study->overflow[0] == 2);
    ObserveSpark(&study->trace[5], 1000, 73);
    assert(!study->trace[5].refilled && !t->refilled);
    TrackSpark(&s, handles, 1, 17);
    assert(study->trace[5].lost && !t->lost);
    for (i = study->used; i <= MAX_TRACKED; ++i) TrackSpark(&s, handles+i, 1, i+20);
    assert(study->used == MAX_TRACKED && study->skipped == 1);
    assert(!RecycleSpark(&s, 0, 20, InspectFixture));
    puts("Passed: spark drain, refill, game queues, ID lookup, slot reservation, overlap and limits");
}

/* Use the source-included proxy in a separate process. Feed script markers
 * from a fixture instead of needing a running game to test dispatch. */
/* Same scene, same objects and timing settings. Only the SDK test varies
 * elapsed time. The two GPU fluids are empty and there is no level geometry. */
static void CheckCosts(SceneState *s, unsigned particles)
{
    unsigned i, fetch[2] = {0}, simulate[2] = {0}, observe[2] = {0};
    for (i = 0; i < 44; ++i) {
        unsigned k = i % 2, seq = s->costs.published + 1;
        const CostRow *r = &s->costs.rows[(seq - 1) % COST_ROWS];
        ((PFN_Simulate)*Slot(s->scene, VT_SCENE_SIMULATE))(s->scene, NULL, (k + 1) / 60.0f);
        assert(((PFN_FetchResults)*Slot(s->scene, VT_SCENE_FETCHRESULTS))(s->scene, NULL, 1, TRUE, NULL));
        assert((unsigned)s->costs.published == seq && r->seq == seq && r->end == seq);
        assert(r->call == s->simCalls && r->polls == 1 && r->sceneSteps == k+1 && r->cpuSteps == k+1);
        assert(r->active == (particles ? 2u : 0u) && r->fluids == 4 && !r->gpuParticles);
        assert(r->particles[0] == particles && r->particles[1] == particles && !(r->flags & ~COST_UNKNOWN_CYCLES));
        if (i < 4) continue;
        fetch[k] += r->fetchUs;
        simulate[k] += r->simulateUs;
        observe[k] += r->observeUs;
    }
    for (i = 0; i < 2; ++i)
        printf("SDK test: %u CPU particles, %u step(s), mean simulate %.1f us, fetch %.1f us, observe %.1f us (20 samples)\n",
               particles * 2, i+1, simulate[i]/20.0, fetch[i]/20.0, observe[i]/20.0);
}

static void SparkTest(void)
{
    unsigned sdkDesc[16] = {65536, 256, 2048}, error = 0, sd[64] = {0};
    unsigned cd[7] = {1, NX_DC_GPU_AUTO, 0x42c80000, 8, 8, 0, 0x3f800000};
    unsigned fd[FLUIDDESC_SIZE/4] = {0}, saved[FLUIDDESC_SIZE/4];
    static float vars[4096], pos[1000][3], life[1000], out[4][1024][3];
    unsigned count[4] = {0}, n = 1000, i;
    void *sdk, *scene, *comp, *fluids[4];
    SceneState *s;
    SetEnvironmentVariableA("CRYO_PHYSX_SPARK_DIAG", NULL);
    SetEnvironmentVariableA("CRYO_PHYSX_SPARK_COST", NULL);
    SetEnvironmentVariableA("CRYO_PHYSX_TIMER", "60");
    SetEnvironmentVariableA("CRYO_PHYSX_STEP", NULL);
    SetEnvironmentVariableA("CRYO_PHYSX_MULTIGPU", NULL);
    SetEnvironmentVariableA("CRYO_PHYSX_GPUHEAP", NULL);
    sdk = Proxy_NxCreatePhysicsSDK(0x02070300, NULL, NULL, sdkDesc, &error);
    assert(sdk && !g_sparkLayout && !g_multiGpu);
    sd[0x24/4] = 0x3c888889; /* 1/60 */
    sd[0x28/4] = 2;
    sd[0x78/4] = 4;
    scene = ((PFN_Method1)*Slot(sdk, VT_SDK_CREATESCENE))(sdk, NULL, sd);
    assert(scene && (s = FindScene(scene)) != NULL);
    comp = ((PFN_Method1)*Slot(scene, VT_SCENE_CREATECOMPARTMENT))(scene, NULL, cd);
    assert(comp);
    ((PFN_SetTiming)*Slot(comp, VT_COMPARTMENT_SETTIMING))(comp, NULL, 0.04f, 1, NX_TIMESTEP_FIXED);
    fd[0x40/4] = 1024;
    fd[0x48/4] = 0x41200000;
    fd[0x4c/4] = 0x447a0000;
    fd[0x50/4] = 0x40000000;
    fd[0x54/4] = 0x40400000;
    fd[0x58/4] = 0x3e800000;
    fd[0x5c/4] = 8;
    fd[0x60/4] = 0x41a00000;
    fd[0x64/4] = 0x40c00000;
    fd[0x98/4] = 1;
    fd[0x9c/4] = 3;
    fd[FLUIDDESC_FLAGS/4] = 4 | NX_FF_HARDWARE;
    fd[FLUIDDESC_COMPARTMENT/4] = (unsigned)comp;
    for (i = 0; i < n; ++i) {
        life[i] = 2.25f;
        pos[i][0] = (i % 10) * 0.2f;
        pos[i][1] = ((i / 10) % 10) * 0.2f;
        pos[i][2] = (i / 100) * 0.2f;
    }
    assert(!SparkRequest(vars, 4090, 2) && !SparkRequest(vars, 10, 4096));
    for (i = 0; i < 4; ++i) {
        BOOL tagged = i == 1 || i == 2;
        unsigned route;
        vars[100+26] = i < 2 ? 971.0f : 972.0f;
        vars[100+27] = tagged ? vars[100+26] + 1000 : 0;
        vars[50] = i < 2 ? 5.0f : 2.0f;
        assert(!SparkRequest(vars, 100, 50));  /* wrong colour */
        vars[50] = i < 2 ? 2.0f : 5.0f;
        route = SparkRequest(vars, 100, 50);
        assert(route == (tagged ? i : 0));
        fd[0] = tagged ? (unsigned)&n : 0;
        fd[1] = tagged ? (unsigned)pos : 0;
        fd[3] = tagged ? (unsigned)life : 0;
        fd[0x20/4] = tagged ? 12 : 0;
        fd[0x28/4] = tagged ? 4 : 0;
        fd[FLUIDDESC_FLAGS/4] = 0x3d; /* Active particle updates, as in the game. */
        fd[0xb4/4] = (unsigned)&count[i];
        fd[0xb8/4] = (unsigned)out[i];
        fd[0xd4/4] = 12;
        memcpy(saved, fd, sizeof(saved));
        fluids[i] = CreateRoutedFluid(scene, NULL, fd, route);
        assert(fluids[i] && IsGpu(fluids[i]) == !tagged);
        assert(!memcmp(saved, fd, sizeof(saved)));
    }
    assert(s->cpu && s->cpuSparks[0] == 1 && s->cpuSparks[1] == 1);
    assert(s->sparks.used == 2 && s->sparks.trace[0].fluid == fluids[1] && s->sparks.trace[1].fluid == fluids[2]);
    assert(!s->sparkRetries && !s->fallbacks && s->peakGpu == 2 && s->created == 4);
    /* A second SDK request can change the default while this timer is live.
     * New scenes should skip pacing, but the first must still wait at 60 Hz. */
    {
        SceneState next = {0};
        LARGE_INTEGER now;
        void *again;
        assert(s->frameTimer && g_capHz == 60);
        SetEnvironmentVariableA("CRYO_PHYSX_TIMER", "0");
        again = Proxy_NxCreatePhysicsSDK(0x02070300, NULL, NULL, sdkDesc, &error);
        assert(again == sdk && !g_capHz);
        next.canPace = TRUE;
        StartSceneTimer(&next);
        assert(!next.frameTimer);
        QueryPerformanceCounter(&now);
        s->simLast = now.QuadPart;
        PaceScene(s, &now);
        assert(s->frameTimer && (now.QuadPart - s->simLast) * 60 >= g_qpf.QuadPart);
        s->simLast = 0;
        ((void (__cdecl *)(void *))g_fn[9])(again);
        puts("Passed: active scene keeps pacing after SDK timer setting changes to zero");
    }
    /* The game compartment's 1/60 s x3, limited to two CPU steps per call (rc7). */
    Timing(s->cpu, VT_COMPARTMENT_GETTIMING, 1 / 60.0f, 2, NX_TIMESTEP_FIXED);
    for (i = 0; i < 120; ++i) {
        ((PFN_Simulate)*Slot(scene, VT_SCENE_SIMULATE))(scene, NULL, 1 / 60.0f);
        assert(((PFN_FetchResults)*Slot(scene, VT_SCENE_FETCHRESULTS))(scene, NULL, 1, TRUE, NULL));
        assert(count[1] == 1000 && count[2] == 1000);
    }
    assert(s->sparks.samples && s->sparks.trace[0].peak == 1000 && s->sparks.trace[1].peak == 1000);
    assert(s->costs.published == 120 && s->costs.rows[0].seq == 65 && s->costs.rows[0].end == 65);
    assert(s->costs.rows[0].active == 2 && s->costs.rows[0].bursts == 2);
    PublishCost(s, 0); /* duplicate completion must not publish twice */
    assert(s->costs.published == 120);
    assert(!s->sparks.trace[0].drained && !s->sparks.trace[1].drained);
    for (i = 0; i < 30; ++i) {
        ((PFN_Simulate)*Slot(scene, VT_SCENE_SIMULATE))(scene, NULL, 1 / 60.0f);
        assert(((PFN_FetchResults)*Slot(scene, VT_SCENE_FETCHRESULTS))(scene, NULL, 1, TRUE, NULL));
    }
    assert(!count[1] && !count[2]);
    assert(s->sparks.trace[0].drained && s->sparks.trace[1].drained);
    assert(!s->sparks.trace[0].lost && !s->sparks.trace[1].lost);
    puts("Passed: two real CPU bursts expired, their live fluids were observed without releasing them");
    CheckCosts(s, 0);
    /* The standalone SDK has no game renderer. Use a fixture for that part,
     * then add real particles to both expired fluids. One refill is
     * unsolicited, the other is a new owner of the reserved negative ID. */
    {
        typedef void (__fastcall *AddBatch)(void *, void *, const unsigned *);
        unsigned batch[16] = {0};
        SparkTrace *t = &s->sparks.trace[0];
        SparkTrace *negative = &s->sparks.trace[1];
        unsigned ids[] = {2, 4, 6};
        assert(!s->sparks.view && !t->seenDraw && !t->ownerSeen);
        assert(!g_recycle && !VerifiedGame());
        testObjects[0] = (unsigned)ids;
        testObjects[2] = ARRAYSIZE(ids);
        testManager[0x64/4] = (unsigned)testFluid;
        testManager[0x6c/4] = 1;
        testFluid[0x54/4] = (unsigned)fluids[2];
        testFluid[0x3c/4] = (unsigned)&count[2];
        testFluid[0x58/4] = negative->gameId = 103;
        testFluid[0x2c/4] = 5;
        testFluid[0x64/4] = negative->owner = 3;
        negative->seenDraw = negative->ownerSeen = TRUE;
        negative->clearFrames = RENDER_HOLD - 1;
        assert(!RecycleSpark(s, 1, 6, InspectFixture));
        ++negative->clearFrames;
        assert(RecycleSpark(s, 1, 6, InspectFixture) == 103);
        assert(!RecycleSpark(s, 1, 4, InspectFixture));
        assert(s->sparks.trace[2].fluid == fluids[2] && negative->passed);
        batch[0] = (unsigned)&n;
        batch[1] = (unsigned)pos;
        batch[3] = (unsigned)life;
        batch[8] = 12;
        batch[10] = 4;
        ((AddBatch)*Slot(fluids[1], 0x24))(fluids[1], NULL, batch);
        ((AddBatch)*Slot(s->sparks.trace[2].fluid, 0x24))(fluids[2], NULL, batch);
        for (i = 0; i < 3; ++i) {
            ((PFN_Simulate)*Slot(scene, VT_SCENE_SIMULATE))(scene, NULL, 1 / 60.0f);
            assert(((PFN_FetchResults)*Slot(scene, VT_SCENE_FETCHRESULTS))(scene, NULL, 1, TRUE, NULL));
        }
        assert(count[1] == n && count[2] == n && t->refilled && !negative->refilled);
        assert(s->sparks.trace[2].peak == n && !s->sparks.trace[2].refilled);
        assert(((GetCount)*Slot(scene, VT_SCENE_COUNT))(scene, NULL) == 4);
        CheckCosts(s, n);
        assert(s->costs.rows[(s->costs.published-1) % COST_ROWS].bursts == 3);
        puts("Passed: SDK refill on reserved ID, independent late refill detected, no extra allocations");
    }
    {
        unsigned samples = s->sparks.samples, seq = s->costs.published;
        const CostRow *row = &s->costs.rows[seq % COST_ROWS];
        ((PFN_Simulate)*Slot(scene, VT_SCENE_SIMULATE))(scene, NULL, 0.001f);
        assert(((PFN_FetchResults)*Slot(scene, VT_SCENE_FETCHRESULTS))(scene, NULL, 1, TRUE, NULL));
        assert(row->seq == seq+1 && !row->sceneSteps && (row->flags & COST_ZERO_STEP));
        assert(s->sparks.samples == samples);
        s->cost.enabled = FALSE;
        ((PFN_Simulate)*Slot(scene, VT_SCENE_SIMULATE))(scene, NULL, 1/60.0f);
        assert(((PFN_FetchResults)*Slot(scene, VT_SCENE_FETCHRESULTS))(scene, NULL, 1, TRUE, NULL));
        assert((unsigned)s->costs.published == seq+1 && s->sparks.samples == samples+1);
        s->cost.enabled = TRUE;
    }
    for (i = 0; i < 4; ++i) ((ReleaseScene)*Slot(scene, 0x1a4))(scene, NULL, fluids[i]);
    ((PFN_Simulate)*Slot(scene, VT_SCENE_SIMULATE))(scene, NULL, 1 / 60.0f);
    assert(((PFN_FetchResults)*Slot(scene, VT_SCENE_FETCHRESULTS))(scene, NULL, 1, TRUE, NULL));
    assert(s->sparks.trace[0].lost && !s->sparks.trace[1].lost && s->sparks.trace[2].lost);
    assert(s->costs.rows[(s->costs.published-1) % COST_ROWS].flags & COST_UNKNOWN_SPARKS);
    puts("Passed: cost trace wrap, active/idle counts, duplicate completion, zero steps, opt-out and release");
    ((ReleaseScene)*Slot(sdk, VT_SDK_RELEASESCENE))(sdk, NULL, scene);
    ((void (__cdecl *)(void *))g_fn[9])(sdk);
    puts("Passed: two 1000-particle CPU sparks, GPU before and after, 120 steps, no overflow");
}

int main(int argc, char **argv)
{
    setbuf(stdout, NULL);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    /* test_chronos.py invokes this inside a temporary fixture only. */
    if (argc == 2 && !strcmp(argv[1], "--test-tags")) {
        WCHAR path[MAX_PATH];
        DWORD n=GetCurrentDirectoryW(MAX_PATH,path);
        assert(n && n+2<MAX_PATH && GetFileAttributesW(L"Cryostasis.exe")==INVALID_FILE_ATTRIBUTES);
        wcscat(path,L"\\");
        printf("Tag status %d\n",InstallTags(path));
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "--verify-game")) {
        WCHAR path[MAX_PATH];
        assert(MultiByteToWideChar(CP_ACP, 0, argv[2], -1, path, MAX_PATH));
        assert(RecycleImage(path) && !VerifiedGame());
        puts("Passed: accepted game image and rejected test executable");
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--sparks")) {
        SparkTest();
        return 0;
    }
    PacingTest();
    RenderTest();
    SparkStudyTest();
    PoolTable();
    GameLayout();
    Smoke();
    return 0;
}
