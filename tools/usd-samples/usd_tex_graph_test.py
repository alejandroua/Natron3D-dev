# Deeper-UsdShade texture/network graph test (helper 0.22.0; generalized
# UsdPreviewSurface networks + primvar graph leaves in 0.25.0).
#
# Run inside Natron's headless interpreter:
#   Natron-install\Renderer\NatronRenderer.exe \
#       Natron\tools\usd-samples\usd_tex_graph_test.py
#
# Fixture: usd_tex_graph.usda (make_usd_shade_sample.py).
#   MatGraphMul     - diffuseColor/emissiveColor = TexA * TexB, TexA on st,
#                     TexB on st2 through UsdTransform2d(+0.5 u).
#   MatGraphCombine - emissiveColor = Combine(TexA.r, TexB.r, 0.0).
#   MatGraphMix     - emissiveColor = Mix(TexA, TexB, 0.5), roughness =
#                     TexA.r * 0.5, metallic = TexB.r + 0.2.
#   MatGraphFunc    - general function nodes + primvar graph leaves (helper
#                     0.25.0): primvars tint/ao, clamp/power/abs/smoothstep/
#                     remap graphs, mesh primvars[] extraction.
#   MatGraphNodeGraph - UsdShadeNodeGraph output feeding emissiveColor.
#   MatGraphMath    - constant-only new-function networks folded to fields.
# Verifies the normalized graph JSON, neutralized scalar factors, per-leaf
# graph UV layers and their baked UV coordinates, primvar values and folded
# material fields. Also forces a cold TEMP load
# so the helper's progressive --stdout stream + engine cache conversion path
# is covered.
# Prints "GRAPHTEST PASS/FAIL" lines and "GRAPHTEST RESULT DONE_OK" on success.

import glob
import json
import os
import struct
import sys
import time

MAGIC = b"USDARC1\n"
FAILS = []
FIXTURE = "usd_tex_graph.usda"
ST_UV = (0.25, 0.5)
ST2_UV = (0.75, 0.5)
XFORM = (1.0, 0.0, 0.5, 0.0, 1.0, 0.0)


def emit(msg):
    sys.stderr.write("GRAPHTEST %s\n" % msg)
    sys.stderr.flush()


def find_script_dir():
    cands = []
    for a in sys.argv:
        if os.path.basename(str(a)) == "usd_tex_graph_test.py":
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
    geo.setScriptName("graph_geo")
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


def near_vec(got, want, label, tol=1e-4):
    if not isinstance(got, list) or len(got) != len(want):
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


def tex_leaves(nodes):
    return [n for n in nodes if isinstance(n, dict) and
            n.get("type") == "tex"]


def check_uniform_layer(archive, base, mesh, layer_name, want_uv,
                        expected_count=24):
    layers = {str(l.get("name", "")): l
              for l in (mesh.get("uvLayers") or [])}
    if layer_name not in layers:
        fail("mesh uvLayers missing %s (got %r)"
             % (layer_name, sorted(layers)))
        return
    pts = floats(archive, base, layers[layer_name]["uvs"], 2)
    if len(pts) != expected_count:
        fail("%s corner count %d != %d"
             % (layer_name, len(pts), expected_count))
    for u, v in pts:
        if abs(u - want_uv[0]) > 1e-4 or abs(v - want_uv[1]) > 1e-4:
            fail("%s UV %r != %r" % (layer_name, (u, v), want_uv))
            return


