# GeomSubset multi-material split test (native helper archive).
#
# Run inside Natron's headless interpreter:
#   Natron-install\Renderer\NatronRenderer.exe \
#       Natron\tools\usd-samples\usd_subset_test.py
#
# Fixture: usd_subset_cube.usda (8 verts / 6 quad faces) split into two
# `familyName=materialBind` GeomSubsets (2 red faces, 4 blue faces). The
# native helper must emit one mesh entry per subset, sharing the point buffer,
# grouped under the mesh prim, with the subset's bound material.
#
# Prints "SUBSET PASS/FAIL" lines and "SUBSET RESULT DONE_OK" on success.

import glob
import json
import os
import struct
import sys
import time

MAGIC = b"USDARC1\n"
FAILS = []


def emit(msg):
    sys.stderr.write("SUBSET %s\n" % msg)
    sys.stderr.flush()


def find_script_dir():
    cands = []
    for a in sys.argv:
        if os.path.basename(str(a)) == "usd_subset_test.py":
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
FIXTURE = os.path.join(ASSETS, "usd_subset_cube.usda")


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
    geo.setScriptName("subset_" + tag)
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


def main():
    emit("RESULT_BEGIN")
    if not os.path.isfile(FIXTURE):
        fail("fixture missing: %s" % FIXTURE)
        emit("RESULT FAILED 1")
        sys.exit(1)

    geo, info = load_geo(FIXTURE, "multi", False)
    if "| USD" not in info:
        fail("multi parse failed: %r" % info)
        emit("RESULT FAILED 1")
        sys.exit(1)
    if "2 mesh" not in info:
        fail("multi info lacks 2 mesh entries: %r" % info)

    found = newest_archive(
        lambda s: s.replace("\\", "/").endswith("usd_subset_cube.usda"))
    if not found:
        fail("no archive found")
        emit("RESULT FAILED 1")
        sys.exit(1)
    archive, manifest, base, _ = found
    gen = manifest.get("generator") or {}
    version = str(gen.get("version", "")) if isinstance(gen, dict) else ""
    if not (version.startswith("0.5") or version.startswith("0.6") or version.startswith("0.7") or version.startswith("0.8")):
        fail("generator %r (expected >= 0.5)" % version)

    nodes = manifest.get("nodes") or []
    meshes = manifest.get("meshes") or []
    mats = manifest.get("materials") or []

    if len(meshes) != 2:
        fail("expected 2 mesh entries, got %d" % len(meshes))
    mesh_nodes = [n for n in nodes if n.get("isMesh")]
    if len(mesh_nodes) != 2:
        fail("expected 2 mesh nodes, got %d" % len(mesh_nodes))
    if not any((not n.get("isMesh")) and str(n.get("path", "")).endswith("/Cube")
               for n in nodes):
        fail("no plain group node for the parent mesh prim")

    names = sorted(str(n.get("name", "")) for n in mesh_nodes)
    if names != ["BlueFaces", "RedFaces"]:
        fail("subset node names %r != ['BlueFaces', 'RedFaces']" % names)

    if len(meshes) == 2:
        m0, m1 = meshes
        for m in meshes:
            if m.get("numVertices") != 8:
                fail("entry has %d verts != 8 (points must be shared)"
                     % m.get("numVertices"))
        offs = {(m["vertices"]["offset"], m["vertices"]["count"]) for m in meshes}
        if len(offs) != 1:
            fail("subset entries do not share the point buffer: %r" % (offs,))
        faces = sorted([m0.get("numFaces", 0), m1.get("numFaces", 0)])
        if faces != [2, 4]:
            fail("subset face counts %r != [2, 4]" % (faces,))

        def face_tuples(m):
            cnt = m.get("faceCounts") or {}
            ind = m.get("faceIndices") or {}
            n_f = int(cnt.get("count", 0))
            n_i = int(ind.get("count", 0))
            with open(archive, "rb") as f:
                f.seek(base + cnt["offset"])
                counts = struct.unpack("<%di" % n_f, f.read(n_f * 4))
                f.seek(base + ind["offset"])
                idx = struct.unpack("<%di" % n_i, f.read(n_i * 4))
            if sum(counts) != n_i:
                raise RuntimeError("faceCounts/faceIndices mismatch")
            out = []
            off = 0
            for c in counts:
                face = idx[off:off + c]
                off += c
                # canonical rotation so the same face compares equal
                best = face
                for r in range(len(face)):
                    cand = face[r:] + face[:r]
                    if cand < best:
                        best = cand
                out.append(tuple(best))
            return out

        try:
            f0 = face_tuples(meshes[0])
            f1 = face_tuples(meshes[1])
            if len(set(f0) & set(f1)) != 0:
                fail("subset faces overlap (duplicate face tuple)")
            if len(set(f0) | set(f1)) != 6:
                fail("subsets do not cover 6 distinct faces: %d"
                     % len(set(f0) | set(f1)))
            red = {(0, 1, 2, 3), (4, 5, 6, 7)}
            for t in f0:
                if tuple(sorted(t)) not in red:
                    fail("red entry contains a non-red face %r" % (t,))
        except Exception as exc:
            fail("face read failed: %s" % exc)

        mat_idx = sorted([m0.get("material", -1), m1.get("material", -1)])
        if mat_idx[0] < 0 or mat_idx[0] == mat_idx[1]:
            fail("expected two distinct material indices, got %r" % (mat_idx,))
        elif mat_idx[1] >= len(mats):
            fail("material index out of range")
        else:
            names_m = sorted(str(mats[i].get("name", "")) for i in mat_idx)
            if names_m != ["Blue", "Red"]:
                fail("subset materials %r != ['Blue', 'Red']" % names_m)
            for i in mat_idx:
                bc = mats[i].get("baseColor") or []
                if len(bc) != 3:
                    fail("material %r has no baseColor" % mats[i].get("name"))

    # Merged single-mesh mode must still produce geometry.
    geo, info1 = load_geo(FIXTURE, "single", True)
    if "| USD" not in info1:
        fail("single-mesh parse failed: %r" % info1)

    try:
        c = app.createNode("fr.inria.built-in.Constant")
        w = app.createWriter(os.path.join(
            os.environ.get("TEMP", "."), "_usd_subset_dummy.png"))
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



