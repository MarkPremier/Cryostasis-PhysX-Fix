# Cryostasis PhysX Fix: technical notes

The [README](../README.md) covers what the fix does and how to install it. This page has the
details: what each part of the DLL does, the log fields, the measuring scripts and the checks
behind spark reuse.

## Cause

Cryostasis uses PhysX SDK 2.7.3. On hardware (GPU) scenes that runtime allows at most
**16 fluids at once**. When the game asks for a 17th, PhysX logs this and returns NULL:

```
NxFluidDesc::ERROR more then 16 Fluids created. Exceeded GPU limit!
```

The game reads the NULL as invalid parameters and terminates. The particle counts are
fine; the problem is only how many fluids exist at the same time. Busy scenes go over the
limit, and the long Chronos fight keeps spawning more.

## What the fix does

`PhysXLoader.dll` is a small proxy that the game loads from its own folder. It passes
every call through to NVIDIA's installed PhysX loader and adds these fixes:

1. **Fluid overflow fallback.** It hooks `NxScene::createFluid`. If the game's GPU fluid
   compartment is full (PhysX 2.7.3 allows 16 GPU fluids per compartment), the proxy
   creates the same fluid, with the same parameters and particle counts, in a CPU fluid
   compartment with the same timing. Slots free up again as fluids are released.
   Nothing is removed or scaled down.

   PhysX also accepts more GPU fluids in extra compartments, but its GPU path mirrors data
   through two fixed pools reserved when the SDK starts: pinned host memory and GPU memory,
   128 MB each. Each compartment takes a large share. When the pinned pool is full, PhysX
   writes `CpuHeapMalloc failure` (in `PxgMirrored.h`) to the game's
   `memory_failure_log.txt` and crashes copying into the empty pointer it got back. In
   long Chronos fights that happened after a third compartment with 2 GB and a fourth
   with 4 GB.

   PhysX has an undocumented SDK-descriptor setting for the pool size, and the proxy
   can raise both pools to 256 MB and measure the pinned one. That fixed the memory
   failure (peak 45 of 256 MB), but then PhysX's GPU simulation thread crashed
   (`PhysXCore+27a70b`) whenever the CPU overflow compartment and two GPU compartments
   were in use together, even with all of them made at level load. The extra GPU
   compartment only gained a few fps at the busiest moments, so it is off by default:
   fluids past 16 go to the CPU, which held up in long Chronos fights. It can be turned
   on with `CRYO_PHYSX_MULTIGPU=1` (experimental; with 4 GB this also enlarges the pools).
   The log's first line shows `multigpu=`, the address space and the pool size; the
   timeline shows how full the pool is.

