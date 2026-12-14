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
#include <intrin.h>
#include <mmsystem.h>
#pragma comment(lib, "winmm.lib")
#include <string.h>
#include <float.h>
#include <limits.h>
#include <wincrypt.h>
#pragma comment(lib, "advapi32.lib")
#include <stdio.h>
#include <stdlib.h>

/* ---- NVIDIA real loader -------------------------------------------------- */

static const char *g_names[10] = {
    "NxCreateModule", "NxCreatePhysicsSDK", "NxCreatePhysicsSDKWithID",
    "NxGetCookingLib", "NxGetCookingLibWithID", "NxGetFoundationSDK",
    "NxGetPhysicsSDK", "NxGetPhysicsSDKAllocator", "NxGetUtilLib",
    "NxReleasePhysicsSDK"};
static FARPROC g_fn[10];
static HMODULE g_real;
static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;

static void LogLine(const char *msg);
static void StartLog(void);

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

static BOOL CALLBACK Initialize(PINIT_ONCE once, void *arg, void **context)
{
    int i;
    (void)once; (void)arg; (void)context;
    StartLog();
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
    return TRUE;
}

static void __cdecl EnsureInit(void)
{
    InitOnceExecuteOnce(&g_once, Initialize, NULL, NULL);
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
static HANDLE g_log = INVALID_HANDLE_VALUE;
static void *g_exceptionHandler;

static void StartLog(void)
{
    WIN32_FILE_ATTRIBUTE_DATA info;
    if (!g_logPath[0]) return;
    /* Keep the log small: past 1 MB, the old one becomes PhysXFluidFix.previous.log. */
    if (GetFileAttributesExA(g_logPath, GetFileExInfoStandard, &info) &&
        (info.nFileSizeHigh || info.nFileSizeLow > 1024 * 1024)) {
        char prev[MAX_PATH];
        size_t n = strlen(g_logPath);
        if (n > 4 && n + sizeof(".previous") < MAX_PATH) {
            memcpy(prev, g_logPath, n - 4);
            strcpy(prev + n - 4, ".previous.log");
            MoveFileExA(g_logPath, prev, MOVEFILE_REPLACE_EXISTING);
        }
    }
    g_log = CreateFileA(g_logPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    LogLine("---- game started (Cryostasis PhysX Fix 1.3.1-rc10) ----");
}

static void LogLine(const char *msg)
{
    DWORD w;
    SYSTEMTIME t;
    char buf[512];
    if (g_log == INVALID_HANDLE_VALUE)
        return;
    GetLocalTime(&t);
    wsprintfA(buf, "%04d-%02d-%02d %02d:%02d:%02d  %s\r\n", t.wYear, t.wMonth, t.wDay, t.wHour,
              t.wMinute, t.wSecond, msg);
    WriteFile(g_log, buf, (DWORD)strlen(buf), &w, NULL);
}

/* ---- PhysX 2.7.3 layout (verified against Cryostasis + PhysXCore 2.7.3) ---- */

#define VT_SDK_CREATESCENE        0x010
#define VT_SCENE_CREATECOMPARTMENT 0x050
#define VT_SCENE_CREATEFLUID      0x1a0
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

/* Checked against the x86 2.7.3.57 runtime. Check both image and method
 * addresses before touching any vtable. A reloaded DLL may have the same base. */
#define VT_SDK_RELEASESCENE       0x014
#define VT_SCENE_COUNT            0x1a8
#define VT_SCENE_FLUIDS           0x1ac
#define VT_FLUID_WRITEDATA        0x030
#define GPU_LIMIT                 16    /* GPU fluids per compartment */
#define EXTRA_GPU                 3     /* most extra GPU compartments: 64 GPU fluids in all */
#define NX_DC_GPU_AUTO            0xffff0001u
#define MAX_TRACKED               128
#define VT_SCENE_SETTIMING        0x100
#define VT_SCENE_GETTIMING        0x104
#define VT_COMPARTMENT_GETTIMING  0x01c
#define VT_SCENE_SIMULATE         0x1e8
#define VT_SCENE_FETCHRESULTS     0x1f0
typedef void (__fastcall *PFN_Simulate)(void *, void *, float);
typedef BOOL (__fastcall *PFN_FetchResults)(void *, void *, unsigned, BOOL, unsigned *);
#define NX_TIMESTEP_FIXED         0
#define NX_TIMESTEP_INHERIT       2
typedef void (__fastcall *PFN_GetTiming)(void *, void *, float *, unsigned *, unsigned *, unsigned *);
typedef void (__fastcall *ReleaseScene)(void *, void *, void *);
typedef unsigned (__fastcall *GetCount)(void *, void *);
typedef void **(__fastcall *GetFluids)(void *, void *);
typedef float (__fastcall *GetFloat)(void *, void *);
typedef void (__fastcall *SetFloat)(void *, void *, float);
typedef struct { unsigned *count; unsigned unused[15]; } ParticleData;
typedef ParticleData *(__fastcall *GetWriteData)(void *, void *, ParticleData *);
static PFN_Method1 g_origCreateScene, g_origCreateFluid, g_origCreateCompartment;
static ReleaseScene g_origReleaseScene;
static BYTE *g_core;
static BOOL g_profile, g_compare, g_predict;
static unsigned g_multiGpu;         /* extra GPU compartments allowed (0-3) */
static unsigned g_stepHz;           /* fluid step rate; 0 keeps the game's step */
static BOOL g_stepScene;            /* CRYO_PHYSX_STEP given: also rescale the scene */
static PFN_SetTiming g_origSetTiming, g_origCompSetTiming;
static PFN_Simulate g_origSimulate;
static PFN_FetchResults g_origFetchResults;
static LARGE_INTEGER g_qpf;
static LONG g_timingLogs;
static SRWLOCK g_lock = SRWLOCK_INIT;

/* PhysX's GPU path mirrors data through two fixed pools reserved at SDK creation:
 * pinned host memory (its "CpuHeap") and GPU memory at the same offsets. Both are
 * 128 MB unless the SDK descriptor sets an undocumented flag (bit 31 of +0x10),
 * then +0x14 gives the size in MB. When the pinned pool is full, PhysX logs
 * "CpuHeapMalloc failure" and copies into the NULL it got back (PhysXCore+28f884).
 * Each GPU fluid compartment takes a large share, so the proxy enlarges the pools
 * with 4 GB, measures the pinned pool, and only adds GPU compartments with room. */
#define NX_SDKF_GPU_HEAP          0x80000000u
#define RVA_GPU_CONTEXT           0x2f5ce8   /* -> manager -> context */
#define RVA_HEAP_VTABLE           0x2c8efc   /* shared by the pinned and GPU heaps */
#define VT_HEAP_ALLOC             0x08
#define VT_HEAP_FREE              0x0c
#define VT_HEAP_OP4               0x10
#define VT_HEAP_OP5               0x14
#define POOL_SLOTS                (1u << 16)
typedef void *(__fastcall *PFN_HeapAlloc)(void *, void *, unsigned);
typedef unsigned (__fastcall *PFN_HeapFree)(void *, void *, void *);
typedef unsigned (__fastcall *PFN_Heap2)(void *, void *, unsigned, unsigned);
static PFN_HeapAlloc g_origHeapAlloc;
static PFN_HeapFree g_origHeapFree;
static PFN_Heap2 g_origHeapOp4, g_origHeapOp5;
static void *volatile g_pinnedHeap;
static unsigned g_poolSize, g_poolUsed, g_poolPeak, g_poolCount, g_gpuHeapMb;
static LONG g_poolFails, g_poolOp4, g_poolOp5;
static BOOL g_poolGauge;
static struct PoolEntry { void *p; unsigned size; } *g_poolMap;
static SRWLOCK g_poolLock = SRWLOCK_INIT;
static void PoolText(char *buf, size_t size);

static void **Slot(void *obj, unsigned off)
{
    return (void **)(*(BYTE **)obj + off);
}

static BOOL Matches(void *obj, unsigned off, unsigned rva, void *hook)
{
    void *fn = *Slot(obj, off);
    return fn == g_core + rva || (hook && fn == hook);
}

/* Called under g_lock. Original is published before making the hook callable. */
static BOOL Patch(void *obj, unsigned off, unsigned rva, void *hook, void **orig)
{
    void **slot = Slot(obj, off);
    DWORD old;
    if (*slot == hook) return *orig == g_core + rva;
    if (*slot != g_core + rva || !VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &old))
        return FALSE;
    *orig = *slot;
    InterlockedExchangePointer(slot, hook);
    VirtualProtect(slot, sizeof(*slot), old, &old);
    return TRUE;
}

/* The runtime's getters read the current scalar directly. This also handles
 * external changes, ignored writes, resets and recycled object addresses.
 * Response has a reversed setter/getter order. Zero is legal for response
 * and damping. Leave NaNs and infinities to the original implementation. */
enum Domain { POSITIVE, NONNEGATIVE, UNIT_INTERVAL };
typedef struct {
    const char *name;
    unsigned setOff, setRva, getOff, getRva;
    enum Domain range;
    SetFloat hook, original;
    volatile LONG invalid, same, forwarded;
} Property;

static void Filter(unsigned i, void *fluid, void *edx, float value);
#define SETTER(name, i) static void __fastcall name(void *f, void *d, float v) { Filter(i, f, d, v); }
SETTER(Stiffness, 0)
SETTER(Viscosity, 1)
SETTER(Damping, 2)
SETTER(StaticRest, 3)
SETTER(StaticAdhesion, 4)
SETTER(DynamicRest, 5)
SETTER(DynamicAdhesion, 6)
SETTER(Response, 7)
static Property g_props[] = {
    {"stiffness",       0x64, 0xfb1b0, 0x60, 0xfb1a0, POSITIVE, Stiffness},
    {"viscosity",       0x6c, 0xfb2e0, 0x68, 0xfb2d0, POSITIVE, Viscosity},
    {"damping",         0x74, 0xfb410, 0x70, 0xfb400, NONNEGATIVE, Damping},
    {"staticRest",      0x94, 0xfb650, 0x90, 0xfb640, UNIT_INTERVAL, StaticRest},
    {"staticAdhesion",  0x9c, 0xfb790, 0x98, 0xfb780, UNIT_INTERVAL, StaticAdhesion},
    {"dynamicRest",     0xac, 0xfb8d0, 0xa8, 0xfb8c0, UNIT_INTERVAL, DynamicRest},
    {"dynamicAdhesion", 0xb4, 0xfba10, 0xb0, 0xfba00, UNIT_INTERVAL, DynamicAdhesion},
    {"response",        0xc0, 0xfbb40, 0xc4, 0xfbc60, NONNEGATIVE, Response}
};

static void Filter(unsigned i, void *fluid, void *edx, float value)
{
    Property *p = &g_props[i];
    if (_finite(value)) {
        if (value < 0 || (p->range == POSITIVE && value == 0) ||
            (p->range == UNIT_INTERVAL && value > 1)) {
            InterlockedIncrement(&p->invalid);
            return;
        }
        if (g_compare && ((GetFloat)*Slot(fluid, p->getOff))(fluid, NULL) == value) {
            if (g_profile) InterlockedIncrement(&p->same);
            return;
        }
    }
    if (g_profile) InterlockedIncrement(&p->forwarded);
    p->original(fluid, edx, value);
}

static BOOL HookProperties(void *fluid)
{
    unsigned i;
    BOOL ok = TRUE;
    if (*(BYTE **)fluid != g_core + 0x2afe0c) return FALSE;
    AcquireSRWLockExclusive(&g_lock);
    for (i = 0; i < ARRAYSIZE(g_props); ++i) {
        Property *p = &g_props[i];
        if (!Matches(fluid, p->getOff, p->getRva, NULL) ||
            !Patch(fluid, p->setOff, p->setRva, p->hook, (void **)&p->original))
            ok = FALSE;
    }
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}

/* A slot refers to one burst generation in this scene's history. Reuse
 * transfers the existing game ID. PhysX objects always retain one owner. */
#define SPARK_SLOTS 3
#define EMPTY_SAMPLES 3
#define RENDER_HOLD 60
#define MAX_RENDER_FLUIDS 256
typedef struct {
    unsigned count, frame;
    float seconds;
    unsigned record[MAX_RENDER_FLUIDS][0x6c / 4];
    BYTE listed[MAX_RENDER_FLUIDS];
} SparkFrame;

typedef struct {
    void *fluid;
    unsigned *counter;  /* identity only, never read across samples */
    unsigned number, colour, birth, peak, zeros, firstEmpty, drained, listIndex;
    BOOL lost, refilled;
    unsigned owner, gameId, row, clearFrames;
    BOOL ownerSeen, seenDraw, changed, relisted, passed, recycled, gpu;
} SparkTrace;

typedef struct {
    SparkTrace trace[MAX_TRACKED];
    unsigned used, skipped, slots[2][SPARK_SLOTS]; /* one-based trace indices */
    unsigned fresh[2], reuse[2], overflow[2], unknown, queued, ownerPresent, ownerUnknown;
    unsigned sampledCall, samples;
    BOOL stepped, disabled;
    unsigned renderFrames, invalidFrames, blocked, pending, neverDrawn;
    unsigned lastFrame;
    float lastSeconds;
    SparkFrame *view;
    BOOL suspended;
    DWORD thread;
} SparkStudy;

/* Read by Measure-Pacing.ps1. Keep writes bounded and off the filesystem.
 * One row per successful ALL_FINISHED, including calls with zero scene steps.
 * Sequence numbers at both ends let the reader reject overwritten rows. */
#define COST_ROWS 64
typedef struct {
    unsigned seq, call, frame, intervalUs, sceneSteps, cpuSteps;
    unsigned simulateUs, gapUs, fetchUs, polls, fetchKCycles;
    unsigned particles[2], active, bursts, fluids, gpuParticles;
    unsigned observeUs, flags, end;
} CostRow;
typedef struct {
    unsigned sceneKey;
    volatile LONG published;
    CostRow rows[COST_ROWS];
} CostBuffer;
typedef struct {
    LONGLONG returned, fetchTicks;
    ULONG64 cycles;
    CostRow row;
    BOOL enabled, pending;
} CostSample;
enum { COST_UNKNOWN_SPARKS=1, COST_UNKNOWN_GPU=2, COST_UNKNOWN_CPU_STEPS=4,
       COST_UNKNOWN_CYCLES=8, COST_ZERO_STEP=16, COST_MIXED_CPU=32,
       COST_GPU_POSITIVE=64, COST_GPU_NEGATIVE=128 };
C_ASSERT(sizeof(CostRow) == 80);

/* PhysX serializes scene modifications in this game. The registry lock only
 * covers registration and lookup, never calls back into the physics engine. */
typedef struct SceneState {
    struct SceneState *next;
    void *scene, *cpu, *extra[EXTRA_GPU];
    unsigned peak, peakGpu, fallbacks, predicted, retries, failed, unknown, created, extraFluids, extras, poolRefusals;
    BOOL prepared, cpuTimed, extraTimed[EXTRA_GPU];
    /* Live GPU fluids and the compartment each one is in. */
    struct { void *fluid, *comp; } gpu[MAX_TRACKED];
    unsigned tracked;
    unsigned samples, peakParticles, peakEmpty, missing;
    LONGLONG worstTicks;
    /* simulate(): calls, PhysX substeps per call (0, 1, 2, 3+), elapsed times */
    unsigned simCalls, simSteps[4];
    float simMin, simMax;
    double simElapsed;
    LONGLONG simFirst, simLast;
    BOOL compartmentLogged, canPace;
    HANDLE frameTimer;
    LONGLONG winPace;
    unsigned winWaits;
    /* Number of completed fetch calls by duration and first CPU fallback.
     * Only counters in the hot path. Report at scene teardown. */
    unsigned fetchCalls[2], fetchSlow[2], fetchVerySlow[2];
    LONGLONG fetchPeak[2];
    /* 10 s timeline: frames, worst frame, time inside simulate and fetchResults */
    LONGLONG winStart, winFrameMax, winSim, winFetch, winFetchMax;
    unsigned winCalls, winSteps;
    unsigned cpuSparks[2], sparkRetries;
    unsigned capHz;  /* Fixed for the lifetime of frameTimer, even across SDK requests. */
    CostBuffer costs;
    CostSample cost;
    SparkStudy sparks;
    /* Trial is opt-in. Never create a second GPU compartment. Reserve at
     * most one allocation per colour for the entire lifetime of this scene. */
    BOOL gpuTrial, gpuStopped;
    unsigned gpuSparks[2];
    void *sparkComp;
} SceneState;
C_ASSERT(FIELD_OFFSET(SceneState, costs) == 0x538);
static SceneState *g_scenes;

/* Frame pacing is on by default: a 1 ms Windows timer and a simulate-call cap.
 * Without the finer timer the engine's frame sleep rounds up to whole 15.6 ms
 * ticks, so Chronos frames needing 16-22 ms drop to 32 fps (47-52 fps with it).
 * CRYO_PHYSX_TIMER=0 turns it off; 30-240 sets the cap in Hz (default 60). */
static unsigned g_capHz = 60;

static unsigned TimerSetting(void)
{
    char value[8];
    DWORD n = GetEnvironmentVariableA("CRYO_PHYSX_TIMER", value, sizeof(value));
    unsigned hz;
    if (!n || n >= sizeof(value)) return 60;
    if (n == 1 && *value == '0') return 0;
    hz = (unsigned)atoi(value);
    return hz >= 30 && hz <= 240 ? hz : 60;
}

/* One balanced request per fluid scene, even for overlapping scenes.
 * Never call multimedia APIs under the loader lock in DllMain. */
static void StartSceneTimer(SceneState *s)
{
    HANDLE timer;
    char msg[96];
    const unsigned cap = g_capHz;
    if (!s->canPace || s->frameTimer || !cap) return;
    timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                  TIMER_MODIFY_STATE | SYNCHRONIZE);
    if (!timer || timeBeginPeriod(1) != TIMERR_NOERROR) {
        if (timer) CloseHandle(timer);
        LogLine("Frame pacing unavailable, keeping original timing");
        return;
    }
    s->capHz = cap;
    s->frameTimer = timer;
    sprintf_s(msg, sizeof(msg), "Frame pacing: 1 ms timer requested, %u Hz simulation call cap active", cap);
    LogLine(msg);
}

