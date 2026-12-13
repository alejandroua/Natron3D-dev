# USD skinning / blend-shape numeric acceptance (spec-based, no Blender).
#
# Run inside Natron's headless interpreter:
#   Natron-install\Renderer\NatronRenderer.exe \
#       Natron\tools\usd-samples\usd_skel_numeric_test.py
#
# Compares the neutral archive written by the native OpenUSD helper against
# `usd_skel_ref.json`, which is produced from OpenUSD's own evaluation
# (UsdSkel.BakeSkinning) by `usd_skel_pxr_ref.py`. This is the acceptance path
# for skinning/blend shapes because Blender's USD importer cannot represent
# this rig (negative-determinant bone matrices) -- see the parity policy in
# tools/usd-scene-tests/README.md.
#
# Fixtures are checked frame by frame (bbox + probe vertices, 11 time codes).
# The optional HumanFemale.walk check (NATRON_USD_WALK=<path>) verifies the
# cage-level per-frame deformation against the pxr reference; subdivision is
# disabled for it so the vertex counts line up.
#
# Prints "SKEL PASS/FAIL <name>" lines and "USD RESULT DONE_OK" on success.

import array
import glob
import json
import os
import struct
import sys
import time

MAGIC = b"USDARC1\n"
FAILS = []


def emit(msg):
    sys.stderr.write("SKEL %s\n" % msg)
    sys.stderr.flush()


def find_script_dir():
    cands = []
    for a in sys.argv:
        if os.path.basename(str(a)) == "usd_skel_numeric_test.py":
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
REF = os.path.join(ASSETS, "usd_skel_ref.json")

FIXTURES = ["usd_skel_cube.usda", "usd_skel_morph.usda"]
WALK_ENV = "NATRON_USD_WALK"
WALK_DEFAULT = r"C:\Users\filmc\Desktop\Demo\USD_tests\UsdSkelExamples\HumanFemale\HumanFemale.walk.usd"
FRAME_TIMES = (101, 110, 118, 129)


def fail(name, msg):
    FAILS.append(name)
    emit("FAIL %s | %s" % (name, msg))


def ok(name, msg=""):
    emit("PASS %s%s" % (name, (" | " + msg) if msg else ""))


# --------------------------------------------------------------------------- #
# archive access
# --------------------------------------------------------------------------- #
def read_archive(path):
    with open(path, "rb") as f:
        magic = f.read(8)
        if magic != MAGIC:
            raise RuntimeError("bad archive magic in %s" % path)
        (jlen,) = struct.unpack("<Q", f.read(8))
        manifest = json.loads(f.read(jlen))
        base = f.tell()
    return manifest, base


def archive_paths():
    tmp = os.environ.get("TEMP") or os.environ.get("TMP") or "."
    return sorted(glob.glob(os.path.join(tmp, "natron_usd_*.usdarc")),
                  key=os.path.getmtime)


def delete_archives(match):
    removed = 0
    for p in archive_paths():
        try:
            manifest, _ = read_archive(p)
        except Exception:
            continue
        if match(str(manifest.get("source", ""))):
            try:
                os.remove(p)
                removed += 1
            except Exception:
                pass
    return removed


def newest_archive(match):
    best = None
    for p in archive_paths():
        try:
            manifest, base = read_archive(p)
        except Exception:
            continue
        if match(str(manifest.get("source", ""))):
            best = (p, manifest, base, os.path.getmtime(p))
    return best


def wait_archive(match, timeout=30.0):
    # The cold load streams the archive and persists the cache in the
    # background; give the writer a moment to land.
    t0 = time.time()
    while time.time() - t0 < timeout:
        found = newest_archive(match)
        if found:
            return found
        time.sleep(0.15)
    return None


def load_readgeo(path, tag, wait=180.0):
    geo = app.createNode("fr.inria.built-in.ReadGeo")
    geo.setScriptName("skel_" + tag)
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


def read_frame_points(archive, base, mesh, frame_index):
    ref = mesh["anim"]["points"]
    frames = len(mesh["anim"]["times"])
    stride = ref["count"] // frames
    with open(archive, "rb") as f:
        f.seek(base + ref["offset"] + frame_index * stride * 4)
        raw = f.read(stride * 4)
    return array.array("f", raw)