2. **Stutter fix.** The game re-applies each spark fluid's whole physics setup (stiffness,
   viscosity, damping, restitution, adhesion, collision response) for every particle it
   adds. Some of the values are invalid: `setViscosity(0)` alone ran about 19,000 times in
   a few minutes, and PhysX rejects each one through its error-reporting path, which causes
   hitches when many effects are on screen. The proxy now handles all eight setters:
   - values PhysX would reject anyway are dropped (the test suite checks each one against
     NVIDIA's own setters);
   - values equal to the fluid's current setting are skipped, comparing against PhysX's
     own getter, so there's no cache to go stale;
   - everything else goes to PhysX unchanged.

   Physics behaves exactly as before. In the test suite, 800,000 repeated setter calls
   take about 5 ms instead of 28 ms.
3. **Smooth fluid effects.** The game steps the whole scene at 60 Hz but gives its GPU
   fluids (sparks, water) a separate fixed 0.04 s step, so they only move 25 times a
   second and look choppy at 60 fps. The proxy runs them in 1/60 s steps instead, with up
   to three steps a frame to cover the same catch-up time, and keeps that if the game
   resets the timing on a level load. That's about 2.4× the fluid simulation work; on an
   RTX GPU the game still held 60 fps. `CRYO_PHYSX_STEP=0` turns this off.
4. **Matching timing for CPU fluids.** Overflow fluids on the CPU step with the same
   timing as the GPU compartment they overflow from.
5. **No wasted GPU attempts.** The proxy tracks which compartment each live GPU fluid is
   in, checked against the scene's own fluid list at each request, and goes straight to
   the CPU once the compartment holds 16. A released slot is used again immediately. If an attempt fails
   anyway, it moves on to the next compartment and finally the CPU.

The proxy checks the exact PhysX 2.7.3.57 runtime and every method address before it
hooks anything; on any other build it passes everything through unchanged. No game files
are modified.

## Log file

The proxy writes `PhysXFluidFix.log` next to the DLL. Once it passes 1 MB, the old log is
kept as `PhysXFluidFix.previous.log`. For each scene it logs a summary when the scene
ends or the game exits:
- how many fluids were created;
- the peak live fluids and peak GPU fluids;
- how many went to the CPU (and how many of those skipped the GPU attempt);
- any creation failures and invalid calls dropped;
- the physics step the game and its fluid compartment use, and any changes the game makes;
- how often the game steps physics, and how many PhysX substeps each step runs;
- every 10 seconds while fluids exist (or the frame rate is low): the frame rate, the worst
  frame, time inside `simulate` and `fetchResults`, the live GPU and CPU fluids, and
  the game's address space use. The rate counts `simulate` calls per second. It
  approximates displayed FPS when the game simulates once per rendered frame.
  The timings exclude asynchronous GPU work and most game-side particle processing;
- any crash exception addresses.

That's useful for bug reports.

### Checking a slowdown on Windows

From the source folder inside the game directory, run
`.\Measure-Cryostasis.ps1` in PowerShell and start the game normally.
The script waits for this copy of Cryostasis. It samples the game's busiest
thread and GPU engines until the process exits or 20 minutes pass. It makes
no changes to the game. Use `-SelfTest` to check the sampler without playing.

The CSV files `Performance-*-raw.log` and `Performance-*-joined.log` stay in
the source folder. The second file averages the samples around each recorded
10-second interval. A blank means no reading was available. GPU values are
the busiest engine per category for this process. Do not add them together.
The hottest thread can change between samples. Menus, pauses and loading
screens can distort the timings.

For comparison, repeat the same camera view and fight phase with the same
physics settings. If 3D utilisation is consistently high, test a lower
resolution at the same aspect ratio. If one thread stays busy while the GPU
has headroom, look at game-side work. Rising `FetchMs` with many CPU fluids
indicates a separate wait for physics. Keep extra GPU compartments off.

### Tracing a Chronos freeze with a verified build

Run `.\Measure-Pacing.ps1 -Chronos` before starting the game. This mode
checks the installed game and proxy hashes. It reads counters without
changing the game. Keep `d.showstats` off. Record the script mode with
`python chronos.py check` before comparing runs. The regular pacing mode
and Chronos mode use different CSV formats.

`Chronos-*.log` keeps cumulative readings about every 50 ms, including
periods when the frame counter stops. Compare successive values within
the same scene. Blank scene fields mean that scene data was unavailable.
`PeakLive` and `PeakGPU` are high-water marks. `Created` counts successful
fluid creations. `FetchSeconds` includes a long wait once the call returns.

Each original Chronos collision requests two one-frame emitters of 1,000
sparks. Each particle attempts a zero viscosity write, which the stable
proxy filters and counts. Two new fluids and about 2,000 additional
`InvalidViscosity` entries together suggest one collision. A burst can
span multiple readings. Other emitters can increment the same counter.
With `setup-once`, expect just two filtered writes from a fresh pair of
spark fluids. Use changes in `Created` to locate possible bursts and
compare `EmittersSeconds` deltas with `ProcessSeconds` around those events.
Emitter, rendering and physics counters can overlap processing time.
On the verified `1.3.1-sparks1` and `1.3.1-rc1` builds, `PositiveCPU` and `NegativeCPU`
count intentionally routed spark fluids. The ordinary overflow count is
separate. `SparkRetries` counts failed CPU requests retried through the
normal route. Other builds leave these three columns blank.
Check any long pause against the PhysX timeline and Windows System log.

### Frame pacing (on by default from 1.3.1)

Cryostasis limits its frame rate by sleeping for the rest of each frame.
With Windows' default 15.6 ms timer, those sleeps round up to whole ticks.
A frame that needs 16-22 ms of work, as in the Chronos fight, becomes a
31.25 ms frame, so the game drops from 64 fps straight to 32 fps. The GPU
was only 20-40% busy at the time. It was not the limit.

When a scene creates its first fluid, the DLL requests 1 ms timer resolution.
It also caps calls to simulate at 60 per second in that scene. Cryostasis
makes one such call per gameplay frame, so this caps gameplay at 60 fps.
The scene releases the request on exit. Menus are outside the cap.
In a Chronos test, the busy part of the fight held 47-52 fps instead of 32.
Calm areas held 58-59 fps.

`CRYO_PHYSX_TIMER=0` turns this off. A value from 30 to 240 sets the cap in Hz,
for example `50` for a steadier frame rate in the fight. A 1 ms timer can
increase power use slightly. Check `PhysXFluidFix.log` for `1 ms timer
requested` and `1 ms timer released`. If the required hooks or the timer
are unavailable, pacing stays off. A wait failure turns it off for that
scene. The `PhysXFluidFix.timer60` marker file from test builds is no longer used.

Earlier GPU timeouts (NVIDIA driver resets) in Chronos happened with about
seven spark fluids on the GPU, with and without the timer. With `cpu-sparks`
the GPU held at most three fluids, and no timeout occurred in two runs.

For a comparison on the supported executable, run `.\Measure-Pacing.ps1`
from the source folder before each launch. Keep `d.showstats` off because
the overlay clears the counters. Compare the same part of the fight with
the same graphics and physics settings. The resulting `Pacing-*.log` reports
engine frame rate and mean milliseconds per frame in each sample.
`LoopMs` includes `ProcessMs` and `SleepMs`. Rendering and physics waits
are already included in processing. The engine counts limiter waits inside
`ProcessMs`. The DLL reports them separately as `cap wait` in its timeline.

The scene summary counts PhysX fetch calls lasting at least 8 ms and at
least 25 ms, split at the first CPU fallback. The 25 ms group is included
in the 8 ms count. The split records when stalls happened. It cannot
identify which device caused them.

### CPU spark step limit (RC7)

RC6's per-update trace of a Chronos run showed one cause for every long
physics wait. All 53 waits of 25 ms or more happened when four CPU spark
bursts were live and the CPU sparks took three 60 Hz steps in one update.
Those updates took 30-57 ms. A frame longer than 33 ms needs a third step,
and the third step made the next frame long too. The fight stayed near
16 fps for about three seconds until enough particles expired. The game
itself limits its scene to two steps per update.

From RC7, CPU fluids take at most two steps per update, the same as the
scene. Updates up to 33.3 ms are stepped exactly as before. In slower
frames the sparks lose time together with the rest of the scene instead
of falling further behind. GPU fluids keep three steps. The log's startup
line shows `cpuIter=2`, and a line `CPU fluid compartment ... maxIter 2
(game compartment 3)` appears when the first CPU fluid is created.
`CRYO_PHYSX_CPU_ITER=0` restores RC6's behaviour.

In a 10-minute Chronos test with 102 bursts and four bursts often live
together, the worst second rose from 15 fps (RC6) to 27 fps. No frame took
50 ms or longer (RC6: 46), and the longest physics wait fell from 57 ms
to 25 ms. Average frame rate while sparks were live was about 49 fps.

Steam version and memory: the Steam exe can only use 2 GB of address space. At
3440x1440 a level already started at about 1,955-1,985 MB (a large-address-aware
exe of the same build used about 1,450 MB in the same save), and the game crashed
within minutes with `Exception c0000005 at Cryostasis.exe+e9b15` once the
timeline's largest free block fell to about 5 MB. Steam refuses to start a
Steam exe with the large-address flag set (`Application load error
3:0000065432`). With the Steam exe, RC8 logged `Chronos CPU routing ready`, but
neither run lasted long enough to create a spark. See
[PCGamingWiki's Cryostasis page](https://www.pcgamingwiki.com/wiki/Cryostasis) for the game's other known issues and fixes.

## RC10 hybrid sparks

RC10 defaults to hybrid simulation on the tested Large Address Aware game build
with SHA-256 `cfb8a6115777d84d1775e7d9b4805d7e42cd9afb67c5e6a5ad1e6343fd8dbe65`.
It checks the runtime and game layout before installing script changes. The DLL
checks exact original and target hashes, stages edits outside the game script
tree and preserves originals in `PhysXFluidFix-backups/RC10/Data`. Restart once
after initial setup to reload any scripts the engine already read. No files
need changing when all three scripts already have the earlier `cpu-sparks` tags.

The GPU path requires the verified executable, DirectX 10 with Shader Model 4,
spark tracking and reuse, the default timer and step settings, and a working
pool gauge. It admits at most one GPU slot per colour and checks a budget of five
total GPU fluids at admission. An older GPU burst must be confirmed empty before
a new GPU group starts. This applies to both new allocations and reused slots.
Two colours requested in one simulation update can still use the GPU together.
The shared GPU compartment uses up to two 60 Hz steps once the GPU path is active.
Use `CRYO_PHYSX_GPU_SPARKS=0` to select the CPU path for tagged bursts.

In an earlier trial, a 2.32 s GPU timeout coincided with the older of two staggered
GPU bursts draining. The new check redirected two such overlaps during a clean
99-burst test. This observation does not establish the cause of every timeout.
A failed fetch or a wait of at least 100 ms after GPU spark activation stops
further GPU spark admissions for that scene. Restart the game if effects freeze.

Look for `RC10 hybrid sparks active`, the per-burst CPU or GPU lines and the final
`RC10 Chronos GPU bursts` counts. The cost trace flags 64 and 128 mark active
positive and negative GPU sparks respectively. The legacy mode name `cpu-sparks`
describes the script tags. The DLL chooses the processor.

For an isolated test with the installed PhysX runtime, run `python gpu_trials.py`
from the source folder. It uses synthetic contacts and render clearance, including
a staggered regression with 152 updates between impacts. It never launches the game.

## Earlier Chronos spark experiments

Each Chronos collision requests two bursts of 1,000 sparks. Their initialisers
write the whole fluid configuration for each particle. The optional Python 3.9+
tool offers three experiments. All preserve the requested particle counts.

- Try `setup-once` first. It configures each new spark fluid once, after its
  first particle. It keeps separate fluids and the original particle ID handling.
  It targets bursts of script work and leaves the number of live fluids unchanged.
- `cpu-sparks` keeps that setup and briefly marks only the two Chronos
  emitters while they create a new fluid. It requires the 1.3.1 DLL. From
  RC8 the DLL recognises the game by its code in memory once it is running,
  so the Steam and retail 1.1 executables can work too (untested so far);
  the script notes when the executable isn't the tested build. On a game
  it doesn't recognise, the log says `game code not recognised` and the
  sparks keep the normal route. Spark reuse stays limited to the tested
  executable. Leave extra GPU compartments off. The DLL checks the game
  layout, call site, preset marker and spark type before requesting the
  existing CPU fluid compartment. Other effects follow the normal routing
  rules, including CPU overflow when the GPU compartment fills. Check for
  `Chronos positive spark: CPU` and `Chronos negative spark: CPU` in the
  log. A routing-ready message alone does not confirm either effect.
  In two Chronos runs the sparks looked normal and the GPU never held more
  than three fluids. Run `setup-once` to remove the routing tags.
- `install` also shares fluids by colour using `Phys_GetFluidByUid`. Sharing
  could change interactions or hit the particle capacity during overlapping bursts.

### RC5 and RC6 experimental CPU spark recycling

With `cpu-sparks` active, the proxy keeps three slots per colour in each scene.
On the first tagged CPU creation it redirects one game script call in
memory, only on the executable whose SHA-256 matches `CPU_GAME` in
`chronos.py`. It checks the call site, engine layout and PhysX runtime.
The executable on disk stays unchanged. Restart with
`CRYO_PHYSX_RECYCLE=0` to disable that redirection.

When an eligible slot exists, the script receives its existing game fluid
ID. The game assigns the new owner and creates the new particles. Each
fluid still has one game record and one set of buffers. The proxy never
releases a game fluid or resets its particle ID sequence. When all slots
are busy, the game allocates an independent fluid.

After seeing particles, the observer requires three empty readings from
distinct completed simulation calls with substeps. At the next request it
checks the old fluid's identity, cached count and pending queue in the
verified game layout. It immediately reserves each selected slot, even
when multiple requests arrive in one frame. The first 128 tagged bursts
per scene are tracked. Additional bursts receive independent fluids.

The proxy checks the local executable's spark draw lists and emitter registry.
The two colour passes build lists of fluid table indices, skip empty
records and copy current particle data to vertex buffers. The proxy takes
read-only snapshots after completed physics steps. A candidate must meet
all of the following conditions.

- The original `owner.id` was present at creation and is now absent.
- The same fluid ID, colour, owner and particle count buffer still match.
- The populated fluid appeared in its colour's draw list. A burst that
  was always offscreen cannot qualify just because the lists are empty.
- After draining, the fluid stayed off both lists for 60 observed updates
  with advancing frame and render counters. Unreadable samples reset the wait.
- The next same-colour request confirms a different live owner, a live CPU
  fluid in the same scene, empty counters and queue, enough capacity for
  1,000 particles, ordered IDs and no draw entry.

In `PhysXFluidFix.log`, look for `RC6 recycling active` and individual
`recycled` lines. Compare the `Spark pool` totals to `Spark render study`.
`objectPresent` is 1 for found, 0 for absent and -1 for unknown.
`actualReuse` counts IDs returned for another burst. `redrawn` counts
those new bursts subsequently observed on a draw list. A culled effect
can remain unseen. An unexpected refill, identity change, lost fluid or
return to a draw list after clearing suspends reuse for that scene.
These checks cannot establish pixel-level correctness. Check both spark
colours during overlapping bursts and after loading a level.

### RC6 active spark timing

RC6 retains the RC5 particle settings, collisions, step rate and recycling
checks. After the first tagged CPU burst, the proxy keeps the latest 64
completed updates in each scene. `Measure-Pacing.ps1 -Chronos` reads these
into a second CSV file ending in `.cost.log`. A successful final fetch
publishes one row per simulation call. A zero-step call can contribute a
timing row without advancing expiry or reuse decisions.

Use `SceneKey` and `Call` to join rows to the scene summary and spark
birth and drain calls. Compare `Sequence` with the summary's `completed`
total to detect missed rows, including any lost at scene teardown. `PollMs`
is the external read time relative to the Chronos log. Several rows can
share a poll. `Frame` is the last observed render counter. `IntervalUs`
measures time since the **previous** simulation start, so compare a slow
call with the **next** interval.

- `SceneSteps` and `CpuSteps` are the scene and CPU fluid compartment
  substeps reported by PhysX. Compare equal step counts and similar GPU
  loads. `PositiveParticles`, `NegativeParticles`, `ActiveBursts` and
  `GpuParticles` are end-of-call counts. Check adjacent rows at transitions.
  `Bursts` is cumulative and `Fluids` counts all live fluid objects.
- `SimulateUs` measures dispatch, `GapUs` the time until the first fetch,
  and `FetchUs` time inside all `Polls` fetch calls for this update.
  `FetchKCycles` is the calling thread's cycle delta in thousands. It
  excludes worker threads and varies with clock speed. `ObserveUs` covers
  post-fetch sampling including the existing render and lifetime checks.
- `Flags` is a bitmask. 1 means incomplete spark counts, 2 incomplete GPU
  counts, 4 unavailable CPU step count, 8 unavailable thread cycles,
  16 zero scene steps and 32 CPU fallback or spark retry in this scene.
  Exclude unknown readings from comparisons.

In a threaded scene the scene step count read at dispatch can lag behind
the completed work. For existing RC6 captures, prefer `CpuSteps` for the
CPU fluid workload and treat `SceneSteps` and flag 16 as provisional.

The SDK test compares two empty CPU fluids with two 1,000-particle
fluids for one and two steps in a scene without level geometry. Game
timings include other physics work. Neither source directly counts
collision contacts or isolates the cost of a specific collision.

### Using the script tool

RC10 installs the tags automatically. For a legacy installation, remove the DLL before
restoring scripts so the next launch leaves them untouched. Run the following commands
from the folder containing the original tool, with the game closed.

```
python chronos.py check      # verify originals or backups and report the active mode
python chronos.py setup-once # back up originals and skip repeated setup only
python chronos.py cpu-sparks # setup-once plus selective CPU routing (1.3.1 DLL)
python chronos.py install    # alternative with shared fluids
python chronos.py restore    # put the originals back
```

Close the game first. All modes validate the originals before changing files.
The tool keeps originals in `PhysXFluidFix-backups/chronos` under the game
folder. Keep backup files outside `Data` because Cryostasis can load them as
duplicate procedures. If an older installation left `.pre-chronos.bak` files
beside the scripts, rerun the selected mode or use `restore` to move the
verified backups out of the script tree. Test one experiment at a time.

## Open observation

Chronos can slow down before any CPU overflow. In one run, two consecutive
intervals with five GPU fluids and zero CPU fluids measured 61.9 and 40.8
simulation calls per second. The two timed PhysX calls together averaged
about 0.05 and 0.06 ms respectively. Later in that run, with 43 CPU fluids,
`fetchResults` alone averaged 10.48 ms for one interval. The early slowdown
and the late waits merit separate tests.
