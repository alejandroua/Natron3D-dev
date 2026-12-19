# Procedural + shape-pattern shader-network test (helper 0.28.0).
#
# Run inside Natron's headless interpreter:
#   Natron-install\Renderer\NatronRenderer.exe \
#       Natron\tools\usd-samples\usd_proc_graph_test.py
#
# Fixture: usd_proc_graph.usda (make_usd_shade_sample.py) with four cards:
#   MatProcNoise   - noise2d (place2d scale/offset), fractal2d, cellnoise2d
#   MatProcVoronoi - worley2d color; noise3d/worley3d/fractal3d/cellnoise3d on
#                    object coordinates (with a vector3 scale on noise3d)
#   MatProcChecker - checkerboard with uvtiling/uvoffset folded into UV affine
#   MatProcRamps   - ramplr/ramptb/splitlr/splittb/ramp4 on scalar/color slots
# Verifies "proc" graph nodes, params, coordinate modes, UV transforms/layers
# and neutralized scalar fields. Prints "PROCTEST PASS/FAIL" lines.

import glob
import json
import os
import struct
import sys
import time

MAGIC = b"USDARC1\n"
FAILS = []
FIXTURE = "usd_proc_graph.usda"


def emit(msg):
    sys.stderr.write("PROCTEST %s\n" % msg)
    sys.stderr.flush()


def find_script_dir():
    cands = []
    for a in sys.argv:
        if os.path.basename(str(a)) == "usd_proc_graph_test.py":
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


def load_geo(path):
    geo = app.createNode("fr.inria.built-in.ReadGeo")
    geo.setScriptName("proc_geo")
    geo.getParam("outputSingleMesh").setValue(0)
    geo.getParam("filename").setValue(path)
    t0 = time.time()
    info = ""
    while time.time() - t0 < 120.0:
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


def near(got, want, label, tol=1e-3):
    if not isinstance(got, (list, tuple)) or len(got) != len(want):
        fail("%s=%r != %r" % (label, got, want))
        return
    if max(abs(float(got[i]) - want[i]) for i in range(len(want))) > tol:
        fail("%s=%r != %r" % (label, got, want))


def graph_nodes(mat, slot):
    g = mat.get(slot)
    if not isinstance(g, dict):
        fail("%s: missing %s" % (mat.get("name"), slot))
        return None, None
    nodes = g.get("nodes")
    root_idx = g.get("root")
    if not isinstance(nodes, list) or not isinstance(root_idx, int) or \
            root_idx < 0 or root_idx >= len(nodes):
        fail("%s: malformed %s" % (mat.get("name"), slot))
        return None, None
    return nodes, nodes[root_idx]


def mesh_for(manifest, idx):
    for m in manifest.get("meshes") or []:
        if int(m.get("material", -2)) == idx:
            return m
    return None


def proc_nodes(nodes):
    return [n for n in nodes if isinstance(n, dict) and
            n.get("type") == "proc"]


def find_proc(nodes, kind):
    for n in proc_nodes(nodes):
        if n.get("proc") == kind:
            return n
    return None


def const_values(nodes, proc, count):
    idxs = proc.get("inputs") or []
    vals = []
    for i in idxs:
        n = nodes[i] if 0 <= i < len(nodes) else {}
        if n.get("type") == "const":
            v = n.get("value")
            vals.append(v)
    return vals


