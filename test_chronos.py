"""Exercise the optional installer on an isolated copy of the user's scripts."""
from contextlib import redirect_stdout
import io
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch
import hashlib
import subprocess
import sys
import chronos as c

source = Path(__file__).resolve().parent.parent
with TemporaryDirectory() as tmp:
    root = Path(tmp)
    originals = {}
    for name, digest in c.FILES.items():
        path = root / c.GFX / name
        path.parent.mkdir(parents=True, exist_ok=True)
        installed = source / c.GFX / name
        backup = source / c.BACKUPS / (name + ".bak")
        if not backup.exists():
            backup = source / c.RC10_BACKUPS / c.GFX / name
        if not backup.exists():
            backup = installed.with_name(installed.name + ".pre-chronos.bak")
        originals[path] = (backup if backup.exists() else installed).read_bytes()
        assert hashlib.sha256(originals[path]).hexdigest() == digest
        path.write_bytes(originals[path])
    gfx = root / c.GFX / "fluids.gfx"
    assert c.run(root, "check") == "original"
    # Simulate a failed write after one preset and the shared script changed.
    real_write = c.write_atomic
    def fail_third(path, data, staging):
        assert staging == root / c.BACKUPS
        if path.name == "negative_effect_physx.cfg":
            raise OSError("simulated write failure")
        real_write(path, data, staging)
    with patch.object(c, "write_atomic", fail_third):
        try:
            c.run(root, "setup-once")
        except OSError as e:
            assert str(e) == "simulated write failure"
        else:
            raise AssertionError("Write failure was ignored")
    assert all(path.read_bytes() == data for path, data in originals.items())
    c.run(root, "setup-once")
    c.run(root, "setup-once")
    setup = gfx.read_bytes()
    def check_tree():
        # Simulate a loader that reads every file regardless of extension.
        files = [p for p in (root / "Data").rglob("*") if p.is_file()]
        assert set(files) == set(originals)
        text = b"\n".join(p.read_bytes() for p in files)
        for proc in (b"prt_fl(", b"CreateEmitter_positive_effect_physx", b"CreateEmitter_negative_effect_physx"):
            assert text.count(b"procedure " + proc) == 1
        for name in c.FILES:
            assert (root / c.BACKUPS / (name + ".bak")).read_bytes() == originals[root / c.GFX / name]
    check_tree()
    # Reproduce a previous installation with three loadable .bak files.
    for name in c.FILES:
        active = root / c.GFX / name
        old = active.with_name(active.name + ".pre-chronos.bak")
        (root / c.BACKUPS / (name + ".bak")).rename(old)
    try:
        c.run(root, "check")
    except ValueError as error:
        assert "Duplicate scripts" in str(error)
    else:
        raise AssertionError("Duplicate scripts went undetected")
    old.write_bytes(b"unrecognised backup")
    try:
        c.run(root, "setup-once")
    except ValueError:
        assert len(list((root / "Data").rglob("*.bak"))) == 3
    else:
        raise AssertionError("Modified backup accepted")
    old.write_bytes(originals[active])
    c.run(root, "setup-once")
    check_tree()
    assert gfx.read_bytes() == setup
    for token in (b"Phys_CreateFluid", b"Phys_GetFluidByUid", b"Phys_AddParticle", b"fluid.uid"):
        assert setup.count(token) == originals[gfx].count(token)
    assert c.run(root, "check") == "setup-once"
    assert setup.count(b"if (configure_fluid = 1)") == 2
    assert setup.count(b"{") == setup.count(b"}") == originals[gfx].count(b"{") + 2
    assert setup.count(b"configure_fluid = 1\r\n  _call Phys_CreateFluid") == 2
    clean = setup
    for sign, kind, marker in (("positive", b"Sparks", b"971"), ("negative", b"Sparks_Blue", b"972")):
        preset = root / c.GFX / "Presets/Sparks" / (sign + "_effect_physx.cfg")
        assert preset.read_bytes() == originals[preset].replace(b"obj_data26 = 0;", b"obj_data26 = " + marker + b";")
        assert b"eminfo.particles = 1000;" in preset.read_bytes()
        proc = b"virtual_procedure GFX_Fluid_" + kind + b".Init"
        body = setup.split(proc)[1].split(b"virtual_procedure")[0]
        assert body.index(b"Phys_AddParticle") < body.index(b'set_objectdata "gfx_params"') < body.index(b"if (configure_fluid = 1)") < body.index(b'set_objectdata "phys.fluid"')
        # Strip only the new guard and marker logic. All original particle,
        # lifetime, rendering and UID operations must survive byte for byte.
        reverted = body.replace(b"float configure_fluid = 1;\r\nif (stack26 = " + marker + b") configure_fluid = 0\r\n", b"")
        reverted = reverted.replace(b"  configure_fluid = 1\r\n", b"")
        before, rest = reverted.split(b"  if (configure_fluid = 1)\r\n  {\r\n")
        settings, after = rest.split(b"\r\n  }", 1)
        assert b"fluid.stiffness" in settings and settings.endswith(b'set_objectdata "phys.fluid"')
        clean = clean.replace(body, before + b"\r\n".join(line[2:] for line in settings.split(b"\r\n")) + after)
    assert clean == originals[gfx]
    # The CPU option adds only the short-lived marker around each new fluid.
    # Unmarked impact sparks still use the original route.
    # Other executables (Steam, retail) are accepted with a note; the DLL
    # decides at run time whether it recognises the game.
    (root / "Cryostasis.exe").write_bytes(b"fixture")
    out = io.StringIO()
    with redirect_stdout(out):
        c.run(root, "cpu-sparks")
    assert "not the build the CPU sparks were tested with" in out.getvalue()
    assert c.run(root, "check") == "cpu-sparks"
    c.run(root, "setup-once")
    out = io.StringIO()
    with patch.object(c, "CPU_GAME", hashlib.sha256(b"fixture").hexdigest()), redirect_stdout(out):
        c.run(root, "cpu-sparks")
        c.run(root, "cpu-sparks")
    assert "Note:" not in out.getvalue()
    check_tree()
    assert c.run(root, "check") == "cpu-sparks"
    tagged = gfx.read_bytes()
    for tag, kind in ((971, "Sparks"), (972, "SparksBlue")):
        on = f"  if (stack26 = {tag}) stack27 = {tag + 1000}\r\n".encode()
        off = f"  if (stack26 = {tag}) stack27 = 0\r\n".encode()
        call = f"  _call Phys_CreateFluid(fluid_type_{kind})\r\n  eminfo.userdata = result\r\n".encode()
        assert tagged.count(on + call + off) == 1
        tagged = tagged.replace(on, b"").replace(off, b"")
    assert tagged == setup
    c.run(root, "setup-once")
    assert gfx.read_bytes() == setup
    gfx.write_bytes(c.transform("fluids.gfx", originals[gfx], pool=False, legacy=True))
    assert c.run(root, "check") == "legacy setup-once"
    c.run(root, "restore")
    check_tree()
    assert all(path.read_bytes() == data for path, data in originals.items())
    c.run(root, "install")
    c.run(root, "install")
    modified = gfx.read_bytes()
    check_tree()
    assert c.run(root, "check") == "pooled"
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
    c.run(root, "setup-once")
    assert gfx.read_bytes() == setup
    c.run(root, "restore")
    c.run(root, "restore")
    check_tree()
    assert all(path.read_bytes() == data for path, data in originals.items())
    print("Optional script tests passed")

    if len(sys.argv) == 2:
        # Start with a stock copy without the old Python backups.
        exe = Path(sys.argv[1]).resolve()
        with TemporaryDirectory() as fixture:
            folder = Path(fixture)
            files = {folder / p.relative_to(root): raw for p, raw in originals.items()}
            for p, raw in files.items():
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(raw)
            def install(expected):
                status = subprocess.check_output([str(exe), "--test-tags"], cwd=folder, text=True)
                assert status.strip() == f"Tag status {expected}", status
                assert not list(folder.rglob("*.tmp"))
            last = list(files)[-1]
            last.write_bytes(files[last] + b"// edited")
            install(0)
            assert not (folder / c.RC10_BACKUPS).exists()
            last.write_bytes(files[last])
            # Windows denies replacement of this open script. Earlier edits roll back.
            with last.open("rb"):
                install(0)
            assert all(p.read_bytes() == raw for p, raw in files.items())
            backup = folder / c.RC10_BACKUPS / last.relative_to(folder)
            backup.write_bytes(b"foreign")
            install(0)
            assert backup.read_bytes() == b"foreign"
            backup.write_bytes(files[last])
            install(2)
            assert c.run(folder, "check") == "cpu-sparks"
            for p, raw in files.items():
                assert p.read_bytes() == c.transform(p.name, raw, pool=False, cpu=True)
                assert (folder / c.RC10_BACKUPS / p.relative_to(folder)).read_bytes() == raw
            install(1)
            last.write_bytes(files[last])
            install(2)
            c.run(folder, "restore")
            assert all(p.read_bytes() == raw for p, raw in files.items())
            print("Automatic RC10 install, upgrade, rollback, recovery and restore passed")