static void StopSceneTimer(SceneState *s)
{
    if (!s->frameTimer) return;
    CloseHandle(s->frameTimer);
    s->frameTimer = NULL;
    s->capHz = 0;
    LogLine(timeEndPeriod(1) == TIMERR_NOERROR ? "Frame pacing: 1 ms timer released" :
                                               "Frame pacing: timer release failed");
}

/* Chronos calls simulate once per gameplay frame. Wait only for the unused
 * part of the interval since the previous actual call. A late frame never
 * earns extra calls. Keep the engine's elapsed value and substeps intact. */
static LONGLONG PacingDelay(LONGLONG last, LONGLONG now, LONGLONG hz, unsigned cap)
{
    LONGLONG ticks;
    if (!cap) return 0;
    ticks = (hz + cap - 1) / cap;
    if (!last || now < last || now - last >= ticks) return 0;
    return ticks - (now - last);
}

static void PaceScene(SceneState *s, LARGE_INTEGER *now)
{
    LONGLONG start = now->QuadPart, hz = g_qpf.QuadPart;
    LONGLONG ticks = PacingDelay(s->simLast, start, hz, s->capHz);
    unsigned attempts = 0;
    if (!ticks) return;
    do {
        LARGE_INTEGER due;
        due.QuadPart = -((ticks * 10000000 + hz - 1) / hz);
        if (++attempts > 3 || !SetWaitableTimer(s->frameTimer, &due, 0, NULL, NULL, FALSE) ||
            WaitForSingleObject(s->frameTimer, 50) != WAIT_OBJECT_0) {
            LogLine("Frame pacing wait failed, disabling for this scene");
            StopSceneTimer(s);
            QueryPerformanceCounter(now);
            return;
        }
        QueryPerformanceCounter(now);
        ticks = PacingDelay(s->simLast, now->QuadPart, hz, s->capHz);
    } while (ticks);
    s->winPace += now->QuadPart - start;
    ++s->winWaits;
}

static SceneState *FindScene(void *scene)
{
    SceneState *s;
    AcquireSRWLockShared(&g_lock);
    for (s = g_scenes; s && s->scene != scene; s = s->next) {}
    ReleaseSRWLockShared(&g_lock);
    return s;
}

static void SparkSummary(const SparkStudy *study)
{
    char msg[320];
    unsigned i, drained = 0, refilled = 0, lost = 0, unseen = 0;
    unsigned owners = 0, drawn = 0, changed = 0, relisted = 0, held = 0, redrawn = 0;
    if (!study->used && !study->skipped) return;
    for (i = 0; i < study->used; ++i) {
        const SparkTrace *t = &study->trace[i];
        drained += !!t->drained;
        refilled += !!t->refilled;
        lost += !!t->lost;
        unseen += !t->peak;
        owners += !!t->ownerSeen;
        drawn += !!t->seenDraw;
        changed += !!t->changed;
        relisted += !!t->relisted;
        held += t->clearFrames >= RENDER_HOLD;
        redrawn += t->recycled && t->seenDraw;
    }
    sprintf_s(msg, sizeof(msg), "  Spark diagnostics: tracked=%u skipped=%u samples=%u drained=%u "
              "neverPopulated=%u refilled=%u lost=%u queuedChecks=%u unknownChecks=%u "
              "candidateObjectPresent=%u candidateObjectUnknown=%u",
              study->used, study->skipped, study->samples, drained, unseen, refilled, lost,
              study->queued, study->unknown, study->ownerPresent, study->ownerUnknown);
    LogLine(msg);
    sprintf_s(msg, sizeof(msg), "  Spark render study: frames=%u unreadable=%u ownersSeen=%u drawn=%u held=%u "
              "identityChanged=%u relisted=%u redrawn=%u blockedChecks=%u notDrawnChecks=%u "
              "holdChecks=%u actualReuse=%u suspended=%d",
              study->renderFrames, study->invalidFrames, owners, drawn, held, changed, relisted,
              redrawn, study->blocked, study->neverDrawn, study->pending,
              study->reuse[0] + study->reuse[1], study->suspended);
    LogLine(msg);
    for (i = 0; i < 2; ++i) {
        sprintf_s(msg, sizeof(msg), "  Spark pool %s: slots=%u fresh=%u overflow=%u actualReuse=%u",
                  i ? "negative" : "positive", SPARK_SLOTS, study->fresh[i], study->overflow[i], study->reuse[i]);
        LogLine(msg);
    }
}

static void Summary(const SceneState *s)
{
    char msg[384];
    unsigned i;
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    sprintf_s(msg, sizeof(msg),
        "Scene %p created=%u peakLive=%u peakGPU=%u extraGPUcompartments=%u extraGPUfluids=%u "
        "CPUfallback=%u predictedOK=%u GPUretries=%u failed=%u unclassifiedHWFailures=%u invalidViscosityTotal=%ld",
        s->scene, s->created, s->peak, s->peakGpu, s->extras, s->extraFluids, s->fallbacks, s->predicted,
        s->retries, s->failed, s->unknown, g_props[1].invalid);
    LogLine(msg);
    if (s->cpuSparks[0] || s->cpuSparks[1] || s->sparkRetries) {
        sprintf_s(msg, sizeof(msg), "  Chronos CPU sparks: positive=%u negative=%u normalRouteRetries=%u",
                  s->cpuSparks[0], s->cpuSparks[1], s->sparkRetries);
        LogLine(msg);
    }
    if (s->gpuTrial) {
        sprintf_s(msg, sizeof(msg), "  RC10 Chronos GPU bursts: positive=%u negative=%u stopped=%d",
                  s->gpuSparks[0], s->gpuSparks[1], s->gpuStopped);
        LogLine(msg);
    }
    SparkSummary(&s->sparks);
    if (s->costs.published) {
        sprintf_s(msg, sizeof(msg), "  Spark timing: sceneKey=%u completed=%ld (per-call data in external profiler)",
                  s->costs.sceneKey, s->costs.published);
        LogLine(msg);
    }
    if (s->simCalls > 1) {
        double wall = (double)(s->simLast - s->simFirst) / freq.QuadPart;
        sprintf_s(msg, sizeof(msg),
            "  physics: %u simulate calls in %.1f s (%.1f per s), PhysX steps per call 0:%u 1:%u 2:%u 3+:%u, "
            "elapsed ms avg %.2f min %.2f max %.2f",
            s->simCalls, wall, wall > 0 ? (s->simCalls - 1) / wall : 0.0, s->simSteps[0], s->simSteps[1],
            s->simSteps[2], s->simSteps[3], 1000 * s->simElapsed / s->simCalls, 1000 * s->simMin, 1000 * s->simMax);
        LogLine(msg);
    }
    for (i = 0; i < 2; ++i) {
        if (!s->fetchCalls[i]) continue;
        sprintf_s(msg, sizeof(msg),
            "  fetchResults %s first CPU fallback: calls=%u >=8ms=%u >=25ms=%u peak=%.3f ms",
            i ? "after" : "before", s->fetchCalls[i], s->fetchSlow[i], s->fetchVerySlow[i],
            1000.0 * s->fetchPeak[i] / freq.QuadPart);
        LogLine(msg);
    }
    if (!g_profile || !s->created) return;
    sprintf_s(msg, sizeof(msg),
        "Creation samples=%u peakReportedParticles=%u peakEmpty=%u missingCounts=%u worstCreateUs=%lld",
        s->samples, s->peakParticles, s->peakEmpty, s->missing, s->worstTicks * 1000000 / freq.QuadPart);
    LogLine(msg);
    for (i = 0; i < ARRAYSIZE(g_props); ++i) {
        Property *p = &g_props[i];
        sprintf_s(msg, sizeof(msg), "Process totals %s invalid=%ld unchanged=%ld forwarded=%ld",
                  p->name, p->invalid, p->same, p->forwarded);
        LogLine(msg);
    }
    if (g_pinnedHeap) {
        PoolText(msg, sizeof(msg));
        LogLine(msg[0] ? msg + 2 : msg);
        sprintf_s(msg, sizeof(msg), "  GPU pool: %ld failed allocations, other heap calls %ld/%ld, %u GPU-pool refusals",
                  g_poolFails, g_poolOp4, g_poolOp5, s->poolRefusals);
        LogLine(msg);
    }
}

static void ForgetScene(void *scene)
{
    SceneState **link, *s;
    AcquireSRWLockExclusive(&g_lock);
    for (link = &g_scenes; *link && (*link)->scene != scene; link = &(*link)->next) {}
    s = *link;
    if (s) *link = s->next;
    ReleaseSRWLockExclusive(&g_lock);
    if (s) {
        StopSceneTimer(s);
        Summary(s);
        if (s->sparks.view) HeapFree(GetProcessHeap(), 0, s->sparks.view);
        HeapFree(GetProcessHeap(), 0, s);
    }
}

/* Ask the live scene at creation time. No shadow release list, no capacity
 * ceiling, and a released GPU slot is available on the very next request.
 * Count only the verified GPU backend, never just a descriptor's request bit. */
