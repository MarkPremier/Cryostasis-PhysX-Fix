# Cryostasis PhysX Fix

**[Download RC10 for Windows](https://github.com/MarkPremier/Cryostasis-PhysX-Fix/releases/download/v1.3.1-rc10/Cryostasis-PhysX-Fix-v1.3.1-rc10.zip)** · [Release notes](https://github.com/MarkPremier/Cryostasis-PhysX-Fix/releases/tag/v1.3.1-rc10) · [Stable 1.3.0](https://github.com/MarkPremier/Cryostasis-PhysX-Fix/releases/tag/v1.3.0)

Keep Advanced PhysX enabled in *Cryostasis* (2009). The fix handles the 16-fluid GPU limit
behind the “Could not create fluid” crash in Beasts, Poison and Chronos. It also improves
frame pacing and runs water and spark physics at 60 Hz.

> [!IMPORTANT]
> **RC10 requires a compatible Large Address Aware (4 GB) Cryostasis.exe on 64-bit Windows.**
> The 4 GB patch is separate. The DLL leaves your executable unchanged and warns if the
> game only has 2 GB of address space. The original Steam executable refused to start
> after a direct LAA flag edit in testing. Keep a backup of your executable.

## Install

1. Close the game. Drag **`PhysXLoader.dll`** from the release ZIP into the folder
   containing `Cryostasis.exe`. Replace an older version of this fix. Back up any other
   DLL with that name first.
2. Start the game normally. If you see **Setup complete**, close and reopen it once.

Use an NVIDIA GPU with the legacy NVIDIA PhysX runtime, **Shader Model 4 (DirectX 10)**,
**Advanced PhysX** and **fluids** enabled. Shader Models 2 and 3 skip the Chronos spark
drawing routines. No Python, launcher or commands are needed.

On the verified 4 GB game build, RC10 automatically tags three original effect scripts
and backs them up under `PhysXFluidFix-backups\RC10\Data`. It recognises existing
`cpu-sparks` tags from earlier releases. Unknown scripts are left alone. Other
executables may still get the basic fluid fix, but automatic setup and hybrid sparks
require the [verified build](docs/TECHNICAL.md#rc10-hybrid-sparks).

**Uninstall** by closing the game, removing this version of `PhysXLoader.dll` and
copying the backed-up `Data` folder back into the game folder. Merge the folders and
replace only the three scripts. If you previously used the Python tool, keep your
older backups and follow the [legacy restore instructions](docs/TECHNICAL.md#using-the-script-tool).

## What changes in Chronos

RC10 tries the GPU first for each spark colour. Two bursts that start together can
run on the GPU together. If an earlier GPU burst is still active, a later burst goes
to the CPU. The game still draws both through DirectX 10. The fix preserves the
requested particle counts and reuses effects only after simulation and rendering
have finished with them.

In one fight with this routing, **78 of 99 bursts** ran on the GPU and 21 on the CPU.
All 99 reached the draw lists and expired. The fight averaged about 51 fps, with
no GPU timeout. This is a release candidate. The intermittent freeze may still occur.
If effects freeze, exit and restart the game. Set `CRYO_PHYSX_GPU_SPARKS=0` before
launch to keep tagged Chronos sparks on the CPU.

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
the 17th on the CPU with the original particle count and a two-step catch-up limit.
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
| `CRYO_PHYSX_GPU_SPARKS` | 1 | Use hybrid Chronos sparks on the verified 4 GB build. Set to `0` for CPU sparks. |
| `CRYO_PHYSX_RECYCLE` | 1 | Reuse spark effects once they've faded, instead of creating new ones. `0` turns it off. |
| `CRYO_PHYSX_COMPARE` | 1 | Skip settings that don't change anything. `0` sends them all to PhysX. |
| `CRYO_PHYSX_PREDICT` | 1 | Go straight to the CPU when the GPU is full. `0` tries the GPU first every time. |
| `CRYO_PHYSX_MULTIGPU` | 0 | Experimental: up to `3` extra GPU sets of 16 before the CPU. Crashes in long Chronos fights. |
| `CRYO_PHYSX_GPUHEAP` | 128 | Size of PhysX's GPU memory pools in MB (`64`–`512`). Raised to 256 for `MULTIGPU` on a 4 GB address space. |
| `CRYO_PHYSX_SPARK_DIAG` | 1 | Track tagged sparks. `0` also turns off reuse. |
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
the spark routing and the frame limiter. With the source folder inside the game folder,
run `python test_chronos.py tests.exe` to test automatic installation on temporary copies.

## Notes

- This repo contains no NVIDIA or game files. The DLL uses the PhysX runtime you
  already have installed.
- Tested on Windows 11 with an RTX card, using the Steam executable and a
  large-address-aware one, mostly by fighting Chronos over and over.
