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
every call through to NVIDIA's installed PhysX loader and adds two things:

1. **Fluid overflow fallback.** It hooks `NxScene::createFluid`. If the GPU refuses a
   fluid because of the 16-fluid limit, the proxy creates the same fluid, with the same
   parameters and particle counts, in a CPU fluid compartment. The first 16 fluids stay
   on the GPU, and slots free up again as fluids are released. Nothing is removed or
   scaled down.
2. **Stutter fix.** The game calls `NxFluid::setViscosity(0)` on spark effects every frame,
   about 19,000 times in a few minutes. PhysX ignores the value because it is invalid, but
   each call still goes through PhysX's error-reporting path, which causes hitches when
   many effects are on screen. The proxy drops calls with a viscosity of 0 or below, so
   physics behaves exactly as before, just without the cost.

No game files are modified.

## Requirements

- Cryostasis (tested with the Steam version)
- An NVIDIA GPU with PhysX support and the **NVIDIA PhysX System Software (legacy)**
  installed. The proxy loads the real loader from
  `C:\Program Files (x86)\NVIDIA Corporation\PhysX\Common\PhysXLoader.dll`.
- Advanced PhysX on: `@p.hardware 1` in `config.cfg`

## Install

1. Download `Cryostasis-PhysX-Fix-v1.0.0.zip` from the
   [Releases](../../releases) page.
2. Extract `PhysXLoader.dll` into the game folder, next to `Cryostasis.exe`. For Steam
   that is `...\steamapps\common\Cryostasis\`.
3. Play.

To uninstall, delete `PhysXLoader.dll` from the game folder.

## Log file

The proxy writes `PhysXFluidFix.log` next to the DLL; the previous run is kept as
`PhysXFluidFix.previous.log`. The log shows when a fluid fell back to the CPU, how many
invalid viscosity calls were dropped, and any crash exception addresses. That's useful
for bug reports.

## Building from source

You need Visual Studio with the C++ x86 tools (any recent version; `build.cmd` finds it
through `vswhere`). Then run:

```
build.cmd
```

The output is `PhysXLoader.dll` (32-bit).

## Other tips

- **Black screen with only music at startup:** on some systems the game doesn't render in
  exclusive fullscreen at its default 800x600. Set `@v.sx` and `@v.sy` in `config.cfg` to
  your desktop resolution.

## Notes

- This project contains no NVIDIA or game binaries. It forwards to the PhysX runtime
  you already have installed.
- Tested on Windows 11 with the Steam version, playing through the Chronos fight with
  Advanced PhysX on.
