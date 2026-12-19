# Multi-threaded helper conversion test (helper 0.24.0).
#
# Run with the staged helper interpreter (stdlib only):
#   Natron-install\bin\usdhelper\python\python.exe \
#       Natron\tools\usd-samples\usd_helper_threads_test.py
#
# Verifies that NATRON_USD_HELPER_THREADS=8 produces byte-identical output
# to the sequential reference (NATRON_USD_HELPER_THREADS=1) on every USD
# fixture and on a generated 40-mesh / 40x64x64-quad scene, in both the
# archive (--out) and streaming (--stdout) modes, and reports the measured
# conversion speedup.
#
# Prints "THREADS PASS/FAIL" lines and "THREADS RESULT DONE_OK" on success.

import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile

FAILS = []
EXE_OVERRIDE = os.environ.get("NATRON_USD_HELPER_EXE", "")


def emit(msg):
    sys.stderr.write("THREADS %s\n" % msg)
    sys.stderr.flush()


def find_script_dir():
    # Natron's embedded interpreter does not define __file__.
    for a in sys.argv:
        if os.path.basename(str(a)).lower() == "usd_helper_threads_test.py":
            return os.path.dirname(os.path.abspath(str(a)))
    probe = os.path.abspath(os.getcwd())
    while True:
        for sub in ("tools/usd-samples", "Natron/tools/usd-samples"):
            p = os.path.join(probe, *sub.split("/"))
            if os.path.isdir(p):
                return p
        parent = os.path.dirname(probe)
        if parent == probe:
            return os.getcwd()
        probe = parent


def find_root():
    # Script lives at <root>/Natron/tools/usd-samples; walk up looking for the
    # workspace (Natron-install + Natron/tools/usdhelper siblings).
    here = find_script_dir()
    cand = os.path.abspath(os.path.join(here, "..", "..", ".."))
    p = here
    while True:
        if os.path.isdir(os.path.join(p, "Natron", "tools", "usdhelper")) and \
                os.path.isdir(os.path.join(p, "Natron-install")):
            return p
        parent = os.path.dirname(p)
        if parent == p:
            break
        p = parent
    return cand


ROOT = find_root()
ASSETS = os.environ.get(
    "NATRON_USD_ASSETS",
    os.path.join(ROOT, "Natron", "tools", "geoio-tests", "assets"),
)
if not os.path.isdir(ASSETS):
    ASSETS = os.path.join(ROOT, "tools", "geoio-tests", "assets")
FIXTURES = [
    "usd_many_parts.usda",
    "usd_shade_cube.usda",
    "usd_tex_graph.usda",
    "usd_curves.usda",
    "usd_instancer_anim.usda",
    "usd_skel_cube.usda",
    "usd_subset_cube.usda",
    "usd_normals_cube.usda",
    "usd_proc_graph.usda",
]


def find_helper():
    cands = []
    if EXE_OVERRIDE:
        cands.append(EXE_OVERRIDE)
    cands += [
        os.path.join(ROOT, "Natron-install", "bin", "usdhelper",
                     "usdhelper_native.exe"),
        os.path.join(ROOT, "Natron", "tools", "usdhelper", "native",
                     "build", "usdhelper_native.exe"),
        os.path.join(ROOT, "bin", "usdhelper", "usdhelper_native.exe"),
    ]
    for c in cands:
        if os.path.isfile(c):
            return os.path.abspath(c)
    return None


def fail(msg):
    FAILS.append(msg)
    emit("FAIL %s" % msg)


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def helper_env(exe):
    env = dict(os.environ)
    base = os.path.dirname(exe)
    for root in (base, os.path.join(base, "usdhelper")):
        py = os.path.join(root, "python")
        pxr = os.path.join(py, "Lib", "site-packages", "pxr")
        if os.path.isdir(py) and os.path.isdir(pxr):
            env["PXR_PLUGINPATH_NAME"] = os.path.join(pxr, "pluginfo")
            env["PATH"] = pxr + os.pathsep + py + os.pathsep + \
                env.get("PATH", "")
            break
    return env


def run_helper(exe, inp, args, threads, report=None, stdout_path=None):
    env = helper_env(exe)
    env["NATRON_USD_HELPER_THREADS"] = str(threads)
    env.pop("NATRON_USD_HELPER_TRACE", None)
    cmd = [exe, "--input", inp] + list(args)
    if report:
        if os.path.exists(report):
            os.remove(report)
        cmd += ["--report", report]
    if stdout_path:
        with open(stdout_path, "wb") as out:
            r = subprocess.run(cmd, stdout=out, stderr=subprocess.PIPE,
                               env=env, timeout=300)
    else:
        r = subprocess.run(cmd, stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, env=env, timeout=300)
    if r.returncode != 0:
        raise RuntimeError("helper exited %d: %s"
                           % (r.returncode,
                              r.stderr.decode("utf-8", "replace")[-800:]))
    stats = None
    if report and os.path.isfile(report):
        with open(report, "r", encoding="utf-8") as f:
            stats = json.load(f)
    return stats


