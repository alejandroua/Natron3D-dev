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


def _kill_blender_leftovers():
    try:
        ps = ("Get-CimInstance Win32_Process -Filter \"Name='blender.exe'\" | "
              "ForEach-Object { \"$($_.ProcessId)|$($_.CommandLine)\" }")
        procs = subprocess.run(["powershell", "-NoProfile", "-Command", ps],
                               capture_output=True, timeout=30)
        for line in (procs.stdout or b"").decode(errors="replace").splitlines():
            if "natron_livelink_startup" in line:
                pid = line.split("|")[0].strip()
                if pid.isdigit():
                    subprocess.run(["taskkill", "/PID", pid, "/T", "/F"],
                                   capture_output=True, timeout=15)
                    print("[e2e-addon] killed leftover blender %s" % pid)
    except Exception:
        pass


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

    _kill_blender_leftovers()

    log_path = os.path.join(HERE, "results", "e2e_addon.log")
    os.makedirs(os.path.dirname(log_path), exist_ok=True)

    env = dict(os.environ)
    env["E2E_DURATION"] = str(args.duration)
    env["E2E_BIT_DEPTH"] = args.bit_depth
    out_exr = os.path.join(HERE, "results", "e2e_addon.####.exr")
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

    # teardown: kill the REAL Blender(s) by command line — the recorded pid
    # can be a transient launcher while the streaming process is another pid
    ps = ("Get-CimInstance Win32_Process -Filter \"Name='blender.exe'\" | "
          "ForEach-Object { \"$($_.ProcessId)|$($_.CommandLine)\" }")
    try:
        procs = subprocess.run(["powershell", "-NoProfile", "-Command", ps],
                               capture_output=True, timeout=30)
        for line in (procs.stdout or b"").decode(errors="replace").splitlines():
            if "natron_livelink_startup" in line:
                pid = line.split("|")[0].strip()
                if pid.isdigit():
                    subprocess.run(["taskkill", "/PID", pid, "/T", "/F"],
                                   capture_output=True, timeout=15)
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
    # verdict comes from the log's E2E lines, not the exit code. For float
    # depths the precision evidence is the addon's own writer-independent
    # frame stats (E2E PRECISION line) — this build's WriteEXR produces
    # files that don't round-trip through a naive parser (see M3-FINDINGS).
    ok = ("E2E RESULT: OK" in out and "E2E STREAM: OK" in out
          and "E2E TIMELINE: OK" in out and "E2E SEEK: OK" in out
          and (args.bit_depth == "RGBA8" or "E2E PRECISION: OK" in out))

    print("[e2e-addon] %s (renderer rc=%s, log: %s)" % ("PASS" if ok else "FAIL", rc, log_path))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