static unsigned Snapshot(SceneState *s)
{
    void *scene = s->scene;
    unsigned n = ((GetCount)*Slot(scene, VT_SCENE_COUNT))(scene, NULL);
    void **list = ((GetFluids)*Slot(scene, VT_SCENE_FLUIDS))(scene, NULL);
    unsigned i, gpu = 0, empty = 0, particles = 0;
    for (i = 0; i < n && list; ++i) {
        void *fluid = list[i], *backend;
        if (!fluid || *(BYTE **)fluid != g_core + 0x2afe0c) continue;
        backend = *(void **)((BYTE *)fluid + 0x14);
        if (backend && *(BYTE **)backend == g_core + 0x2c3734) ++gpu;
        if (g_profile && Matches(fluid, VT_FLUID_WRITEDATA, 0xfacb0, NULL)) {
            ParticleData data = {0};
            ((GetWriteData)*Slot(fluid, VT_FLUID_WRITEDATA))(fluid, NULL, &data);
            if (!data.count) ++s->missing;
            else if (*data.count == 0) ++empty;
            else particles += *data.count;
        }
    }
    s->peak = max(s->peak, n);
    s->peakGpu = max(s->peakGpu, gpu);
    if (g_profile) {
        ++s->samples;
        s->peakEmpty = max(s->peakEmpty, empty);
        s->peakParticles = max(s->peakParticles, particles);
    }
    return gpu;
}

static void LogTiming(const char *what, const void *obj, float step, unsigned iter, unsigned method)
{
    static const char *names[3] = {"fixed", "variable", "inherit"};
    char msg[192];
    sprintf_s(msg, sizeof(msg), "%s %p timing: step %.4f s (%.1f Hz) maxIter=%u %s", what, obj,
              step, step > 0 ? 1 / step : 0.0f, iter, method < 3 ? names[method] : "?");
    LogLine(msg);
}

/* Split a fixed step longer than 1/g_stepHz s into 1/g_stepHz s steps.
 * maxIter grows so a frame can still catch up the same amount of time.
 * By default this applies to fluid compartments at 60 Hz (the Steam game
 * steps fluids at 0.04 s = 25 Hz); CRYO_PHYSX_STEP=N picks N Hz and also
 * covers the scene, CRYO_PHYSX_STEP=0 keeps the game's timing. */
static BOOL Rescale(float *step, unsigned *iter, unsigned method)
{
    float target, steps;
    unsigned n;
    if (!g_stepHz || method != NX_TIMESTEP_FIXED || !(*step > 0)) return FALSE;
    target = 1.0f / g_stepHz;
    if (*step <= target * 1.001f) return FALSE;
    steps = *step * (*iter ? *iter : 1) / target;
    n = (unsigned)steps;
    if (n < steps - 0.001f) ++n;
    *step = target;
    *iter = n ? n : 1;
    return TRUE;
}

static void __fastcall Hook_SetTiming(void *scene, void *edx, float step, unsigned iter, unsigned method)
{
    float newStep = step;
    unsigned newIter = iter;
    BOOL changed = g_stepScene && Rescale(&newStep, &newIter, method);
    if (InterlockedIncrement(&g_timingLogs) <= 32) {
        LogTiming("Game set scene", scene, step, iter, method);
        if (changed) LogTiming("  finer step applied to", scene, newStep, newIter, method);
    }
    g_origSetTiming(scene, edx, newStep, newIter, method);
}

/* Every 10 s while fluids exist or frames are slow: frame rate, worst frame,
 * physics steps, time the game spent in simulate/fetchResults, live fluids. */
/* The Steam exe is 32-bit and not large-address-aware: 2 GB of address space,
 * or 4 GB on 64-bit Windows once the LAA flag is set (PCGamingWiki's fix). */
static SIZE_T AddressLimit(void)
{
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return (SIZE_T)si.lpMaximumApplicationAddress;
}

static void AddressSpace(unsigned *usedMb, unsigned *largestFreeMb)
{
    MEMORY_BASIC_INFORMATION m;
    BYTE *p = (BYTE *)0x10000;
    SIZE_T used = 0, largest = 0, limit = AddressLimit();
    while ((SIZE_T)p < limit && VirtualQuery(p, &m, sizeof(m)) == sizeof(m)) {
        if (m.State == MEM_FREE) { if (m.RegionSize > largest) largest = m.RegionSize; }
        else used += m.RegionSize;
        p = (BYTE *)m.BaseAddress + m.RegionSize;
    }
    *usedMb = (unsigned)(used >> 20);
    *largestFreeMb = (unsigned)(largest >> 20);
}

static unsigned PoolHash(void *p)
{
    return ((unsigned)p >> 4) * 2654435761u >> 16;
}

/* Under g_poolLock. Open addressing; removal shifts later entries back. */
static void PoolAdd(void *p, unsigned size)
{
    unsigned i;
    for (i = PoolHash(p); g_poolMap[i].p; i = (i + 1) & (POOL_SLOTS - 1)) {
        if (g_poolMap[i].p == p) {
            g_poolUsed -= g_poolMap[i].size;
            break;
        }
    }
    if (!g_poolMap[i].p) {
        if (g_poolCount >= POOL_SLOTS / 8 * 7) {
            g_poolGauge = FALSE;               /* too many to track: assume no room */
            return;
        }
        ++g_poolCount;
    }
    g_poolMap[i].p = p;
    g_poolMap[i].size = size;
    g_poolUsed += size;
    if (g_poolUsed > g_poolPeak) g_poolPeak = g_poolUsed;
}

static void PoolRemove(void *p)
{
    unsigned i, j, k;
    for (i = PoolHash(p); g_poolMap[i].p != p; i = (i + 1) & (POOL_SLOTS - 1))
        if (!g_poolMap[i].p) return;           /* allocated before the hook */
    g_poolUsed -= g_poolMap[i].size;
    --g_poolCount;
    for (j = i;;) {
        j = (j + 1) & (POOL_SLOTS - 1);
        if (!g_poolMap[j].p) break;
        k = PoolHash(g_poolMap[j].p);
        if (i <= j ? (i < k && k <= j) : (i < k || k <= j)) continue;
        g_poolMap[i] = g_poolMap[j];
        i = j;
    }
    g_poolMap[i].p = NULL;
}

static void *__fastcall Hook_HeapAlloc(void *heap, void *edx, unsigned size)
{
    void *p = g_origHeapAlloc(heap, edx, size);
    if (heap == g_pinnedHeap) {
        AcquireSRWLockExclusive(&g_poolLock);
        if (!p) ++g_poolFails;
        else if (g_poolGauge) PoolAdd(p, size);
        ReleaseSRWLockExclusive(&g_poolLock);
    }
    return p;
}

static unsigned __fastcall Hook_HeapFree(void *heap, void *edx, void *p)
{
    if (heap == g_pinnedHeap && p) {
        AcquireSRWLockExclusive(&g_poolLock);
        if (g_poolGauge) PoolRemove(p);
        ReleaseSRWLockExclusive(&g_poolLock);
    }
    return g_origHeapFree(heap, edx, p);
}

/* Two heap methods of unknown use: counted, so the log shows if the gauge misses them. */
static unsigned __fastcall Hook_HeapOp4(void *heap, void *edx, unsigned a, unsigned b)
{
    if (heap == g_pinnedHeap) InterlockedIncrement(&g_poolOp4);
    return g_origHeapOp4(heap, edx, a, b);
}

static unsigned __fastcall Hook_HeapOp5(void *heap, void *edx, unsigned a, unsigned b)
{
    if (heap == g_pinnedHeap) InterlockedIncrement(&g_poolOp5);
    return g_origHeapOp5(heap, edx, a, b);
}

/* Called under g_lock after SDK creation. FALSE: no GPU pools or unknown layout. */
static BOOL HookPinnedPool(void)
{
    unsigned **mgr = *(unsigned ***)(g_core + RVA_GPU_CONTEXT), *ctx;
    void *heap;
    if (!mgr || !(ctx = *mgr)) return FALSE;
    heap = (void *)ctx[0x48 / 4];
    if (!heap || *(BYTE **)heap != g_core + RVA_HEAP_VTABLE || ctx[0x50 / 4] < (16u << 20)) return FALSE;
    if (heap == g_pinnedHeap) return g_poolGauge || g_poolCount;
    if (!g_poolMap) g_poolMap = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, POOL_SLOTS * sizeof(*g_poolMap));
    if (!g_poolMap ||
        !Patch(heap, VT_HEAP_ALLOC, 0x269ae0, Hook_HeapAlloc, (void **)&g_origHeapAlloc) ||
        !Patch(heap, VT_HEAP_FREE, 0x269b50, Hook_HeapFree, (void **)&g_origHeapFree) ||
        !Patch(heap, VT_HEAP_OP4, 0x269bc0, Hook_HeapOp4, (void **)&g_origHeapOp4) ||
        !Patch(heap, VT_HEAP_OP5, 0x269c30, Hook_HeapOp5, (void **)&g_origHeapOp5))
        return FALSE;
    AcquireSRWLockExclusive(&g_poolLock);
    memset(g_poolMap, 0, POOL_SLOTS * sizeof(*g_poolMap));
    g_poolSize = ctx[0x50 / 4];
    g_poolUsed = g_poolPeak = g_poolCount = 0;
    g_poolGauge = TRUE;
    g_pinnedHeap = heap;
    ReleaseSRWLockExclusive(&g_poolLock);
    return TRUE;
}

/* Has the pinned pool's peak stayed at most percent full? Mirrored data is
 * allocated and freed within each frame (in the Chronos fight 16 MB stayed in use
 * between frames, peaking at 30 MB with 16 GPU fluids), so the peak is what runs
 * out. Without a working gauge: no. */
static BOOL PoolRoom(unsigned percent)
{
    BOOL room;
    AcquireSRWLockShared(&g_poolLock);
    room = g_poolGauge && g_poolSize && g_poolPeak / 100 * 100 <= g_poolSize / 100 * percent;
    ReleaseSRWLockShared(&g_poolLock);
    return room;
}

static void PoolText(char *buf, size_t size)
{
    AcquireSRWLockShared(&g_poolLock);
    if (g_pinnedHeap)
        sprintf_s(buf, size, ", GPU pool %u of %u MB used (peak %u)%s", g_poolUsed >> 20, g_poolSize >> 20,
                  g_poolPeak >> 20, g_poolGauge ? "" : " [gauge off]");
    else
        *buf = 0;
    ReleaseSRWLockShared(&g_poolLock);
}

static void Timeline(SceneState *s, LONGLONG now)
{
    double secs = (double)(now - s->winStart) / g_qpf.QuadPart, ms = 1000.0 / g_qpf.QuadPart;
    unsigned live, gpu, usedMb, freeMb;
    char msg[400], pool[96];
    if (secs < 10) return;
    PoolText(pool, sizeof(pool));
    AddressSpace(&usedMb, &freeMb);
    live = ((GetCount)*Slot(s->scene, VT_SCENE_COUNT))(s->scene, NULL);
    gpu = Snapshot(s);
    if (live || s->winCalls < secs * 55) {
        sprintf_s(msg, sizeof(msg),
            "  timeline: %.1f fps (worst frame %.0f ms), %.2f PhysX steps/frame, per frame: simulate %.2f ms, "
            "fetchResults %.2f ms (worst %.0f ms), fluids GPU %u CPU %u, memory %u MB used, largest free %u MB%s, "
            "cap wait %.3f ms/frame (%u of %u calls)",
            s->winCalls / secs, s->winFrameMax * ms, s->winCalls ? (double)s->winSteps / s->winCalls : 0.0,
            s->winCalls ? s->winSim * ms / s->winCalls : 0.0, s->winCalls ? s->winFetch * ms / s->winCalls : 0.0,
            s->winFetchMax * ms, gpu, live - gpu, usedMb, freeMb, pool,
            s->winCalls ? s->winPace * ms / s->winCalls : 0.0, s->winWaits, s->winCalls);
        LogLine(msg);
    }
    s->winStart = now;
    s->winCalls = s->winSteps = 0;
    s->winPace = s->winWaits = 0;
    s->winFrameMax = s->winSim = s->winFetch = s->winFetchMax = 0;
}

static unsigned Micros(LONGLONG ticks)
{
    double us = ticks * (1000000.0 / g_qpf.QuadPart);
    return us <= 0 ? 0 : us >= UINT_MAX ? UINT_MAX : (unsigned)(us + 0.5);
}

/* Record how often the game steps physics and how many PhysX substeps each call runs. */
static void __fastcall Hook_Simulate(void *scene, void *edx, float elapsed)
{
    SceneState *s = FindScene(scene);
    float step;
    unsigned iter, method, sub = 0;
    LARGE_INTEGER now, done, dispatch;
    BOOL trace = s && s->cost.enabled && s->sparks.used;
    QueryPerformanceCounter(&now);
    if (s) {
        if (s->frameTimer) PaceScene(s, &now);
        if (s->simCalls && now.QuadPart - s->simLast > s->winFrameMax) s->winFrameMax = now.QuadPart - s->simLast;
        if (!s->winStart) s->winStart = now.QuadPart;
        else Timeline(s, now.QuadPart);   /* before simulate: the scene is idle */
    }
    if (trace) QueryPerformanceCounter(&dispatch); /* exclude pacing and timeline logging */
    g_origSimulate(scene, edx, elapsed);
    if (!s) return;
    QueryPerformanceCounter(&done);
    s->winSim += done.QuadPart - now.QuadPart;
    ++s->winCalls;
    ((PFN_GetTiming)*Slot(scene, VT_SCENE_GETTIMING))(scene, NULL, &step, &iter, &method, &sub);
    s->sparks.stepped = sub != 0;
    if (trace) {
        CostSample *p = &s->cost;
        memset(&p->row, 0, sizeof(p->row));
        p->row.sceneSteps = sub;
        p->row.simulateUs = Micros(done.QuadPart - dispatch.QuadPart);
        if (s->simCalls) p->row.intervalUs = Micros(now.QuadPart - s->simLast);
        p->returned = done.QuadPart;
        p->cycles = p->fetchTicks = 0;
        p->pending = TRUE;
    }
    s->winSteps += sub;
    if (!s->simCalls++) {
        s->simFirst = now.QuadPart;
        s->simMin = s->simMax = elapsed;
    }
    s->simLast = now.QuadPart;
    ++s->simSteps[sub < 3 ? sub : 3];
    s->simElapsed += elapsed;
    if (elapsed < s->simMin) s->simMin = elapsed;
    if (elapsed > s->simMax) s->simMax = elapsed;
}