def main():
    emit("RESULT_BEGIN")
    cold_tmp = os.path.join(os.environ.get("TEMP") or os.environ.get("TMP") or ".",
                            "natron_usd_proc_graph_stream_%d" % os.getpid())
    os.makedirs(cold_tmp, exist_ok=True)
    os.environ["TEMP"] = cold_tmp
    os.environ["TMP"] = cold_tmp
    os.environ["TMPDIR"] = cold_tmp
    path = os.path.join(ASSETS, FIXTURE)
    if not os.path.isfile(path):
        fail("fixture missing: %s" % path)
        emit("RESULT FAILED 1")
        sys.exit(1)
    geo, info = load_geo(path)
    if "| USD" not in info:
        fail("parse failed: %r" % info)
        emit("RESULT FAILED 1")
        sys.exit(1)
    if "12 mesh" not in info:
        fail("expected 12 mesh entries: %r" % info)
    found = None
    t0 = time.time()
    while time.time() - t0 < 5.0:
        found = newest_archive(
            lambda s: s.replace("\\", "/").endswith(FIXTURE))
        if found:
            break
        time.sleep(0.05)
    if not found:
        fail("no archive found")
        emit("RESULT FAILED 1")
        sys.exit(1)
    archive, manifest, base, _ = found
    gen = manifest.get("generator") or {}
    version = str(gen.get("version", "")) if isinstance(gen, dict) else ""
    if not version.startswith("0.28"):
        fail("generator %r (expected helper 0.28.x)" % version)
    mats = manifest.get("materials") or []
    by_name = {str(m.get("name", "")): (i, m) for i, m in enumerate(mats)}

    # --- MatProcNoise -----------------------------------------------------
    if "MatProcNoise" not in by_name:
        fail("missing MatProcNoise, got %r" % sorted(by_name))
    else:
        mi, mm = by_name["MatProcNoise"]
        nodes, root = graph_nodes(mm, "emissiveGraph")
        if nodes is not None:
            if root.get("type") != "combine":
                fail("MatProcNoise emissive root=%r" % root)
            pn = find_proc(nodes, "noise")
            pf = find_proc(nodes, "fractal")
            pc = find_proc(nodes, "cell")
            if not pn or not pf or not pc:
                fail("MatProcNoise procs=%r" % proc_nodes(nodes))
            else:
                if pn.get("kind") != "float" or int(pn.get("dims", 0)) != 2 or \
                        pn.get("coord") != "uv":
                    fail("MatProcNoise noise node=%r" % pn)
                near(pn.get("uvTransform") or [], [4.0, 0.0, 0.1, 0.0, 2.0, 0.2],
                     "MatProcNoise noise uvTransform")
                if str(pn.get("uvLayer", "")) != "UVL%d_emissive_0" % mi:
                    fail("MatProcNoise noise uvLayer=%r" % pn.get("uvLayer"))
                params = pn.get("params") or {}
                near([params.get("amplitude"), params.get("pivot")],
                     [0.5, 0.25], "MatProcNoise noise params")
                if int(pf.get("dims", 0)) != 2 or str(pf.get("uvSet", "")) != "st":
                    fail("MatProcNoise fractal node=%r" % pf)
                if str(pf.get("uvLayer", "")) != "UVL%d_emissive_1" % mi:
                    fail("MatProcNoise fractal uvLayer=%r" % pf.get("uvLayer"))
                if "uvTransform" in pf:
                    fail("MatProcNoise fractal unexpected uvTransform=%r"
                         % pf.get("uvTransform"))
                fp = pf.get("params") or {}
                near([fp.get("amplitude"), fp.get("pivot"),
                      fp.get("octaves"), fp.get("lacunarity"),
                      fp.get("diminish")],
                     [0.4, 0.0, 4.0, 2.5, 0.6], "MatProcNoise fractal params")
                if int(pc.get("dims", 0)) != 2 or \
                        str(pc.get("uvLayer", "")) != "UVL%d_emissive_2" % mi:
                    fail("MatProcNoise cell node=%r" % pc)
                if (root.get("inputs") or []) != [nodes.index(pn),
                                                  nodes.index(pf),
                                                  nodes.index(pc)]:
                    fail("MatProcNoise combine inputs=%r" % root.get("inputs"))
        mesh = mesh_for(manifest, mi)
        if mesh is None:
            fail("no mesh for MatProcNoise")
        else:
            layers = {str(l.get("name", "")): l
                      for l in (mesh.get("uvLayers") or [])}
            want_names = {"UVL%d_emissive_0" % mi, "UVL%d_emissive_1" % mi,
                          "UVL%d_emissive_2" % mi}
            if set(layers) != want_names:
                fail("MatProcNoise uvLayers=%r != %r"
                     % (sorted(layers), sorted(want_names)))
            else:
                got0 = floats(archive, base,
                              layers["UVL%d_emissive_0" % mi]["uvs"], 2)
                want0 = [(0.1, 0.2), (4.1, 0.2), (4.1, 2.2), (0.1, 2.2)]
                got1 = floats(archive, base,
                              layers["UVL%d_emissive_1" % mi]["uvs"], 2)
                want1 = [(0.0, 0.0), (1.0, 0.0), (1.0, 1.0), (0.0, 1.0)]
                for k in range(4):
                    near(got0[k], want0[k], "MatProcNoise place2d uv[%d]" % k)
                    near(got1[k], want1[k], "MatProcNoise raw uv[%d]" % k)

    # --- MatProcVoronoi ---------------------------------------------------
    if "MatProcVoronoi" not in by_name:
        fail("missing MatProcVoronoi, got %r" % sorted(by_name))
    else:
        mi, mm = by_name["MatProcVoronoi"]
        nodes, root = graph_nodes(mm, "emissiveGraph")
        if nodes is not None:
            p = root
            if p.get("type") != "proc" or p.get("proc") != "worley" or \
                    p.get("kind") != "color" or int(p.get("dims", 0)) != 2:
                fail("MatProcVoronoi worley2=%r" % p)
            pr = p.get("params") or {}
            near([pr.get("jitter"), pr.get("style")], [0.6, 1.0],
                 "MatProcVoronoi worley2 params")
            if str(p.get("uvLayer", "")) != "UVL%d_emissive_0" % mi:
                fail("MatProcVoronoi worley2 uvLayer=%r" % p.get("uvLayer"))
        for slot, kind in (("roughnessGraph", "noise"),
                           ("metallicGraph", "worley"),
                           ("opacityGraph", "fractal"),
                           ("displacementGraph", "cell")):
            nodes, root = graph_nodes(mm, slot)
            if nodes is None:
                continue
            if root.get("type") != "proc" or root.get("proc") != kind or \
                    int(root.get("dims", 0)) != 3 or \
                    root.get("coord") != "object":
                fail("MatProcVoronoi %s root=%r" % (slot, root))
                continue
            if "uvLayer" in root or "uvTransform" in root:
                fail("MatProcVoronoi %s unexpected UV fields=%r"
                     % (slot, root))
            if slot == "roughnessGraph":
                near(root.get("coordScale") or [], [2.0, 3.0, 4.0],
                     "MatProcVoronoi noise3 coordScale")
            if slot == "metallicGraph":
                mp = root.get("params") or {}
                near([mp.get("jitter"), mp.get("style")], [0.75, 0.0],
                     "MatProcVoronoi worley3 params")
            if slot == "opacityGraph":
                fp = root.get("params") or {}
                near([fp.get("amplitude"), fp.get("octaves"),
                      fp.get("lacunarity"), fp.get("diminish")],
                     [0.3, 5.0, 2.1, 0.4], "MatProcVoronoi fractal3 params")
        near([mm.get("displacementScale"), mm.get("displacementMidlevel"),
              mm.get("displacementMethod")], [1.0, 0.0, 2.0],
             "MatProcVoronoi displacement neutral")
        mesh = mesh_for(manifest, mi)
        if mesh is not None:
            names = {str(l.get("name", "")) for l in (mesh.get("uvLayers") or [])}
            if names != {"UVL%d_emissive_0" % mi}:
                fail("MatProcVoronoi uvLayers=%r" % sorted(names))

    # --- MatProcChecker ---------------------------------------------------
    if "MatProcChecker" not in by_name:
        fail("missing MatProcChecker, got %r" % sorted(by_name))
    else:
        mi, mm = by_name["MatProcChecker"]
        nodes, root = graph_nodes(mm, "emissiveGraph")
        if nodes is not None:
            if root.get("type") != "proc" or root.get("proc") != "checker" or \
                    root.get("kind") != "color":
                fail("MatProcChecker root=%r" % root)
            near(root.get("uvTransform") or [],
                 [2.0, 0.0, -0.25, 0.0, 4.0, -0.5],
                 "MatProcChecker uvTransform")
            if str(root.get("uvLayer", "")) != "UVL%d_emissive_0" % mi:
                fail("MatProcChecker uvLayer=%r" % root.get("uvLayer"))
            ins = root.get("inputs") or []
            if len(ins) != 2:
                fail("MatProcChecker inputs=%r" % ins)
            else:
                n0, n1 = nodes[ins[0]], nodes[ins[1]]
                if n0.get("type") != "const" or n1.get("type") != "const":
                    fail("MatProcChecker color inputs=%r/%r" % (n0, n1))
                else:
                    near((n0.get("value") or [])[:3], [1, 0, 0],
                         "MatProcChecker color1")
                    near((n1.get("value") or [])[:3], [0, 1, 0],
                         "MatProcChecker color2")
        mesh = mesh_for(manifest, mi)
        if mesh is not None:
            layers = {str(l.get("name", "")): l
                      for l in (mesh.get("uvLayers") or [])}
            if set(layers) != {"UVL%d_emissive_0" % mi}:
                fail("MatProcChecker uvLayers=%r" % sorted(layers))
            else:
                got = floats(archive, base,
                             layers["UVL%d_emissive_0" % mi]["uvs"], 2)
                want = [(-0.25, -0.5), (1.75, -0.5), (1.75, 3.5), (-0.25, 3.5)]
                for k in range(4):
                    near(got[k], want[k], "MatProcChecker uv[%d]" % k)

    # --- MatProcRamps -----------------------------------------------------
    if "MatProcRamps" not in by_name:
        fail("missing MatProcRamps, got %r" % sorted(by_name))
    else:
        mi, mm = by_name["MatProcRamps"]
        slots = [("emissiveGraph", "ramp_lr", "color"),
                 ("roughnessGraph", "ramp_tb", "float"),
                 ("metallicGraph", "split_lr", "float"),
                 ("opacityGraph", "split_tb", "float"),
                 ("displacementGraph", "ramp_4", "float")]
        for slot, kind, out_kind in slots:
            nodes, root = graph_nodes(mm, slot)
            if nodes is None:
                continue
            if root.get("type") != "proc" or root.get("proc") != kind or \
                    root.get("kind") != out_kind:
                fail("MatProcRamps %s root=%r" % (slot, root))
                continue
            if str(root.get("uvSet", "")) != "st" or \
                    not str(root.get("uvLayer", "")).startswith("UVL%d_" % mi):
                fail("MatProcRamps %s uv fields=%r" % (slot, root))
            ins = root.get("inputs") or []
            vals = []
            for i in ins:
                n = nodes[i] if 0 <= i < len(nodes) else {}
                vals.append(n.get("value"))
            if kind == "ramp_lr":
                near((vals[0] or [])[:3], [1, 0, 0], "MatProcRamps ramp_lr v0")
                near((vals[1] or [])[:3], [0, 0, 1], "MatProcRamps ramp_lr v1")
            elif kind == "ramp_tb":
                near(vals, [0.0, 1.0], "MatProcRamps ramp_tb values")
            elif kind == "split_lr":
                near(vals, [0.2, 0.8], "MatProcRamps split_lr values")
                near([(root.get("params") or {}).get("center")], [0.4],
                     "MatProcRamps split_lr center")
            elif kind == "split_tb":
                near(vals, [0.1, 0.9], "MatProcRamps split_tb values")
                near([(root.get("params") or {}).get("center")], [0.6],
                     "MatProcRamps split_tb center")
            elif kind == "ramp_4":
                near(vals, [1.0, 0.5, 0.25, 0.0],
                     "MatProcRamps ramp4 values")
        near([mm.get("displacementScale"), mm.get("displacementMidlevel"),
              mm.get("displacementMethod")], [1.0, 0.0, 2.0],
             "MatProcRamps displacement neutral")
        mesh = mesh_for(manifest, mi)
        if mesh is not None:
            names = {str(l.get("name", "")) for l in (mesh.get("uvLayers") or [])}
            want_names = {"UVL%d_emissive_0" % mi, "UVL%d_roughness_0" % mi,
                          "UVL%d_metallic_0" % mi, "UVL%d_opacity_0" % mi,
                          "UVL%d_displacement_0" % mi}
            if names != want_names:
                fail("MatProcRamps uvLayers=%r != %r"
                     % (sorted(names), sorted(want_names)))

    # --- Shape-pattern nodes (helper 0.27.0) ------------------------------
    if "MatProcShapes" not in by_name:
        fail("missing MatProcShapes, got %r" % sorted(by_name))
    else:
        mi, mm = by_name["MatProcShapes"]
        nodes, root = graph_nodes(mm, "emissiveGraph")
        if nodes is not None:
            if root.get("type") != "combine" or root.get("kind") != "color":
                fail("MatProcShapes emissive root=%r" % root)
            circ = find_proc(nodes, "circle")
            lin = find_proc(nodes, "line")
            hx = find_proc(nodes, "hexagon")
            if not circ or not lin or not hx:
                fail("MatProcShapes procs=%r" % proc_nodes(nodes))
            else:
                near((circ.get("vparams") or {}).get("center") or [],
                     [0.5, 0.5, 0.0], "MatProcShapes circle center")
                near([(circ.get("params") or {}).get("radius")], [0.35],
                     "MatProcShapes circle radius")
                if str(circ.get("uvLayer", "")) != "UVL%d_emissive_0" % mi:
                    fail("MatProcShapes circle uvLayer=%r" % circ.get("uvLayer"))
                near((lin.get("vparams") or {}).get("center") or [],
                     [0.0, 0.0, 0.0], "MatProcShapes line center")
                near((lin.get("vparams") or {}).get("point1") or [],
                     [0.1, 0.2, 0.0], "MatProcShapes line point1")
                near((lin.get("vparams") or {}).get("point2") or [],
                     [0.9, 0.8, 0.0], "MatProcShapes line point2")
                near([(lin.get("params") or {}).get("radius")], [0.05],
                     "MatProcShapes line radius")
                near((hx.get("vparams") or {}).get("center") or [],
                     [0.5, 0.5, 0.0], "MatProcShapes hexagon center")
                near([(hx.get("params") or {}).get("radius")], [0.3],
                     "MatProcShapes hexagon radius")
                if str(hx.get("uvLayer", "")) != "UVL%d_emissive_2" % mi:
                    fail("MatProcShapes hexagon uvLayer=%r" % hx.get("uvLayer"))
        nodes, root = graph_nodes(mm, "roughnessGraph")
        if nodes is not None:
            if root.get("type") != "proc" or root.get("proc") != "cloverleaf":
                fail("MatProcShapes cloverleaf root=%r" % root)
            else:
                near((root.get("vparams") or {}).get("center") or [],
                     [0.5, 0.5, 0.0], "MatProcShapes cloverleaf center")
                near([(root.get("params") or {}).get("radius")], [0.4],
                     "MatProcShapes cloverleaf radius")
                if str(root.get("uvLayer", "")) != "UVL%d_roughness_0" % mi:
                    fail("MatProcShapes cloverleaf uvLayer=%r"
                         % root.get("uvLayer"))
        mesh = mesh_for(manifest, mi)
        if mesh is not None:
            names = {str(l.get("name", "")) for l in (mesh.get("uvLayers") or [])}
            want_names = {"UVL%d_roughness_0" % mi, "UVL%d_emissive_0" % mi,
                          "UVL%d_emissive_1" % mi, "UVL%d_emissive_2" % mi}
            if names != want_names:
                fail("MatProcShapes uvLayers=%r != %r"
                     % (sorted(names), sorted(want_names)))

    color_specs = [
        ("MatShapeGrid", "grid", {"thickness": 0.06, "staggered": 0.0},
         [4.0, 0.0, -0.1, 0.0, 4.0, -0.2]),
        ("MatShapeCross", "crosshatch", {"thickness": 0.08, "staggered": 1.0},
         [3.0, 0.0, 0.0, 0.0, 3.0, 0.0]),
        ("MatShapeTiledCircles", "tiledcircles",
         {"size": 0.8, "staggered": 0.0}, [2.0, 0.0, 0.0, 0.0, 2.0, 0.0]),
        ("MatShapeTiledClover", "tiledcloverleafs",
         {"size": 0.7, "staggered": 1.0}, [3.0, 0.0, 0.0, 0.0, 2.0, 0.0]),
        ("MatShapeTiledHex", "tiledhexagons",
         {"size": 0.7, "staggered": 1.0}, [2.0, 0.0, 0.0, 0.0, 2.0, 0.0]),
    ]
    for mat_name, kind, params, tf in color_specs:
        if mat_name not in by_name:
            fail("missing %s, got %r" % (mat_name, sorted(by_name)))
            continue
        mi, mm = by_name[mat_name]
        nodes, root = graph_nodes(mm, "emissiveGraph")
        if nodes is None:
            continue
        if root.get("type") != "proc" or root.get("proc") != kind or \
                root.get("kind") != "color":
            fail("%s root=%r" % (mat_name, root))
            continue
        gotp = root.get("params") or {}
        for k, want in params.items():
            if abs(float(gotp.get(k, -99.0)) - want) > 1e-3:
                fail("%s param %s=%r != %r" % (mat_name, k, gotp.get(k), want))
        near(root.get("uvTransform") or [], tf, "%s uvTransform" % mat_name)
        if str(root.get("uvLayer", "")) != "UVL%d_emissive_0" % mi:
            fail("%s uvLayer=%r" % (mat_name, root.get("uvLayer")))
        mesh = mesh_for(manifest, mi)
        if mesh is not None:
            names = {str(l.get("name", "")) for l in (mesh.get("uvLayers") or [])}
            if names != {"UVL%d_emissive_0" % mi}:
                fail("%s uvLayers=%r" % (mat_name, sorted(names)))

    # --- unifiednoise2d/3d + flake2d/3d (helper 0.28.0) -------------------
    if "MatProcUnified" not in by_name:
        fail("missing MatProcUnified, got %r" % sorted(by_name))
    else:
        mi, mm = by_name["MatProcUnified"]
        slot_specs = [
            ("roughnessGraph", 2, {"type": 0.0, "jitter": 1.0,
                                   "outmin": 0.0, "outmax": 1.0,
                                   "clampoutput": 1.0, "octaves": 3.0,
                                   "lacunarity": 2.0, "diminish": 0.5},
             {"freq": [2.0, 2.0, 0.0], "offset": [0.1, 0.2, 0.0]}),
            ("metallicGraph", 2, {"type": 1.0, "jitter": 1.0},
             {"freq": [3.0, 3.0, 0.0], "offset": [0.0, 0.0, 0.0]}),
            ("opacityGraph", 2, {"type": 2.0, "style": 1.0, "jitter": 0.8},
             {"freq": [4.0, 4.0, 0.0], "offset": [-0.1, -0.2, 0.0]}),
            ("displacementGraph", 2,
             {"type": 3.0, "octaves": 4.0, "lacunarity": 2.5,
              "diminish": 0.6, "outmin": 0.1, "outmax": 0.9,
              "clampoutput": 0.0},
             {"freq": [2.0, 3.0, 0.0], "offset": [0.3, 0.1, 0.0]}),
        ]
        for slot, dims, params, vparams in slot_specs:
            nodes, root = graph_nodes(mm, slot)
            if nodes is None:
                continue
            if root.get("type") != "proc" or \
                    root.get("proc") != "unifiednoise" or \
                    int(root.get("dims", 0)) != dims or \
                    root.get("kind") != "float":
                fail("MatProcUnified %s root=%r" % (slot, root))
                continue
            gp = root.get("params") or {}
            for k, want in params.items():
                if abs(float(gp.get(k, -999.0)) - want) > 1e-3:
                    fail("MatProcUnified %s param %s=%r != %r"
                         % (slot, k, gp.get(k), want))
            gv = root.get("vparams") or {}
            near(gv.get("freq") or [], vparams["freq"],
                 "MatProcUnified %s freq" % slot)
            near(gv.get("offset") or [], vparams["offset"],
                 "MatProcUnified %s offset" % slot)
            if str(root.get("uvSet", "")) != "st" or \
                    not str(root.get("uvLayer", "")).startswith("UVL%d_" % mi):
                fail("MatProcUnified %s uv fields=%r" % (slot, root))
            if slot == "roughnessGraph":
                near(root.get("uvTransform") or [],
                     [2.0, 0.0, 0.05, 0.0, 2.0, 0.1],
                     "MatProcUnified roughness uvTransform")
        nodes, root = graph_nodes(mm, "emissiveGraph")
        if nodes is not None:
            if root.get("type") != "combine":
                fail("MatProcUnified emissive root=%r" % root)
            us = [n for n in nodes if n.get("proc") == "unifiednoise"]
            if len(us) != 3:
                fail("MatProcUnified emissive unified count=%d" % len(us))
            else:
                for n, typ in zip(us, [0.0, 1.0, 2.0]):
                    gp = n.get("params") or {}
                    if int(n.get("dims", 0)) != 3 or \
                            n.get("coord") != "object" or \
                            abs(float(gp.get("type", -1.0)) - typ) > 1e-3:
                        fail("MatProcUnified U3 node=%r" % n)
                    near(n.get("coordScale") or [], [2.0, 2.0, 2.0],
                         "MatProcUnified U3 coordScale")
                near([(us[0].get("params") or {}).get("outmin")], [0.2],
                     "MatProcUnified U3A outmin")
                near([(us[0].get("params") or {}).get("outmax")], [0.8],
                     "MatProcUnified U3A outmax")
                near((us[0].get("vparams") or {}).get("offset") or [],
                     [0.2, 0.3, 0.4], "MatProcUnified U3A offset")
                near((us[2].get("vparams") or {}).get("freq") or [],
                     [1.5, 2.0, 1.0], "MatProcUnified U3C freq")
        mesh = mesh_for(manifest, mi)
        if mesh is not None:
            names = {str(l.get("name", "")) for l in (mesh.get("uvLayers") or [])}
            want_names = {"UVL%d_roughness_0" % mi, "UVL%d_metallic_0" % mi,
                          "UVL%d_opacity_0" % mi,
                          "UVL%d_displacement_0" % mi}
            if names != want_names:
                fail("MatProcUnified uvLayers=%r != %r"
                     % (sorted(names), sorted(want_names)))

    if "MatProcFlake" not in by_name:
        fail("missing MatProcFlake, got %r" % sorted(by_name))
    else:
        mi, mm = by_name["MatProcFlake"]
        nodes, root = graph_nodes(mm, "emissiveGraph")
        if nodes is not None:
            fl = find_proc(nodes, "flake")
            if root.get("type") != "op" or root.get("op") != "multiply":
                fail("MatProcFlake emissive root=%r" % root)
            if not fl or fl.get("procOut") != "flakenormal" or \
                    fl.get("kind") != "color":
                fail("MatProcFlake normal node=%r" % fl)
            else:
                gp = fl.get("params") or {}
                near([gp.get("size"), gp.get("roughness"), gp.get("coverage")],
                     [0.02, 0.25, 0.6], "MatProcFlake normal params")
                if str(fl.get("uvLayer", "")) != "UVL%d_emissive_0" % mi:
                    fail("MatProcFlake normal uvLayer=%r" % fl.get("uvLayer"))
        for slot, po in (("roughnessGraph", "presence"),
                         ("metallicGraph", "rand"),
                         ("opacityGraph", "id")):
            nodes, root = graph_nodes(mm, slot)
            if nodes is None:
                continue
            if root.get("type") != "proc" or root.get("proc") != "flake" or \
                    root.get("procOut") != po or root.get("kind") != "float" \
                    or int(root.get("dims", 0)) != 2:
                fail("MatProcFlake %s root=%r" % (slot, root))
            elif str(root.get("uvLayer", "")) != "UVL%d_%s_0" % (mi, slot[:-5]):
                fail("MatProcFlake %s uvLayer=%r" % (slot, root.get("uvLayer")))
        nodes, root = graph_nodes(mm, "displacementGraph")
        if nodes is not None:
            if root.get("type") != "proc" or root.get("proc") != "flake" or \
                    root.get("procOut") != "presence" or \
                    int(root.get("dims", 0)) != 3 or \
                    root.get("coord") != "object":
                fail("MatProcFlake displacement root=%r" % root)
            elif "uvLayer" in root:
                fail("MatProcFlake displacement has uvLayer=%r" % root)
            else:
                gp = root.get("params") or {}
                near([gp.get("size"), gp.get("roughness"), gp.get("coverage")],
                     [0.04, 0.2, 0.7], "MatProcFlake 3D params")
        mesh = mesh_for(manifest, mi)
        if mesh is not None:
            names = {str(l.get("name", "")) for l in (mesh.get("uvLayers") or [])}
            want_names = {"UVL%d_emissive_0" % mi, "UVL%d_roughness_0" % mi,
                          "UVL%d_metallic_0" % mi, "UVL%d_opacity_0" % mi}
            if names != want_names:
                fail("MatProcFlake uvLayers=%r != %r"
                     % (sorted(names), sorted(want_names)))

    try:
        c = app.createNode("fr.inria.built-in.Constant")
        w = app.createWriter(os.path.join(
            os.environ.get("TEMP", "."), "_usd_proc_graph_dummy.png"))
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
