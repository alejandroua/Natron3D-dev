# Curve / subdivision fidelity test (native helper archive).
#
# Run inside Natron's headless interpreter:
#   Natron-install\Renderer\NatronRenderer.exe \
#       Natron\tools\usd-samples\usd_curve_test.py
#
# Fixtures (make_usd_curve_sample.py):
#   usd_curves.usda      - linear, cubic Bezier, B-spline, Catmull-Rom and a
#                          quadratic NURBS curve (per-point widths).
#   usd_subdiv_cube.usda - one catmullClark cube.
#
# Checks the default tessellation (8-sided tubes, 8 segments per cubic span):
# ring counts, tube vertex/face counts, Bezier/NURBS spine positions, and the
# default level-1 subdivision cage (26 verts / 24 faces).
#
# Prints "CURVE PASS/FAIL" lines and "CURVE RESULT DONE_OK" on success.

import glob
import json
import os
import struct
import sys
import time

MAGIC = b"USDARC1\n"
FAILS = []
SIDES = 12
STEPS = 8

# Bezier control points used by the fixture.
BEZ = [(0.0, 0.0, 0.0), (0.5, 1.5, 0.0), (1.5, 1.5, 0.0), (2.0, 0.0, 0.0)]
# NURBS fixture data.
NURBS_P = [(0.0, 0.0, 2.0), (1.0, 1.0, 2.0),
           (2.0, 1.0, 2.0), (3.0, 0.0, 2.0)]
NURBS_KNOTS = [0.0, 0.0, 0.0, 1.0, 2.0, 2.0, 2.0]
NURBS_ORDER = 3

EXPECTED = {
    "Linear": (3 * SIDES, 2 * SIDES),
    "Bezier": ((1 + STEPS) * SIDES, STEPS * SIDES),
    "BSpline": ((1 + 4 * STEPS) * SIDES, 4 * STEPS * SIDES),
    "Catmull": ((1 + 4 * STEPS) * SIDES, 4 * STEPS * SIDES),
    "Nurbs": ((1 + 2 * STEPS) * SIDES, 2 * STEPS * SIDES),
    "NurbsRational": ((1 + 4 * STEPS) * SIDES, 4 * STEPS * SIDES),
    "Ribbon": (2 * (1 + STEPS), STEPS),
}


def emit(msg):
    sys.stderr.write("CURVE %s\n" % msg)
    sys.stderr.flush()


def find_script_dir():
    cands = []
    for a in sys.argv:
        if os.path.basename(str(a)) == "usd_curve_test.py":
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


def load_geo(path, tag, wait=180.0):
    geo = app.createNode("fr.inria.built-in.ReadGeo")
    geo.setScriptName("curve_" + tag)
    geo.getParam("outputSingleMesh").setValue(0)
    geo.getParam("filename").setValue(path)
    t0 = time.time()
    info = ""
    while time.time() - t0 < wait:
        info = str(geo.getParam("info").get() or "")
        if "| USD" in info or "error" in info.lower():
            break
        time.sleep(0.25)
    return geo, info


def f32(archive, base, ref):
    count = int(ref.get("count", 0))
    with open(archive, "rb") as f:
        f.seek(base + ref["offset"])
        raw = f.read(count * 4)
    return struct.unpack("<%df" % count, raw)


