"""Opt-in Chronos spark pooling for the verified Steam scripts, Python 3.9+."""
import argparse
import hashlib
import os
from pathlib import Path
import tempfile

GFX = Path("Data/Scripts/emitters/emgfx")
FILES = {
    "fluids.gfx": "2c38788d840ada824927a0dafd435a177591d1543a7baacc808a0b95591ff075",
    "Presets/Sparks/positive_effect_physx.cfg": "86d9532e1bfc97adbb2f72b6712b1a699229e5922ab447c0738706b28ad80c40",
    "Presets/Sparks/negative_effect_physx.cfg": "f8dbe0410595ae0000213b9c2e9f587165839150c1283e817ac95968931ae71e",
}


def once(data, old, new):
    if data.count(old) != 1:
        raise ValueError("Unexpected number of matches for " + repr(old))
    return data.replace(old, new)


def transform(name, original):
    if name != "fluids.gfx":
        uid = b"971" if "positive" in name else b"972"
        return once(original, b"obj_data26 = 0;", b"obj_data26 = " + uid + b";")
    text = original.decode("latin1").replace("\r\n", "\n")
    for suffix, kind, uid in [("", "Sparks", 971), ("_Blue", "SparksBlue", 972)]:
        proc = "virtual_procedure GFX_Fluid_Sparks" + suffix
        start = text.index(proc + ".Init")
        end = text.index(proc + ".Draw", start)
        block = text[start:end]
        # Only the two marked presets use a shared UID. Always add and render
        # each particle. Configure the new fluid after its first particle as in
        # the original. Keep the other spark emitters' per-particle updates.
        block = once(block, 'get_objectdata "emitter.info"', f'''float configure_fluid = 1;
if (stack26 = {uid}) configure_fluid = 0
get_objectdata "emitter.info"''')
        block = once(block, f"  _call Phys_CreateFluid(fluid_type_{kind})", f'''  if (stack26 = {uid})
  {{
    _call Phys_GetFluidByUid(stack26)
    if (!result)
    {{
      _call Phys_CreateFluid(fluid_type_{kind})
      configure_fluid = 1
    }}
  }}
  if (stack26 != {uid}) _call Phys_CreateFluid(fluid_type_{kind})''')
        block = once(block, "  fluid.stiffness", "  if (!configure_fluid) exit\n  fluid.stiffness")
        block = once(block, '  set_objectdata "phys.fluid"',
                     f'  if (stack26 = {uid}) fluid.uid = stack26\n  set_objectdata "phys.fluid"')
        text = text[:start] + block + text[end:]
    return text.replace("\n", "\r\n").encode("latin1")


def write_atomic(path, data):
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as f:
        temp = Path(f.name)
        f.write(data)
    try:
        os.replace(temp, path)
    finally:
        temp.unlink(missing_ok=True)


def run(root, action):
    plans = []
    for name, expected in FILES.items():
        path = root / GFX / name
        backup = path.with_name(path.name + ".pre-chronos.bak")
        current = path.read_bytes()
        original = backup.read_bytes() if backup.exists() else current
        if hashlib.sha256(original).hexdigest() != expected:
            raise ValueError(f"Unsupported or edited source/backup: {path}")
        patched = transform(name, original)
        if current not in (original, patched):
            raise ValueError(f"Refusing to overwrite edits: {path}")
        target = patched if action == "install" else original
        plans.append((path, backup, current, original, target))
    if action == "check":
        print("Verified scripts. Patched files:", sum(c != o for _, _, c, o, _ in plans))
        return
    if action == "install":
        for _, backup, _, original, _ in plans:
            if not backup.exists():
                with backup.open("xb") as f:
                    f.write(original)
    changed = []
    try:
        for path, _, current, _, target in plans:
            if current != target:
                write_atomic(path, target)
                changed.append((path, current))
                if path.read_bytes() != target:
                    raise IOError(f"Verification failed: {path}")
    except Exception:
        for path, previous in reversed(changed):
            write_atomic(path, previous)
        raise
    print(action, "files changed:", len(changed))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["check", "install", "restore"])
    parser.add_argument("--game", type=Path, default=Path(__file__).resolve().parent.parent)
    args = parser.parse_args()
    run(args.game.resolve(), args.action)
