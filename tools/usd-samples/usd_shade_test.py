# Deeper-UsdShade test: primvar base color + UV set / UsdTransform2d baking.
#
# Run inside Natron's headless interpreter:
#   Natron-install\Renderer\NatronRenderer.exe \
#       Natron\tools\usd-samples\usd_shade_test.py
#
# Fixture: usd_shade_cube.usda (make_usd_shade_sample.py).
#   ColorCube - diffuseColor <- UsdPrimvarReader_float3("Col").
#   UVCube    - UsdUVTexture st <- UsdTransform2d(scale 2,3 / translate .1,.2)
#               <- UsdPrimvarReader_float2("st2").
#   MultiUV   - diffuse reads "st", emissive reads "st3" through its own
#               UsdTransform2d(scale .5,.5 / translate .05,.15).
#   FxCube    - UsdUVTexture scale/bias + wrapS/wrapT, roughness via
#               Separate(outg), metallic via Separate(outg) <- Combine(in2)
#               <- texture.r.
# The native helper must emit the "Col" primvar as vertex colors, select the
# "st2" UV set and bake the affine transform into the entry's UVs, emit a
# per-map UV layer for the emissive channel of MultiUV, and record per-map
# UsdUVTexture scale/bias/wrap + channel routing for FxCube.
#
# Prints "SHADE PASS/FAIL" lines and "SHADE RESULT DONE_OK" on success.

import glob
import json
import os
import struct
import sys
import time

MAGIC = b"USDARC1\n"
FAILS = []
FIXTURE = "usd_shade_cube.usda"

COLS = [(i / 8.0, 0.25, 1.0 - i / 8.0) for i in range(8)]
ST = [(0.0, 0.0), (1.0, 0.0), (1.0, 1.0), (0.0, 1.0)] * 2
ST2 = [(0.0, 0.0), (0.5, 0.0), (0.5, 0.25), (0.0, 0.25)] * 2
ST3 = [(0.25, 0.25), (0.75, 0.25), (0.75, 0.75), (0.25, 0.75)] * 2
XFORM = [2.0, 0.0, 0.1, 0.0, 3.0, 0.2]
UV_EXPECT = {(0.1, 0.2), (0.1, 0.95), (1.1, 0.2), (1.1, 0.95)}
ST_EXPECT = {(0.0, 0.0), (1.0, 0.0), (1.0, 1.0), (0.0, 1.0)}
EMIS_XFORM = [0.5, 0.0, 0.05, 0.0, 0.5, 0.15]
EMIS_EXPECT = {(0.175, 0.275), (0.425, 0.275), (0.425, 0.525), (0.175, 0.525)}
DIFFUSE_SCALE = [0.5, 0.5, 0.5, 1.0]
DIFFUSE_BIAS = [0.1, 0.05, 0.2, 0.0]
ROUGH_SCALE = [0.5, 0.75, 1.0, 1.0]
ROUGH_BIAS = [0.1, 0.2, 0.0, 0.0]
METAL_SCALE = [1.0, 0.5, 1.0, 0.25]
METAL_BIAS = [0.0, 0.05, 0.0, 0.1]


def emit(msg):
    sys.stderr.write("SHADE %s\n" % msg)
    sys.stderr.flush()


def find_script_dir():
    cands = []
    for a in sys.argv:
        if os.path.basename(str(a)) == "usd_shade_test.py":
            cands.append(os.path.dirname(os.path.abspath(str(a))))
    probe = os.path.abspath(os.getcwd())
    while True:
        for sub in ("tools/usd-samples", "Natron/tools/usd-samples"):
            p = os.path.join(probe, *sub.split("/"))
            if os.path.isdir(p):
                cands.append(p)
        parent = os.path.dirname(probe)
        if parent == probe:
            break
        probe = parent
    for c in cands:
        if c and os.path.isdir(c):
            return os.path.abspath(c)
    return os.getcwd()