def ring_centers(verts, sides):
    out = []
    for i in range(0, len(verts) // 3, sides):
        cx = sum(verts[(i + k) * 3] for k in range(sides)) / sides
        cy = sum(verts[(i + k) * 3 + 1] for k in range(sides)) / sides
        cz = sum(verts[(i + k) * 3 + 2] for k in range(sides)) / sides
        out.append((cx, cy, cz))
    return out


def eval_bezier(t):
    u = 1.0 - t
    return [BEZ[0][k] * u**3 + BEZ[1][k] * 3 * u * u * t +
            BEZ[2][k] * 3 * u * t * t + BEZ[3][k] * t**3 for k in range(3)]


def eval_nurbs(u):
    n = len(NURBS_P)
    deg = NURBS_ORDER - 1
    k = deg
    for kk in range(deg, n):
        if NURBS_KNOTS[kk] <= u < NURBS_KNOTS[kk + 1]:
            k = kk
            break
    else:
        k = n - 1
    d = [list(NURBS_P[j + k - deg]) for j in range(deg + 1)]
    for r in range(1, deg + 1):
        for j in range(deg, r - 1, -1):
            lo = j + k - deg
            den = NURBS_KNOTS[j + 1 + k - r] - NURBS_KNOTS[lo]
            a = (u - NURBS_KNOTS[lo]) / den if den > 1e-12 else 0.0
            d[j] = [d[j - 1][c] * (1 - a) + d[j][c] * a for c in range(3)]
    return d[deg]


def on_spine(actual, expected, tol=5e-4):
    return max(abs(actual[k] - expected[k]) for k in range(3)) <= tol


def check_curves():
    path = os.path.join(ASSETS, "usd_curves.usda")
    if not os.path.isfile(path):
        fail("missing usd_curves.usda")
        return
    geo, info = load_geo(path, "curves")
    if "| USD" not in info:
        fail("curves parse failed: %r" % info)
        return
    found = newest_archive(lambda s: s.replace("\\", "/").endswith("usd_curves.usda"))
    if not found:
        fail("no curves archive")
        return
    archive, manifest, base, _ = found
    nodes = manifest.get("nodes") or []
    meshes = manifest.get("meshes") or []
    by_name = {}
    for n in nodes:
        if n.get("isMesh"):
            by_name[str(n.get("name", ""))] = meshes[int(n["meshIndex"])]

    for name, (nv, nf) in EXPECTED.items():
        m = by_name.get(name)
        if m is None:
            fail("curve %s has no mesh entry" % name)
            continue
        if int(m.get("numVertices", -1)) != nv:
            fail("%s verts %r != %d" % (name, m.get("numVertices"), nv))
        if int(m.get("numFaces", -1)) != nf:
            fail("%s faces %r != %d" % (name, m.get("numFaces"), nf))

    m = by_name.get("Bezier")
    if m is not None:
        verts = f32(archive, base, m["vertices"])
        centers = ring_centers(verts, SIDES)
        for j, c in enumerate(centers):
            want = eval_bezier(min(1.0, j / float(STEPS)))
            if not on_spine(c, want):
                fail("Bezier ring %d %r != %r" % (j, c, want))
                break

    m = by_name.get("Nurbs")
    if m is not None:
        verts = f32(archive, base, m["vertices"])
        centers = ring_centers(verts, SIDES)
        # sampler: P0, then span [0,1] t=1/8..1, then [1,2] t=1/8..1
        us = [0.0] + [s / float(STEPS) for s in range(1, STEPS + 1)]
        us += [1.0 + s / float(STEPS) for s in range(1, STEPS + 1)]
        for j, c in enumerate(centers):
            if j >= len(us):
                break
            want = eval_nurbs(us[j])
            if not on_spine(c, want):
                fail("NURBS ring %d %r != %r" % (j, c, want))
                break

    m = by_name.get("NurbsRational")
    if m is not None:
        verts = f32(archive, base, m["vertices"])
        centers = ring_centers(verts, SIDES)
        for j, c in enumerate(centers):
            r = (c[0] * c[0] + c[1] * c[1]) ** 0.5
            if abs(r - 1.0) > 3e-3:
                fail("rational NURBS ring %d radius %r != 1" % (j, r))
                break
            if abs(c[2] - 3.0) > 3e-3:
                fail("rational NURBS ring %d z %r != 3" % (j, c[2]))
                break

    m = by_name.get("Ribbon")
    if m is not None:
        verts = f32(archive, base, m["vertices"])
        for j in range(len(verts) // 6):
            x0, y0, z0 = verts[j * 6], verts[j * 6 + 1], verts[j * 6 + 2]
            x1, y1, z1 = verts[j * 6 + 3], verts[j * 6 + 4], verts[j * 6 + 5]
            if abs(x0 - x1) > 1e-4 or abs(y0 - y1) > 1e-4:
                fail("ribbon pair %d not normal-aligned (%r,%r)" %
                     (j, (x0, y0, z0), (x1, y1, z1)))
                break
            if abs(abs(z0 - 4.0) - 0.1) > 2e-3 or \
                    abs(abs(z1 - 4.0) - 0.1) > 2e-3:
                fail("ribbon pair %d width %r/%r != 0.1" %
                     (j, z0 - 4.0, z1 - 4.0))
                break


def check_skinned_curves():
    path = os.path.join(ASSETS, "usd_skel_curves.usda")
    if not os.path.isfile(path):
        fail("missing usd_skel_curves.usda")
        return
    geo, info = load_geo(path, "skel_curves")
    if "| USD" not in info:
        fail("skinned curves parse failed: %r" % info)
        return
    found = newest_archive(
        lambda s: s.replace("\\", "/").endswith("usd_skel_curves.usda"))
    if not found:
        fail("no skinned curves archive")
        return
    archive, manifest, base, _ = found
    by_name = {}
    for n in manifest.get("nodes") or []:
        if n.get("isMesh"):
            by_name[str(n.get("name", ""))] = (manifest.get("meshes") or [])[
                int(n["meshIndex"])]
    m = by_name.get("Curve")
    if m is None:
        fail("skinned curve has no mesh entry")
        return
    if int(m.get("numVertices", -1)) != 3 * SIDES or \
            int(m.get("numFaces", -1)) != 2 * SIDES:
        fail("skinned curve topology %r/%r" %
             (m.get("numVertices"), m.get("numFaces")))
    verts = f32(archive, base, m["vertices"])
    centers = ring_centers(verts, SIDES)
    for j, want in enumerate([(0.0, 0.0, 0.0), (0.0, 1.0, 0.0),
                              (0.0, 2.0, 0.0)]):
        if not on_spine(centers[j], want):
            fail("skinned rest ring %d %r != %r" % (j, centers[j], want))
            break
    anim = m.get("anim")
    if not anim:
        fail("skinned curve has no anim")
        return
    times = anim.get("times") or []
    if len(times) != 11:
        fail("skinned curve anim frames %d != 11" % len(times))
        return
    pts = f32(archive, base, anim["points"])
    nv = int(m["numVertices"])
    stride = nv * 3
    if len(pts) != len(times) * stride:
        fail("skinned curve anim points %d != %d" %
             (len(pts), len(times) * stride))
        return
    last = pts[(len(times) - 1) * stride:]
    centers = ring_centers(last, SIDES)
    for j, want in enumerate([(0.0, 0.0, 0.0), (0.0, 1.0, 0.0),
                              (0.0, 1.0, 1.0)]):
        if not on_spine(centers[j], want):
            fail("skinned frame 11 ring %d %r != %r" %
                 (j, centers[j], want))
            break

    rm = by_name.get("Ribbon")
    if rm is None:
        fail("skinned ribbon has no mesh entry")
        return
    if int(rm.get("numVertices", -1)) != 6 or \
            int(rm.get("numFaces", -1)) != 2:
        fail("skinned ribbon topology %r/%r" %
             (rm.get("numVertices"), rm.get("numFaces")))
    ranim = rm.get("anim")
    if not ranim or len(ranim.get("times") or []) != 11:
        fail("skinned ribbon anim missing/short")
        return
    rpts = f32(archive, base, ranim["points"])
    rstride = int(rm["numVertices"]) * 3
    rlast = rpts[10 * rstride:(10 + 1) * rstride]
    v0 = rlast[12:15]
    v1 = rlast[15:18]
    if abs(v0[0] - 1.0) > 2e-3 or abs(v1[0] - 1.0) > 2e-3 or \
            abs(v0[2] - 1.0) > 2e-3 or abs(v1[2] - 1.0) > 2e-3 or \
            abs(abs(v0[1] - 1.0) - 0.1) > 2e-3 or \
            abs(abs(v1[1] - 1.0) - 0.1) > 2e-3 or \
            abs(v0[1] + v1[1] - 2.0) > 2e-3:
        fail("skinned ribbon frame 11 tip %r %r not skinned normal" %
             (v0, v1))


def check_subdiv():
    path = os.path.join(ASSETS, "usd_subdiv_cube.usda")
    if not os.path.isfile(path):
        fail("missing usd_subdiv_cube.usda")
        return
    geo, info = load_geo(path, "subdiv")
    if "| USD" not in info:
        fail("subdiv parse failed: %r" % info)
        return
    found = newest_archive(
        lambda s: s.replace("\\", "/").endswith("usd_subdiv_cube.usda"))
    if not found:
        fail("no subdiv archive")
        return
    _, manifest, _, _ = found
    meshes = manifest.get("meshes") or []
    if len(meshes) != 1:
        fail("subdiv meshes %d != 1" % len(meshes))
        return
    m = meshes[0]
    if int(m.get("numVertices", -1)) != 26:
        fail("subdiv level-1 verts %r != 26" % m.get("numVertices"))
    if int(m.get("numFaces", -1)) != 24:
        fail("subdiv level-1 faces %r != 24" % m.get("numFaces"))


def main():
    emit("RESULT_BEGIN")
    try:
        check_curves()
    except Exception as exc:
        fail("curves exception: %s" % exc)
    try:
        check_subdiv()
    except Exception as exc:
        fail("subdiv exception: %s" % exc)
    try:
        check_skinned_curves()
    except Exception as exc:
        fail("skinned curves exception: %s" % exc)

    try:
        c = app.createNode("fr.inria.built-in.Constant")
        w = app.createWriter(os.path.join(
            os.environ.get("TEMP", "."), "_usd_curve_dummy.png"))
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