def main():
    emit("RESULT_BEGIN")
    # Force a cold load in a private TEMP so this test always exercises the
    # helper's progressive --stdout stream and the background cache writer.
    cold_tmp = os.path.join(os.environ.get("TEMP") or os.environ.get("TMP") or ".",
                            "natron_usd_graph_stream_test_%d" % os.getpid())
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
    if "6 mesh" not in info:
        fail("expected 6 mesh entries: %r" % info)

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
    if not version.startswith("0.29"):
        fail("generator %r (expected helper 0.29.x)" % version)

    mats = manifest.get("materials") or []
    meshes = manifest.get("meshes") or []
    by_name = {}
    for i, m in enumerate(mats):
        by_name[str(m.get("name", ""))] = (i, m)

    def mesh_for(idx):
        for m in meshes:
            if int(m.get("material", -2)) == idx:
                return m
        return None

    # --- MatGraphMul: diffuse + emissive TexA * TexB -----------------------
    if "MatGraphMul" not in by_name:
        fail("missing MatGraphMul, got %r" % sorted(by_name))
    else:
        mi, mm = by_name["MatGraphMul"]
        near_vec(mm.get("baseColor"), [1.0, 1.0, 1.0],
                 "MatGraphMul baseColor")
        near_vec(mm.get("emission"), [1.0, 1.0, 1.0],
                 "MatGraphMul emission")
        if abs(float(mm.get("emissionStrength", -1.0)) - 1.0) > 1e-4:
            fail("MatGraphMul emissionStrength=%r != 1.0"
                 % mm.get("emissionStrength"))
        for slot, expect_diffuse in (("diffuseGraph", True),
                                     ("emissiveGraph", False)):
            nodes, root = graph_nodes(mm, slot)
            if nodes is None:
                continue
            if root.get("type") != "op" or root.get("op") != "multiply" or \
                    root.get("kind") != "color":
                fail("MatGraphMul %s root=%r" % (slot, root))
            leaves = tex_leaves(nodes)
            if len(leaves) != 2:
                fail("MatGraphMul %s tex leaves=%d != 2"
                     % (slot, len(leaves)))
                continue
            uvsets = {str(n.get("uvSet", "")) for n in leaves}
            if uvsets != {"st", "st2"}:
                fail("MatGraphMul %s leaf uvSets=%r" % (slot, sorted(uvsets)))
            for n in leaves:
                if str(n.get("path", "")).replace("\\", "/").endswith(
                        "textures/graph_tex.png") is False:
                    fail("MatGraphMul %s leaf path=%r" % (slot, n.get("path")))
                if str(n.get("uvSet", "")) == "st2":
                    near_vec(n.get("uvTransform") or [], list(XFORM),
                             "MatGraphMul %s st2 uvTransform" % slot)
            if expect_diffuse:
                layers = [(str(n.get("uvSet", "")),
                           str(n.get("uvLayer", ""))) for n in leaves]
                if ("st", "") not in layers:
                    fail("MatGraphMul diffuse primary leaf not on standard uvs:"
                         " %r" % layers)
                if ("st2", "UVL%d_diffuse_0" % mi) not in layers:
                    fail("MatGraphMul diffuse st2 layer=%r != %r"
                         % (layers, "UVL%d_diffuse_0" % mi))
            else:
                for n in leaves:
                    if str(n.get("uvSet", "")) == "st":
                        want = "UVL%d_emissive_0" % mi
                    else:
                        want = "UVL%d_emissive_1" % mi
                    if str(n.get("uvLayer", "")) != want:
                        fail("MatGraphMul emissive layer=%r != %r"
                             % (n.get("uvLayer"), want))
        mesh = mesh_for(mi)
        if mesh is None:
            fail("no mesh for MatGraphMul")
        else:
            std = floats(archive, base, mesh["uvs"], 2)
            if len(std) != 24:
                fail("MatGraphMul standard uv corner count %d != 24" % len(std))
            for u, v in std:
                if abs(u - ST_UV[0]) > 1e-4 or abs(v - ST_UV[1]) > 1e-4:
                    fail("MatGraphMul standard UV %r != %r"
                         % ((u, v), ST_UV))
                    break
            names = {str(l.get("name", ""))
                     for l in (mesh.get("uvLayers") or [])}
            want_names = {"UVL%d_diffuse_0" % mi,
                          "UVL%d_emissive_0" % mi,
                          "UVL%d_emissive_1" % mi}
            if names != want_names:
                fail("MatGraphMul uvLayers=%r != %r"
                     % (sorted(names), sorted(want_names)))
            check_uniform_layer(archive, base, mesh,
                                "UVL%d_diffuse_0" % mi, ST2_UV)
            check_uniform_layer(archive, base, mesh,
                                "UVL%d_emissive_0" % mi, ST_UV)
            check_uniform_layer(archive, base, mesh,
                                "UVL%d_emissive_1" % mi, ST2_UV)

    # --- MatGraphCombine: Combine(TexA.r, TexB.r, 0.0) ---------------------
    if "MatGraphCombine" not in by_name:
        fail("missing MatGraphCombine, got %r" % sorted(by_name))
    else:
        mi, mm = by_name["MatGraphCombine"]
        near_vec(mm.get("emission"), [1.0, 1.0, 1.0],
                 "MatGraphCombine emission")
        if abs(float(mm.get("emissionStrength", -1.0)) - 1.0) > 1e-4:
            fail("MatGraphCombine emissionStrength=%r != 1.0"
                 % mm.get("emissionStrength"))
        nodes, root = graph_nodes(mm, "emissiveGraph")
        if nodes is not None:
            if root.get("type") != "combine" or root.get("kind") != "color":
                fail("MatGraphCombine root=%r" % root)
            ins = root.get("inputs") or []
            if len(ins) != 3:
                fail("MatGraphCombine root inputs=%r" % ins)
            else:
                def node_at(i):
                    return nodes[i] if 0 <= i < len(nodes) else {}
                n0, n1, n2 = node_at(ins[0]), node_at(ins[1]), node_at(ins[2])
                for idx, expect_uv, layer in (
                        (0, "st", "UVL%d_emissive_0" % mi),
                        (1, "st2", "UVL%d_emissive_1" % mi)):
                    ch = n0 if idx == 0 else n1
                    if ch.get("type") != "channel" or \
                            ch.get("kind") != "float" or \
                            int(ch.get("channel", -1)) != 0:
                        fail("MatGraphCombine input%d channel=%r" % (idx, ch))
                        continue
                    ti = int(ch.get("input", -1))
                    tn = node_at(ti)
                    if tn.get("type") != "tex" or \
                            str(tn.get("uvSet", "")) != expect_uv or \
                            str(tn.get("uvLayer", "")) != layer:
                        fail("MatGraphCombine input%d tex=%r" % (idx, tn))
                    if expect_uv == "st2":
                        near_vec(tn.get("uvTransform") or [], list(XFORM),
                                 "MatGraphCombine st2 uvTransform")
                if n2.get("type") != "const" or n2.get("kind") != "float" or \
                        abs(float(n2.get("value", -1.0))) > 1e-4:
                    fail("MatGraphCombine input2 const=%r" % n2)
        mesh = mesh_for(mi)
        if mesh is None:
            fail("no mesh for MatGraphCombine")
        else:
            names = {str(l.get("name", ""))
                     for l in (mesh.get("uvLayers") or [])}
            want_names = {"UVL%d_emissive_0" % mi,
                          "UVL%d_emissive_1" % mi}
            if names != want_names:
                fail("MatGraphCombine uvLayers=%r != %r"
                     % (sorted(names), sorted(want_names)))
            check_uniform_layer(archive, base, mesh,
                                "UVL%d_emissive_0" % mi, ST_UV)
            check_uniform_layer(archive, base, mesh,
                                "UVL%d_emissive_1" % mi, ST2_UV)

    # --- MatGraphMix: mix + scalar roughness/metallic graphs ----------------
    if "MatGraphMix" not in by_name:
        fail("missing MatGraphMix, got %r" % sorted(by_name))
    else:
        mi, mm = by_name["MatGraphMix"]
        near_vec(mm.get("emission"), [1.0, 1.0, 1.0],
                 "MatGraphMix emission")
        if abs(float(mm.get("emissionStrength", -1.0)) - 1.0) > 1e-4:
            fail("MatGraphMix emissionStrength=%r != 1.0"
                 % mm.get("emissionStrength"))
        if abs(float(mm.get("roughness", -1.0)) - 0.5) > 1e-4:
            fail("MatGraphMix roughness=%r != neutral 0.5"
                 % mm.get("roughness"))
        if abs(float(mm.get("metallic", -1.0))) > 1e-4:
            fail("MatGraphMix metallic=%r != neutral 0.0"
                 % mm.get("metallic"))
        nodes, root = graph_nodes(mm, "emissiveGraph")
        if nodes is not None:
            if root.get("type") != "op" or root.get("op") != "mix" or \
                    root.get("kind") != "color":
                fail("MatGraphMix emissiveGraph root=%r" % root)
            ins = root.get("inputs") or []
            if len(ins) != 3:
                fail("MatGraphMix mix inputs=%r" % ins)
            else:
                fac = nodes[ins[2]] if 0 <= ins[2] < len(nodes) else {}
                if fac.get("type") != "const" or fac.get("kind") != "float" \
                        or abs(float(fac.get("value", -1.0)) - 0.5) > 1e-4:
                    fail("MatGraphMix mix factor=%r" % fac)
                for k, expect_uv, layer in (
                        (0, "st", "UVL%d_emissive_0" % mi),
                        (1, "st2", "UVL%d_emissive_1" % mi)):
                    idx = ins[k] if 0 <= ins[k] < len(nodes) else -1
                    n = nodes[idx] if idx >= 0 else {}
                    if n.get("type") != "tex" or \
                            str(n.get("uvSet", "")) != expect_uv or \
                            str(n.get("uvLayer", "")) != layer:
                        fail("MatGraphMix mix input%d=%r" % (k, n))
        for slot, op, cval, leaf_uv, layer in (
                ("roughnessGraph", "multiply", 0.5, "st",
                 "UVL%d_roughness_0" % mi),
                ("metallicGraph", "add", 0.2, "st2",
                 "UVL%d_metallic_0" % mi)):
            nodes, root = graph_nodes(mm, slot)
            if nodes is None:
                continue
            if root.get("type") != "op" or root.get("op") != op or \
                    root.get("kind") != "float":
                fail("MatGraphMix %s root=%r" % (slot, root))
            leaves = tex_leaves(nodes)
            if len(leaves) != 1:
                fail("MatGraphMix %s tex leaves=%d != 1"
                     % (slot, len(leaves)))
            else:
                tn = leaves[0]
                if str(tn.get("uvSet", "")) != leaf_uv or \
                        str(tn.get("uvLayer", "")) != layer:
                    fail("MatGraphMix %s leaf=%r" % (slot, tn))
                if leaf_uv == "st2":
                    near_vec(tn.get("uvTransform") or [], list(XFORM),
                             "MatGraphMix %s st2 uvTransform" % slot)
            ins = root.get("inputs") or []
            types = {nodes[i].get("type") for i in ins
                     if 0 <= i < len(nodes)}
            if types != {"channel", "const"}:
                fail("MatGraphMix %s root input types=%r"
                     % (slot, sorted(types)))
            consts = [nodes[i] for i in ins
                      if 0 <= i < len(nodes) and
                      nodes[i].get("type") == "const"]
            if len(consts) != 1 or \
                    abs(float(consts[0].get("value", -1.0)) - cval) > 1e-4:
                fail("MatGraphMix %s const=%r != %r" % (slot, consts, cval))
            chans = [nodes[i] for i in ins
                     if 0 <= i < len(nodes) and
                     nodes[i].get("type") == "channel"]
            if len(chans) != 1 or int(chans[0].get("channel", -1)) != 0:
                fail("MatGraphMix %s channel=%r" % (slot, chans))
        mesh = mesh_for(mi)
        if mesh is None:
            fail("no mesh for MatGraphMix")
        else:
            names = {str(l.get("name", ""))
                     for l in (mesh.get("uvLayers") or [])}
            want_names = {"UVL%d_emissive_0" % mi,
                          "UVL%d_emissive_1" % mi,
                          "UVL%d_roughness_0" % mi,
                          "UVL%d_metallic_0" % mi}
            if names != want_names:
                fail("MatGraphMix uvLayers=%r != %r"
                     % (sorted(names), sorted(want_names)))
            check_uniform_layer(archive, base, mesh,
                                "UVL%d_emissive_0" % mi, ST_UV)
            check_uniform_layer(archive, base, mesh,
                                "UVL%d_emissive_1" % mi, ST2_UV)
            check_uniform_layer(archive, base, mesh,
                                "UVL%d_roughness_0" % mi, ST_UV)
            check_uniform_layer(archive, base, mesh,
                                "UVL%d_metallic_0" % mi, ST2_UV)

    # --- MatGraphFunc: function nodes + primvar graph leaves --------------
    if "MatGraphFunc" not in by_name:
        fail("missing MatGraphFunc, got %r" % sorted(by_name))
    else:
        mi, mm = by_name["MatGraphFunc"]
        near_vec(mm.get("baseColor"), [1.0, 1.0, 1.0],
                 "MatGraphFunc baseColor")
        near_vec(mm.get("emission"), [1.0, 1.0, 1.0],
                 "MatGraphFunc emission")
        if abs(float(mm.get("displacementScale", -1.0)) - 1.0) > 1e-4 or \
                abs(float(mm.get("displacementMidlevel", -1.0))) > 1e-4 or \
                int(mm.get("displacementMethod", -1)) != 2:
            fail("MatGraphFunc displacement neutral fields=%r/%r/%r"
                 % (mm.get("displacementScale"), mm.get("displacementMidlevel"),
                    mm.get("displacementMethod")))
        nodes, root = graph_nodes(mm, "diffuseGraph")
        if nodes is not None:
            if root.get("type") != "op" or root.get("op") != "multiply" or \
                    root.get("kind") != "color":
                fail("MatGraphFunc diffuse root=%r" % root)
            kinds = {n.get("type") for n in nodes}
            if kinds != {"tex", "primvar", "op"}:
                fail("MatGraphFunc diffuse node types=%r" % sorted(kinds))
            pvs = [n for n in nodes if n.get("type") == "primvar"]
            if len(pvs) != 1 or pvs[0].get("name") != "tint" or \
                    pvs[0].get("kind") != "color":
                fail("MatGraphFunc diffuse primvar=%r" % pvs)
            texs = tex_leaves(nodes)
            if len(texs) != 1 or str(texs[0].get("uvSet", "")) != "st" or \
                    str(texs[0].get("uvLayer", "")) != "":
                fail("MatGraphFunc diffuse tex=%r" % texs)
        nodes, root = graph_nodes(mm, "roughnessGraph")
        if nodes is not None:
            if root.get("type") != "op" or root.get("op") != "clamp" or \
                    root.get("kind") != "float":
                fail("MatGraphFunc roughness root=%r" % root)
            ins = root.get("inputs") or []
            if len(ins) != 3:
                fail("MatGraphFunc roughness clamp inputs=%r" % ins)
            else:
                x = nodes[ins[0]]
                if x.get("type") != "op" or x.get("op") != "multiply":
                    fail("MatGraphFunc roughness clamp x=%r" % x)
                if abs(float(nodes[ins[1]].get("value", -1)) - 0.25) > 1e-4 or \
                        abs(float(nodes[ins[2]].get("value", -1)) - 0.75) > 1e-4:
                    fail("MatGraphFunc roughness clamp bounds=%r/%r"
                         % (nodes[ins[1]], nodes[ins[2]]))
                ch = [n for n in nodes if n.get("type") == "channel"]
                if len(ch) != 1 or int(ch[0].get("channel", -1)) != 0:
                    fail("MatGraphFunc roughness channel=%r" % ch)
            leaves = tex_leaves(nodes)
            if len(leaves) != 1 or \
                    str(leaves[0].get("uvLayer", "")) != \
                    "UVL%d_roughness_0" % mi:
                fail("MatGraphFunc roughness leaf=%r" % leaves)
        nodes, root = graph_nodes(mm, "metallicGraph")
        if nodes is not None:
            if root.get("type") != "op" or root.get("op") != "power":
                fail("MatGraphFunc metallic root=%r" % root)
            ins = root.get("inputs") or []
            if len(ins) != 2 or nodes[ins[0]].get("op") != "abs" or \
                    abs(float(nodes[ins[1]].get("value", -1)) - 2.0) > 1e-4:
                fail("MatGraphFunc metallic power=%r" % [nodes[i] for i in ins
                                                         if 0 <= i < len(nodes)])
            sub = nodes[ins[0]].get("inputs", []) if len(ins) == 2 else []
            if len(sub) < 1 or nodes[sub[0]].get("op") != "subtract":
                fail("MatGraphFunc metallic abs/sub=%r" % sub)
            leaves = tex_leaves(nodes)
            if len(leaves) != 1 or str(leaves[0].get("uvSet", "")) != "st2" or \
                    str(leaves[0].get("uvLayer", "")) != \
                    "UVL%d_metallic_0" % mi:
                fail("MatGraphFunc metallic leaf=%r" % leaves)
        nodes, root = graph_nodes(mm, "opacityGraph")
        if nodes is not None:
            if root.get("type") != "op" or root.get("op") != "clamp":
                fail("MatGraphFunc opacity root=%r" % root)
            ins = root.get("inputs") or []
            if len(ins) != 3 or nodes[ins[0]].get("type") != "primvar" or \
                    nodes[ins[0]].get("name") != "ao" or \
                    nodes[ins[0]].get("kind") != "float" or \
                    abs(float(nodes[ins[1]].get("value", -1)) - 0.2) > 1e-4 or \
                    abs(float(nodes[ins[2]].get("value", -1)) - 0.8) > 1e-4:
                fail("MatGraphFunc opacity nodes=%r"
                     % [nodes[i] for i in ins if 0 <= i < len(nodes)])
        nodes, root = graph_nodes(mm, "emissiveGraph")
        if nodes is not None:
            if root.get("type") != "combine" or root.get("kind") != "color":
                fail("MatGraphFunc emissive root=%r" % root)
            ins = root.get("inputs") or []
            if len(ins) != 3 or nodes[ins[0]].get("op") != "smoothstep":
                fail("MatGraphFunc emissive combine=%r" % ins)
            if abs(float(nodes[ins[1]].get("value", -1))) > 1e-4 or \
                    abs(float(nodes[ins[2]].get("value", -1)) - 0.1) > 1e-4:
                fail("MatGraphFunc emissive consts=%r/%r"
                     % (nodes[ins[1]], nodes[ins[2]]))
            leaves = tex_leaves(nodes)
            if len(leaves) != 1 or \
                    str(leaves[0].get("uvLayer", "")) != \
                    "UVL%d_emissive_0" % mi:
                fail("MatGraphFunc emissive leaf=%r" % leaves)
        nodes, root = graph_nodes(mm, "displacementGraph")
        if nodes is not None:
            if root.get("type") != "op" or root.get("op") != "remap" or \
                    root.get("kind") != "float":
                fail("MatGraphFunc displacement root=%r" % root)
            ins = root.get("inputs") or []
            if len(ins) != 5:
                fail("MatGraphFunc displacement inputs=%r" % ins)
            else:
                vals = [nodes[i].get("value") for i in ins[1:]
                        if 0 <= i < len(nodes) and
                        nodes[i].get("type") == "const"]
                for got, want in zip(vals, [0.0, 1.0, 0.0, 0.25]):
                    if abs(float(got) - want) > 1e-4:
                        fail("MatGraphFunc displacement consts=%r" % vals)
                        break
                if nodes[ins[0]].get("type") != "channel":
                    fail("MatGraphFunc displacement x=%r" % nodes[ins[0]])
            leaves = tex_leaves(nodes)
            if len(leaves) != 1 or \
                    str(leaves[0].get("uvLayer", "")) != \
                    "UVL%d_displacement_0" % mi:
                fail("MatGraphFunc displacement leaf=%r" % leaves)
        mesh = mesh_for(mi)
        if mesh is None:
            fail("no mesh for MatGraphFunc")
        else:
            pvs = {str(p.get("name", "")): p
                   for p in (mesh.get("primvars") or [])}
            if set(pvs) != {"tint", "ao"}:
                fail("MatGraphFunc primvars=%r" % sorted(pvs))
            else:
                if int(pvs["tint"].get("comps", 0)) != 3 or \
                        int(pvs["ao"].get("comps", 0)) != 1:
                    fail("MatGraphFunc primvar comps=%r/%r"
                         % (pvs["tint"].get("comps"), pvs["ao"].get("comps")))
                tints = floats(archive, base, pvs["tint"]["values"], 3)
                aos = floats(archive, base, pvs["ao"]["values"], 1)
                if len(tints) != 24 or len(aos) != 24:
                    fail("MatGraphFunc primvar counts=%d/%d (expected 24)"
                         % (len(tints), len(aos)))
                else:
                    want_t = [(1, 0, 0), (0, 1, 0), (0, 0, 1), (1, 1, 0)]
                    want_a = [0.0, 0.25, 0.5, 0.75]
                    for k in range(4):
                        near_vec(list(tints[k]), list(want_t[k]),
                                 "MatGraphFunc tint[%d]" % k)
                        if abs(aos[k][0] - want_a[k]) > 1e-4:
                            fail("MatGraphFunc ao[%d]=%r != %r"
                                 % (k, aos[k][0], want_a[k]))
            names = {str(l.get("name", ""))
                     for l in (mesh.get("uvLayers") or [])}
            want_names = {"UVL%d_roughness_0" % mi,
                          "UVL%d_metallic_0" % mi,
                          "UVL%d_emissive_0" % mi,
                          "UVL%d_displacement_0" % mi}
            if names != want_names:
                fail("MatGraphFunc uvLayers=%r != %r"
                     % (sorted(names), sorted(want_names)))
            check_uniform_layer(archive, base, mesh,
                                "UVL%d_roughness_0" % mi, ST_UV)
            check_uniform_layer(archive, base, mesh,
                                "UVL%d_metallic_0" % mi, ST_UV)
            check_uniform_layer(archive, base, mesh,
                                "UVL%d_emissive_0" % mi, ST_UV)
            check_uniform_layer(archive, base, mesh,
                                "UVL%d_displacement_0" % mi, ST_UV)

    # --- MatGraphNodeGraph: UsdShadeNodeGraph output indirection -----------
    if "MatGraphNodeGraph" not in by_name:
        fail("missing MatGraphNodeGraph, got %r" % sorted(by_name))
    else:
        mi, mm = by_name["MatGraphNodeGraph"]
        nodes, root = graph_nodes(mm, "emissiveGraph")
        if nodes is not None:
            if root.get("type") != "op" or root.get("op") != "multiply":
                fail("MatGraphNodeGraph root=%r" % root)
            leaves = tex_leaves(nodes)
            if len(leaves) != 1 or \
                    str(leaves[0].get("uvLayer", "")) != \
                    "UVL%d_emissive_0" % mi:
                fail("MatGraphNodeGraph leaf=%r" % leaves)
            consts = [n for n in nodes if n.get("type") == "const"]
            if len(consts) != 1:
                fail("MatGraphNodeGraph consts=%r" % consts)
            else:
                near_vec((consts[0].get("value") or [])[:3],
                         [0.5, 1.0, 0.5], "MatGraphNodeGraph const")
        mesh = mesh_for(mi)
        if mesh is None:
            fail("no mesh for MatGraphNodeGraph")
        else:
            names = {str(l.get("name", ""))
                     for l in (mesh.get("uvLayers") or [])}
            if names != {"UVL%d_emissive_0" % mi}:
                fail("MatGraphNodeGraph uvLayers=%r" % sorted(names))
            check_uniform_layer(archive, base, mesh,
                                "UVL%d_emissive_0" % mi, ST_UV)

    # --- MatGraphMath: constant-only new function nodes fold --------------
    if "MatGraphMath" not in by_name:
        fail("missing MatGraphMath, got %r" % sorted(by_name))
    else:
        _, mm = by_name["MatGraphMath"]
        for k in sorted(mm):
            if k.endswith("Graph"):
                fail("MatGraphMath unexpected graph %s" % k)
        near_vec(mm.get("baseColor"), [0.9, 0.8, 0.7],
                 "MatGraphMath baseColor")
        near_vec(mm.get("emission"), [0.4, 0.5, 0.3],
                 "MatGraphMath emission")
        for field, want in (("roughness", 0.25), ("metallic", 0.5),
                            ("specular", 0.5), ("opacity", 0.4)):
            if abs(float(mm.get(field, -9.0)) - want) > 1e-4:
                fail("MatGraphMath %s=%r != %r"
                     % (field, mm.get(field), want))

    # NatronRenderer needs a writer node in the project to exit cleanly.
    try:
        c = app.createNode("fr.inria.built-in.Constant")
        w = app.createWriter(os.path.join(
            os.environ.get("TEMP", "."), "_usd_tex_graph_dummy.png"))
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
