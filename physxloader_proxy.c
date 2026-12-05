/*
 * Cryostasis GPU PhysX fluid fix - PhysXLoader.dll proxy
 *
 * Root cause of "Could not create fluid / Probably invalid fluid parameters":
 *   The PhysX 2.7.3 GPU runtime (PhysXCore.dll v2.7.3, NgScene.cpp) refuses to
 *   create more than 16 fluids per GPU scene:
 *     "NxFluidDesc::ERROR more then 16 Fluids created.  Exceeded GPU limit!"
 *   Cryostasis creates a new NxFluid for many effects (water splashes, Chronos
 *   annihilation sparks, ...). In heavy scenes more than 16 exist at once,
 *   NxScene::createFluid returns NULL and the game aborts.
 *
 * Fix:
 *   This DLL sits in the game folder as PhysXLoader.dll, forwards every export to
 *   NVIDIA's real PhysXLoader.dll, and hooks NxScene::createFluid. When the GPU
 *   refuses a fluid (all 16 GPU fluid slots in use), that one fluid is created in a
 *   CPU fluid compartment instead, with identical parameters. Fluids 1-16 stay on
 *   the GPU; nothing else changes. GPU slots free up again as fluids are released.
 *
 *   It also drops NxFluid::setViscosity calls with values <= 0. The game re-applies
 *   viscosity 0 to spark fluids continuously; PhysX ignores every such call but
 *   reports an error each time, which caused heavy stutter in effect-heavy scenes.
 *
 * Build: build.cmd (MSVC, x86).
 */
#include <windows.h>
#include <string.h>

/* ---- NVIDIA real loader -------------------------------------------------- */

static const char *g_names[10] = {
    "NxCreateModule", "NxCreatePhysicsSDK", "NxCreatePhysicsSDKWithID",
    "NxGetCookingLib", "NxGetCookingLibWithID", "NxGetFoundationSDK",
    "NxGetPhysicsSDK", "NxGetPhysicsSDKAllocator", "NxGetUtilLib",
    "NxReleasePhysicsSDK"};
static FARPROC g_fn[10];
static HMODULE g_real;
static volatile LONG g_initDone;

static void LogLine(const char *msg);

static HMODULE LoadRealLoader(void)
{
    static const char *envs[2] = {"%ProgramFiles(x86)%", "%ProgramFiles%"};
    char path[MAX_PATH * 2];
    int i;
    for (i = 0; i < 2; i++) {
        DWORD n = ExpandEnvironmentStringsA(envs[i], path, MAX_PATH);
        HMODULE h;
        if (n == 0 || n >= MAX_PATH || path[0] == '%')
            continue;
        strcat(path, "\\NVIDIA Corporation\\PhysX\\Common\\PhysXLoader.dll");
        h = LoadLibraryA(path);
        if (h)
            return h;
    }
    return NULL;
}

static void __cdecl EnsureInit(void)
{
    int i;
    if (g_initDone)
        return;
    g_real = LoadRealLoader();
    if (!g_real) {
        LogLine("ERROR: NVIDIA PhysXLoader.dll not found in Program Files\\NVIDIA Corporation\\PhysX\\Common");
        MessageBoxA(NULL,
                    "PhysXFluidFix: NVIDIA PhysX Legacy (PhysXLoader.dll) was not found.\n"
                    "Install NVIDIA PhysX Legacy System Software, or delete PhysXLoader.dll from the game folder.",
                    "Cryostasis PhysX fluid fix", MB_ICONERROR);
        ExitProcess(1);
    }
    for (i = 0; i < 10; i++)
        g_fn[i] = GetProcAddress(g_real, g_names[i]);
    InterlockedExchange(&g_initDone, 1);
}

/* Exports other than NxCreatePhysicsSDK jump straight to the real loader. */
#define FORWARD(name, idx)                          \
    __declspec(naked) void Fwd_##name(void)          \
    {                                                \
        __asm call EnsureInit                        \
        __asm jmp dword ptr [g_fn + idx * 4]         \
    }

FORWARD(NxCreateModule, 0)
FORWARD(NxCreatePhysicsSDKWithID, 2)
FORWARD(NxGetCookingLib, 3)
FORWARD(NxGetCookingLibWithID, 4)
FORWARD(NxGetFoundationSDK, 5)
FORWARD(NxGetPhysicsSDK, 6)
FORWARD(NxGetPhysicsSDKAllocator, 7)
FORWARD(NxGetUtilLib, 8)
FORWARD(NxReleasePhysicsSDK, 9)

