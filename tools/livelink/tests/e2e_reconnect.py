# M3-3 reconnect e2e — host harness.
#
#   1. launch NatronRenderer with e2e_reconnect_natron.py
#   2. launch Blender A (bl_session); wait until the renderer reports streaming
#   3. hard-kill Blender A (PID tree); signal "killed"
#   4. launch Blender B; signal "blender_b_up"
#   5. read the renderer's verdict
#
# Verifies: hold-last-frame on sender death + automatic re-attach to a new
# session (the node's sender-heartbeat detection).

import argparse
import json
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
RENDERER = os.path.join(HERE, "..", "..", "..", "..", "Natron-install",
                        "Renderer", "NatronRenderer.exe")
PHASE_FILE = os.path.join(HERE, "results", "e2e_reconnect.json")


def _set_phase(phase):
    os.makedirs(os.path.dirname(PHASE_FILE), exist_ok=True)
    tmp = PHASE_FILE + ".tmp"
    with open(tmp, "w") as f:
        json.dump({"phase": phase}, f)
    os.replace(tmp, PHASE_FILE)


def _read_phase():
    try:
        with open(PHASE_FILE) as f:
            return json.load(f).get("phase", "")
    except Exception:
        return ""


def _kill_pid_tree(pid):
    subprocess.run(["taskkill", "/PID", str(pid), "/T", "/F"],
                   capture_output=True, timeout=15)


def _kill_streaming_blenders():
    """Kill every blender.exe whose command line carries our startup script.

    Killing bl_session's Popen pid is NOT reliable: this Blender install
    spawns helper processes and the pid we recorded can be a transient
    launcher while the real streaming process is a child with a different
    pid. The streaming process always carries
    '--python ...natron_livelink_startup.py' on its command line.
    """
    ps = ("Get-CimInstance Win32_Process -Filter \"Name='blender.exe'\" | "
          "ForEach-Object { \"$($_.ProcessId)|$($_.CommandLine)\" }")
    try:
        procs = subprocess.run(["powershell", "-NoProfile", "-Command", ps],
                               capture_output=True, timeout=30)
    except Exception:
        return 0
    n = 0
    for line in (procs.stdout or b"").decode(errors="replace").splitlines():
        if "natron_livelink_startup" in line:
            pid = line.split("|")[0].strip()
            if pid.isdigit():
                _kill_pid_tree(pid)
                n += 1
    return n


def _cleanup_leftovers():
    """Kill leftover test processes from a previous (possibly crashed) run:
    they compete for the session registry and corrupt results."""
    try:
        ps = ("Get-CimInstance Win32_Process -Filter \"Name='blender.exe'\" | "
              "ForEach-Object { \"$($_.ProcessId)|$($_.CommandLine)\" }")
        procs = subprocess.run(["powershell", "-NoProfile", "-Command", ps],
                               capture_output=True, timeout=30)
        for line in (procs.stdout or b"").decode(errors="replace").splitlines():
            if "natron_livelink_startup" in line:
                pid = line.split("|")[0].strip()
                if pid.isdigit():
                    _kill_pid_tree(pid)
                    print("[cleanup] killed leftover blender %s" % pid)
    except Exception:
        pass


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--no-install", action="store_true")
    args = ap.parse_args()

    _cleanup_leftovers()
    renderer = os.path.abspath(RENDERER)
    if not os.path.isfile(renderer):
        raise SystemExit("NatronRenderer not found (run build.cmd 06-install)")

    log_path = os.path.join(HERE, "results", "e2e_reconnect.log")
    os.makedirs(os.path.dirname(log_path), exist_ok=True)
    try:
        os.remove(PHASE_FILE)
    except OSError:
        pass

    env = dict(os.environ)
    print("[reconnect] launching NatronRenderer…")
    natron = subprocess.Popen(
        [renderer, os.path.join(HERE, "e2e_reconnect_natron.py")],
        cwd=os.path.abspath(os.path.join(HERE, "..", "..", "..", "..")),
        stdout=open(log_path, "wb"), stderr=subprocess.STDOUT, env=env)

    def bl_launch():
        bl_args = [sys.executable, os.path.join(HERE, "bl_session.py"),
                   "--duration", "120", "--auto-scrub",
                   "--results-dir", os.path.join(HERE, "results")]
        if args.no_install:
            bl_args += ["--no-install"]
        return subprocess.Popen(bl_args, cwd=HERE)

    # --- Blender A ---
    print("[reconnect] launching Blender A…")
    blA = bl_launch()
    pidA = None
    pid_file = os.path.join(HERE, "results", "blender.pid")
    t0 = time.time()
    while time.time() - t0 < 30 and not pidA:
        try:
            with open(pid_file) as f:
                pidA = int(f.read().strip())
        except Exception:
            time.sleep(0.5)

    # wait for the renderer's "streaming" phase
    t0 = time.time()
    while time.time() - t0 < 90 and _read_phase() != "streaming":
        if natron.poll() is not None:
            break
        time.sleep(1.0)

    # --- kill Blender A (by command line: the recorded pid can be a
    # transient launcher — the real streaming process is another pid) ---
    print("[reconnect] killing Blender A…")
    n_killed = _kill_streaming_blenders()
    print("[reconnect] killed %d streaming blender process(es)" % n_killed)
    _set_phase("killed")
    time.sleep(3.0)

    # --- Blender B ---
    print("[reconnect] launching Blender B…")
    blB = bl_launch()
    # signal B-up only when a FRESH session appears (heartbeat after the
    # kill) — a fixed delay races with B's boot: if B starts streaming before
    # the renderer's hold window closes, the hold assertion is meaningless
    kill_ms = int(time.time() * 1000)
    reg = os.path.expanduser("~/.Natron/livelink/sessions.json")
    t0 = time.time()
    b_up = False
    while time.time() - t0 < 60:
        try:
            with open(reg) as f:
                for s in json.load(f).get("sessions", []):
                    if int(s.get("last_heartbeat_ms", 0)) > kill_ms:
                        b_up = True
        except Exception:
            pass
        if b_up:
            break
        time.sleep(1.0)
    print("[reconnect] blender B session visible: %s" % b_up)
    _set_phase("blender_b_up")

    # wait for the renderer to finish
    t0 = time.time()
    while natron.poll() is None and time.time() - t0 < 150:
        time.sleep(1.0)

    for p in (blA, blB):
        try:
            p.terminate()
        except Exception:
            pass
    _kill_streaming_blenders()
    time.sleep(2.0)
    if natron.poll() is None:
        natron.terminate()

    out = open(log_path, "r", errors="replace").read()
    for line in out.splitlines():
        if "E2E" in line:
            print(line)
    ok = "E2E RESULT: OK" in out and "E2E RESUME: OK" in out and "E2E HOLD: OK" in out
    print("[reconnect] %s (log: %s)" % ("PASS" if ok else "FAIL", log_path))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
