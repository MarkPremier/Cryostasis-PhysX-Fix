"""Opt-in Chronos spark optimisations for verified Steam scripts, Python 3.9+."""
import argparse
import hashlib
import os
from pathlib import Path
import tempfile

GFX = Path("Data/Scripts/emitters/emgfx")
# Cryostasis parses files in the script tree even if they end in .bak.
# Keep originals and temporary script copies outside Data and the source repo.
BACKUPS = Path("PhysXFluidFix-backups/chronos")
RC10_BACKUPS = Path("PhysXFluidFix-backups/RC10")
CPU_GAME = "cfb8a6115777d84d1775e7d9b4805d7e42cd9afb67c5e6a5ad1e6343fd8dbe65"
FILES = {
    "fluids.gfx": "2c38788d840ada824927a0dafd435a177591d1543a7baacc808a0b95591ff075",
    "Presets/Sparks/positive_effect_physx.cfg": "86d9532e1bfc97adbb2f72b6712b1a699229e5922ab447c0738706b28ad80c40",
    "Presets/Sparks/negative_effect_physx.cfg": "f8dbe0410595ae0000213b9c2e9f587165839150c1283e817ac95968931ae71e",
}


def once(data, old, new):
    if data.count(old) != 1:
        raise ValueError("Unexpected number of matches for " + repr(old))
    return data.replace(old, new)


def transform(name, original, *, pool=True, legacy=False, cpu=False):
    if cpu and (pool or legacy):
        raise ValueError("CPU sparks require separate fluids and setup-once")
    if name != "fluids.gfx":
        uid = b"971" if "positive" in name else b"972"
        return once(original, b"obj_data26 = 0;", b"obj_data26 = " + uid + b";")
    text = original.decode("latin1").replace("\r\n", "\n")
    for suffix, kind, uid in [("", "Sparks", 971), ("_Blue", "SparksBlue", 972)]:
        proc = "virtual_procedure GFX_Fluid_Sparks" + suffix
        start = text.index(proc + ".Init")
        end = text.index(proc + ".Draw", start)
        block = text[start:end]
        # Only the two marked presets use the fast path. Always add and render
        # each particle. Configure the new fluid after its first particle as in
        # the original. Keep the other spark emitters' per-particle updates.
        block = once(block, 'get_objectdata "emitter.info"', f'''float configure_fluid = 1;
if (stack26 = {uid}) configure_fluid = 0
get_objectdata "emitter.info"''')
        create = f"  _call Phys_CreateFluid(fluid_type_{kind})"
        if pool:
            block = once(block, create, f'''  if (stack26 = {uid})
  {{
    _call Phys_GetFluidByUid(stack26)
    if (!result)
    {{
      _call Phys_CreateFluid(fluid_type_{kind})
      configure_fluid = 1
    }}
  }}
  if (stack26 != {uid}) _call Phys_CreateFluid(fluid_type_{kind})''')
            block = once(block, '  set_objectdata "phys.fluid"',
                         f'  if (stack26 = {uid}) fluid.uid = stack26\n  set_objectdata "phys.fluid"')
        else:
            # Preserve the game's allocation, UID, lifetime and particle IDs.
            # In this mode stack26 is only a marker for these two presets.
            block = once(block, create, "  configure_fluid = 1\n" + create)
            if cpu:
                # Stack 27 is unused (zero) in both verified presets. Scope
                # the signal to creation, saving result before clearing it.
                result = "  eminfo.userdata = result"
                block = once(block, create + "\n" + result,
                             f"  if (stack26 = {uid}) stack27 = {uid + 1000}\n"
                             f"{create}\n{result}\n  if (stack26 = {uid}) stack27 = 0")
        if pool or legacy:
            block = once(block, "  fluid.stiffness", "  if (!configure_fluid) exit\n  fluid.stiffness")
        else:
            # Keep control flow inside the virtual initialiser. Only guard the
            # final constant settings, never the per-particle work above them.
            start_config = block.index("  fluid.stiffness")
            end_config = block.index('  set_objectdata "phys.fluid"') + len('  set_objectdata "phys.fluid"')
            body = block[start_config:end_config]
            block = once(block, body, "  if (configure_fluid = 1)\n  {\n" +
                         "\n".join("  " + line for line in body.split("\n")) + "\n  }")
        text = text[:start] + block + text[end:]
    return text.replace("\n", "\r\n").encode("latin1")


