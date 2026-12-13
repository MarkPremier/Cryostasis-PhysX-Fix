"""Exercise the optional installer on an isolated copy of the user's scripts."""
from pathlib import Path
from tempfile import TemporaryDirectory
import chronos as c

source = Path(__file__).resolve().parent.parent
with TemporaryDirectory() as tmp:
    root = Path(tmp)
    originals = {}
    for name in c.FILES:
        path = root / c.GFX / name
        path.parent.mkdir(parents=True, exist_ok=True)
        originals[path] = (source / c.GFX / name).read_bytes()
        path.write_bytes(originals[path])
    c.run(root, "install")
    c.run(root, "install")
    gfx = root / c.GFX / "fluids.gfx"
    modified = gfx.read_bytes()
    assert modified.count(b"Phys_AddParticle") == originals[gfx].count(b"Phys_AddParticle")
    assert modified.count(b"Phys_GetFluidByUid") == originals[gfx].count(b"Phys_GetFluidByUid") + 2
    assert modified.count(b"if (!configure_fluid) exit") == 2
    assert modified.count(b"{") == modified.count(b"}")
    for sign, uid in [("positive", b"971"), ("negative", b"972")]:
        cfg = (root / c.GFX / "Presets/Sparks" / (sign + "_effect_physx.cfg")).read_bytes()
        assert b"obj_data26 = " + uid + b";" in cfg and b"eminfo.particles = 1000;" in cfg
    gfx.write_bytes(modified + b"// local edit")
    try:
        c.run(root, "restore")
    except ValueError:
        pass
    else:
        raise AssertionError("Edited script not protected")
    gfx.write_bytes(modified)
    c.run(root, "restore")
    c.run(root, "restore")
    assert all(path.read_bytes() == data for path, data in originals.items())
    print("Optional script tests passed")