HERE = find_script_dir()
ASSETS = os.environ.get(
    "NATRON_USD_ASSETS",
    os.path.abspath(os.path.join(HERE, "..", "geoio-tests", "assets")),
)


def fail(msg):
    FAILS.append(msg)
    emit("FAIL %s" % msg)


def read_archive(path):
    with open(path, "rb") as f:
        if f.read(8) != MAGIC:
            raise RuntimeError("bad magic")
        (jlen,) = struct.unpack("<Q", f.read(8))
        manifest = json.loads(f.read(jlen))
        base = f.tell()
    return manifest, base


def newest_archive(match):
    tmp = os.environ.get("TEMP") or os.environ.get("TMP") or "."
    best = None
    for p in glob.glob(os.path.join(tmp, "natron_usd_*.usdarc")):
        try:
            manifest, base = read_archive(p)
        except Exception:
            continue
        if match(str(manifest.get("source", ""))):
            if best is None or os.path.getmtime(p) > best[3]:
                best = (p, manifest, base, os.path.getmtime(p))
    return best


def load_geo(path, tag, single, wait=120.0):
    geo = app.createNode("fr.inria.built-in.ReadGeo")
    geo.setScriptName("shade_" + tag)
    geo.getParam("outputSingleMesh").setValue(1 if single else 0)
    geo.getParam("filename").setValue(path)
    t0 = time.time()
    info = ""
    while time.time() - t0 < wait:
        info = str(geo.getParam("info").get() or "")
        if "| USD" in info or "error" in info.lower():
            break
        time.sleep(0.25)
    return geo, info


def floats(archive, base, ref, n_per):
    count = int(ref.get("count", 0))
    with open(archive, "rb") as f:
        f.seek(base + ref["offset"])
        raw = f.read(count * 4)
    vals = struct.unpack("<%df" % count, raw)
    return [vals[i:i + n_per] for i in range(0, count, n_per)]