def write_atomic(path, data, staging):
    with tempfile.NamedTemporaryFile(dir=staging, delete=False) as f:
        temp = Path(f.name)
        f.write(data)
    try:
        os.replace(temp, path)
    finally:
        temp.unlink(missing_ok=True)


def run(root, action):
    exe = root / "Cryostasis.exe"
    if action == "cpu-sparks" and not (exe.is_file() and hashlib.sha256(exe.read_bytes()).hexdigest() == CPU_GAME):
        # Steam and retail 1.1 executables wrap the same game in copy
        # protection. The 1.3.1-rc8 DLL recognises the game by its code once
        # it is running and otherwise keeps the sparks on the normal route.
        print("Note: this Cryostasis.exe is not the build the CPU sparks were tested with.")
        print("The DLL (1.3.1-rc8 or later) checks the running game and uses CPU sparks only if it")
        print("recognises it. After playing, look for 'Chronos CPU routing ready' in PhysXFluidFix.log.")
    plans = []
    migrations = []
    staging = root / BACKUPS
    for name, expected in FILES.items():
        path = root / GFX / name
        backup = staging / (name + ".bak")
        legacy = path.with_name(path.name + ".pre-chronos.bak")
        current = path.read_bytes()
        automatic = root / RC10_BACKUPS / GFX / name
        original = (backup.read_bytes() if backup.exists() else
                    automatic.read_bytes() if automatic.exists() else current)
        if legacy.exists():
            old = legacy.read_bytes()
            if legacy.is_symlink() or hashlib.sha256(old).hexdigest() != expected:
                raise ValueError(f"Unrecognised in-game backup, left untouched: {legacy}")
            if not backup.exists():
                original = old
            migrations.append((legacy, backup))
        if hashlib.sha256(original).hexdigest() != expected:
            raise ValueError(f"Unsupported or edited source/backup: {path}")
        patched = transform(name, original)
        setup = transform(name, original, pool=False)
        cpu = transform(name, original, pool=False, cpu=True)
        if current not in (original, patched, setup, cpu, transform(name, original, pool=False, legacy=True)):
            raise ValueError(f"Refusing to overwrite edits: {path}")
        target = {"install": patched, "setup-once": setup, "cpu-sparks": cpu,
                  "restore": original, "check": current}[action]
        plans.append((path, backup, current, original, target))
    if action == "check":
        if migrations:
            raise ValueError("Duplicate scripts in Data. Run setup-once, install or restore to move the verified backups.")
        changed = sum(c != o for _, _, c, o, _ in plans)
        mode = "original" if not changed else "mixed"
        if changed:
            for variant, options in (("cpu-sparks", {"pool": False, "cpu": True}),
                                     ("setup-once", {"pool": False}), ("pooled", {"pool": True}),
                                     ("legacy setup-once", {"pool": False, "legacy": True})):
                if all(current == transform(name, original, **options)
                       for name, (_, _, current, original, _) in zip(FILES, plans)):
                    mode = variant
                    break
        print(f"Verified scripts. Patched files: {changed}. Mode: {mode}")
        return mode
    # Validate every original and active file before moving any old backup.
    # If both locations exist, preserve the redundant copy outside Data too.
    for old, backup in migrations:
        backup.parent.mkdir(parents=True, exist_ok=True)
        dest = backup
        if dest.exists():
            dest = backup.with_name(old.name)
            if dest.exists():
                raise FileExistsError(dest)
        old.rename(dest)
        print("Moved script backup outside Data:", old.name)
    if action in ("install", "setup-once", "cpu-sparks"):
        for _, backup, _, original, _ in plans:
            if not backup.exists():
                backup.parent.mkdir(parents=True, exist_ok=True)
                with backup.open("xb") as f:
                    f.write(original)
            if backup.read_bytes() != original:
                raise IOError(f"Backup verification failed: {backup}")
    changed = []
    if action == "restore" and any(current != target for _, _, current, _, target in plans):
        staging.mkdir(parents=True, exist_ok=True)
    try:
        for path, _, current, _, target in plans:
            if current != target:
                write_atomic(path, target, staging)
                changed.append((path, current))
                if path.read_bytes() != target:
                    raise IOError(f"Verification failed: {path}")
    except Exception:
        for path, previous in reversed(changed):
            write_atomic(path, previous, staging)
        raise
    print(action, "files changed:", len(changed))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["check", "setup-once", "cpu-sparks", "install", "restore"])
    parser.add_argument("--game", type=Path, default=Path(__file__).resolve().parent.parent)
    args = parser.parse_args()
    run(args.game.resolve(), args.action)