/* The game gives its GPU fluid compartment its own fixed step (0.04 s in the
 * Steam version), so fluids update at 25 Hz while the scene runs at 60 Hz. */
static void __fastcall Hook_CompSetTiming(void *comp, void *edx, float step, unsigned iter, unsigned method)
{
    float newStep = step;
    unsigned newIter = iter;
    BOOL changed = Rescale(&newStep, &newIter, method);
    if (changed && InterlockedIncrement(&g_timingLogs) <= 32) {
        LogTiming("Game set compartment", comp, step, iter, method);
        LogTiming("  finer step applied to", comp, newStep, newIter, method);
    }
    g_origCompSetTiming(comp, edx, newStep, newIter, method);
}

static void RecordFetch(SceneState *s, LONGLONG ticks)
{
    unsigned i = s->fallbacks != 0;
    ++s->fetchCalls[i];
    if (ticks * 1000 >= g_qpf.QuadPart * 8) ++s->fetchSlow[i];
    if (ticks * 1000 >= g_qpf.QuadPart * 25) ++s->fetchVerySlow[i];
    s->fetchPeak[i] = max(s->fetchPeak[i], ticks);
    s->winFetch += ticks;
    s->winFetchMax = max(s->winFetchMax, ticks);
}

static void ObserveSpark(SparkTrace *t, unsigned count, unsigned call)
{
    char msg[192];
    if (count) {
        if (t->drained && !t->refilled) {
            t->refilled = TRUE;
            sprintf_s(msg, sizeof(msg), "Spark #%u REFILLED at call=%u count=%u (discard reuse estimate)",
                      t->number, call, count);
            LogLine(msg);
        }
        t->peak = max(t->peak, count);
        t->zeros = 0;
    } else if (t->peak && !t->drained) {
        if (!t->zeros) t->firstEmpty = call;
        if (++t->zeros == EMPTY_SAMPLES) {
            t->drained = call;
            sprintf_s(msg, sizeof(msg), "Spark #%u %s drained: peak=%u birthCall=%u firstEmptyCall=%u confirmedCall=%u",
                      t->number, t->colour ? "negative" : "positive", t->peak, t->birth, t->firstEmpty, call);
            LogLine(msg);
        }
    }
}

/* Only inspect live objects after a successful ALL_FINISHED fetch. A fluid
 * can disappear between calls, so never invoke methods on cached pointers. */
static void SampleRenderLists(SparkStudy *study);

static BOOL IsGpuFluid(void *fluid);
static BOOL ReadGame(UINT_PTR address, void *out, SIZE_T size);

/* Never query cached fluid handles. Counts refer to the completed step,
 * so the previous row matters too when a burst drains. */
static void SampleLoad(SceneState *s, CostRow *row, void **list, unsigned n)
{
    unsigned i, iter, method;
    float step;
    row->fluids = n;
    if (s->fallbacks || s->sparkRetries) row->flags |= COST_MIXED_CPU;
    row->cpuSteps = UINT_MAX;
    if (s->cpu && Matches(s->cpu, VT_COMPARTMENT_GETTIMING, 0x1516c0, NULL))
        ((PFN_GetTiming)*Slot(s->cpu, VT_COMPARTMENT_GETTIMING))(s->cpu, NULL, &step, &iter, &method, &row->cpuSteps);
    if (row->cpuSteps == UINT_MAX) row->flags |= COST_UNKNOWN_CPU_STEPS;
    if (n > MAX_RENDER_FLUIDS || (n && !list)) {
        row->flags |= COST_UNKNOWN_GPU;
        return;
    }
    for (i = 0; i < n; ++i) {
        ParticleData data = {0};
        unsigned count;
        if (!IsGpuFluid(list[i])) continue;
        if (Matches(list[i], VT_FLUID_WRITEDATA, 0xfacb0, NULL))
            ((GetWriteData)*Slot(list[i], VT_FLUID_WRITEDATA))(list[i], NULL, &data);
        if (!ReadGame((UINT_PTR)data.count, &count, sizeof(count)) || count > UINT_MAX - row->gpuParticles)
            row->flags |= COST_UNKNOWN_GPU;
        else row->gpuParticles += count;
    }
}

static void SampleSparks(SceneState *s, CostRow *row)
{
    SparkStudy *study = &s->sparks;
    unsigned i, n;
    void **list;
    BOOL observe = study->stepped && study->sampledCall != s->simCalls;
    if (!study->used || (!observe && !row)) return;
    if (observe) {
        study->sampledCall = s->simCalls;
        ++study->samples;
    }
    n = ((GetCount)*Slot(s->scene, VT_SCENE_COUNT))(s->scene, NULL);
    list = ((GetFluids)*Slot(s->scene, VT_SCENE_FLUIDS))(s->scene, NULL);
    if (row) {
        SampleLoad(s, row, list, n);
        if (study->skipped) row->flags |= COST_UNKNOWN_SPARKS;
        if (!observe) row->flags |= COST_ZERO_STEP;
    }
    for (i = 0; i < study->used; ++i) {
        SparkTrace *t = &study->trace[i];
        ParticleData data = {0};
        unsigned j = t->listIndex;
        if (t->passed) continue;
        if (t->lost) {
            if (row) row->flags |= COST_UNKNOWN_SPARKS;
            continue;
        }
        if (list && (j >= n || list[j] != t->fluid)) {
            for (j = 0; j < n && list[j] != t->fluid; ++j) {}
            if (observe) t->listIndex = j;
        }
        if (list && j < n && *(BYTE **)list[j] == g_core + 0x2afe0c &&
            Matches(list[j], VT_FLUID_WRITEDATA, 0xfacb0, NULL))
            ((GetWriteData)*Slot(list[j], VT_FLUID_WRITEDATA))(list[j], NULL, &data);
        if (!data.count || (t->counter && t->counter != data.count)) {
            if (row) row->flags |= COST_UNKNOWN_SPARKS;
            if (observe) t->lost = TRUE;
            continue;
        }
        if (row) {
            unsigned count;
            if (!ReadGame((UINT_PTR)data.count, &count, sizeof(count)) || count > 1000)
                row->flags |= COST_UNKNOWN_SPARKS;
            else {
                row->particles[t->colour] += count;
                if (count) {
                    ++row->active;
                    if (t->gpu) row->flags |= t->colour ? COST_GPU_NEGATIVE : COST_GPU_POSITIVE;
                }
            }
        }
        if (observe) {
            t->counter = data.count;
            ObserveSpark(t, *data.count, s->simCalls);
        }
    }
    if (observe && study->view) SampleRenderLists(study);
}

static void PublishCost(SceneState *s, LONGLONG fetched)
{
    CostSample *p = &s->cost;
    CostBuffer *buf = &s->costs;
    unsigned seq = (unsigned)buf->published + 1;
    CostRow *dest = &buf->rows[(seq-1) % COST_ROWS];
    LARGE_INTEGER sampled;
    if (!p->pending) return;
    p->pending = FALSE;
    p->row.call = s->simCalls;
    p->row.frame = s->sparks.lastFrame;
    p->row.bursts = s->cpuSparks[0] + s->cpuSparks[1] + s->gpuSparks[0] + s->gpuSparks[1];
    p->row.fetchUs = Micros(p->fetchTicks);
    p->row.fetchKCycles = (unsigned)(p->cycles / 1000);
    QueryPerformanceCounter(&sampled);
    p->row.observeUs = Micros(sampled.QuadPart - fetched);
    if (!buf->published) buf->sceneKey = (unsigned)s->simFirst;
    p->row.end = seq;
    InterlockedExchange((volatile LONG *)&dest->seq, 0);
    *dest = p->row;
    InterlockedExchange((volatile LONG *)&dest->seq, seq);
    InterlockedExchange(&buf->published, seq);
}

static void StopGpuSparks(SceneState *s, const char *reason)
{
    if (!s->gpuStopped) {
        s->gpuStopped = TRUE;
        LogLine(reason);
    }
}

static void CheckGpuFetch(SceneState *s, LONGLONG ticks, BOOL failed)
{
    if (s->sparkComp && (failed || ticks >= g_qpf.QuadPart / 10))
        StopGpuSparks(s, "RC10: slow or failed fetch, subsequent sparks use CPU this scene");
}

static BOOL __fastcall Hook_FetchResults(void *scene, void *edx, unsigned status, BOOL block, unsigned *error)
{
    SceneState *s = FindScene(scene);
    LARGE_INTEGER a, b;
    CostSample *p = s && s->cost.pending ? &s->cost : NULL;
    ULONG64 before, after;
    BOOL cycles = p && QueryThreadCycleTime(GetCurrentThread(), &before);
    BOOL r;
    QueryPerformanceCounter(&a);
    r = g_origFetchResults(scene, edx, status, block, error);
    QueryPerformanceCounter(&b);
    if (p) {
        if (cycles && QueryThreadCycleTime(GetCurrentThread(), &after) && after >= before)
            p->cycles += after - before;
        else p->row.flags |= COST_UNKNOWN_CYCLES;
        if (!p->row.polls++) p->row.gapUs = Micros(a.QuadPart - p->returned);
        p->fetchTicks += b.QuadPart - a.QuadPart;
    }
    if (s) RecordFetch(s, b.QuadPart - a.QuadPart);
    if (s && s->gpuTrial)
        CheckGpuFetch(s, b.QuadPart - a.QuadPart, (block && !r) || (r && error && *error));
    if (s && r && status == 1 && (!error || !*error)) {
        SampleSparks(s, p ? &p->row : NULL);
        if (p) PublishCost(s, b.QuadPart);
    }
    return r;
}

static BOOL IsGpuFluid(void *fluid)
{
    void *backend;
    if (!fluid || *(BYTE **)fluid != g_core + 0x2afe0c) return FALSE;
    backend = *(void **)((BYTE *)fluid + 0x14);
    return backend && *(BYTE **)backend == g_core + 0x2c3734;
}

/* Drop tracked fluids the game has released (no longer in the scene's list). */
static void Prune(SceneState *s)
{
    void *scene = s->scene;
    unsigned n = ((GetCount)*Slot(scene, VT_SCENE_COUNT))(scene, NULL);
    void **list = ((GetFluids)*Slot(scene, VT_SCENE_FLUIDS))(scene, NULL);
    unsigned i, j, kept = 0;
    for (i = 0; i < s->tracked; ++i) {
        for (j = 0; j < n && list && list[j] != s->gpu[i].fluid; ++j) {}
        if (list && j < n) s->gpu[kept++] = s->gpu[i];
    }
    s->tracked = kept;
}

static unsigned CountIn(const SceneState *s, void *comp)
{
    unsigned i, n = 0;
    for (i = 0; i < s->tracked; ++i) n += s->gpu[i].comp == comp;
    return n;
}

static void Track(SceneState *s, void *fluid, void *comp)
{
    unsigned i;
    for (i = 0; i < s->tracked && s->gpu[i].fluid != fluid; ++i) {}
    if (i == s->tracked) {
        if (s->tracked == MAX_TRACKED) return;
        ++s->tracked;
    }
    s->gpu[i].fluid = fluid;
    s->gpu[i].comp = comp;
}

/* CPU fluid compartment step limit. The 60 Hz rescale turns the game's 0.04 s x1
 * fluid step into 1/60 s x3, while the game limits its scene to 2 steps per call.
 * In rc6's Chronos trace every fetch of 25 ms or more (53 of 53) was a 3-step
 * update with four CPU spark bursts live: once a frame passed 33 ms, the CPU
 * sparks needed a third step, which took 30-57 ms, so the next frame was long
 * too. That held for 53 updates (~3 s at ~16 fps) until particles expired.
 * Two steps match the scene, so frames up to 33.3 ms are stepped exactly as
 * before; in slower frames the sparks lose time with the rest of the scene.
 * CRYO_PHYSX_CPU_ITER: unset = 2, 1-8 = that limit, 0 = copy unchanged (rc6). */
static unsigned g_cpuIter = 2;

static unsigned CpuIterSetting(void)
{
    char value[4];
    DWORD n = GetEnvironmentVariableA("CRYO_PHYSX_CPU_ITER", value, sizeof(value));
    unsigned v;
    if (!n || n >= sizeof(value)) return 2;
    v = (unsigned)atoi(value);
    if (n == 1 && *value == '0') return 0;
    return v >= 1 && v <= 8 ? v : 2;
}

/* Copy a compartment's timing to a compartment the fix created. A nonzero
 * maxIter limits fixed-step substeps per simulate call. */
static void CopyTiming(void *from, void *to, unsigned maxIter)
{
    float step = 0.04f;
    unsigned iter = 1, method = NX_TIMESTEP_INHERIT, sub, copied;
    if (from && Matches(from, VT_COMPARTMENT_GETTIMING, 0x1516c0, NULL))
        ((PFN_GetTiming)*Slot(from, VT_COMPARTMENT_GETTIMING))(from, NULL, &step, &iter, &method, &sub);
    copied = iter;
    if (maxIter && method == NX_TIMESTEP_FIXED && iter > maxIter) iter = maxIter;
    ((PFN_SetTiming)*Slot(to, VT_COMPARTMENT_SETTIMING))(to, NULL, step, iter, method);
    if (iter != copied) {
        char msg[160];
        sprintf_s(msg, sizeof(msg), "CPU fluid compartment %p: step %.4f s, maxIter %u (game compartment %u)",
                  to, step, iter, copied);
        LogLine(msg);
    }
}

