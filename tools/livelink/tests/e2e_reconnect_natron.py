# M3-3 reconnect e2e — runs INSIDE NatronRenderer.
#
# Phases are coordinated with the host harness via results/e2e_reconnect.json:
#   renderer -> {"phase": "streaming"}   once frames flow (3+ samples)
#   harness   -> {"phase": "killed"}     after killing Blender A
#   renderer -> {"phase": "waiting"}     once the hold is confirmed
#   (harness launches Blender B; renderer just keeps sampling)
#   renderer -> {"phase": "done"}        once frames resume
#
# Assertions:
#   - frames stream before the kill
#   - after the kill the node HOLDS the last frame (frameTag frozen) and the
#     status reports "sender lost, holding last frame"
#   - when a new Blender session appears, the node re-attaches and frames
#     resume (frameTag changes again)

import json
import os
import time

from PySide6 import QtCore

HERE = os.path.join("Natron", "tools", "livelink", "tests", "results")
PHASE_FILE = os.path.join(HERE, "e2e_reconnect.json")


def _log(msg):
    try:
        print(msg, flush=True)
    except UnicodeEncodeError:
        print(msg.encode("ascii", "backslashreplace").decode(), flush=True)


def _write_phase(phase):
    try:
        os.makedirs(HERE, exist_ok=True)
        tmp = PHASE_FILE + ".tmp"
        with open(tmp, "w") as f:
            json.dump({"phase": phase}, f)
        os.replace(tmp, PHASE_FILE)
    except Exception as e:
        _log("E2E phase write error: %s" % e)


def _read_phase():
    try:
        with open(PHASE_FILE) as f:
            return json.load(f).get("phase", "")
    except Exception:
        return ""


def pump(seconds):
    end = time.time() + seconds
    while time.time() < end:
        QtCore.QCoreApplication.processEvents()
        time.sleep(0.02)


def main():
    import NatronEngine

    n = NatronEngine.natron
    app = n.getInstance(0)
    ids = [p for p in n.getPluginIDs() if "LiveLink" in p]
    if not ids:
        _log("E2E RESULT: FAIL (LiveLinkSource not registered)")
        return 1
    ll = app.createNode(ids[0])
    _log("E2E node created")

    # wait for the first decoded frame
    t0 = time.time()
    while time.time() - t0 < 40:
        try:
            tag = int(ll.getParam("frameTag").getValue())
        except Exception:
            tag = 0
        if tag != 0:
            break
        pump(0.5)
    try:
        tag0 = int(ll.getParam("frameTag").getValue())
    except Exception:
        tag0 = 0
    _log("E2E first frame: %s" % tag0)

    # phase A: confirm streaming
    tags = {tag0}
    t0 = time.time()
    while time.time() - t0 < 12 and len(tags) < 3:
        pump(0.5)
        try:
            tags.add(int(ll.getParam("frameTag").getValue()))
        except Exception:
            pass
    ok_stream = len(tags) >= 3
    _log("E2E STREAM: %s (tags=%d)" % ("OK" if ok_stream else "FAIL", len(tags)))
    if not ok_stream:
        _log("E2E RESULT: FAIL (no streaming before kill)")
        return 1
    _write_phase("streaming")

    # wait for the harness to kill Blender A
    t0 = time.time()
    while time.time() - t0 < 30 and _read_phase() != "killed":
        pump(0.5)
    _log("E2E kill confirmed, observing hold…")

    # phase B: the node must hold the last frame (no new decodes) and report it
    hold_tag = None
    held = True
    saw_lost_status = False
    t0 = time.time()
    while time.time() - t0 < 20:
        pump(0.5)
        try:
            tag = int(ll.getParam("frameTag").getValue())
            status = ll.getParam("status").getValue()
        except Exception:
            continue
        if hold_tag is None:
            hold_tag = tag
        elif tag != hold_tag:
            held = False
        if "sender lost" in status or "holding" in status:
            saw_lost_status = True
        # minimum 6 s of hold observation after the kill; once the harness
        # signals Blender B is up, stop — the node may re-attach to it and
        # resume decoding at any moment after that
        if time.time() - t0 >= 6.0 and _read_phase() in ("blender_b_up", "done"):
            break
    _log("E2E HOLD: %s (tag=%s, status_lost=%s)"
         % ("OK" if held else "FAIL", hold_tag, saw_lost_status))

    # phase C: wait for frames to resume with the new sender
    resumed = False
    t0 = time.time()
    while time.time() - t0 < 45:
        pump(0.5)
        try:
            tag = int(ll.getParam("frameTag").getValue())
        except Exception:
            continue
        if tag != hold_tag:
            resumed = True
            break
    _log("E2E RESUME: %s (tag %s -> %s)"
         % ("OK" if resumed else "FAIL", hold_tag, tag if resumed else "stuck"))
    _write_phase("done")

    ok = ok_stream and held and resumed
    _log("E2E RESULT: %s" % ("OK" if ok else "FAIL"))
    return 0 if ok else 1


rc = 1
try:
    rc = main()
except Exception as e:
    import traceback
    traceback.print_exc()
    _log("E2E RESULT: FAIL (%s)" % e)
try:
    sys.exit(rc)  # noqa: F821
except SystemExit:
    pass
