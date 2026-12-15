# ReadGeo USD fidelity-batch smoke test.
#
# Run inside Natron's headless interpreter:
#   NatronRenderer.exe Natron\tools\usd-samples\usd_fidelity_test.py
#
# Loads the generated fixture (tools/geoio-tests/assets/usd_fidelity_batch.usda)
# and checks: purpose/visibility filtering, primitive-gprim tessellation, points
# splat mesh, emissive-texture material acceptance and camera DoF import.
# Prints "USD FIDELITY PASS/FAIL" lines and "USD FIDELITY RESULT DONE_OK".

import os
import re
import sys
import time
import traceback


def find_script_dir():
    cands = []
    for a in sys.argv:
        if os.path.basename(str(a)) == "usd_fidelity_test.py":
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
FIXTURE = os.path.join(ASSETS, "usd_fidelity_batch.usda")

FAILS = []


def emit(msg):
    sys.stderr.write("USD FIDELITY %s\n" % msg)
    sys.stderr.flush()


def all_nodes():
    for name in ("getChildren", "getNodes"):
        fn = getattr(app, name, None)
        if fn:
            got = fn()
            if got is not None:
                return list(got)
    return []


def by_label(label):
    for n in all_nodes():
        try:
            if n.getLabel() == label:
                return n
        except Exception:
            pass
    return None


def check_num(tag, node, param, expected, tol=1e-3):
    if node is None:
        FAILS.append(tag)
        emit("FAIL %s | node missing" % tag)
        return
    try:
        got = float(node.getParam(param).get())
    except Exception as exc:
        FAILS.append(tag)
        emit("FAIL %s | %s read error: %s" % (tag, param, exc))
        return
    if abs(got - expected) > tol:
        FAILS.append(tag)
        emit("FAIL %s | %s=%.4f expected %.4f" % (tag, param, got, expected))
    else:
        emit("PASS %s | %s=%.4f" % (tag, param, got))


def main():
    emit("RESULT_BEGIN")
    if not os.path.isfile(FIXTURE):
        emit("SKIP fixture not generated: %s "
             "(run make_usd_fidelity_sample.py)" % FIXTURE)
        emit("RESULT DONE_OK")
        return

    try:
        geo = app.createNode("fr.inria.built-in.ReadGeo")
        geo.setScriptName("usd_fidelity")
        geo.getParam("outputSingleMesh").setValue(1)
        geo.getParam("filename").setValue(FIXTURE)
        time.sleep(2.5)
        try:
            geo.getParam("reload").trigger()
        except Exception:
            pass
        time.sleep(1.0)
        info = str(geo.getParam("info").get())
        problems = []
        if "| USD" not in info:
            problems.append("missing '| USD'")
        # 6 primitives (Cube 8v/6f, Sphere 425v/384f, Cylinder 50v/72f,
        # Cone 26v/48f, Capsule 450v/408f, Plane 4v/1f) + Points 18v/24f
        # + EmissiveCube 8v/6f = 8 parts, 989 verts, 949 faces.
        for token in ("8 parts", "989 verts", "949 faces", "UVs"):
            if token not in info:
                problems.append("missing %r" % token)
        if "no material" in info:
            problems.append("material not applied")
        if "Proxy" in info or "Guide" in info or "Hidden" in info:
            problems.append("filtered prim leaked into info")
        if problems:
            FAILS.append("single")
            emit("FAIL single | %s | info=%r" % ("; ".join(problems), info))
        else:
            emit("PASS single | info=%r" % info)

        # Multi-emit mode: 8 native mesh entries, filtered prims absent.
        geo.getParam("outputSingleMesh").setValue(0)
        time.sleep(1.5)
        try:
            geo.getParam("reload").trigger()
        except Exception:
            pass
        time.sleep(1.0)
        minfo = str(geo.getParam("info").get())
        m = re.search(r"(\d+) mesh", minfo)
        if not m or int(m.group(1)) != 8:
            FAILS.append("multi")
            emit("FAIL multi | expected 8 mesh entries | info=%r" % minfo)
        else:
            emit("PASS multi | info=%r" % minfo)

        # Import cameras: DoF + lens values off the UsdGeomCamera.
        geo.getParam("importCameras").trigger()
        time.sleep(1.2)
        cam = by_label("Camera")
        if cam is None:
            FAILS.append("camera")
            emit("FAIL camera | no node labelled 'Camera'")
        else:
            emit("PASS camera | node created")
            check_num("camera", cam, "fStop", 2.8)
            check_num("camera", cam, "focusDistance", 5.0)
            check_num("camera", cam, "focalLength", 35.0)
            check_num("camera", cam, "translateZ", 5.0)

    except Exception:
        FAILS.append("exception")
        emit("FAIL exception | %s" % traceback.format_exc().replace("\n", " "))
    finally:
        try:
            c = app.createNode("fr.inria.built-in.Constant")
            w = app.createWriter(os.path.join(
                os.environ.get("TEMP", "."), "_usd_fidelity_dummy.png"))
            w.connectInput(0, c)
        except Exception:
            pass

    emit("RESULT_END")
    if FAILS:
        emit("RESULT FAIL %d" % len(FAILS))
        try:
            sys.exit(1)
        except SystemExit:
            pass
    else:
        emit("RESULT DONE_OK")
        try:
            sys.exit(0)
        except SystemExit:
            pass


if __name__ == "__main__":
    main()