/* Our compartments, made with the original createCompartment (not the hook). */
static void *NewCompartment(SceneState *s, unsigned device)
{
    unsigned cd[7] = {NX_SCT_FLUID, device, 0x42c80000, 8, 8, 0, 0x3f800000};
    PFN_Method1 create = g_origCreateCompartment ? g_origCreateCompartment
                                                 : (PFN_Method1)*Slot(s->scene, VT_SCENE_CREATECOMPARTMENT);
    void *comp = create(s->scene, NULL, cd);
    return comp && Matches(comp, VT_COMPARTMENT_SETTIMING, 0x151650, Hook_CompSetTiming) ? comp : NULL;
}

static BOOL MakeExtra(SceneState *s, unsigned i, const char *when)
{
    void *comp = NewCompartment(s, NX_DC_GPU_AUTO);
    unsigned usedMb, freeMb;
    char msg[256], pool[96];
    if (!comp) return FALSE;
    s->extra[i] = comp;
    ++s->extras;
    AddressSpace(&usedMb, &freeMb);
    PoolText(pool, sizeof(pool));
    sprintf_s(msg, sizeof(msg), "Extra GPU fluid compartment %u created %s (%p), memory %u MB used, largest free %u MB%s",
              i + 1, when, comp, usedMb, freeMb, pool);
    LogLine(msg);
    return TRUE;
}

/* With extra GPU compartments on (opt-in), the fix makes its compartments at
 * level load, right after the game makes its GPU fluid compartment, and copies
 * that compartment's timing when each is first used. That did not avoid the
 * GPU-thread crash (PhysXCore+27a70b) with three fluid compartments. Without
 * extra GPU compartments, the CPU compartment is made on first overflow, as in
 * the builds that held up (rc5, rc10, rc11). */
static void *__fastcall Hook_CreateCompartment(void *scene, void *edx, const void *desc)
{
    void *comp = g_origCreateCompartment(scene, edx, desc);
    const unsigned *d = desc;
    SceneState *s;
    if (comp && d && d[0] == NX_SCT_FLUID && d[1] != NX_DC_CPU && g_multiGpu &&
        (s = FindScene(scene)) != NULL && !s->prepared) {
        unsigned i;
        char msg[160];
        s->prepared = TRUE;
        s->cpu = NewCompartment(s, NX_DC_CPU);
        for (i = 0; i < g_multiGpu && i < EXTRA_GPU && PoolRoom(50); ++i)
            if (!MakeExtra(s, i, "at load")) break;
        sprintf_s(msg, sizeof(msg), "Game GPU fluid compartment %p: CPU overflow compartment %s, %u extra GPU",
                  comp, s->cpu ? "ready" : "FAILED", s->extras);
        LogLine(msg);
    }
    return comp;
}

/* PhysX 2.7.3 allows 16 GPU fluids per compartment, not per scene, so a full
 * game compartment can overflow into extra GPU compartments of the same kind. */
static void *TryExtraGPU(SceneState *s, const void *desc, void *game)
{
    unsigned copy[FLUIDDESC_SIZE / 4], i;
    for (i = 0; i < g_multiGpu && i < EXTRA_GPU; ++i) {
        void *fluid;
        /* A new compartment only with the pinned pool's peak at most half full, a
         * fluid in an existing one at most three quarters. Prepared compartments
         * are never added mid-level. */
        if (!PoolRoom(s->extra[i] ? 75 : 50)) {
            char msg[160], pool[96];
            if (++s->poolRefusals == 1) {
                PoolText(pool, sizeof(pool));
                sprintf_s(msg, sizeof(msg), "Extra GPU compartment refused, overflow to the CPU%s", pool);
                LogLine(msg);
            }
            return NULL;
        }
        if (!s->extra[i] && (s->prepared || !MakeExtra(s, i, "mid-level"))) return NULL;
        if (g_predict && CountIn(s, s->extra[i]) >= GPU_LIMIT) continue;
        if (!s->extraTimed[i]) {
            CopyTiming(game, s->extra[i], 0);
            s->extraTimed[i] = TRUE;
        }
        memcpy(copy, desc, sizeof(copy));
        copy[FLUIDDESC_COMPARTMENT / 4] = (unsigned)s->extra[i];
        fluid = g_origCreateFluid(s->scene, NULL, copy);
        if (fluid && IsGpuFluid(fluid)) {
            Track(s, fluid, s->extra[i]);
            ++s->extraFluids;
            return fluid;
        }
        if (fluid) return fluid;    /* created, but not on the GPU: keep it */
        ++s->retries;
    }
    return NULL;
}

static void *TryCPU(SceneState *s, const void *desc)
{
    unsigned copy[FLUIDDESC_SIZE / 4];
    if (!s->cpu && !(s->cpu = NewCompartment(s, NX_DC_CPU))) return NULL;
    if (!s->cpuTimed) {
        /* Step CPU fluids like the GPU compartment they overflow from, with at
         * most g_cpuIter steps per call (see CpuIterSetting). */
        CopyTiming((void *)((const unsigned *)desc)[FLUIDDESC_COMPARTMENT / 4], s->cpu, g_cpuIter);
        s->cpuTimed = TRUE;
    }
    memcpy(copy, desc, sizeof(copy));
    copy[FLUIDDESC_FLAGS / 4] &= ~NX_FF_HARDWARE;
    copy[FLUIDDESC_COMPARTMENT / 4] = (unsigned)s->cpu;
    return g_origCreateFluid(s->scene, NULL, copy);
}

/* The engine uses spark types 2 and 5 elsewhere too. Only the two marked
 * presets signal a CPU request, and only during their Phys_CreateFluid call.
 * These are read-only checks of the local game's script variables.
 *
 * The Steam and retail 1.1 executables carry a copy-protection wrapper, so
 * their file headers differ from the unwrapped build this was written on.
 * Recognise the game by its code in memory instead. The check runs when the
 * game starts PhysX, after any wrapper has unpacked it, and only reads. The
 * three sites also hold the script-variable addresses TaggedRequest reads.
 * GameCode reads through ReadGame, so a different image fails the check
 * instead of faulting. */
static BOOL ReadGame(UINT_PTR address, void *out, SIZE_T size);
static BOOL GameCode(UINT_PTR address, const char *bytes, SIZE_T size)
{
    BYTE code[16];
    return size <= sizeof(code) && ReadGame(address, code, size) && !memcmp(code, bytes, size);
}

static BOOL SparkLayoutSupported(void)
{
    float values[2];
    unsigned slots[2];
    return (UINT_PTR)GetModuleHandleW(NULL) == 0x400000 &&
           GameCode(0x5bbb63, "\x89\x35\xa8\xd1\x77\x08", 6) &&  /* stack[36] */
           GameCode(0x5bdd64, "\x8b\x0d\x5c\xd2\x77\x08\xd9\x04\x8d\x98\x19\x7e\x08", 13) &&
           GameCode(0x587545, "\x8b\x92\xa0\x01\x00\x00\x8d\x44\x24\x20\x50\xff\xd2", 13) &&
           ReadGame(0x0877d1a8, &slots[0], 4) && ReadGame(0x0877d25c, &slots[1], 4) &&
           ReadGame(0x087e1998, &values[0], 4) && ReadGame(0x087e1998 + 4095 * 4, &values[1], 4);
}

static unsigned SparkRequest(const volatile float *values, unsigned stack, unsigned param)
{
    if (!stack || stack > 4096 - 36 || !param || param >= 4096) return 0;
    if (values[stack+26] == 971 && values[stack+27] == 1971 && values[param] == 2) return 1;
    if (values[stack+26] == 972 && values[stack+27] == 1972 && values[param] == 5) return 2;
    return 0;
}

static BOOL g_sparkLayout;
static BOOL g_recycle;
static BOOL Enabled(const char *name, BOOL def);

static unsigned TaggedRequest(void)
{
    if (!g_sparkLayout) return 0;
    return SparkRequest((const volatile float *)0x087e1998,
                        *(const volatile unsigned *)0x0877d1a8,
                        *(const volatile unsigned *)0x0877d25c);
}

/* In this executable Phys_AddParticle writes owner.id at +0x64. The script
 * index is a different variable. Also check the renderer's two index lists. */
static BOOL ReadGame(UINT_PTR address, void *out, SIZE_T size)
{
    SIZE_T got;
    return address >= 0x10000 && address <= UINT_MAX - size &&
           ReadProcessMemory(GetCurrentProcess(), (const void *)address, out, size, &got) && got == size;
}

static int SparkObjectState(UINT_PTR address, unsigned id)
{
    unsigned table[3], low = 0, high;
    if (!id || id > INT_MAX || !ReadGame(address, table, sizeof(table)) ||
        !table[2] || table[2] > 1000000 || table[0] > UINT_MAX - 4 * table[2]) return -1;
    high = table[2];
    while (low < high) {
        unsigned mid = low + (high - low) / 2, key;
        if (!ReadGame(table[0] + 4 * mid, &key, sizeof(key))) return -1;
        if (key == id) return 1;
        if (key < id) low = mid + 1;
        else high = mid;
    }
    return 0;
}

typedef struct { unsigned id, queued, cached, object; int present; BOOL listed; } SparkCheck;

static BOOL InspectSparkTable(const SparkTrace *t, SparkCheck *check, unsigned manager, UINT_PTR objects)
{
    unsigned table[3], i;
    if (manager > UINT_MAX - 0x70 || !ReadGame(manager + 0x64, table, sizeof(table)) ||
        table[2] > 512 || table[0] > UINT_MAX - 0x6c * table[2]) return FALSE;
    for (i = 0; i < table[2]; ++i) {
        unsigned record[0x6c/4];
        if (!ReadGame(table[0] + 0x6c * i, record, sizeof(record))) return FALSE;
        if (record[0x54/4] != (unsigned)t->fluid) continue;
        if (record[0x3c/4] != (unsigned)t->counter || record[0x2c/4] != (t->colour ? 5u : 2u) ||
            !record[0x58/4] || record[0x68/4]) return FALSE;
        check->id = record[0x58/4];
        check->queued = record[0x48/4];
        check->cached = record[0x38/4];
        check->object = record[0x64/4];
        check->present = SparkObjectState(objects, check->object);
        check->listed = FALSE;
        return TRUE;
    }
    return FALSE;
}

/* The two spark passes rebuild arrays of indices into the 0x6c-byte fluid
 * table, skip empty records, and copy particle data into vertex buffers.
 * Check those paths and the frame timer independently of CPU routing. */
static BOOL SparkRenderLayout(void)
{
    if (!g_sparkLayout ||
        !GameCode(0x5bdda1, "\xb9\x78\x8d\x7b\x08", 5) ||
        !GameCode(0x5760b7, "\x8b\x56\x04\x8b\x42\x6c", 6) ||
        !GameCode(0x581e80, "\x8b\x6b\x64\x03\xef", 5) ||
        !GameCode(0x56e585, "\x8d\x71\x48\x33\xdb", 5) ||
        !GameCode(0x5822d7, "\x6b\xc9\x6c\x8b\x4c\x19\x58", 7) ||
        !GameCode(0x5be1d0, "\x89\x46\x64", 3) ||
        !GameCode(0x50aa72, "\x81\xc1\x50\x04\xb5\x02", 6) ||
        !GameCode(0x5bc236, "\x68\x30\x5c\x69\x00\x89\x15\x8c\xd1\x77\x08", 11) ||
        !GameCode(0x5be1bf, "\xa1\x8c\xd1\x77\x08", 5) ||
        !GameCode(0x6730c0, "\x6a\x02\xb9\xb4\xcb\x6d\x00", 7) ||
        !GameCode(0x6730e0, "\x6a\x05\xb9\xa4\xd5\x6d\x00", 7) ||
        !GameCode(0x47f434, "\xb9\xb4\xcb\x6d\x00\xe8\x27\xca\xf8\xff", 10) ||
        !GameCode(0x47f884, "\xb9\xa4\xd5\x6d\x00\xe8\xd7\xc5\xf8\xff", 10) ||
        !GameCode(0x490a27, "\x33\xdb\x8b\xe9\x89\x5d\x08", 7) ||
        !GameCode(0x490a64, "\x6b\xf6\x6c\x8b\x54\x31\x2c", 7) ||
        !GameCode(0x490a72, "\xe8\x94\x40\xf7\xff\x85\xc0\x74", 8) ||
        !GameCode(0x49081f, "\x8b\x34\x91\x6b\xf6\x6c\x03\x30", 8) ||
        !GameCode(0x490880, "\x57\x56\x53\xe8\xe8\xe1\x17\x00", 8) ||
        !GameCode(0x52775e, "\xd9\x1d\x68\xc5\x77\x08", 6)) return FALSE;
    return TRUE;
}

static unsigned ScriptOwner(void)
{
    unsigned slot;
    float owner;
    if (!ReadGame(0x0877d18c, &slot, sizeof(slot)) || !slot || slot >= 4096 ||
        !ReadGame(0x087e1998 + slot * 4, &owner, sizeof(owner)) ||
        !(owner > 0 && owner < 16777216) || (float)(unsigned)owner != owner) return 0;
    return (unsigned)owner;
}

static BOOL ReadDrawList(SparkFrame *v, UINT_PTR address, unsigned type)
{
    unsigned header[5], after[5], index[MAX_RENDER_FLUIDS], j;
    if (v->count > MAX_RENDER_FLUIDS || !ReadGame(address, header, sizeof(header)) || header[4] != type ||
        header[2] > v->count || (header[2] && !ReadGame(header[0], index, header[2]*4)) ||
        !ReadGame(address, after, sizeof(after)) || memcmp(header, after, sizeof(header))) return FALSE;
    for (j = 0; j < header[2]; ++j) {
        unsigned row = index[j];
        if (row >= v->count || v->listed[row] || v->record[row][0x2c/4] != type) return FALSE;
        v->listed[row] = TRUE;
    }
    return TRUE;
}

