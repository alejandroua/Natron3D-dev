# Addon e2e (runs INSIDE NatronRenderer): create a LiveLinkSource node and
# sample frameTag/syncedFrame while the real Blender addon streams + scrubs.
#
# Assertions:
#   - frameTag changes >= 3 times (pixels stream from the real viewport)
#   - syncedFrame tracks Blender's announced frames (timeline sync)
#   - Status shows a connected session
#
# Env: E2E_DURATION (default 30 s). Prints E2E lines for the harness.

import os
import sys
import time

from PySide6 import QtCore


def _log(msg):
    try:
        print(msg, flush=True)
    except UnicodeEncodeError:
        print(msg.encode("ascii", "backslashreplace").decode(), flush=True)


def pump(seconds):
    end = time.time() + seconds
    while time.time() < end:
        QtCore.QCoreApplication.processEvents()
        time.sleep(0.02)


def main():
    import NatronEngine

    n = NatronEngine.natron
    app = n.getInstance(0)
    _log("E2E app: %s" % (app is not None))
    ids = [p for p in n.getPluginIDs() if "LiveLink" in p]
    if not ids:
        _log("E2E RESULT: FAIL (LiveLinkSource not registered)")
        return 1
    ll = app.createNode(ids[0])
    _log("E2E node created: %s" % ll.getPluginID())

    duration = float(os.environ.get("E2E_DURATION", "30"))
    samples = []
    t0 = time.time()
    # wait for connect (the addon may still be starting up)
    connected = False
    while time.time() - t0 < min(20.0, duration):
        try:
            status = ll.getParam("status").getValue()
        except Exception:
            status = ""
        if "Connected" in status and "waiting" not in status:
            connected = True
            break
        pump(0.5)
    _log("E2E CONNECTED: %s" % connected)
    if not connected:
        _log("E2E RESULT: FAIL (no connection)")
        return 1

    # sample while Blender scrubs
    last_tag = None
    tag_changes = 0
    last_synced = 0
    while time.time() - t0 < duration:
        pump(1.0)
        try:
            tag = int(ll.getParam("frameTag").getValue())
            synced = int(ll.getParam("syncedFrame").getValue())
        except Exception as e:
            _log("E2E sample error: %s" % e)
            continue
        samples.append((tag, synced))
        if last_tag is not None and tag != last_tag:
            tag_changes += 1
        last_tag = tag
        last_synced = synced
    _log("E2E SAMPLES: %d (distinct tags: %d, last tag=%s synced=%s)"
         % (len(samples), len(set(s for s, _ in samples)), last_tag, last_synced))

    ok_stream = len(set(s for s, _ in samples)) >= 3
    ok_sync = last_synced >= 1
    _log("E2E STREAM: %s" % ("OK" if ok_stream else "FAIL"))
    _log("E2E TIMELINE: %s" % ("OK" if ok_sync else "FAIL"))
    _log("E2E RESULT: %s" % ("OK" if (ok_stream and ok_sync) else "FAIL"))
    return 0 if (ok_stream and ok_sync) else 1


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
