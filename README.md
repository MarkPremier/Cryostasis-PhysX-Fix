# Cryostasis PhysX Fix

Fixes the **"Could not create fluid. Probably invalid fluid parameters."** crash in
*Cryostasis* while keeping GPU PhysX and Advanced PhysX effects enabled, and removes the
stutter that effect-heavy scenes cause.

The crash shows up in:

- Chapter 13 "Beasts": in the kitchen after one of the Mental Echoes
- Chapter 14 "Poison": when the glacier hits the starboard side
- Chapter 17 "Chronos": when the Chronos fight lasts too long

The usual workarounds are to run PhysX on the CPU (`@p.hardware 0`) or turn fluids off
(`p.fluids 0`). You don't need either with this fix.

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

## Requirements

- Cryostasis (tested with the Steam version)
- An NVIDIA GPU with PhysX support and the **NVIDIA PhysX System Software (legacy)**
  installed. The proxy loads the real loader from
  `C:\Program Files (x86)\NVIDIA Corporation\PhysX\Common\PhysXLoader.dll`.
- Advanced PhysX on: `@p.hardware 1` in `config.cfg`

## Install

1. Download `Cryostasis-PhysX-Fix-v1.3.0.zip` from the
   [Releases](../../releases) page.
2. Extract `PhysXLoader.dll` into the game folder, next to `Cryostasis.exe`. For Steam
   that is `...\steamapps\common\Cryostasis\`.
3. Play.

To uninstall, delete `PhysXLoader.dll` from the game folder.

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
  frame, how long each frame spent in PhysX (`simulate`, `fetchResults`), the live GPU
  and CPU fluids, and the game's address space use, so you can tell whether a slowdown
  is PhysX;
- any crash exception addresses.

That's useful for bug reports.

### Options (environment variables, for testing)

| Variable | Default | Effect |
|---|---|---|
| `CRYO_PHYSX_COMPARE` | 1 | Skip setter calls that don't change the value. `0` forwards them. |
| `CRYO_PHYSX_PREDICT` | 1 | Skip compartments already holding 16 GPU fluids. `0` tries each one in turn. |
| `CRYO_PHYSX_MULTIGPU` | 0 | Experimental: extra GPU compartments (16 fluids each) before the CPU, `0`–`3`. Crashed PhysX in long Chronos fights. |
| `CRYO_PHYSX_GPUHEAP` | 256 with extra GPU compartments and 4 GB, else unchanged | Size of PhysX's two GPU pools in MB, `64`–`512`; `0` keeps PhysX's 128 MB. Each MB is taken once from the game's address space and once from video memory. |
| `CRYO_PHYSX_PROFILE` | 0 | `1` adds per-setter counts, particle counts and creation timings to the log. |
| `CRYO_PHYSX_STEP` | fluids at 60 | `0` keeps the game's own fluid timing (25 Hz). A rate in Hz (30–240) uses that rate for fluids and also splits any coarser scene step. |

From Steam you can set one with the launch option `cmd /c "set CRYO_PHYSX_PROFILE=1&& %command%"`.

## Optional: shared Chronos spark fluids

Every Chronos particle collision makes two new 1,000-particle spark fluids, and their
physics settings are identical. `chronos.py` (Python 3.9+) can switch the two Chronos
spark presets to the game's own fluid reuse (`Phys_GetFluidByUid`, already used by
bullet impacts), so overlapping collisions share two fluids instead of making new ones.
Particle counts stay at 1,000.

This edits three game scripts, so it's separate from the DLL and off unless you install it:

```
python chronos.py check      # verify the scripts are the known Steam versions
python chronos.py install    # back them up (*.pre-chronos.bak) and patch them
python chronos.py restore    # put the originals back
```

It refuses to run on scripts it doesn't recognise or that you've edited. It hasn't been
checked visually in the Chronos fight yet.

## Building from source

You need Visual Studio with the C++ x86 tools (any recent version; `build.cmd` finds it
through `vswhere`). Then run:

```
build.cmd
```

The output is `PhysXLoader.dll` (32-bit). `build.cmd test` also builds and runs `tests.c`
against the installed PhysX runtime. It covers:
- each setter, including that every value the proxy drops is also ignored by PhysX;
- 16 GPU fluids plus 8 CPU overflow fluids;
- GPU slot reuse after a release.

`python test_chronos.py` tests the Chronos script tool on a temporary copy of the scripts.

## Other tips

- **Black screen with only music at startup:** on some systems the game doesn't render in
  exclusive fullscreen at its default 800x600. Set `@v.sx` and `@v.sy` in `config.cfg` to
  your desktop resolution.

## Notes

- This project contains no NVIDIA or game binaries. It forwards to the PhysX runtime
  you already have installed.
- Tested on Windows 11 with an RTX GPU and Advanced PhysX on, with both the Steam exe and a
  large-address-aware exe, playing the Chronos fight repeatedly. With the default setup the
  fight ran for 8 minutes with up to 77 fluids at once (16 on the GPU, 61 on the CPU) and no
  crash. The test suite runs against the real PhysX runtime.
- The Chronos fight drops to about 32 fps at its busiest even with vsync off. The log shows
  PhysX taking under 0.1 ms of each frame there, so that's the fight itself, not PhysX. With
  30–50 fluids on the CPU, PhysX adds some waits of a few milliseconds, which costs a few fps
  at the very peak.