/* One bounded snapshot per completed simulation, shared across all bursts.
 * Discard samples during table changes or a frame/renderer transition. */
static BOOL ReadSparkFrame(SparkFrame *v)
{
    unsigned manager, table[3], after[3], frame, end;
    float seconds;
    if (!g_sparkLayout || !ReadGame(0x0877c524, &v->frame, 4) ||
        !ReadGame(0x0877c568, &v->seconds, 4) || !_finite(v->seconds) || v->seconds <= 0 ||
        !ReadGame(0x087b8d7c, &manager, 4) || manager > UINT_MAX - 0x70 ||
        !ReadGame(manager + 0x64, table, sizeof(table)) || !table[2] || table[2] > MAX_RENDER_FLUIDS ||
        !ReadGame(table[0], v->record, table[2] * sizeof(v->record[0]))) return FALSE;
    v->count = table[2];
    memset(v->listed, 0, v->count);
    return ReadDrawList(v, 0x006dcbb4, 2) && ReadDrawList(v, 0x006dd5a4, 5) &&
           ReadGame(manager + 0x64, after, sizeof(after)) && !memcmp(table, after, sizeof(table)) &&
           ReadGame(0x087b8d7c, &end, 4) && end == manager &&
           ReadGame(0x0877c524, &frame, 4) && frame == v->frame &&
           ReadGame(0x0877c568, &seconds, 4) && seconds == v->seconds;
}

static BOOL MatchRenderRow(SparkTrace *t, const SparkFrame *v)
{
    unsigned j = t->row;
    const unsigned *r;
    if (j >= v->count || v->record[j][0x54/4] != (unsigned)t->fluid) {
        for (j = 0; j < v->count && v->record[j][0x54/4] != (unsigned)t->fluid; ++j) {}
        if (j == v->count) return FALSE;
    }
    r = v->record[j];
    if (!t->owner || r[0x64/4] != t->owner || r[0x3c/4] != (unsigned)t->counter ||
        r[0x2c/4] != (t->colour ? 5u : 2u) || !r[0x34/4] || !r[0x58/4] ||
        r[0x5c/4] || r[0x68/4] || (t->gameId && t->gameId != r[0x58/4])) return FALSE;
    t->row = j;
    t->gameId = r[0x58/4];
    return TRUE;
}

static void ObserveRender(SparkStudy *study, const SparkFrame *v)
{
    unsigned i;
    BOOL advance = v && v->frame > study->lastFrame && v->seconds > study->lastSeconds;
    BOOL reset = v && (v->frame < study->lastFrame || v->seconds < study->lastSeconds);
    if (!v) ++study->invalidFrames;
    else {
        if (advance) ++study->renderFrames;
        study->lastFrame = v->frame;
        study->lastSeconds = v->seconds;
    }
    for (i = 0; i < study->used; ++i) {
        SparkTrace *t = &study->trace[i];
        const unsigned *r;
        if (t->passed || !t->peak || t->lost || t->changed || t->refilled) continue;
        if (!v || reset) { t->clearFrames = 0; continue; }
        if (!MatchRenderRow(t, v)) {
            t->changed = TRUE;
            t->clearFrames = 0;
            continue;
        }
        r = v->record[t->row];
        if (v->listed[t->row]) {
            if (advance && !t->drained && r[0x38/4]) t->seenDraw = TRUE;
            if (t->clearFrames || t->passed) t->relisted = TRUE;
            t->clearFrames = 0;
        } else if (r[0x38/4] || r[0x48/4]) {
            if (t->clearFrames || t->passed) t->relisted = TRUE;
            t->clearFrames = 0;
        } else if (advance && t->seenDraw && t->drained && !t->relisted) {
            ++t->clearFrames;
        }
    }
}

static void SampleRenderLists(SparkStudy *study)
{
    unsigned i;
    ObserveRender(study, ReadSparkFrame(study->view) ? study->view : NULL);
    for (i = 0; !study->suspended && i < study->used; ++i) {
        const SparkTrace *t = &study->trace[i];
        if (!t->passed && (t->refilled || t->relisted || t->changed || t->lost)) {
            study->suspended = TRUE;
            LogLine("Spark recycling suspended for this scene: unexpected lifetime or identity change");
        }
    }
}

/* The game's ID lookup uses binary search. Reject a disordered table, a
 * stale record or particle IDs that could cease to round-trip through float. */
static BOOL ReusableRecord(const SparkFrame *v, const SparkTrace *t)
{
    unsigned i, last = 0;
    const unsigned *r;
    if (t->row >= v->count || v->count > MAX_RENDER_FLUIDS) return FALSE;
    for (i = 0; i < v->count; ++i) {
        unsigned id = v->record[i][0x58/4];
        if (id <= last || id >= 16777216) return FALSE;
        last = id;
    }
    r = v->record[t->row];
    return r[0x58/4] == t->gameId && r[0x30/4] && r[0x34/4] &&
           r[0x50/4] >= 1000 && r[0x4c/4] <= 16777216 - 1000 &&
           !r[0x48/4] && !r[0x38/4] && !v->listed[t->row];
}

static BOOL CheckSpark(SceneState *s, SparkTrace *t, SparkCheck *check)
{
    SparkStudy *study = &s->sparks;
    unsigned manager, particles, n, j;
    void **list;
    ParticleData data = {0};
    if (!study->view || !ReadSparkFrame(study->view) || !MatchRenderRow(t, study->view) ||
        !ReadGame(0x087b8d7c, &manager, sizeof(manager)) ||
        !InspectSparkTable(t, check, manager, 0x04ad1470)) return FALSE;
    n = ((GetCount)*Slot(s->scene, VT_SCENE_COUNT))(s->scene, NULL);
    list = ((GetFluids)*Slot(s->scene, VT_SCENE_FLUIDS))(s->scene, NULL);
    if (!list || n != study->view->count) return FALSE;
    for (j = 0; j < n && list[j] != t->fluid; ++j) {}
    if (j == n || *(BYTE **)list[j] != g_core + 0x2afe0c || IsGpuFluid(list[j]) != t->gpu ||
        !Matches(list[j], VT_FLUID_WRITEDATA, 0xfacb0, NULL)) return FALSE;
    ((GetWriteData)*Slot(list[j], VT_FLUID_WRITEDATA))(list[j], NULL, &data);
    if (!data.count || data.count != t->counter ||
        !ReadGame((UINT_PTR)data.count, &particles, sizeof(particles))) return FALSE;
    check->listed = study->view->listed[t->row];
    if (check->listed || check->queued || check->cached || particles) {
        if (particles) t->refilled = TRUE;
        if (t->clearFrames) t->relisted = TRUE;
        t->clearFrames = 0;
        if (t->refilled || t->relisted) {
            study->suspended = TRUE;
            LogLine("Spark recycling suspended for this scene: activity returned before reuse");
        }
        return TRUE; /* known busy, RenderCandidate rejects it */
    }
    return ReusableRecord(study->view, t);
}

static BOOL RenderCandidate(const SparkTrace *t, const SparkCheck *check)
{
    return t->drained && !t->passed && !t->lost && !t->refilled && !t->changed && !t->relisted &&
           t->ownerSeen && t->seenDraw && t->clearFrames >= RENDER_HOLD && !check->listed &&
           !check->queued && !check->cached && check->present == 0 &&
           t->gameId && check->id == t->gameId && t->owner && check->object == t->owner;
}

static unsigned NextBurst(const SceneState *s)
{
    return s->created + s->sparks.reuse[0] + s->sparks.reuse[1] + 1;
}

/* Only real allocations enter here. Overflow stays independent until scene exit. */
static void TrackSpark(SceneState *s, void *fluid, unsigned colour, unsigned owner)
{
    SparkStudy *study = &s->sparks;
    unsigned j, *slots = study->slots[colour];
    SparkTrace *t;
    if (study->used == MAX_TRACKED) {
        if (!study->skipped++) LogLine("Spark diagnostic limit reached, further bursts unmeasured");
        return;
    }
    for (j = 0; j < study->used; ++j)
        if (!study->trace[j].passed && study->trace[j].fluid == fluid) study->trace[j].lost = TRUE;
    t = &study->trace[study->used++];
    t->fluid = fluid;
    t->gpu = s->gpuTrial && IsGpuFluid(fluid);
    t->owner = owner;
    if (study->view) t->ownerSeen = SparkObjectState(0x04ad1470, owner) == 1;
    t->number = NextBurst(s);
    t->colour = colour;
    t->birth = s->simCalls;
    for (j = 0; j < SPARK_SLOTS; ++j) {
        if (slots[j]) continue;
        slots[j] = study->used;
        ++study->fresh[colour];
        return;
    }
    ++study->overflow[colour];
}

/* A policy bound, not a hardware limit. Older driver timeouts occurred
 * even with five live GPU fluids. Count real scene members, including water,
 * and refuse an unknown backend or a failed pool gauge. Never allocate
 * another GPU fluid to replace one that failed the render checks. */
#define SPARK_GPU_BUDGET 5
static BOOL GpuSparkRoom(SceneState *s, BOOL reuse)
{
    unsigned i,n,count=0;
    void **list;
    BOOL healthy;
    if (!s->gpuTrial || s->gpuStopped || g_multiGpu || !s->canPace ||
        s->sparks.suspended || s->sparks.disabled || s->sparks.used>=MAX_TRACKED ||
        s->sparks.thread!=GetCurrentThreadId()) return FALSE;
    /* In the RC9 timeout trace the first staggered GPU pair stalled as
     * its older burst emptied. Apply the same check to allocation and reuse.
     * An unpopulated slot is still reserved until confirmed drained. */
    for (i=0; i<s->sparks.used; ++i) {
        const SparkTrace *t=&s->sparks.trace[i];
        if (!t->gpu || t->passed) continue;
        if (t->lost || t->changed || t->refilled || t->relisted) return FALSE;
        if (!t->drained && t->birth!=s->simCalls) {
            char msg[144];
            sprintf_s(msg,sizeof(msg),"RC10: earlier GPU spark #%u pending at call %u, keeping staggered burst on CPU",
                      t->number,s->simCalls);
            LogLine(msg);
            return FALSE;
        }
    }
    AcquireSRWLockShared(&g_poolLock);
    healthy = g_poolGauge && g_poolSize && g_poolPeak <= g_poolSize/2 && !g_poolFails;
    ReleaseSRWLockShared(&g_poolLock);
    if (!healthy) {
        StopGpuSparks(s, "RC10: pool pressure or missing gauge, subsequent sparks use CPU");
        return FALSE;
    }
    n=((GetCount)*Slot(s->scene,VT_SCENE_COUNT))(s->scene,NULL);
    list=((GetFluids)*Slot(s->scene,VT_SCENE_FLUIDS))(s->scene,NULL);
    if ((n && !list) || n>=MAX_RENDER_FLUIDS) return FALSE;
    for (i=0;i<n;++i) {
        if (!list[i] || *(BYTE **)list[i]!=g_core+0x2afe0c ||
            !*(void **)((BYTE *)list[i]+0x14)) return FALSE;
        count+=IsGpuFluid(list[i]);
    }
    return count+(reuse?0u:1u)<=SPARK_GPU_BUDGET;
}

/* Reserve before returning to the script. The old trace becomes history,
 * so two simultaneous requests cannot share a live generation. */
static unsigned RecycleSpark(SceneState *s, unsigned colour, unsigned owner,
                             BOOL (*inspect)(SceneState *, SparkTrace *, SparkCheck *))
{
    SparkStudy *study = &s->sparks;
    unsigned j, *slots;
    char msg[320];
    if (!owner || colour > 1 || study->disabled || study->suspended || study->used >= MAX_TRACKED) return 0;
    slots = study->slots[colour];
    for (j = 0; j < SPARK_SLOTS; ++j) {
        SparkCheck check;
        SparkTrace *t, *next;
        if (!slots[j]) break;
        t = &study->trace[slots[j] - 1];
        if (t->passed || t->lost || t->refilled || !t->drained || t->changed || t->relisted ||
            t->colour != colour || t->owner == owner) continue;
        if (t->gpu && !GpuSparkRoom(s, TRUE)) continue;
        if (!inspect(s, t, &check)) {
            t->clearFrames = 0;
            if (!study->unknown++) LogLine("Spark check unavailable: unverified game record, skipping slot");
            continue;
        }
        sprintf_s(msg, sizeof(msg), "Spark check #%u before #%u: id=%u queued=%u cached=%u "
                  "objectIndex=%u objectPresent=%d emptyForCalls=%u ownerSeen=%d drawn=%d listed=%d clearFrames=%u eligible=%d",
                  t->number, NextBurst(s), check.id, check.queued, check.cached,
                  check.object, check.present, s->simCalls - t->firstEmpty,
                  t->ownerSeen, t->seenDraw, check.listed, t->clearFrames, RenderCandidate(t, &check));
        LogLine(msg);
        if (check.queued || check.cached) ++study->queued;
        if (check.present > 0) ++study->ownerPresent;
        if (check.present < 0) ++study->ownerUnknown;
        if (!RenderCandidate(t, &check)) {
            ++study->blocked;
            if (study->suspended) return 0;
            if (!t->seenDraw) ++study->neverDrawn;
            else if (t->clearFrames < RENDER_HOLD) ++study->pending;
            continue;
        }
        next = &study->trace[study->used++];
        next->number = NextBurst(s);
        next->owner = owner;
        next->ownerSeen = next->recycled = TRUE;
        next->gameId = t->gameId;
        next->fluid = t->fluid;
        next->gpu = t->gpu;
        next->counter = t->counter;
        next->colour = colour;
        next->birth = s->simCalls;
        t->passed = TRUE;
        slots[j] = study->used;
        ++study->reuse[colour];
        if (t->gpu) ++s->gpuSparks[colour];
        else ++s->cpuSparks[colour];
        sprintf_s(msg, sizeof(msg), "Chronos %s spark: %s, recycled #%u as #%u id=%u slot=%u clearFrames=%u",
                  colour ? "negative" : "positive", t->gpu ? "GPU" : "CPU", t->number, next->number,
                  t->gameId, j+1, t->clearFrames);
        LogLine(msg);
        return t->gameId;
    }
    return 0;
}

