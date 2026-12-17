# Curve / subdivision fidelity test (native helper archive).
#
# Run inside Natron's headless interpreter:
#   Natron-install\Renderer\NatronRenderer.exe \
#       Natron\tools\usd-samples\usd_curve_test.py
#
# Fixtures (make_usd_curve_sample.py):
#   usd_curves.usda      - linear, cubic Bezier, B-spline, Catmull-Rom and a
#                          quadratic NURBS curve (per-point widths), a periodic
#                          quadratic NURBS diamond, and an adaptive-sampling
#                          cubic Bezier probe.
#   usd_subdiv_cube.usda - one catmullClark cube.
#
# Checks the default tessellation (12-sided tubes, 8 segments per cubic span,
# adaptive tolerance 0.075 / depth 4): ring counts, tube vertex/face counts,
# Bezier/NURBS/periodic-NURBS/adaptive-Bezier spine positions, seam closure,
# and the default level-1 subdivision cage (26 verts / 24 faces).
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
# Periodic quadratic NURBS diamond (first order-1 CPs duplicated at the end).
PERIODIC_P = [(1.0, 0.0, 5.0), (0.0, 1.0, 5.0), (-1.0, 0.0, 5.0),
              (0.0, -1.0, 5.0), (1.0, 0.0, 5.0), (0.0, 1.0, 5.0)]
PERIODIC_KNOTS = [float(i) for i in range(len(PERIODIC_P) + 3)]
PERIODIC_ORDER = 3
# High-curvature cubic Bezier (adaptive-sampling probe).
ADAPTIVE_P = [(0.0, 0.0, 6.0), (4.0, 0.0, 6.0),
              (-4.0, 4.0, 6.0), (0.0, 4.0, 6.0)]
ADAPT_TOL = 0.075
ADAPT_DEPTH = 4

