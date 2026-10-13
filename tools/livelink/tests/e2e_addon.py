# T-3 lite — full autonomous addon e2e:
#   1. launch NatronRenderer headless with the LiveLink node (pumping loop)
#   2. launch Blender via bl_session.py (addon auto-connects + auto-scrubs)
#   3. assert pixels stream + timeline syncs
#   4. teardown both processes
#
# Usage: python e2e_addon.py --duration 40
# Needs the staged install (Natron-install/) and a Blender install.

import argparse
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
RENDERER = os.path.join(HERE, "..", "..", "..", "..", "Natron-install", "Renderer", "NatronRenderer.exe")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--duration", type=float, default=40.0)
    ap.add_argument("--bit-depth", default="RGBA8",
                    choices=["RGBA8", "RGBA16F", "RGBA32F"])
    ap.add_argument("--blender-path", default="")
    ap.add_argument("--no-install", action="store_true")
    args = ap.parse_args()

    renderer = os.path.abspath(RENDERER)
    if not os.path.isfile(renderer):
        raise SystemExit("NatronRenderer not found: %s (run build.cmd 06-install)" % renderer)

    log_path = os.path.join(HERE, "results", "e2e_addon.log")
    os.makedirs(os.path.dirname(log_path), exist_ok=True)

    env = dict(os.environ)
    env["E2E_DURATION"] = str(args.duration)
    env["E2E_BIT_DEPTH"] = args.bit_depth
    out_exr = os.path.join(HERE, "results", "e2e_addon.777.exr")
    if args.bit_depth != "RGBA8":
        env["E2E_OUT"] = out_exr

    print("[e2e-addon] launching NatronRenderer (headless node)...")
    natron = subprocess.Popen(
        [renderer, os.path.join(HERE, "e2e_addon_natron.py")],
        cwd=os.path.abspath(os.path.join(HERE, "..", "..", "..", "..")),
        stdout=open(log_path, "wb"),
        stderr=subprocess.STDOUT,
        env=env)

    time.sleep(2.0)   # let the node come up before Blender connects

    print("[e2e-addon] launching Blender via bl_session.py...")
    bl_args = [sys.executable, os.path.join(HERE, "bl_session.py"),
               "--duration", str(args.duration + 15),
               "--auto-scrub", "--bit-depth", args.bit_depth,
               "--results-dir", os.path.join(HERE, "results")]
    if args.bit_depth != "RGBA8":
        bl_args += ["--gradient"]
    if args.blender_path:
        bl_args += ["--blender-path", args.blender_path]
    if args.no_install:
        bl_args += ["--no-install"]
    blender = subprocess.Popen(bl_args, cwd=HERE)

    # wait for NatronRenderer to finish (the script exits after the assertions)
    t0 = time.time()
    while natron.poll() is None and time.time() - t0 < args.duration + 90:
        time.sleep(1.0)

    # teardown: kill the REAL Blender (by PID tree — killing the bl_session
    # wrapper would orphan blender.exe, whose addon keeps heartbeating and
    # pollutes the next run's session registry with zombie sessions)
    pid_file = os.path.join(HERE, "results", "blender.pid")
    if os.path.isfile(pid_file):
        try:
            with open(pid_file) as f:
                subprocess.run(["taskkill", "/PID", f.read().strip(), "/T", "/F"],
                               capture_output=True, timeout=15)
            os.remove(pid_file)
        except Exception:
            pass
    try:
        blender.terminate()
    except Exception:
        pass
    time.sleep(2.0)
    if natron.poll() is None:
        natron.terminate()

    rc = natron.returncode if natron.poll() is not None else 1
    out = open(log_path, "r", errors="replace").read()
    for line in out.splitlines():
        if "E2E" in line:
            print(line)
    # NOTE: NatronRenderer has a pre-existing exit-time teardown crash
    # (0xC0000005 after the script finishes — observed since M1), so the
    # verdict comes from the log's E2E lines, not the exit code.
    ok = ("E2E RESULT: OK" in out and "E2E STREAM: OK" in out
          and "E2E TIMELINE: OK" in out and "E2E SEEK: OK" in out)

    # M3-2: for float depths, verify the rendered EXR round-trips HDR +
    # sub-8-bit precision (8-bit display path clamps at 1.0 and <=256 steps)
    if ok and args.bit_depth != "RGBA8":
        vh = subprocess.run(
            [sys.executable, os.path.join(HERE, "verify_hdr.py"), out_exr],
            capture_output=True, timeout=120)
        vh_out = (vh.stdout or b"").decode(errors="replace")
        print(vh_out.strip())
        ok = vh.returncode == 0 and "E2E HDR: OK" in vh_out

    print("[e2e-addon] %s (renderer rc=%s, log: %s)" % ("PASS" if ok else "FAIL", rc, log_path))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