def main():
    emit("RESULT_BEGIN")
    path = os.path.join(ASSETS, FIXTURE)
    if not os.path.isfile(path):
        fail("fixture missing: %s" % path)
        emit("RESULT FAILED 1")
        sys.exit(1)

    geo, info = load_geo(path, "multi", False)
    if "| USD" not in info:
        fail("parse failed: %r" % info)
        emit("RESULT FAILED 1")
        sys.exit(1)
    if "4 mesh" not in info:
        fail("expected 4 mesh entries: %r" % info)

    found = newest_archive(
        lambda s: s.replace("\\", "/").endswith(FIXTURE))
    if not found:
        fail("no archive found")
        emit("RESULT FAILED 1")
        sys.exit(1)
    archive, manifest, base, _ = found
    gen = manifest.get("generator") or {}
    version = str(gen.get("version", "")) if isinstance(gen, dict) else ""
    if not version.startswith("0."):
        fail("generator %r (expected a native helper)" % version)

    mats = manifest.get("materials") or []
    meshes = manifest.get("meshes") or []
    by_name = {}
    for i, m in enumerate(mats):
        by_name[str(m.get("name", ""))] = (i, m)

    if "MatCol" not in by_name or "MatUV" not in by_name:
        fail("expected materials MatCol and MatUV, got %r"
             % sorted(by_name))
    else:
        _, mc = by_name["MatCol"]
        if not mc.get("baseColorFromVertexColor"):
            fail("MatCol baseColorFromVertexColor is not set")
        if str(mc.get("baseColorPrimvar", "")) != "Col":
            fail("MatCol baseColorPrimvar=%r != 'Col'"
                 % mc.get("baseColorPrimvar"))

        _, mu = by_name["MatUV"]
        dpath = str(mu.get("diffuseMapPath", "")).replace("\\", "/")
        if not dpath.endswith("textures/shade_tex.png"):
            fail("MatUV diffuseMapPath=%r" % mu.get("diffuseMapPath"))
        if str(mu.get("diffuseUVSet", "")) != "st2":
            fail("MatUV diffuseUVSet=%r != 'st2'"
                 % mu.get("diffuseUVSet"))
        xf = mu.get("diffuseUVTransform") or []
        if len(xf) != 6 or max(abs(float(xf[i]) - XFORM[i])
                               for i in range(6)) > 1e-4:
            fail("MatUV diffuseUVTransform=%r != %r" % (xf, XFORM))

        # Per-entry checks keyed by material index.
        def mesh_for(mat_idx):
            for m in meshes:
                if int(m.get("material", -2)) == mat_idx:
                    return m
            return None

        c_mesh = mesh_for(by_name["MatCol"][0])
        u_mesh = mesh_for(by_name["MatUV"][0])
        if c_mesh is None or u_mesh is None:
            fail("no mesh bound to MatCol/MatUV")
        else:
            if not c_mesh.get("hasVertexColors"):
                fail("ColorCube entry has no vertex colors")
            else:
                rgb = floats(archive, base, c_mesh["vertexColors"], 3)
                got = {(round(r, 4), round(g, 4), round(b, 4))
                       for r, g, b in rgb}
                want = {(round(r, 4), round(g, 4), round(b, 4))
                        for r, g, b in COLS}
                if got != want:
                    fail("Col vertex colors differ from the fixture")
                if len(rgb) == 0:
                    fail("empty vertex color array")

            if not u_mesh.get("hasUVs"):
                fail("UVCube entry has no UVs")
            else:
                uv = floats(archive, base, u_mesh["uvs"], 2)
                got = {(round(u, 4), round(v, 4)) for u, v in uv}
                if got != UV_EXPECT:
                    fail("baked UVs %r != %r" % (sorted(got), sorted(UV_EXPECT)))
                if len(uv) != 24:
                    fail("UV corner count %d != 24" % len(uv))

    if "MatMulti" not in by_name:
        fail("expected material MatMulti, got %r" % sorted(by_name))
    else:
        mi, mm_multi = by_name["MatMulti"]
        if str(mm_multi.get("emissiveUVSet", "")) != "st3":
            fail("MatMulti emissiveUVSet=%r != 'st3'"
                 % mm_multi.get("emissiveUVSet"))
        exf = mm_multi.get("emissiveUVTransform") or []
        if len(exf) != 6 or max(abs(float(exf[i]) - EMIS_XFORM[i])
                                for i in range(6)) > 1e-4:
            fail("MatMulti emissiveUVTransform=%r != %r"
                 % (exf, EMIS_XFORM))
        want_layer = "UVL%d_emissive" % mi
        layer = str(mm_multi.get("emissiveUVLayer", ""))
        if layer != want_layer:
            fail("MatMulti emissiveUVLayer=%r != %r" % (layer, want_layer))
        if mm_multi.get("diffuseUVLayer"):
            fail("MatMulti diffuseUVLayer should be unset "
                 "(diffuse is the standard channel)")
        m_mesh = None
        for m in meshes:
            if int(m.get("material", -2)) == mi:
                m_mesh = m
                break
        if m_mesh is None:
            fail("no mesh bound to MatMulti")
        else:
            if not m_mesh.get("hasUVs"):
                fail("MultiUV entry has no standard UVs")
            else:
                uv = floats(archive, base, m_mesh["uvs"], 2)
                got = {(round(u, 4), round(v, 4)) for u, v in uv}
                if got != ST_EXPECT:
                    fail("MultiUV standard UVs %r != %r"
                         % (sorted(got), sorted(ST_EXPECT)))
            layers = m_mesh.get("uvLayers") or []
            names = [str(l.get("name", "")) for l in layers]
            if names != [want_layer]:
                fail("MultiUV uvLayers=%r != [%r]" % (names, want_layer))
            else:
                luv = floats(archive, base, layers[0]["uvs"], 2)
                got = {(round(u, 4), round(v, 4)) for u, v in luv}
                if got != EMIS_EXPECT:
                    fail("MultiUV emissive layer UVs %r != %r"
                         % (sorted(got), sorted(EMIS_EXPECT)))
                if len(luv) != 24:
                    fail("MultiUV emissive layer corner count %d != 24"
                         % len(luv))
    def vec4_ok(label, got, want):
        if not isinstance(got, list) or len(got) != 4:
            fail("%s=%r != %r" % (label, got, want))
            return
        if max(abs(float(got[i]) - want[i]) for i in range(4)) > 1e-4:
            fail("%s=%r != %r" % (label, got, want))

    if "MatFx" not in by_name:
        fail("expected material MatFx, got %r" % sorted(by_name))
    else:
        _, mfx = by_name["MatFx"]
        if str(mfx.get("diffuseMapPath", "")).replace("\\", "/").endswith(
                "textures/shade_tex.png") is False:
            fail("MatFx diffuseMapPath=%r" % mfx.get("diffuseMapPath"))
        vec4_ok("MatFx diffuseScale", mfx.get("diffuseScale"),
                DIFFUSE_SCALE)
        vec4_ok("MatFx diffuseBias", mfx.get("diffuseBias"), DIFFUSE_BIAS)
        if str(mfx.get("diffuseWrapS", "")) != "clamp":
            fail("MatFx diffuseWrapS=%r != 'clamp'"
                 % mfx.get("diffuseWrapS"))
        if str(mfx.get("diffuseWrapT", "")) != "black":
            fail("MatFx diffuseWrapT=%r != 'black'"
                 % mfx.get("diffuseWrapT"))
        if int(mfx.get("roughnessMapChannel", -1)) != 1:
            fail("MatFx roughnessMapChannel=%r != 1"
                 % mfx.get("roughnessMapChannel"))
        vec4_ok("MatFx roughnessScale", mfx.get("roughnessScale"),
                ROUGH_SCALE)
        vec4_ok("MatFx roughnessBias", mfx.get("roughnessBias"), ROUGH_BIAS)
        if str(mfx.get("roughnessWrapS", "")) != "clamp":
            fail("MatFx roughnessWrapS=%r != 'clamp'"
                 % mfx.get("roughnessWrapS"))
        if mfx.get("roughnessWrapT"):
            fail("MatFx roughnessWrapT should be omitted (repeat), got %r"
                 % mfx.get("roughnessWrapT"))
        if int(mfx.get("metallicMapChannel", -1)) != 0:
            fail("MatFx metallicMapChannel=%r != 0 (texture.r routed "
                 "through Combine(in2) -> Separate(outg))"
                 % mfx.get("metallicMapChannel"))
        vec4_ok("MatFx metallicScale", mfx.get("metallicScale"),
                METAL_SCALE)
        vec4_ok("MatFx metallicBias", mfx.get("metallicBias"), METAL_BIAS)
        if str(mfx.get("metallicWrapS", "")) != "mirror":
            fail("MatFx metallicWrapS=%r != 'mirror'"
                 % mfx.get("metallicWrapS"))
        if str(mfx.get("metallicWrapT", "")) != "clamp":
            fail("MatFx metallicWrapT=%r != 'clamp'"
                 % mfx.get("metallicWrapT"))

    if "MatUV" in by_name:
        muv_extra = [k for k in by_name["MatUV"][1]
                     if k.startswith(("diffuseScale", "diffuseBias",
                                      "diffuseWrap"))]
        if muv_extra:
            fail("MatUV unexpectedly carries fx fields %r" % muv_extra)

    geo1, info1 = load_geo(path, "single", True)
    if "| USD" not in info1:
        fail("single-mesh parse failed: %r" % info1)

    try:
        c = app.createNode("fr.inria.built-in.Constant")
        w = app.createWriter(os.path.join(
            os.environ.get("TEMP", "."), "_usd_shade_dummy.png"))
        w.connectInput(0, c)
    except Exception:
        pass

    emit("RESULT_END")
    if FAILS:
        emit("RESULT FAILED %d" % len(FAILS))
        sys.exit(1)
    emit("RESULT DONE_OK")
    return 0


main()