/* The game wraps each newly created NxFluid in a record that owns its
 * buffers and releases it at teardown. Recycle the integer ID before
 * allocation, never return a borrowed NxFluid to a second owning record.
 * The normal script continuation looks the ID up and assigns owner.id.
 * Phys_AddParticle still generates new particle IDs and writes every spark. */
typedef unsigned (__fastcall *GameCreate)(void *, void *, const unsigned *, unsigned);
static unsigned __fastcall GameSpark(void *game, void *edx, const unsigned *desc, unsigned create)
{
    unsigned spark = TaggedRequest();
    if (g_recycle && spark && create == 1 && (UINT_PTR)game == 0x087b8d78 && desc &&
        desc[0x2c/4] == (spark == 1 ? 2u : 5u)) {
        unsigned manager, scene;
        if (ReadGame((UINT_PTR)game + 4, &manager, 4) && manager <= UINT_MAX - 8 &&
            ReadGame(manager + 4, &scene, 4)) {
            SceneState *s = FindScene((void *)scene);
            if (s && (s->cpu || s->sparkComp) && s->canPace && s->sparks.view && !s->sparks.suspended &&
                s->sparks.thread == GetCurrentThreadId() && s->sparks.sampledCall &&
                s->sparks.sampledCall == s->simCalls) {
                unsigned owner = ScriptOwner();
                if (SparkObjectState(0x04ad1470, owner) == 1) {
                    unsigned id = RecycleSpark(s, spark - 1, owner, CheckSpark);
                    if (id) return id;
                }
            }
        }
    }
    return ((GameCreate)0x0040a45c)(game, edx, desc, create);
}

/* In addition to the in-memory signatures, restrict the call-site change
 * to the executable accepted by chronos.py. Hash once at SDK startup. */
static BOOL FileSha256(const WCHAR *path, BYTE digest[32])
{
    HCRYPTPROV provider = 0;
    HCRYPTHASH hash = 0;
    BYTE data[8192];
    DWORD bytes, len = 32;
    BOOL ok = FALSE;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                              NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    if (CryptAcquireContextW(&provider, NULL, NULL, PROV_RSA_AES, CRYPT_VERIFYCONTEXT) &&
        CryptCreateHash(provider, CALG_SHA_256, 0, 0, &hash)) {
        while (ReadFile(file, data, sizeof(data), &bytes, NULL)) {
            if (!bytes) {
                ok = CryptGetHashParam(hash, HP_HASHVAL, digest, &len, 0) &&
                     len == 32;
                break;
            }
            if (!CryptHashData(hash, data, bytes, 0)) break;
        }
    }
    if (hash) CryptDestroyHash(hash);
    if (provider) CryptReleaseContext(provider, 0);
    CloseHandle(file);
    return ok;
}

static BOOL RecycleImage(const WCHAR *path)
{
    static const BYTE expected[32] = {
        0xcf,0xb8,0xa6,0x11,0x57,0x77,0xd8,0x4d,0x17,0x75,0xe7,0xd9,0xb4,0x80,0x5d,0x7e,
        0x42,0xcd,0x9a,0xfb,0x67,0xc5,0xe6,0xa5,0xad,0x1e,0x63,0x43,0xfd,0x8d,0xbe,0x65
    };
    BYTE digest[32];
    return FileSha256(path,digest) && !memcmp(digest,expected,sizeof(expected));
}

static BOOL VerifiedGame(void)
{
    static int result;
    if (!result) {
        WCHAR path[MAX_PATH];
        DWORD len = GetModuleFileNameW(NULL, path, ARRAYSIZE(path));
        result = len && len < ARRAYSIZE(path) && RecycleImage(path) ? 1 : -1;
    }
    return result == 1;
}

#ifndef CRYO_OFFLINE
#include "rc10_install.h"
#else
#define HybridEnabled() FALSE
#endif

/* Install once on the serial game script thread during its first tagged
 * CPU creation. Only the target of the verified script call changes in
 * memory. Keep the loader resident while the game references it. */
static BOOL InstallRecycling(void)
{
    BYTE *call = (BYTE *)0x005bdda6;
    DWORD relative = (DWORD)(UINT_PTR)GameSpark - (DWORD)(UINT_PTR)(call + 5), old, unused;
    HMODULE self;
    if (!g_recycle || !SparkRenderLayout() ||
        memcmp(call - 15, "\x6a\x01\x8d\x84\x24\x98\x00\x00\x00\x50\xb9\x78\x8d\x7b\x08\xe8", 16) ||
        memcmp(call + 5, "\x8b\x0d\x58\xd2\x77\x08\x89\x44\x24\x10", 10) ||
        memcmp((const void *)0x0040a45c, "\xe9\x5f\x78\x16\x00", 5) ||
        memcmp((const void *)0x005bde2f, "\x89\x46\x64\xe8", 4) ||
        memcmp((const void *)0x0056e410, "\x8b\x51\x48\x83\xc8\xff\x3b\x51\x50", 9)) return FALSE;
    if (!memcmp(call + 1, &relative, sizeof(relative))) return TRUE;
    if (memcmp(call + 1, "\xb1\xc6\xe4\xff", 4) ||
        !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            (LPCSTR)GameSpark, &self) ||
        !VirtualProtect(call + 1, sizeof(relative), PAGE_EXECUTE_READWRITE, &old)) return FALSE;
    memcpy(call + 1, &relative, sizeof(relative));
    if (!FlushInstructionCache(GetCurrentProcess(), call, 5) ||
        !VirtualProtect(call + 1, sizeof(relative), old, &unused)) {
        memcpy(call + 1, "\xb1\xc6\xe4\xff", 4);
        FlushInstructionCache(GetCurrentProcess(), call, 5);
        VirtualProtect(call + 1, sizeof(relative), old, &unused);
        return FALSE;
    }
    return TRUE;
}

static void PrepareSparkStudy(SceneState *s)
{
    if (s->sparks.used || s->sparks.thread || s->sparks.view || s->sparks.disabled) return;
    if (SparkRenderLayout())
        s->sparks.view = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(SparkFrame));
    if (s->sparks.view && s->canPace && InstallRecycling()) {
        s->sparks.thread = GetCurrentThreadId();
        LogLine("RC6 recycling active: three slots per colour, 60 clear rendered frames");
    } else LogLine("RC6 recycling inactive: independent CPU fluids only");
}

static void *TryGpuSpark(SceneState *s, void *comp, const unsigned *d, unsigned colour)
{
    void *fluid;
    unsigned iter,method,sub;
    float step;
    if (!s->gpuTrial || s->gpuSparks[colour] || s->sparks.fresh[colour] ||
        (s->sparks.view && !ScriptOwner()) ||
        (s->sparkComp && s->sparkComp!=comp) || d[0x40/4]!=5500 ||
        !GpuSparkRoom(s,FALSE) || !Matches(comp,VT_COMPARTMENT_GETTIMING,0x1516c0,NULL) ||
        !Matches(comp,VT_COMPARTMENT_SETTIMING,0x151650,Hook_CompSetTiming)) return NULL;
    ((PFN_GetTiming)*Slot(comp,VT_COMPARTMENT_GETTIMING))(comp,NULL,&step,&iter,&method,&sub);
    if (method!=NX_TIMESTEP_FIXED || step!=1.0f/60 || (iter!=2 && iter!=3)) return NULL;
    /* Keep the solver and descriptor intact. Limit catch-up in the game's
     * shared fluid compartment only when the experiment is active. */
    if (iter==3) {
        ((PFN_SetTiming)*Slot(comp,VT_COMPARTMENT_SETTIMING))(comp,NULL,step,2,method);
        ((PFN_GetTiming)*Slot(comp,VT_COMPARTMENT_GETTIMING))(comp,NULL,&step,&iter,&method,&sub);
        if (iter!=2 || method!=NX_TIMESTEP_FIXED || step!=1.0f/60) return NULL;
        LogLine("RC10: shared GPU fluids at 60 Hz, two steps maximum");
    }
    fluid=g_origCreateFluid(s->scene,NULL,d);
    if (!fluid || !IsGpuFluid(fluid)) {
        StopGpuSparks(s,"RC10: GPU spark unavailable, using CPU this scene");
        return fluid; /* A non-NULL software fallback already belongs to the game. */
    }
    s->sparkComp=comp;
    Track(s,fluid,comp);
    return fluid;
}

static void *CreateRoutedFluid(void *scene, void *edx, const void *desc, unsigned spark)
{
    SceneState *s = FindScene(scene);
    const unsigned *d = desc;
    void *fluid = NULL, *comp;
    unsigned gpu;
    BOOL hardware;
    LARGE_INTEGER start, end;
    if (!s || !desc) return g_origCreateFluid(scene, edx, desc);
    if (g_profile) QueryPerformanceCounter(&start);
    hardware = (d[FLUIDDESC_FLAGS / 4] & NX_FF_HARDWARE) != 0;
    comp = (void *)d[FLUIDDESC_COMPARTMENT / 4];
    gpu = Snapshot(s);
    if (hardware && comp && !s->compartmentLogged && Matches(comp, VT_COMPARTMENT_GETTIMING, 0x1516c0, NULL)) {
        float step;
        unsigned iter, method, sub;
        BOOL hooked;
        s->compartmentLogged = TRUE;
        /* Later setTiming calls on any compartment go through the rescaling hook. */
        AcquireSRWLockExclusive(&g_lock);
        hooked = !g_stepHz ||
                 Patch(comp, VT_COMPARTMENT_SETTIMING, 0x151650, Hook_CompSetTiming, (void **)&g_origCompSetTiming);
        ReleaseSRWLockExclusive(&g_lock);
        if (!hooked) LogLine("Unknown compartment setTiming slot");
        ((PFN_GetTiming)*Slot(comp, VT_COMPARTMENT_GETTIMING))(comp, NULL, &step, &iter, &method, &sub);
        LogTiming("GPU fluid compartment", comp, step, iter, method);
        if (Rescale(&step, &iter, method)) {
            ((PFN_SetTiming)*Slot(comp, VT_COMPARTMENT_SETTIMING))(comp, NULL, step, iter, method);
            LogTiming("  finer step applied to", comp, step, iter, method);
        }
    }
    if (hardware && comp && (spark == 1 || spark == 2) && !g_multiGpu) {
        if (s->gpuTrial) {
            PrepareSparkStudy(s);
            fluid = TryGpuSpark(s, comp, d, spark - 1);
        }
        if (!fluid) fluid = TryCPU(s, desc);
        if (fluid) {
            char msg[128];
            BOOL onGpu = IsGpuFluid(fluid);
            if (onGpu) ++s->gpuSparks[spark - 1];
            else ++s->cpuSparks[spark - 1];
            sprintf_s(msg, sizeof(msg), "Chronos %s spark: %s, created #%u",
                      spark == 1 ? "positive" : "negative",
                      onGpu ? "GPU" : "CPU", NextBurst(s));
            LogLine(msg);
            if (!s->sparks.disabled && (!onGpu || s->gpuTrial)) {
                if (!s->gpuTrial) PrepareSparkStudy(s);
                TrackSpark(s, fluid, spark - 1, s->sparks.view ? ScriptOwner() : 0);
            }
        } else {
            ++s->sparkRetries;
            if (s->gpuTrial) {
                ++s->failed;
                LogLine("RC10: CPU fallback failed, refusing an unguarded GPU retry");
                return NULL;
            }
            LogLine("Chronos CPU spark unavailable, retrying normal route");
        }
    }
    if (!fluid && hardware && comp) {
        /* The game's compartment first, then extra GPU compartments, then the CPU.
         * A compartment already holding 16 live GPU fluids is skipped. */
        BOOL full;
        Prune(s);
        full = g_predict && CountIn(s, comp) >= GPU_LIMIT;
        if (!full) {
            fluid = g_origCreateFluid(scene, edx, desc);
            if (fluid && IsGpuFluid(fluid)) Track(s, fluid, comp);
            if (!fluid && CountIn(s, comp) < GPU_LIMIT) ++s->unknown;
        }
        if (!fluid && g_multiGpu) {
            fluid = TryExtraGPU(s, desc, comp);
            if (fluid && s->extraFluids == 1) LogLine("First fluid in an extra GPU compartment");
        }
        if (!fluid) {
            fluid = TryCPU(s, desc);
            if (fluid) {
                if (full) ++s->predicted;
                if (++s->fallbacks == 1) LogLine("First CPU fallback: all GPU compartments full");
            }
        }
    } else if (!fluid) {
        fluid = g_origCreateFluid(scene, edx, desc);
        if (!fluid && hardware) {
            ++s->unknown;
            fluid = TryCPU(s, desc);
            if (fluid && ++s->fallbacks == 1) LogLine("CPU fallback after unclassified hardware rejection");
        }
    }
    if (fluid) {
        if (!HookProperties(fluid) && !s->created) LogLine("Some fluid setters unavailable");
        if (!s->created) StartSceneTimer(s);
        ++s->created;
        {
            unsigned live = ((GetCount)*Slot(scene, VT_SCENE_COUNT))(scene, NULL);
            s->peak = max(s->peak, live);
        }
        if (IsGpuFluid(fluid)) s->peakGpu = max(s->peakGpu, gpu + 1);
    } else {
        ++s->failed;
        LogLine("ERROR: fluid creation failed");
    }
    if (g_profile) {
        QueryPerformanceCounter(&end);
        s->worstTicks = max(s->worstTicks, end.QuadPart - start.QuadPart);
    }
    return fluid;
}

