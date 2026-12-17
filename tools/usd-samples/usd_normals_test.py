# Authored-normals test: per-vertex normals from USD (archive level).
#
# Run inside Natron's headless interpreter:
#   Natron-install\Renderer\NatronRenderer.exe \
#       Natron\tools\usd-samples\usd_normals_test.py
#
# Fixture: usd_normals_cube.usda (make_usd_normals_sample.py).
#   HardCube   - faceVarying flat face normals over 8 points: topology stays
#                8 vertices, with 24 per-corner normals (4 per face axis).
#   SmoothQuad - vertex-interpolated (0.6, 0, 0.8) normals: 4 vertices, 4
#                corner normals.
#   HardCubeLH - leftHanded hard-edge cube: 8 vertices, 24 axis normals.
#   SpinQuad   - animated vertex normals (usd_normals_anim.usda): 2 time
#                samples, (0,0,1) at frame 1 and (0,-1,0) at frame 11.
#   Skinned    - usd_skel_cube.usda: authored radial normals; top-ring corners
#                must rotate with the Tip joint per frame (helper 0.13.0).
#   Morph      - usd_skel_morph.usda: Bulge blend shape has an inbetween at
#                weight 0.5, sparse pointIndices and normalOffsets; middle-ring
#                normals must bend upward by 0.5 at frame 6 and 1.0 at frame 11
#                (helper 0.14.0).
#
# Prints "NORMALS PASS/FAIL" lines and "NORMALS RESULT DONE_OK" on success.

import glob
import json
import os
import struct
import sys
import time

MAGIC = b"USDARC1\n"
FAILS = []
FIXTURE = "usd_normals_cube.usda"