/* ---- logging -------------------------------------------------------------- */

static char g_logPath[MAX_PATH];

static void LogLine(const char *msg)
{
    HANDLE f;
    DWORD w;
    SYSTEMTIME t;
    char buf[512];
    if (!g_logPath[0])
        return;
    f = CreateFileA(g_logPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return;
    GetLocalTime(&t);
    wsprintfA(buf, "%04d-%02d-%02d %02d:%02d:%02d  %s\r\n", t.wYear, t.wMonth, t.wDay, t.wHour,
              t.wMinute, t.wSecond, msg);
    WriteFile(f, buf, (DWORD)strlen(buf), &w, NULL);
    CloseHandle(f);
}

/* ---- PhysX 2.7.3 layout (verified against Cryostasis + PhysXCore 2.7.3) ---- */

#define VT_SDK_CREATESCENE        0x010
#define VT_SCENE_CREATECOMPARTMENT 0x050
#define VT_SCENE_CREATEFLUID      0x1a0
#define VT_SCENE_RELEASEFLUID     0x1a4
#define VT_COMPARTMENT_SETTIMING  0x018

#define FLUIDDESC_SIZE            0x140
#define FLUIDDESC_FLAGS           0x11c
#define FLUIDDESC_COMPARTMENT     0x128
#define NX_FF_HARDWARE            0x10

#define NX_SCT_FLUID              1
#define NX_DC_CPU                 0xffff0000u

/* thiscall methods are called/hooked through __fastcall (ecx = this, edx unused). */
typedef void *(__fastcall *PFN_Method1)(void *self, void *edx, const void *arg);
typedef void(__fastcall *PFN_SetTiming)(void *self, void *edx, float maxTimestep, unsigned maxIter, unsigned method);
typedef void *(__cdecl *PFN_CreateSDK)(unsigned ver, void *alloc, void *out, const void *desc, void *err);

static PFN_Method1 g_origCreateScene;
static PFN_Method1 g_origCreateFluid;
static PFN_Method1 g_origReleaseFluid;

/* live fluid tracking, for the log */
#define MAX_TRACKED 512
static void *g_cpuFluidList[MAX_TRACKED];
static LONG g_liveGpu, g_liveCpu, g_peakGpu;

static void *g_cpuScene;       /* scene that owns g_cpuCompartment */
static void *g_cpuCompartment; /* CPU fluid compartment for overflow fluids */
static LONG g_gpuFluids, g_cpuFluids;

static int PatchVtableSlot(void *obj, unsigned off, void *hook, void **orig)
{
    void **slot = (void **)(*(char **)obj + off);
    DWORD old;
    if (*slot == hook)
        return 1; /* this vtable is already hooked; *orig belongs to it */
    if (!VirtualProtect(slot, sizeof(void *), PAGE_EXECUTE_READWRITE, &old))
        return 0;
    /* Always take the original from the vtable being patched: PhysXCore.dll can be
       unloaded and reloaded (at another address) when the game recreates the SDK. */
    *orig = *slot;
    *slot = hook;
    VirtualProtect(slot, sizeof(void *), old, &old);
    FlushInstructionCache(GetCurrentProcess(), slot, sizeof(void *));
    return 1;
}

static void *GetCpuCompartment(void *scene)
{
    unsigned desc[7];
    PFN_Method1 createCompartment;
    void *comp;
    if (g_cpuScene == scene && g_cpuCompartment)
        return g_cpuCompartment;

    /* NxCompartmentDesc: type, deviceCode, gridHashCellSize, gridHashTablePower,
       flags, threadMask, timeScale - same as the game's GPU fluid compartment,
       but on the CPU. */
    desc[0] = NX_SCT_FLUID;
    desc[1] = NX_DC_CPU;
    *(float *)&desc[2] = 100.0f;
    desc[3] = 8;
    desc[4] = 8;
    desc[5] = 0;
    *(float *)&desc[6] = 1.0f;
    createCompartment = *(PFN_Method1 *)(*(char **)scene + VT_SCENE_CREATECOMPARTMENT);
    comp = createCompartment(scene, NULL, desc);
    if (comp) {
        /* match the game's fluid compartment timing: setTiming(0.04, 1, NX_TIMESTEP_FIXED) */
        PFN_SetTiming setTiming = *(PFN_SetTiming *)(*(char **)comp + VT_COMPARTMENT_SETTIMING);
        setTiming(comp, NULL, 0.04f, 1, 0);
        LogLine("Created CPU fluid compartment for fluids beyond the 16-fluid GPU limit");
    } else {
        LogLine("ERROR: could not create CPU fluid compartment");
    }
    g_cpuScene = scene;
    g_cpuCompartment = comp;
    return comp;
}

/* ---- NxFluid::setViscosity filter ------------------------------------------
 * The game re-applies each fluid emitter's viscosity continuously. Spark effects
 * use viscosity 0, which PhysX rejects every time ("Viscosity needs to be positive,
 * NxFluid::setViscosity() ignored") after formatting an error and calling the
 * game's error handler - thousands of times per second when many sparks are on
 * screen, which causes stutter. Dropping those calls here gives exactly the same
 * simulation result (PhysX ignores them anyway) without the error path. */
#define VT_FLUID_SETVISCOSITY     0x06c
#define RVA_SETVISCOSITY_273      0xfb2e0 /* PhysXCore.dll 2.7.3.57 */

typedef void(__fastcall *PFN_SetFloat)(void *self, void *edx, float v);
static PFN_SetFloat g_origSetViscosity;
static void *g_fluidVtableHooked;
static LONG g_viscositySkipped;

static void __fastcall Hook_SetViscosity(void *fluid, void *edx, float v)
{
    if (!(v > 0.0f)) { /* PhysX would reject it: skip the error report */
        g_viscositySkipped++;
        return;
    }
    g_origSetViscosity(fluid, edx, v);
}

static void HookFluidVtable(void *fluid)
{
    void *vt = *(void **)fluid, *fn;
    HMODULE core;
    if (vt == g_fluidVtableHooked)
        return;
    g_fluidVtableHooked = vt;
    fn = *(void **)((char *)vt + VT_FLUID_SETVISCOSITY);
    core = GetModuleHandleA("PhysXCore.dll");
    if (fn == (void *)Hook_SetViscosity)
        return;
    if (!core || (char *)fn - (char *)core != RVA_SETVISCOSITY_273) {
        LogLine("setViscosity filter not installed (unexpected PhysXCore build)");
        return;
    }
    if (PatchVtableSlot(fluid, VT_FLUID_SETVISCOSITY, (void *)Hook_SetViscosity, (void **)&g_origSetViscosity))
        LogLine("setViscosity filter installed (drops viscosity <= 0 that PhysX rejects)");
}

static void *__fastcall Hook_CreateFluid(void *scene, void *edx, const void *desc)
{
    unsigned char copy[FLUIDDESC_SIZE];
    unsigned flags;
    void *fluid = g_origCreateFluid(scene, edx, desc);
    if (fluid || !desc) {
        if (fluid) {
            HookFluidVtable(fluid);
            InterlockedIncrement(&g_gpuFluids);
            if (++g_liveGpu > g_peakGpu) {
                char msg[96];
                g_peakGpu = g_liveGpu;
                wsprintfA(msg, "New peak of live fluids on GPU: %ld (limit 16)", g_peakGpu);
                LogLine(msg);
            }
        }
        return fluid;
    }

    flags = *(const unsigned *)((const char *)desc + FLUIDDESC_FLAGS);
    if (!(flags & NX_FF_HARDWARE))
        return NULL; /* software fluid failed for some other reason: leave it to the game */

    memcpy(copy, desc, FLUIDDESC_SIZE);
    *(unsigned *)(copy + FLUIDDESC_FLAGS) = flags & ~NX_FF_HARDWARE;
    *(void **)(copy + FLUIDDESC_COMPARTMENT) = GetCpuCompartment(scene);
    if (!*(void **)(copy + FLUIDDESC_COMPARTMENT))
        return NULL;

    fluid = g_origCreateFluid(scene, edx, copy);
    if (fluid) {
        int i;
        HookFluidVtable(fluid);
        for (i = 0; i < MAX_TRACKED; i++)
            if (!g_cpuFluidList[i]) { g_cpuFluidList[i] = fluid; break; }
        g_liveCpu++;
    }
    {
        char msg[160];
        LONG n = fluid ? InterlockedIncrement(&g_cpuFluids) : g_cpuFluids;
        wsprintfA(msg, "GPU fluid limit reached: fluid created on CPU instead (%s, CPU overflow fluids so far: %ld)",
                  fluid ? "ok" : "FAILED", n);
        LogLine(msg);
    }
    return fluid;
}

static void *__fastcall Hook_ReleaseFluid(void *scene, void *edx, const void *fluid)
{
    int i, cpu = 0;
    if (fluid) {
        for (i = 0; i < MAX_TRACKED; i++)
            if (g_cpuFluidList[i] == fluid) { g_cpuFluidList[i] = NULL; cpu = 1; break; }
        if (cpu) g_liveCpu--; else if (g_liveGpu > 0) g_liveGpu--;
    }
    return g_origReleaseFluid(scene, edx, fluid);
}

static void *__fastcall Hook_CreateScene(void *sdk, void *edx, const void *desc)
{
    void *scene = g_origCreateScene(sdk, edx, desc);
    char msg[128];
    wsprintfA(msg, "createScene -> %p (invalid setViscosity calls dropped so far: %ld)", scene, g_viscositySkipped);
    LogLine(msg);
    if (scene) {
        int i;
        /* a new scene starts with no fluids */
        g_liveGpu = g_liveCpu = 0;
        for (i = 0; i < MAX_TRACKED; i++) g_cpuFluidList[i] = NULL;
        g_cpuScene = NULL;
        g_cpuCompartment = NULL;
        if (PatchVtableSlot(scene, VT_SCENE_CREATEFLUID, (void *)Hook_CreateFluid, (void **)&g_origCreateFluid) &&
            PatchVtableSlot(scene, VT_SCENE_RELEASEFLUID, (void *)Hook_ReleaseFluid, (void **)&g_origReleaseFluid))
            LogLine("Scene created: createFluid hook installed");
        else
            LogLine("ERROR: could not hook createFluid/releaseFluid");
    }
    return scene;
}

/* Exported as NxCreatePhysicsSDK */
void *__cdecl Proxy_NxCreatePhysicsSDK(unsigned ver, void *alloc, void *out, const void *desc, void *err)
{
    void *sdk;
    char msg[96];
    EnsureInit();
    sdk = ((PFN_CreateSDK)g_fn[1])(ver, alloc, out, desc, err);
    wsprintfA(msg, "NxCreatePhysicsSDK(version %08x) -> %s, PhysXCore.dll at %p", ver, sdk ? "ok" : "failed",
              (void *)GetModuleHandleA("PhysXCore.dll"));
    LogLine(msg);
    if (sdk && !PatchVtableSlot(sdk, VT_SDK_CREATESCENE, (void *)Hook_CreateScene, (void **)&g_origCreateScene))
        LogLine("ERROR: could not hook createScene");
    return sdk;
}

/* Diagnostics: record serious CPU exceptions (module + offset) in the log. */
static LONG g_excLogged;

static LONG CALLBACK ExceptionLogger(EXCEPTION_POINTERS *ep)
{
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    if ((code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_ILLEGAL_INSTRUCTION ||
         code == EXCEPTION_STACK_OVERFLOW || code == EXCEPTION_INT_DIVIDE_BY_ZERO ||
         code == EXCEPTION_PRIV_INSTRUCTION || code == 0xC0000409 /* stack buffer overrun */) &&
        InterlockedIncrement(&g_excLogged) <= 20) {
        char mod[MAX_PATH] = "?", msg[MAX_PATH + 160];
        HMODULE hm = NULL;
        void *addr = ep->ExceptionRecord->ExceptionAddress;
        char *name;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCSTR)addr, &hm))
            GetModuleFileNameA(hm, mod, MAX_PATH);
        name = strrchr(mod, '\\');
        wsprintfA(msg, "Exception %08lx at %s+%lx (info %lx %lx)", code, name ? name + 1 : mod,
                  (unsigned long)((char *)addr - (char *)hm),
                  ep->ExceptionRecord->NumberParameters > 0 ? (unsigned long)ep->ExceptionRecord->ExceptionInformation[0] : 0,
                  ep->ExceptionRecord->NumberParameters > 1 ? (unsigned long)ep->ExceptionRecord->ExceptionInformation[1] : 0);
        LogLine(msg);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH) {
        char *slash;
        DisableThreadLibraryCalls(inst);
        if (GetModuleFileNameA(inst, g_logPath, MAX_PATH) && (slash = strrchr(g_logPath, '\\')) != NULL)
            strcpy(slash + 1, "PhysXFluidFix.log");
        else
            g_logPath[0] = 0;
        AddVectoredExceptionHandler(1, ExceptionLogger);
        LogLine("---- game started (Cryostasis PhysX Fix 1.0.0) ----");
    }
    (void)reserved;
    return TRUE;
}