static void *__fastcall Hook_CreateFluid(void *scene, void *edx, const void *desc)
{
    unsigned spark = 0;
    if (g_sparkLayout && (UINT_PTR)_ReturnAddress() == 0x587552) {
        spark = TaggedRequest();
    }
    return CreateRoutedFluid(scene, edx, desc, spark);
}

static void __fastcall Hook_ReleaseScene(void *sdk, void *edx, void *scene)
{
    ForgetScene(scene);
    g_origReleaseScene(sdk, edx, scene);
}

static void *__fastcall Hook_CreateScene(void *sdk, void *edx, const void *desc)
{
    void *scene = g_origCreateScene(sdk, edx, desc);
    SceneState *s;
    BOOL timing;
    if (!scene) return NULL;
    ForgetScene(scene);
    if (*(BYTE **)scene != g_core + 0x2b9a44 ||
        !Matches(scene, VT_SCENE_COUNT, 0x13cee0, NULL) ||
        !Matches(scene, VT_SCENE_FLUIDS, 0x13cef0, NULL) ||
        !Matches(scene, VT_SCENE_CREATECOMPARTMENT, 0x139280, Hook_CreateCompartment)) {
        LogLine("Unknown scene layout, forwarding unchanged");
        return scene;
    }
    s = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*s));
    if (!s) return scene;
    s->scene = scene;
    s->sparks.disabled = !Enabled("CRYO_PHYSX_SPARK_DIAG", TRUE);
    s->gpuTrial = g_recycle && HybridEnabled() &&
                  !s->sparks.disabled && !g_multiGpu && !g_gpuHeapMb &&
                  g_stepHz==60 && g_cpuIter==2 && g_capHz==60;
    if (s->gpuTrial) LogLine("RC10 hybrid sparks active: one GPU slot per colour, CPU for staggered overlap");
    else if (g_recycle && Enabled("CRYO_PHYSX_GPU_SPARKS",TRUE))
        LogLine("RC10 hybrid sparks inactive: check scripts, Shader Model 4, diagnostics and timing settings");
    s->cost.enabled = !s->sparks.disabled && Enabled("CRYO_PHYSX_SPARK_COST", TRUE);
    AcquireSRWLockExclusive(&g_lock);
    if (Patch(scene, VT_SCENE_CREATEFLUID, 0x141600, Hook_CreateFluid, (void **)&g_origCreateFluid)) {
        s->next = g_scenes;
        g_scenes = s;
    } else {
        HeapFree(GetProcessHeap(), 0, s);
        s = NULL;
        LogLine("ERROR: unknown createFluid slot");
    }
    if (s && !Patch(scene, VT_SCENE_CREATECOMPARTMENT, 0x139280, Hook_CreateCompartment, (void **)&g_origCreateCompartment))
        LogLine("Unknown createCompartment slot, compartments made on demand");
    timing = s && Matches(scene, VT_SCENE_GETTIMING, 0x139e60, NULL) &&
             Patch(scene, VT_SCENE_SETTIMING, 0x139dc0, Hook_SetTiming, (void **)&g_origSetTiming);
    if (timing) {
        s->canPace = Patch(scene, VT_SCENE_SIMULATE, 0x13f260, Hook_Simulate, (void **)&g_origSimulate) &&
                     Patch(scene, VT_SCENE_FETCHRESULTS, 0x147d00, Hook_FetchResults, (void **)&g_origFetchResults);
        if (!s->canPace) LogLine("Unknown simulate/fetchResults slot, physics timeline unavailable");
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (timing) {
        float step;
        unsigned iter, method, sub;
        ((PFN_GetTiming)*Slot(scene, VT_SCENE_GETTIMING))(scene, NULL, &step, &iter, &method, &sub);
        LogTiming("Scene", scene, step, iter, method);
        if (g_stepScene && Rescale(&step, &iter, method)) {
            g_origSetTiming(scene, NULL, step, iter, method);
            LogTiming("  finer step applied to", scene, step, iter, method);
        }
    }
    return scene;
}

static BOOL Enabled(const char *name, BOOL def)
{
    char value[2];
    if (GetEnvironmentVariableA(name, value, sizeof(value)) != 1) return def;
    return *value == '1' ? TRUE : *value == '0' ? FALSE : def;
}

static BOOL Supported(BYTE *module)
{
    IMAGE_NT_HEADERS *nt;
    if (!module) return FALSE;
    nt = (IMAGE_NT_HEADERS *)(module + ((IMAGE_DOS_HEADER *)module)->e_lfanew);
    return nt->FileHeader.TimeDateStamp == 0x60ed964e &&
           nt->OptionalHeader.SizeOfImage == 0x528000;
}

/* The supported PhysXCore, checked from its file before it is loaded. */
static BOOL CoreFileSupported(void)
{
    char path[MAX_PATH];
    BYTE head[4096];
    DWORD got = 0;
    HANDLE f;
    BYTE *core = (BYTE *)GetModuleHandleA("PhysXCore.dll");
    IMAGE_NT_HEADERS *nt;
    LONG at;
    if (core) return Supported(core);
    if (!ExpandEnvironmentStringsA("%ProgramFiles%\\NVIDIA Corporation\\PhysX\\Engine\\v2.7.3\\PhysXCore.dll",
                                   path, sizeof(path)))
        return FALSE;
    f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return FALSE;
    ReadFile(f, head, sizeof(head), &got, NULL);
    CloseHandle(f);
    if (got < sizeof(IMAGE_DOS_HEADER) || ((IMAGE_DOS_HEADER *)head)->e_magic != IMAGE_DOS_SIGNATURE) return FALSE;
    at = ((IMAGE_DOS_HEADER *)head)->e_lfanew;
    if (at < 0 || (DWORD)at + sizeof(IMAGE_NT_HEADERS) > got) return FALSE;
    nt = (IMAGE_NT_HEADERS *)(head + at);
    return nt->Signature == IMAGE_NT_SIGNATURE && nt->FileHeader.TimeDateStamp == 0x60ed964e &&
           nt->OptionalHeader.SizeOfImage == 0x528000;
}

/* CRYO_PHYSX_MULTIGPU: extra GPU compartments, 0-3 (default 0). */
static unsigned MultiGpuSetting(void)
{
    char value[4];
    DWORD n = GetEnvironmentVariableA("CRYO_PHYSX_MULTIGPU", value, sizeof(value));
    return n == 1 && *value >= '0' && *value <= '3' ? (unsigned)(*value - '0') : 0;
}

/* CRYO_PHYSX_GPUHEAP: pool size in MB (64-512), 0 for PhysX's 128 MB.
 * Default: 256 MB when extra GPU compartments are on and the game has 4 GB. */
static unsigned GpuHeapMb(void)
{
    char value[8];
    DWORD n = GetEnvironmentVariableA("CRYO_PHYSX_GPUHEAP", value, sizeof(value));
    unsigned mb = n && n < sizeof(value) ? (unsigned)atoi(value) : ~0u;
    if (n == 1 && *value == '0') return 0;
    if (mb >= 64 && mb <= 512) return mb;
    return MultiGpuSetting() && AddressLimit() > 0x80000000u ? 256 : 0;
}

void *__cdecl Proxy_NxCreatePhysicsSDK(unsigned ver, void *alloc, void *out, const void *desc, void *err)
{
    void *sdk;
    BYTE *core;
    BOOL ok, pool;
    char msg[256];
    unsigned copy[16];
    const void *use = desc;
    EnsureInit();
    /* PhysX reserves the pools whenever it starts the SDK. The game releases and
     * recreates it between the menu and levels; while one is alive, a create call
     * returns it and ignores the descriptor. So every call gets the larger size. */
    g_gpuHeapMb = 0;
    if (desc && ver == 0x02070300 && GpuHeapMb() && CoreFileSupported()) {
        BOOL read = TRUE;
        __try { memcpy(copy, desc, sizeof(copy)); }
        __except (EXCEPTION_EXECUTE_HANDLER) { read = FALSE; }
        if (read && !((copy[4] & NX_SDKF_GPU_HEAP) && copy[5] >= GpuHeapMb())) {
            g_gpuHeapMb = GpuHeapMb();
            copy[4] |= NX_SDKF_GPU_HEAP;
            copy[5] = g_gpuHeapMb;
            use = copy;
        }
    }
    sdk = ((PFN_CreateSDK)g_fn[1])(ver, alloc, out, use, err);
    core = (BYTE *)GetModuleHandleA("PhysXCore.dll");
    if (!sdk || ver != 0x02070300 || !Supported(core) || *(BYTE **)sdk != core + 0x2b6d04) {
        LogLine("SDK unavailable or unverified build, bypassing PhysX fixes");
        return sdk;
    }
#ifndef CRYO_OFFLINE
    {
        static INIT_ONCE setup=INIT_ONCE_STATIC_INIT;
        InitOnceExecuteOnce(&setup,SetupTags,NULL,NULL);
    }
#endif
    AcquireSRWLockExclusive(&g_lock);
    g_core = core;
    QueryPerformanceFrequency(&g_qpf);
    g_profile = Enabled("CRYO_PHYSX_PROFILE", FALSE);
    g_compare = Enabled("CRYO_PHYSX_COMPARE", TRUE);
    g_predict = Enabled("CRYO_PHYSX_PREDICT", TRUE);
    pool = HookPinnedPool();
    /* Extra GPU compartments are off by default. With PhysX's 128 MB pools they ran
     * the pinned pool out (CpuHeapMalloc failure, crash at PhysXCore+28f884). With
     * 256 MB pools the pool held (peak 45 MB), but PhysX's GPU simulation thread
     * crashed (PhysXCore+27a70b) whenever the CPU overflow compartment and two GPU
     * compartments were in use together, whether made mid-fight or at load. The one
     * extra compartment only gained a few fps at the busiest moments. */
    g_multiGpu = MultiGpuSetting();
    g_capHz = TimerSetting();
    g_cpuIter = CpuIterSetting();
    g_sparkLayout = !g_multiGpu && SparkLayoutSupported();
    g_recycle = g_sparkLayout && Enabled("CRYO_PHYSX_RECYCLE", TRUE) && VerifiedGame();
    LogLine(g_multiGpu ? "Chronos CPU routing off with extra GPU compartments, keeping normal routing" :
            !g_sparkLayout ? "Chronos CPU routing unavailable: game code not recognised, keeping normal routing" :
            g_recycle ? "Chronos CPU routing ready for tagged sparks (spark reuse on)" :
            VerifiedGame() ? "Chronos CPU routing ready for tagged sparks (spark reuse off)" :
                             "Chronos CPU routing ready for tagged sparks (spark reuse off: executable not the tested build)");
    {
        char value[8];
        DWORD n = GetEnvironmentVariableA("CRYO_PHYSX_STEP", value, sizeof(value));
        unsigned hz = n && n < sizeof(value) ? (unsigned)atoi(value) : 60;
        g_stepScene = FALSE;
        if (n == 1 && *value == '0') {
            g_stepHz = 0;                      /* game's own timing */
        } else if (n && hz >= 30 && hz <= 240) {
            g_stepHz = hz;
            g_stepScene = TRUE;
        } else {
            g_stepHz = 60;                     /* default: fluids only */
        }
    }
    ok = Patch(sdk, VT_SDK_RELEASESCENE, 0x12f080, Hook_ReleaseScene, (void **)&g_origReleaseScene) &&
         Patch(sdk, VT_SDK_CREATESCENE, 0x130810, Hook_CreateScene, (void **)&g_origCreateScene);
    ReleaseSRWLockExclusive(&g_lock);
    sprintf_s(msg, sizeof(msg), "PhysX 2.7.3.57 hooks=%d compare=%d predict=%d multigpu=%d profile=%d step=%u%s timer=%u cpuIter=%u address space %u MB, "
              "GPU pools %u MB%s%s",
              ok, g_compare, g_predict, g_multiGpu, g_profile, g_stepHz,
              !g_stepHz ? " (game timing)" : g_stepScene ? " (scene+fluids)" : " (fluids)", g_capHz, g_cpuIter,
              (unsigned)((AddressLimit() >> 20) + 1), g_poolSize >> 20,
              g_gpuHeapMb ? " (enlarged)" : "", pool ? ", gauge on" : ", no gauge");
    LogLine(msg);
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
        DWORD len = GetModuleFileNameA(inst, g_logPath, MAX_PATH);
        if (len && len < MAX_PATH && (slash = strrchr(g_logPath, '\\')) != NULL &&
            (slash + 1 - g_logPath) + sizeof("PhysXFluidFix.log") <= MAX_PATH)
            memcpy(slash + 1, "PhysXFluidFix.log", sizeof("PhysXFluidFix.log"));
        else
            g_logPath[0] = 0;
        g_exceptionHandler = AddVectoredExceptionHandler(1, ExceptionLogger);
    } else if (reason == DLL_PROCESS_DETACH) {
        /* Scenes the game never released (normal exit): write their summaries. On
         * process exit (reserved != NULL) other threads are already gone, so no lock. */
        SceneState *s;
        for (s = g_scenes; s; s = s->next) Summary(s);
        if (g_exceptionHandler) RemoveVectoredExceptionHandler(g_exceptionHandler);
        if (g_log != INVALID_HANDLE_VALUE) CloseHandle(g_log);
    }
    (void)reserved;
    return TRUE;
}