def nearest_frame(times, t):
    best = None
    for i, v in enumerate(times):
        d = abs(v - t)
        if best is None or d < best[1]:
            best = (i, d)
    return best


def close(a, b, abs_tol, rel_tol=0.0):
    return abs(a - b) <= abs_tol + rel_tol * max(abs(a), abs(b))


# --------------------------------------------------------------------------- #
# fixture check: bbox + probe vertices vs pxr
# --------------------------------------------------------------------------- #
def check_fixture(name, ref_entry):
    path = os.path.join(ASSETS, name)
    if not os.path.isfile(path):
        emit("SKIP %s (asset missing)" % name)
        return

    geo, info = load_readgeo(path, name.replace(".", "_"))
    if "| USD" not in info:
        fail(name, "ReadGeo parse failed: %r" % info)
        return
    found = wait_archive(lambda s: s.replace("\\", "/").endswith(name))
    if not found:
        fail(name, "no neutral archive found for %s" % name)
        return
    archive, manifest, base, _ = found
    if not manifest.get("meshes"):
        fail(name, "archive has no meshes")
        return

    mesh = manifest["meshes"][0]
    if not mesh.get("anim"):
        fail(name, "archive mesh has no per-frame animation")
        return
    times = mesh["anim"]["times"]
    if len(times) != len(ref_entry["times"]):
        fail(name, "frame count %d != reference %d"
             % (len(times), len(ref_entry["times"])))
        return

    probes = [(pr["index"], pr["points"]) for pr in ref_entry["probes"]]
    problems = []
    for ri, t in enumerate(ref_entry["times"]):
        idx, d = nearest_frame(times, t)
        if d > 1e-4:
            problems.append("no archive sample near t=%.5f" % t)
            continue
        pts = read_frame_points(archive, base, mesh, idx)
        n = len(pts) // 3
        if n <= max(i for i, _ in probes):
            problems.append("too few vertices %d" % n)
            break
        mn = [min(pts[k::3]) for k in range(3)]
        mx = [max(pts[k::3]) for k in range(3)]
        rmn, rmx = ref_entry["bbox"][ri]
        for k in range(3):
            span = max(1.0, abs(rmx[k] - rmn[k]))
            if not close(mn[k], rmn[k], 5e-4 * span + 5e-4):
                problems.append("t=%.4f bbox min[%d] %.5f != %.5f"
                                % (t, k, mn[k], rmn[k]))
            if not close(mx[k], rmx[k], 5e-4 * span + 5e-4):
                problems.append("t=%.4f bbox max[%d] %.5f != %.5f"
                                % (t, k, mx[k], rmx[k]))
        for pi, (vi, rpts) in enumerate(probes):
            rp = rpts[ri]
            ap = pts[vi * 3:vi * 3 + 3]
            for k in range(3):
                if not close(ap[k], rp[k], 5e-4):
                    problems.append("t=%.4f probe v%d[%d] %.6f != %.6f"
                                    % (t, vi, k, ap[k], rp[k]))
        if len(problems) > 6:
            break

    if problems:
        fail(name, "; ".join(problems[:6]))
    else:
        ok(name, "%d time codes, bbox+probes match pxr" % len(times))


