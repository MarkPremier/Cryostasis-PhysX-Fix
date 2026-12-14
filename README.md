# Cryostasis PhysX Fix

*Cryostasis* (2009) was one of NVIDIA's hardware PhysX showcase games: dripping
water, sparks and ice effects on a frozen ship. Turn Advanced PhysX on, though, and
sooner or later it crashes with this:

> **Could not create fluid. Probably invalid fluid parameters.**

The usual advice is to turn PhysX off. This fix keeps it on. It's a single DLL you drop
into the game folder, and it doesn't change any game files.

**[Download 1.3.1 RC8](https://github.com/MarkPremier/Cryostasis-PhysX-Fix/releases/tag/v1.3.1-rc8)**
(recommended, especially for the Chronos fight) ·
[1.3.0 stable](https://github.com/MarkPremier/Cryostasis-PhysX-Fix/releases/latest)

## What it fixes

- **The crash.** It hits in three places:
  - Chapter 13 "Beasts": the kitchen, after one of the Mental Echoes.
  - Chapter 14 "Poison": when the glacier hits the starboard side.
  - Chapter 17 "Chronos": whenever the boss fight runs long.

  With the fix, a Chronos fight ran for 8 minutes with 77 fluid effects alive at once
  and didn't crash.
- **Choppy water and sparks.** The game moves its fluid effects only 25 times a second,
  even at 60 fps. The fix runs them at 60.
- **32 fps in the Chronos fight** (1.3.1). A Windows timer quirk was locking the game to
  32 fps while the GPU sat mostly idle. The fight now runs at about 45–52 fps.
- **Hitches in busy scenes.** The game re-sends every spark's full physics setup for
  each particle it adds, some of it invalid. One invalid value alone arrived about 19,000
  times in a few minutes, each going through PhysX's error handling. The fix drops what
  PhysX would reject anyway and skips values that haven't changed. Physics behaves
  exactly as before.
- **Optional: Chronos sparks on the CPU** (1.3.1). In testing, the boss fight's sparks
  occasionally reset the GPU driver. That hasn't happened once since they moved to the
  CPU, and RC7 stops them from dragging the fight down to 16 fps.

## Install

You need an NVIDIA GPU, the **NVIDIA PhysX System Software (legacy)**, and Advanced
PhysX on (`@p.hardware 1` in `config.cfg`).

1. Close the game and download the zip from the release page.
2. Put `PhysXLoader.dll` in the game folder, next to `Cryostasis.exe`. On Steam that's
   `...\steamapps\common\Cryostasis\`.
3. Play.

To uninstall, delete the DLL. If you used the spark tool below, run its `restore`
command first.

### Optional: Chronos sparks on the CPU

Every hit on Chronos throws two bursts of 1,000 sparks. On the GPU, enough of them at
once could reset the driver. A small Python script (3.9 or newer) tags the two spark effects so the
DLL can send them to the CPU instead. Everything else stays on the GPU, and the sparks
look the same.

Extract the `PhysXFluidFix` folder from the zip into the game folder. Then, with the game
closed, run these from the game folder:

```
python PhysXFluidFix/chronos.py cpu-sparks   # back up three scripts and tag the sparks
python PhysXFluidFix/chronos.py check        # confirm: "Mode: cpu-sparks"
python PhysXFluidFix/chronos.py restore      # undo
```

From RC8, the DLL checks the game's code once it's running, so this should work with the
Steam and retail 1.1 versions too. It recognised the Steam version in testing. Check `PhysXFluidFix.log` after a Chronos
fight: `Chronos positive spark: CPU` means it's working, and `game code not recognised`
means your version is different and the sparks stayed on the GPU. The script checks the
three game scripts before changing anything and refuses if they aren't the originals. It
keeps its backups in `PhysXFluidFix-backups`. Leave them there, because the game would
load backup copies left inside `Data`.

## How it works

The game loads `PhysXLoader.dll` from its own folder first. This one passes everything
through to NVIDIA's real PhysX loader and patches a few calls on the way. Before
changing anything, it checks that it's talking to exactly PhysX 2.7.3.57. On any other
version it just passes everything through.

### The crash: a limit of 16

PhysX 2.7 runs at most **16 fluids at once on the GPU**. Ask for a 17th and it logs
`more then 16 Fluids created. Exceeded GPU limit!` and returns nothing. Cryostasis
reads that as "invalid fluid parameters" and quits. Busy rooms go over the limit, and the
Chronos fight keeps making more effects the longer it runs.

The fix watches how many fluids are on the GPU. When all 16 slots are taken, it creates
the 17th on the CPU with the same settings, the same particle count and the same timing.
Nothing is removed or scaled down, and freed GPU slots get used again straight away.

**Why not a second GPU set of 16?** PhysX can do that, but its GPU path shares two
fixed 128 MB memory pools, and each extra set takes a large share. Long Chronos fights
ran the pools dry and crashed. With bigger pools, PhysX's GPU thread crashed instead.
An extra GPU set only gained a few fps, so overflow goes to the CPU, which held up in
every long test.

### The 32 fps mystery

The Chronos fight sat at exactly 32 fps while the GPU was only 20–40% busy. The cause
turned out to be Windows itself. The game finishes each frame by sleeping until the
next one is due. Windows' default timer ticks every 15.6 ms, so sleeps round up to a
whole tick. A frame that needs 17 ms of work ends up taking 31.25 ms, and the game drops
straight from 64 fps to 32.

From 1.3.1 the DLL asks Windows for a 1 ms timer while a level is running, and does the
60 fps limiting itself. The busy part of the fight went from 32 fps to about 47–52.

### The 16 fps spiral (fixed in RC7)

With the sparks on the CPU, the fight still sometimes stalled at around 16 fps for a few
seconds. A per-frame recording found the cause. When a second pair of spark bursts
arrived before the first had faded, one frame ran past 33 ms. To catch up, the CPU
sparks took a third physics step, which took up to 57 ms, so the next frame was slow too,
and so on until enough sparks expired.

The game already limits everything else to two steps a frame, so RC7 gives the sparks
the same limit. In a 10-minute fight with heavy overlap:

| | RC6 | RC7 |
|---|---|---|
| Worst second | 15 fps | 27 fps |
| Frames of 50 ms or longer | 46 | 0 |
| Average with sparks on screen | 48 fps | 49 fps |

Any frame up to 33 ms is simulated exactly as before. In slower ones, the sparks slow
down with everything else instead of falling further behind.

## Settings

The defaults are what's been tested, so you shouldn't need these. They exist for
testing and troubleshooting. You can set one with a Steam launch option such as
`cmd /c "set CRYO_PHYSX_TIMER=0&& %command%"`.

| Variable | Default | What it does |
|---|---|---|
| `CRYO_PHYSX_TIMER` | 60 | Frame limit in fps (`30`–`240`) with the 1 ms timer. `0` turns both off. |
| `CRYO_PHYSX_STEP` | 60 | Fluid update rate in Hz (`30`–`240`). `0` keeps the game's choppy 25. |
| `CRYO_PHYSX_CPU_ITER` | 2 | Most physics steps per frame for CPU fluids (`1`–`8`). `0` uses the GPU fluids' 3, as before RC7. |
| `CRYO_PHYSX_RECYCLE` | 1 | Reuse spark effects once they've faded, instead of creating new ones. `0` turns it off. |
| `CRYO_PHYSX_COMPARE` | 1 | Skip settings that don't change anything. `0` sends them all to PhysX. |
| `CRYO_PHYSX_PREDICT` | 1 | Go straight to the CPU when the GPU is full. `0` tries the GPU first every time. |
| `CRYO_PHYSX_MULTIGPU` | 0 | Experimental: up to `3` extra GPU sets of 16 before the CPU. Crashes in long Chronos fights. |
| `CRYO_PHYSX_GPUHEAP` | 128 | Size of PhysX's GPU memory pools in MB (`64`–`512`). Raised to 256 for `MULTIGPU` on a 4 GB address space. |
| `CRYO_PHYSX_SPARK_DIAG` | 1 | Track the CPU sparks. `0` also turns off reuse. |
| `CRYO_PHYSX_SPARK_COST` | 1 | Record per-frame spark timings for the profiler. |
| `CRYO_PHYSX_PROFILE` | 0 | `1` writes much more detail to the log. |

## Something wrong?

The DLL writes `PhysXFluidFix.log` next to itself. The log shows how many effects were
created, how many went to the CPU, the frame rate every 10 seconds, and any errors.
Attach it to a bug report.

- **Black screen with only music at startup:** some systems can't show the game's
  default 800x600 fullscreen. Set `@v.sx` and `@v.sy` in `config.cfg` to your desktop
  resolution.
- **Steam version crashing after a few minutes:** the Steam exe can only use 2 GB of
  memory. At 3440x1440 it ran out within minutes and crashed, with
  `Exception c0000005 at Cryostasis.exe+e9b15` in the log and the timeline's `memory ... MB
  used` close to 2048. That happens in the game itself, not in PhysX. Steam refuses to start
  a 4GB-patched Steam exe (`Application load error 3:0000065432`), so those patch tools
  don't help there. A lower desktop resolution should use less memory, but that's untested.
  [PCGamingWiki's Cryostasis page](https://www.pcgamingwiki.com/wiki/Cryostasis) covers the game's other known issues and fixes.
- **Still crashing?** Check that the log exists and has a line starting
  `PhysX 2.7.3.57 hooks=1`. If it says `bypassing PhysX fixes` instead, your PhysX runtime
  isn't the one the fix was built for, so it's only passing calls through.

The measuring tools (`Measure-Cryostasis.ps1`, `Measure-Pacing.ps1`), the log fields
and the spark reuse checks are covered in [docs/TECHNICAL.md](docs/TECHNICAL.md).

## Building it yourself

Install Visual Studio with the C++ x86 tools, then run `build.cmd`. That builds the
32-bit `PhysXLoader.dll`. `build.cmd test` also runs the test suite against your
installed PhysX, covering every patched setting, 16 GPU fluids plus overflow, slot reuse,
the spark routing and the frame limiter. `python test_chronos.py` tests the spark script
on a temporary copy of the game scripts.

## Notes

- This repo contains no NVIDIA or game files. The DLL uses the PhysX runtime you
  already have installed.
- Tested on Windows 11 with an RTX card, using the Steam executable and a
  large-address-aware one, mostly by fighting Chronos over and over.