FACE_AXES = [(0.0, 0.0, -1.0), (0.0, 0.0, 1.0), (0.0, -1.0, 0.0),
             (1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (-1.0, 0.0, 0.0)]
SMOOTH_N = (0.6, 0.0, 0.8)
RADIAL = [(-0.70710678, 0.0, -0.70710678),
          (0.70710678, 0.0, -0.70710678),
          (0.70710678, 0.0, 0.70710678),
          (-0.70710678, 0.0, 0.70710678)]


def unit3(v):
    length = (v[0] ** 2 + v[1] ** 2 + v[2] ** 2) ** 0.5
    return (v[0] / length, v[1] / length, v[2] / length)


def morph_normal(v, up):
    r = RADIAL[v % 4]
    if 4 <= v < 8:
        return unit3((r[0], r[1] + up, r[2]))
    return r


def emit(msg):
    sys.stderr.write("NORMALS %s\n" % msg)
    sys.stderr.flush()


def find_script_dir():
    cands = []
    for a in sys.argv:
        if os.path.basename(str(a)) == "usd_normals_test.py":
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
    geo.setScriptName("norm_" + tag)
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


def ints(archive, base, ref):
    count = int(ref.get("count", 0))
    with open(archive, "rb") as f:
        f.seek(base + ref["offset"])
        raw = f.read(count * 4)
    return struct.unpack("<%di" % count, raw)


def approx(a, b, tol=1e-4):
    return all(abs(a[i] - b[i]) <= tol for i in range(len(b)))


def check_axis_normals(label, normals):
    if len(normals) != 24:
        fail("%s expected 24 normals, got %d" % (label, len(normals)))
        return
    counts = {}
    for n in normals:
        length = (n[0] ** 2 + n[1] ** 2 + n[2] ** 2) ** 0.5
        if abs(length - 1.0) > 1e-3:
            fail("%s normal %r is not unit length" % (label, n))
            return
        hit = None
        for ax in FACE_AXES:
            if approx(n, ax, 1e-4):
                hit = ax
                break
        if hit is None:
            fail("%s normal %r is not an axis face normal" % (label, n))
            return
        counts[hit] = counts.get(hit, 0) + 1
    if len(counts) != 6 or any(v != 4 for v in counts.values()):
        fail("%s expected 4 corners per face axis, got %r"
             % (label, counts))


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
    if "3 mesh" not in info:
        fail("expected 3 mesh entries: %r" % info)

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

    def mesh_for(name):
        if name not in by_name:
            fail("missing material %s (have %r)" % (name, sorted(by_name)))
            return None
        mi = by_name[name][0]
        for m in meshes:
            if int(m.get("material", -2)) == mi:
                return m
        fail("no mesh bound to %s" % name)
        return None

    hard = mesh_for("MatHard")
    if hard is not None:
        if not hard.get("hasNormals"):
            fail("HardCube hasNormals is not set")
        elif int(hard.get("numVertices", 0)) != 8:
            fail("HardCube expected 8 vertices (topology unchanged), got %r"
                 % hard.get("numVertices"))
        else:
            ref = hard.get("normals")
            if not ref:
                fail("HardCube missing normals buffer")
            else:
                ns = floats(archive, base, ref, 3)
                if len(ns) != 24:
                    fail("HardCube normals count %d != 24" % len(ns))
                else:
                    check_axis_normals("HardCube", ns)
                    emit("PASS HardCube faceVarying corner normals (24 corners)")

    smooth = mesh_for("MatSmooth")
    if smooth is not None:
        if not smooth.get("hasNormals"):
            fail("SmoothQuad hasNormals is not set")
        elif int(smooth.get("numVertices", 0)) != 4:
            fail("SmoothQuad expected 4 vertices (no split), got %r"
                 % smooth.get("numVertices"))
        else:
            ref = smooth.get("normals")
            if not ref:
                fail("SmoothQuad missing normals buffer")
            else:
                ns = floats(archive, base, ref, 3)
                if len(ns) != 4:
                    fail("SmoothQuad normals count %d != 4" % len(ns))
                elif not all(approx(n, SMOOTH_N) for n in ns):
                    fail("SmoothQuad normals %r != %r" % (ns, SMOOTH_N))
                else:
                    emit("PASS SmoothQuad vertex normals preserved")

    lh = mesh_for("MatHardLH")
    if lh is not None:
        if not lh.get("hasNormals"):
            fail("HardCubeLH hasNormals is not set")
        elif int(lh.get("numVertices", 0)) != 8:
            fail("HardCubeLH expected 8 vertices (topology unchanged), got %r"
                 % lh.get("numVertices"))
        else:
            ref = lh.get("normals")
            if not ref:
                fail("HardCubeLH missing normals buffer")
            else:
                ns = floats(archive, base, ref, 3)
                if len(ns) != 24:
                    fail("HardCubeLH normals count %d != 24" % len(ns))
                else:
                    check_axis_normals("HardCubeLH", ns)
                    emit("PASS HardCubeLH leftHanded normals follow winding")

    # ---- animated vertex normals (helper 0.13.0) --------------------------
    anim_fixture = "usd_normals_anim.usda"
    anim_path = os.path.join(ASSETS, anim_fixture)
    if not os.path.isfile(anim_path):
        fail("fixture missing: %s" % anim_path)
    else:
        _, info_a = load_geo(anim_path, "anim", True)
        found_a = newest_archive(
            lambda s: s.replace("\\", "/").endswith(anim_fixture))
        if "| USD" not in info_a:
            fail("animated parse failed: %r" % info_a)
        elif not found_a:
            fail("no archive found for %s" % anim_fixture)
        else:
            arc_a, man_a, base_a, _ = found_a
            meshes_a = man_a.get("meshes") or []
            mesh_a = meshes_a[0] if meshes_a else None
            anim = (mesh_a or {}).get("anim") or {}
            times = anim.get("times") or []
            nref = anim.get("normals")
            if not (mesh_a and mesh_a.get("hasNormals")):
                fail("SpinQuad hasNormals is not set")
            elif not nref:
                fail("SpinQuad anim has no normals track")
            elif len(times) != 2:
                fail("SpinQuad expected 2 anim times, got %r" % (times,))
            else:
                ns = floats(arc_a, base_a, nref, 3)
                if len(ns) != 8:
                    fail("SpinQuad anim normals count %d != 8" % len(ns))
                elif not (all(approx(n, (0.0, 0.0, 1.0)) for n in ns[:4]) and
                          all(approx(n, (0.0, -1.0, 0.0)) for n in ns[4:])):
                    fail("SpinQuad anim normals wrong: %r"
                         % (list(ns[:1]) + list(ns[4:5]),))
                else:
                    emit("PASS SpinQuad animated normals (2 time samples)")

    # ---- skinned per-frame normals (helper 0.13.0) ------------------------
    skel_fixture = "usd_skel_cube.usda"
    skel_path = os.path.join(ASSETS, skel_fixture)
    if not os.path.isfile(skel_path):
        fail("fixture missing: %s" % skel_path)
    else:
        _, info_s = load_geo(skel_path, "skel", True)
        found_s = newest_archive(
            lambda s: s.replace("\\", "/").endswith(skel_fixture))
        if "| USD" not in info_s:
            fail("skinned parse failed: %r" % info_s)
        elif not found_s:
            fail("no archive found for %s" % skel_fixture)
        else:
            arc_s, man_s, base_s, _ = found_s
            meshes_s = man_s.get("meshes") or []
            mesh_s = meshes_s[0] if meshes_s else None
            anim_s = (mesh_s or {}).get("anim") or {}
            times = anim_s.get("times") or []
            nref = anim_s.get("normals")
            if not (mesh_s and mesh_s.get("hasNormals")):
                fail("skinned column hasNormals is not set")
            elif not nref or not times:
                fail("skinned column has no anim normals track")
            else:
                fv = ints(arc_s, base_s, mesh_s["faceIndices"])
                ns = floats(arc_s, base_s, nref, 3)
                corners = len(fv)
                if len(ns) != corners * len(times):
                    fail("skinned anim normals count %d != %d"
                         % (len(ns), corners * len(times)))
                else:
                    last = ns[(len(times) - 1) * corners:]
                    first = ns[:corners]
                    unit = all(abs(sum(c * c for c in n) ** 0.5 - 1.0) <= 1e-3
                               for n in last)
                    top_moved = all(
                        not approx(first[ci], last[ci], 1e-3)
                        for ci, v in enumerate(fv) if v >= 8)
                    bot_same = all(
                        approx(first[ci], last[ci], 1e-3)
                        for ci, v in enumerate(fv) if v < 8)
                    if not unit:
                        fail("skinned anim normals are not unit length")
                    elif not top_moved:
                        fail("skinned top-ring normals did not rotate")
                    elif not bot_same:
                        fail("skinned root-weighted normals changed")
                    else:
                        emit("PASS Skinned column per-frame normals "
                             "(%d samples)" % len(times))

    # ---- blend-shape normal offsets + inbetween/sparse indices (0.14.0) ---
    morph_fixture = "usd_skel_morph.usda"
    morph_path = os.path.join(ASSETS, morph_fixture)
    if not os.path.isfile(morph_path):
        fail("fixture missing: %s" % morph_path)
    else:
        _, info_m = load_geo(morph_path, "morph", True)
        found_m = newest_archive(
            lambda s: s.replace("\\", "/").endswith(morph_fixture))
        if "| USD" not in info_m:
            fail("morph parse failed: %r" % info_m)
        elif not found_m:
            fail("no archive found for %s" % morph_fixture)
        else:
            arc_m, man_m, base_m, _ = found_m
            meshes_m = man_m.get("meshes") or []
            mesh_m = meshes_m[0] if meshes_m else None
            anim_m = (mesh_m or {}).get("anim") or {}
            times = anim_m.get("times") or []
            nref = anim_m.get("normals")
            if not (mesh_m and mesh_m.get("hasNormals")):
                fail("morph column hasNormals is not set")
            elif not nref or len(times) != 11:
                fail("morph column expected 11 anim normal samples, got %r"
                     % (len(times),))
            else:
                fv = ints(arc_m, base_m, mesh_m["faceIndices"])
                ns = floats(arc_m, base_m, nref, 3)
                corners = len(fv)
                if len(ns) != corners * len(times):
                    fail("morph anim normals count %d != %d"
                         % (len(ns), corners * len(times)))
                else:
                    bad = None
                    for fi, up in ((0, 0.0), (5, 0.5), (10, 1.0)):
                        block = ns[fi * corners:(fi + 1) * corners]
                        for ci, v in enumerate(fv):
                            exp = morph_normal(v, up)
                            if not approx(block[ci], exp, 2e-3):
                                bad = (fi, ci, v, block[ci], exp)
                                break
                        if bad:
                            break
                    if bad:
                        fail("morph normals frame %d corner %d (v%d): "
                             "%r != %r" % bad)
                    else:
                        emit("PASS Blend-shape normal offsets + inbetween/"
                             "sparse indices (frames 1/6/11)")

    geo1, info1 = load_geo(path, "single", True)
    if "| USD" not in info1:
        fail("single-mesh parse failed: %r" % info1)

    try:
        c = app.createNode("fr.inria.built-in.Constant")
        w = app.createWriter(os.path.join(
            os.environ.get("TEMP", "."), "_usd_normals_dummy.png"))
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