# --------------------------------------------------------------------------- #
# walk check: cage-level per-frame deformation vs pxr
# --------------------------------------------------------------------------- #
def check_walk(ref_entry):
    path = os.environ.get(WALK_ENV, WALK_DEFAULT)
    if not path or not os.path.isfile(path):
        emit("SKIP walk (set %s to the HumanFemale.walk.usd path)" % WALK_ENV)
        return

    # Subdivision would change the vertex count; the reference is cage-level.
    os.environ["NATRON_USD_SUBDIV"] = "0"
    removed = delete_archives(
        lambda s: s.replace("\\", "/").endswith("HumanFemale.walk.usd"))
    if removed:
        emit("walk: dropped %d cached archive(s)" % removed)

    geo, info = load_readgeo(path, "walk", wait=600.0)
    if "| USD" not in info:
        fail("walk", "ReadGeo parse failed: %r" % info)
        return
    found = wait_archive(
        lambda s: s.replace("\\", "/").endswith("HumanFemale.walk.usd"))
    if not found:
        fail("walk", "no neutral archive found")
        return
    archive, manifest, base, _ = found

    gen = manifest.get("generator") or {}
    version = str(gen.get("version", "")) if isinstance(gen, dict) else str(gen)
    if not (version.startswith("0.4") or version.startswith("0.5") or
            version.startswith("0.6") or
            version.startswith("0.7") or
            version.startswith("0.8")):
        fail("walk", "native helper generator %r (expected >= 0.4)" % version)
        return

    meshes = manifest.get("meshes") or []
    if len(meshes) != int(ref_entry["meshCount"]):
        fail("walk", "mesh count %d != reference %d"
             % (len(meshes), ref_entry["meshCount"]))
        return
    if not all(m.get("anim") for m in meshes):
        bad = sum(1 for m in meshes if not m.get("anim"))
        fail("walk", "%d meshes have no per-frame points" % bad)
        return

    frame_times = ref_entry["times"]
    frames = int(ref_entry["frames"][0])
    del frames
    sums = []
    verts_total = 0
    problems = []
    for fi, t in enumerate(frame_times):
        acc = [0.0, 0.0, 0.0]
        mn = [1e30, 1e30, 1e30]
        mx = [-1e30, -1e30, -1e30]
        n = 0
        for mesh in meshes:
            times = mesh["anim"]["times"]
            idx, d = nearest_frame(times, t)
            if d > 1e-4:
                problems.append("no sample near t=%.5f in a mesh" % t)
                break
            pts = read_frame_points(archive, base, mesh, idx)
            n += len(pts) // 3
            for k in range(3):
                acc[k] += sum(pts[k::3])
                mn[k] = min(mn[k], min(pts[k::3]))
                mx[k] = max(mx[k], max(pts[k::3]))
        if problems:
            break
        verts_total = n
        rn = int(ref_entry["points"][fi])
        if n != rn:
            problems.append("t=%.4f vertices %d != reference %d" % (t, n, rn))
            break
        rsum = ref_entry["sums"][fi]
        rmn, rmx = ref_entry["bbox"][fi]
        for k in range(3):
            if not close(acc[k], rsum[k], 500.0, 2e-4):
                problems.append("t=%.4f coord sum[%d] %.1f != %.1f"
                                % (t, k, acc[k], rsum[k]))
            span = max(1.0, abs(rmx[k] - rmn[k]))
            if not close(mn[k], rmn[k], 5e-4 * span + 5e-4):
                problems.append("t=%.4f bbox min[%d] %.4f != %.4f"
                                % (t, k, mn[k], rmn[k]))
            if not close(mx[k], rmx[k], 5e-4 * span + 5e-4):
                problems.append("t=%.4f bbox max[%d] %.4f != %.4f"
                                % (t, k, mx[k], rmx[k]))
        sums.append(acc)

    if not problems:
        # Guard against a "static per frame" regression (the walk cycle returns
        # to its start pose, so compare every frame against the first).
        if len(sums) > 1:
            spread = max(abs(sums[0][k] - s[k])
                         for s in sums[1:] for k in range(3))
            if spread < 1000.0:
                problems.append("archive deformation is static (sum spread "
                                "%.1f)" % spread)

    if problems:
        fail("walk", "; ".join(problems[:6]))
    else:
        ok("walk", "%d meshes, %d verts/frame, %d frames match pxr"
           % (len(meshes), verts_total, len(frame_times)))


def main():
    emit("RESULT_BEGIN")
    if not os.path.isfile(REF):
        fail("reference", "missing %s -- run usd_skel_pxr_ref.py with a pxr "
             "Python first (see the header)" % REF)
        ref = {"fixtures": {}, "walk": None}
    else:
        with open(REF, "r", encoding="utf-8") as f:
            ref = json.load(f)

    for name in FIXTURES:
        entry = ref.get("fixtures", {}).get(name)
        if not entry:
            emit("SKIP %s (no reference entry)" % name)
            continue
        try:
            check_fixture(name, entry)
        except Exception as exc:
            fail(name, "exception: %s" % exc)

    walk = ref.get("walk")
    if walk:
        try:
            check_walk(walk)
        except Exception as exc:
            fail("walk", "exception: %s" % exc)
    else:
        emit("SKIP walk (no reference entry)")

    try:
        c = app.createNode("fr.inria.built-in.Constant")
        w = app.createWriter(os.path.join(
            os.environ.get("TEMP", "."), "_usd_skel_dummy.png"))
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