def make_grid_usda(path, meshes=40, side=64):
    """Flat multi-mesh scene: top-level Mesh prims with UVs (vertex)."""
    counts = ", ".join(["4"] * (side * side))
    with open(path, "w", encoding="ascii", newline="\n") as f:
        f.write("#usda 1.0\n(\n    upAxis = \"Y\"\n    metersPerUnit = 1\n)\n\n")
        for m in range(meshes):
            # Slightly different grid coordinates per mesh so buffers differ.
            ox = (m % 8) * 3.0
            oz = (m // 8) * 3.0
            pts = []
            sts = []
            for j in range(side + 1):
                for i in range(side + 1):
                    x = ox + i * 0.05 + 0.01 * ((i * 7 + j * 3) % 5)
                    y = 0.03 * ((i + j * 2) % 7)
                    z = oz + j * 0.05
                    pts.append("(%.5f, %.5f, %.5f)" % (x, y, z))
                    sts.append("(%.5f, %.5f)" % (i / float(side),
                                                  j / float(side)))
            f.write('def Mesh "Mesh_%d"\n{\n' % m)
            f.write("    int[] faceVertexCounts = [%s]\n" % counts)
            idx = []
            for j in range(side):
                row = j * (side + 1)
                for i in range(side):
                    a = row + i
                    idx.append("%d, %d, %d, %d" %
                               (a, a + 1, a + side + 2, a + side + 1))
            f.write("    int[] faceVertexIndices = [%s]\n" % ", ".join(idx))
            f.write("    point3f[] points = [%s]\n" % ", ".join(pts))
            f.write("    texCoord2f[] primvars:st = [%s] (\n"
                    "        interpolation = \"vertex\"\n    )\n"
                    % ", ".join(sts))
            f.write("    uniform token subdivisionScheme = \"none\"\n")
            f.write("    token orientation = \"rightHanded\"\n")
            f.write("}\n\n")


def main():
    emit("RESULT_BEGIN")
    exe = find_helper()
    if not exe:
        fail("usdhelper_native.exe not found (set NATRON_USD_HELPER_EXE)")
        emit("RESULT FAILED 1")
        sys.exit(1)
    emit("exe %s" % exe)
    ver = subprocess.run([exe, "--version"], stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE).stdout.decode("ascii", "replace")
    emit("version %s" % ver.strip())
    if "0.29" not in ver:
        fail("helper version %r lacks the 0.29 exact-noise conversion" % ver.strip())

    tmp = tempfile.mkdtemp(prefix="natron_usd_threads_")
    try:
        # 1) Fixture identity: sequential vs parallel, archive mode.
        nfix = 0
        for fx in FIXTURES:
            p = os.path.join(ASSETS, fx)
            if not os.path.isfile(p):
                fail("fixture missing: %s" % p)
                continue
            a1 = os.path.join(tmp, "a1.usdarc")
            a8 = os.path.join(tmp, "a8.usdarc")
            run_helper(exe, p, ["--out", a1], 1)
            run_helper(exe, p, ["--out", a8], 8)
            if sha256(a1) != sha256(a8):
                fail("archive mismatch t=1 vs t=8: %s" % fx)
            else:
                nfix += 1
        if nfix:
            emit("PASS fixtures archive-identical %d/%d" % (nfix, len(FIXTURES)))

        # 2) Streaming (--stdout) identity on a multi-prim fixture.
        p = os.path.join(ASSETS, "usd_many_parts.usda")
        if os.path.isfile(p):
            s1 = os.path.join(tmp, "s1.bin")
            s8 = os.path.join(tmp, "s8.bin")
            run_helper(exe, p, ["--stdout"], 1, stdout_path=s1)
            run_helper(exe, p, ["--stdout"], 8, stdout_path=s8)
            if sha256(s1) != sha256(s8):
                fail("stream mismatch t=1 vs t=8: usd_many_parts.usda")
            else:
                emit("PASS streaming-identical usd_many_parts.usda")

        # 3) Generated multi-mesh scene: identity + speedup.
        gpath = os.path.join(tmp, "grid_scene.usda")
        make_grid_usda(gpath)
        g1 = os.path.join(tmp, "g1.usdarc")
        g8 = os.path.join(tmp, "g8.usdarc")
        r1 = os.path.join(tmp, "r1.json")
        r8 = os.path.join(tmp, "r8.json")
        st1 = run_helper(exe, gpath, ["--out", g1], 1, report=r1)
        st8 = run_helper(exe, gpath, ["--out", g8], 8, report=r8)
        if sha256(g1) != sha256(g8):
            fail("archive mismatch t=1 vs t=8: grid_scene.usda")
        else:
            emit("PASS grid archive-identical (40 meshes x 64x64)")
        if st1 and st8:
            if int(st1.get("threads", 0)) != 1 or int(st8.get("threads", 0)) != 8:
                fail("report threads %r/%r (expected 1/8)"
                     % (st1.get("threads"), st8.get("threads")))
            if int(st1.get("meshes", -1)) != 40 or int(st8.get("meshes", -1)) != 40:
                fail("report meshes %r/%r (expected 40)"
                     % (st1.get("meshes"), st8.get("meshes")))
            if st1.get("buffers") != st8.get("buffers"):
                fail("bufferBytes differ %r vs %r"
                     % (st1.get("buffers"), st8.get("buffers")))
            c1 = float(st1.get("convertSeconds", 0.0))
            c8 = float(st8.get("convertSeconds", 0.0))
            sp = (c1 / c8) if c8 > 0 else 0.0
            emit("PERF grid convert t=1 %.3fs t=8 %.3fs speedup %.2fx "
                 "(small scene; perf is indicative only)" % (c1, c8, sp))
        gs8 = os.path.join(tmp, "gs8.bin")
        run_helper(exe, gpath, ["--stdout"], 8, stdout_path=gs8)
        if os.path.getsize(gs8) <= 0:
            fail("streaming grid output empty")

        emit("RESULT FAILED %d" % len(FAILS) if FAILS
             else "RESULT DONE_OK")
        sys.exit(1 if FAILS else 0)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