EXPECTED = {
    "Linear": (3 * SIDES, 2 * SIDES),
    "Bezier": ((1 + STEPS) * SIDES, STEPS * SIDES),
    "BSpline": ((1 + 4 * STEPS) * SIDES, 4 * STEPS * SIDES),
    "Catmull": ((1 + 4 * STEPS) * SIDES, 4 * STEPS * SIDES),
    "Nurbs": ((1 + 2 * STEPS) * SIDES, 2 * STEPS * SIDES),
    "NurbsRanged": ((1 + 2 * STEPS) * SIDES, 2 * STEPS * SIDES),
    "NurbsRational": ((1 + 4 * STEPS) * SIDES, 4 * STEPS * SIDES),
    "NurbsPeriodic": ((1 + 4 * STEPS) * SIDES, 4 * STEPS * SIDES),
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


def i32(archive, base, ref):
    count = int(ref.get("count", 0))
    with open(archive, "rb") as f:
        f.seek(base + ref["offset"])
        raw = f.read(count * 4)
    return struct.unpack("<%di" % count, raw)


def vsub(a, b):
    return [a[k] - b[k] for k in range(3)]


def vcross(a, b):
    return [a[1] * b[2] - a[2] * b[1],
            a[2] * b[0] - a[0] * b[2],
            a[0] * b[1] - a[1] * b[0]]


def vdot(a, b):
    return sum(a[k] * b[k] for k in range(3))


def vlen(a):
    return sum(x * x for x in a) ** 0.5


def cor_normal(data, i):
    return [data[i * 3], data[i * 3 + 1], data[i * 3 + 2]]


def unit_check(data, tag):
    for i in range(0, len(data), 3):
        if abs(vlen(cor_normal(data, i // 3)) - 1.0) > 2e-3:
            fail("%s normal %d not unit" % (tag, i // 3))
            return False
    return True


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


def eval_deboor(pts, knots, order, u):
    n = len(pts)
    deg = order - 1
    k = deg
    for kk in range(deg, n):
        if knots[kk] <= u < knots[kk + 1]:
            k = kk
            break
    else:
        k = n - 1
    d = [list(pts[j + k - deg]) for j in range(deg + 1)]
    for r in range(1, deg + 1):
        for j in range(deg, r - 1, -1):
            lo = j + k - deg
            den = knots[j + 1 + k - r] - knots[lo]
            a = (u - knots[lo]) / den if den > 1e-12 else 0.0
            d[j] = [d[j - 1][c] * (1 - a) + d[j][c] * a for c in range(3)]
    return d[deg]


def eval_nurbs(u):
    return eval_deboor(NURBS_P, NURBS_KNOTS, NURBS_ORDER, u)


def eval_bezier_pts(pts, t):
    u = 1.0 - t
    return [pts[0][k] * u**3 + pts[1][k] * 3 * u * u * t +
            pts[2][k] * 3 * u * t * t + pts[3][k] * t**3 for k in range(3)]


def adaptive_bezier_times():
    ts = [0.0]

    def refine(t0, p0, t1, p1, depth):
        if depth < ADAPT_DEPTH:
            tm = 0.5 * (t0 + t1)
            pm = eval_bezier_pts(ADAPTIVE_P, tm)
            dev = sum((pm[k] - 0.5 * (p0[k] + p1[k])) ** 2
                      for k in range(3)) ** 0.5
            chord = sum((p1[k] - p0[k]) ** 2 for k in range(3)) ** 0.5
            if dev > ADAPT_TOL * max(chord, 1e-12):
                refine(t0, p0, tm, pm, depth + 1)
                refine(tm, pm, t1, p1, depth + 1)
                return
        ts.append(t1)

    for k in range(STEPS):
        t0 = k / float(STEPS)
        t1 = (k + 1) / float(STEPS)
        refine(t0, eval_bezier_pts(ADAPTIVE_P, t0),
               t1, eval_bezier_pts(ADAPTIVE_P, t1), 0)
    return ts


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

    m = by_name.get("NurbsRanged")
    if m is not None:
        verts = f32(archive, base, m["vertices"])
        centers = ring_centers(verts, SIDES)
        us = [0.5]
        us += [0.5 + 0.5 * s / float(STEPS) for s in range(1, STEPS + 1)]
        us += [1.0 + 0.5 * s / float(STEPS) for s in range(1, STEPS + 1)]
        ranged_p = [(p[0], p[1], 7.0) for p in NURBS_P]
        if len(centers) != len(us):
            fail("ranged NURBS rings %d != %d" % (len(centers), len(us)))
        else:
            for j, c in enumerate(centers):
                want = eval_deboor(ranged_p, NURBS_KNOTS, NURBS_ORDER, us[j])
                if not on_spine(c, want):
                    fail("ranged NURBS ring %d %r != %r" % (j, c, want))
                    break
            # Widths are interpolated in the clipped spans: start of span j=2
            # at frac 0.5 -> radius (0.1+0.3)/4 = 0.10; end at span j=3 frac
            # 0.5 -> radius (0.3+0.5)/4 = 0.20.
            for ring_i, want_r in ((0, 0.10), (len(centers) - 1, 0.20)):
                c = centers[ring_i]
                r = vlen(vsub(verts[ring_i * SIDES * 3:
                                    ring_i * SIDES * 3 + 3], c))
                if abs(r - want_r) > 2e-3:
                    fail("ranged NURBS ring %d radius %r != %r" %
                         (ring_i, r, want_r))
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

    m = by_name.get("NurbsPeriodic")
    if m is not None:
        verts = f32(archive, base, m["vertices"])
        centers = ring_centers(verts, SIDES)
        deg = PERIODIC_ORDER - 1
        us = [PERIODIC_KNOTS[deg]]
        for j in range(deg, len(PERIODIC_P)):
            a = PERIODIC_KNOTS[j]
            b = PERIODIC_KNOTS[j + 1]
            for s in range(1, STEPS + 1):
                us.append(a + (b - a) * s / float(STEPS))
        if len(centers) != len(us):
            fail("periodic NURBS rings %d != %d" % (len(centers), len(us)))
        else:
            for j, c in enumerate(centers):
                want = eval_deboor(PERIODIC_P, PERIODIC_KNOTS,
                                   PERIODIC_ORDER, us[j])
                if not on_spine(c, want):
                    fail("periodic NURBS ring %d %r != %r" %
                         (j, c, want))
                    break
            if not on_spine(centers[0], centers[-1]):
                fail("periodic NURBS seam %r != %r" %
                     (centers[0], centers[-1]))

    m = by_name.get("AdaptiveBezier")
    if m is not None:
        verts = f32(archive, base, m["vertices"])
        centers = ring_centers(verts, SIDES)
        ts = adaptive_bezier_times()
        if len(centers) != len(ts):
            fail("adaptive Bezier rings %d != %d" %
                 (len(centers), len(ts)))
        else:
            if len(ts) <= 1 + STEPS:
                fail("adaptive Bezier did not refine: %d rings" % len(ts))
            for j, c in enumerate(centers):
                want = eval_bezier_pts(ADAPTIVE_P, ts[j])
                if not on_spine(c, want):
                    fail("adaptive Bezier ring %d %r != %r" %
                         (j, c, want))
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

    # Curve shading normals: every curve emits per-face-corner normals; round
    # tubes use their analytic radial normals, ribbons follow face winding.
    for name in EXPECTED:
        m = by_name.get(name)
        if m is None:
            continue
        if not m.get("hasNormals"):
            fail("%s has no normals" % name)
            continue
        fi = i32(archive, base, m["faceIndices"])
        nrm = f32(archive, base, m["normals"])
        if len(nrm) != len(fi) * 3:
            fail("%s normals %d != corners %d * 3" %
                 (name, len(nrm), len(fi)))
            continue
        if not unit_check(nrm, name):
            continue

    m = by_name.get("Bezier")
    if m is not None and m.get("hasNormals"):
        verts = f32(archive, base, m["vertices"])
        fi = i32(archive, base, m["faceIndices"])
        nrm = f32(archive, base, m["normals"])
        centers = ring_centers(verts, SIDES)
        for k, v in enumerate(fi):
            c = centers[v // SIDES]
            radial = vsub(verts[v * 3:v * 3 + 3], c)
            rl = vlen(radial)
            if rl <= 1e-12:
                fail("Bezier ring radial degenerate")
                break
            if vdot(cor_normal(nrm, k),
                    [radial[q] / rl for q in range(3)]) < 0.999:
                fail("Bezier tube corner %d normal not radial" % k)
                break

    m = by_name.get("Ribbon")
    if m is not None and m.get("hasNormals"):
        verts = f32(archive, base, m["vertices"])
        fi = i32(archive, base, m["faceIndices"])
        nrm = f32(archive, base, m["normals"])
        nsamp = len(verts) // 6
        centers = []
        sides = []
        for j in range(nsamp):
            v0 = verts[j * 6:j * 6 + 3]
            v1 = verts[j * 6 + 3:j * 6 + 6]
            c = [(v0[q] + v1[q]) * 0.5 for q in range(3)]
            w = vsub(v1, v0)
            wl = vlen(w)
            centers.append(c)
            sides.append([x / wl for x in w] if wl > 1e-12 else [0, 0, 1])
        for k, v in enumerate(fi):
            sm = v // 2
            if sm + 1 < nsamp:
                d = vsub(centers[sm + 1], centers[sm])
            else:
                d = vsub(centers[sm], centers[sm - 1])
            dl = vlen(d)
            d = [x / dl for x in d]
            fn = vcross(sides[sm], d)
            fl = vlen(fn)
            if fl <= 1e-12:
                fail("Ribbon sample %d degenerate normal" % sm)
                break
            fn = [x / fl for x in fn]
            if vdot(cor_normal(nrm, k), fn) < 0.999:
                fail("Ribbon corner %d normal != geometric cross(side,tangent)"
                     % k)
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
    fi = i32(archive, base, m["faceIndices"])
    an = anim.get("normals")
    if not an:
        fail("skinned curve anim has no normals")
    else:
        fnrm = f32(archive, base, an)
        if len(fnrm) != len(times) * len(fi) * 3:
            fail("skinned curve anim normals %d != %d" %
                 (len(fnrm), len(times) * len(fi) * 3))
        else:
            last_n = fnrm[(len(times) - 1) * len(fi) * 3:]
            if not unit_check(last_n, "skinned curve frame 11"):
                pass
            else:
                for k, v in enumerate(fi):
                    c = centers[v // SIDES]
                    radial = vsub(last[v * 3:v * 3 + 3], c)
                    rl = vlen(radial)
                    if rl <= 1e-12 or vdot(
                            cor_normal(last_n, k),
                            [radial[q] / rl for q in range(3)]) < 0.999:
                        fail("skinned curve frame 11 corner %d not radial" % k)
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
    rn = ranim.get("normals")
    if not rn:
        fail("skinned ribbon anim has no normals")
    else:
        rnrm = f32(archive, base, rn)
        rfi = i32(archive, base, rm["faceIndices"])
        if len(rnrm) != len(ranim.get("times") or []) * len(rfi) * 3:
            fail("skinned ribbon anim normals %d != %d" %
                 (len(rnrm), len(ranim.get("times") or []) * len(rfi) * 3))
        else:
            last_rn = rnrm[(len(ranim["times"]) - 1) * len(rfi) * 3:]
            if unit_check(last_rn, "skinned ribbon frame 11"):
                nsamp = int(rm["numVertices"]) // 2
                centers = []
                sides = []
                for j in range(nsamp):
                    v0 = rlast[j * 6:j * 6 + 3]
                    v1 = rlast[j * 6 + 3:j * 6 + 6]
                    c = [(v0[q] + v1[q]) * 0.5 for q in range(3)]
                    w = vsub(v1, v0)
                    wl = vlen(w)
                    centers.append(c)
                    sides.append([x / wl for x in w] if wl > 1e-12
                                 else [0, 0, 1])
                for k, v in enumerate(rfi):
                    sm = v // 2
                    if sm + 1 < nsamp:
                        d = vsub(centers[sm + 1], centers[sm])
                    else:
                        d = vsub(centers[sm], centers[sm - 1])
                    dl = vlen(d)
                    d = [x / dl for x in d]
                    fn = vcross(sides[sm], d)
                    fl = vlen(fn)
                    if fl <= 1e-12:
                        fail("skinned ribbon sample %d degenerate" % sm)
                        break
                    fn = [x / fl for x in fn]
                    if vdot(cor_normal(last_rn, k), fn) < 0.999:
                        fail("skinned ribbon corner %d normal != geometric "
                             "cross(side,tangent)" % k)
                        break


def check_curve_morph():
    path = os.path.join(ASSETS, "usd_skel_curve_morph.usda")
    if not os.path.isfile(path):
        fail("missing usd_skel_curve_morph.usda")
        return
    geo, info = load_geo(path, "curve_morph")
    if "| USD" not in info:
        fail("curve morph parse failed: %r" % info)
        return
    found = newest_archive(
        lambda s: s.replace("\\", "/").endswith("usd_skel_curve_morph.usda"))
    if not found:
        fail("no curve morph archive")
        return
    archive, manifest, base, _ = found
    by_name = {}
    for n in manifest.get("nodes") or []:
        if n.get("isMesh"):
            by_name[str(n.get("name", ""))] = (manifest.get("meshes") or [])[
                int(n["meshIndex"])]

    def frame_points(m, idx):
        nv = int(m["numVertices"])
        pts = f32(archive, base, m["anim"]["points"])
        return pts[idx * nv * 3:(idx + 1) * nv * 3]

    # Non-skinned and skinned morph curves: Bulge moves control point 1 along
    # +X; weights run 0 -> 1 over frames 1..11, with the Mid inbetween at 0.5
    # carrying a 0.2 offset. Frame 6 (weight 0.5) must therefore be 0.2, not
    # 0.5 (inbetween consumed) and frame 11 is the full 1.0 offset.
    for name, base_x in (("MorphCurve", 0.0), ("SkinnedMorphCurve", 5.0)):
        m = by_name.get(name)
        if m is None:
            fail("curve morph %s has no mesh entry" % name)
            continue
        if int(m.get("numVertices", -1)) != 3 * SIDES or \
                int(m.get("numFaces", -1)) != 2 * SIDES:
            fail("%s topology %r/%r" %
                 (name, m.get("numVertices"), m.get("numFaces")))
            continue
        anim = m.get("anim")
        if not anim or len(anim.get("times") or []) != 11:
            fail("%s anim missing/short" % name)
            continue
        for idx, off in ((0, 0.0), (5, 0.2), (10, 1.0)):
            fr = frame_points(m, idx)
            c = ring_centers(fr, SIDES)[1]
            want = (base_x + off, 1.0, 0.0)
            if not on_spine(c, want):
                fail("%s frame %d point1 %r != %r" %
                     (name, idx + 1, c, want))
                break
        an = anim.get("normals")
        fi = i32(archive, base, m["faceIndices"])
        if not an:
            fail("%s anim has no normals" % name)
        else:
            fnrm = f32(archive, base, an)
            if len(fnrm) != len(anim["times"]) * len(fi) * 3:
                fail("%s anim normals %d != %d" %
                     (name, len(fnrm), len(anim["times"]) * len(fi) * 3))
            elif not unit_check(fnrm, name + " anim"):
                pass

    # Normals-backed ribbon: blend normal offsets tilt the width direction on
    # control point 1 (0.2 at frame 6, 1.0 at frame 11), and point offsets move
    # the ribbon midpoint by the same 0.2 / 1.0 along X.
    m = by_name.get("MorphRibbon")
    if m is None:
        fail("MorphRibbon has no mesh entry")
        return
    if int(m.get("numVertices", -1)) != 6 or \
            int(m.get("numFaces", -1)) != 2:
        fail("MorphRibbon topology %r/%r" %
             (m.get("numVertices"), m.get("numFaces")))
        return
    anim = m.get("anim")
    if not anim or len(anim.get("times") or []) != 11:
        fail("MorphRibbon anim missing/short")
        return
    for idx, mx, off in ((0, 10.0, 0.0), (5, 10.2, 0.2), (10, 11.0, 1.0)):
        fr = frame_points(m, idx)
        v0 = fr[6:9]
        v1 = fr[9:12]
        mid = [(v0[q] + v1[q]) * 0.5 for q in range(3)]
        if not on_spine(mid, (mx, 1.0, 0.0)):
            fail("MorphRibbon frame %d midpoint %r != %r" %
                 (idx + 1, tuple(mid), (mx, 1.0, 0.0)))
            break
        sd = [(v1[q] - v0[q]) / (2.0 * 0.1) for q in range(3)]
        # Sample 1 uses its forward tangent to the next sample, and the
        # authored normal is tilted by the blended normal offset (off, 0, 1).
        c2 = [(fr[12 + q] + fr[15 + q]) * 0.5 for q in range(3)]
        d = vsub(c2, mid)
        dl = vlen(d)
        d = [x / dl for x in d]
        nv = [off, 0.0, 1.0]
        dn = vdot(nv, d)
        side = [nv[q] - d[q] * dn for q in range(3)]
        sl = vlen(side)
        side = [x / sl for x in side]
        if max(abs(sd[q] - side[q]) for q in range(3)) > 2e-3:
            fail("MorphRibbon frame %d width dir %r != %r" %
                 (idx + 1, tuple(sd), tuple(side)))
            break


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
        check_curve_morph()
    except Exception as exc:
        fail("curve morph exception: %s" % exc)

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

