# M1 end-to-end headless test — runs INSIDE NatronRenderer (positional script).
#
# Creates a LiveLinkSource node (auto-connect pairs it with the fake sender),
# waits for the worker to hold a frame, renders one frame through WriteOIIO to
# EXR, prints E2E signal lines.
# Configuration via env: E2E_OUT (output EXR path, use #### padding),
# E2E_W/E2E_H (expected dims).

import json
import os
import sys
import time


def _log(msg):
    # NatronRenderer's stdout may use a legacy codepage (cp1252): the status
    # text carries the "⚠" mismatch glyph — degrade gracefully instead of dying
    try:
        print(msg, flush=True)
    except UnicodeEncodeError:
        print(msg.encode("ascii", "backslashreplace").decode(), flush=True)


def pump(seconds):
    """Run NatronRenderer's Qt event loop for ~seconds instead of blocking it.

    The one-shot script normally blocks the main thread, which starves every
    main-thread callback: the LiveLink auto-refresh posts, the control-channel
    socket signals, and the timeline seeks. Pumping keeps the app alive while
    we wait — exactly what the real GUI event loop would do.
    """
    try:
        from PySide6 import QtCore
        end = time.time() + seconds
        while time.time() < end:
            QtCore.QCoreApplication.processEvents()
            time.sleep(0.02)
    except Exception:
        time.sleep(seconds)


import NatronEngine

n = NatronEngine.natron


def main():
    out = os.environ.get("E2E_OUT") or os.path.join(os.getcwd(), "e2e_m1.####.exr")
    expect_w = int(os.environ.get("E2E_W", "1280"))
    expect_h = int(os.environ.get("E2E_H", "720"))

    app = n.getInstance(0)
    _log("E2E app: %s" % (app is not None))

    ids = list(n.getPluginIDs())
    ll_ids = [p for p in ids if "LiveLink" in p]
    _log("E2E livelink plugin ids: %s" % ll_ids)
    if not ll_ids:
        _log("E2E RESULT: FAIL (LiveLinkSource not registered)")
        return 1

    # (no canvas plumbing needed: the autotest's fake sender publishes at
    # the default project format 1920x1080, so the RoD matches the canvas)

    ll = app.createNode("fr.inria.built-in.LiveLinkSource")
    _log("E2E node created: %s" % ll.getPluginID())

    # wait for auto-connect (status shows the session + stream header)
    status = ""
    connected = False
    for _ in range(60):
        try:
            status = ll.getParam("status").getValue()
        except Exception as e:
            status = "<status error: %s>" % e
        if "Connected" in status and "waiting" not in status:
            connected = True
            break
        pump(0.25)
    _log("E2E STATUS: %s" % status)
    _log("E2E CONNECTED: %s" % connected)

    if not connected:
        _log("E2E RESULT: FAIL (no connection)")
        return 1

    # give the worker thread time to fetch its first frames + let the queued
    # auto-refresh posts, the control channel and timeline seeks run
    pump(3.0)

    # (the project format is preset to the stream dims above — no mid-run
    # canvas change needed)
    # writer node: prefer WriteOIIO — this build's WriteEXR writes files
    # whose scanline data doesn't round-trip (see M3-FINDINGS)
    wr_id = [p for p in ids if "WriteOIIO" in p] or [p for p in ids if "WriteEXR" in p]
    _log("E2E writer ids: %s" % wr_id)
    if not wr_id:
        _log("E2E RESULT: FAIL (WriteOIIO missing)")
        return 1
    wr = app.createNode(wr_id[0])
    wr.connectInput(0, ll)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    for param_name in ("file", "filename", "outputFilename"):
        try:
            p = wr.getParam(param_name)
            p.setValue(out)
            _log("E2E filename set via %s" % param_name)
            break
        except Exception:
            continue
    for param_name in ("overwrite", "forceOverwrite"):
        try:
            p = wr.getParam(param_name)
            p.setValue(True)
            _log("E2E %s set true" % param_name)
            break
        except Exception:
            continue
    # The writer must fetch the colour plane. WriteEXR has no layer param;
    # skip the outputChannels handling for it.
    if "WriteOIIO" in wr_id[0]:
        try:
            wr.getParam("outputChannels").setValue(1)
            _log("E2E outputChannels set to 1")
        except Exception as e:
            _log("E2E outputChannels set failed: %s" % e)

    # uncompressed EXR so the pixel verifier can decode it without OpenEXR
    try:
        wr.getParam("compression").setValue(0)  # WriteEXR: 0 = "No compression"
        _log("E2E compression set to 0")
    except Exception as e:
        _log("E2E compression param not set: %s" % e)

    # Render frame 777: outside NatronRenderer's own post-script render range
    # (1..250), so the output file is not rewritten after the script returns.
    first_frame = 777
    first_file = out.replace("####", "%04d" % first_frame)
    try:
        app.render(wr, first_frame, first_frame, 1)
        _log("E2E render submitted (frame %d)" % first_frame)
    except Exception as e:
        _log("E2E frame 777 render error: %s — falling back to frame 1" % e)
        first_frame = 1
        first_file = out.replace("####", "%04d" % first_frame)
        try:
            app.render(wr, first_frame, first_frame, 1)
            _log("E2E render submitted (frame %d)" % first_frame)
        except Exception as e2:
            _log("E2E RESULT: FAIL (render error: %s)" % e2)
            return 1

    # wait for the file to appear (pump: the writer encode + the stream keep
    # feeding the event loop)
    for _ in range(120):
        if os.path.exists(first_file) and os.path.getsize(first_file) > 0:
            break
        pump(0.5)
    # let the queued control-channel traffic settle before the assertions
    pump(2.0)
    ok = os.path.exists(first_file) and os.path.getsize(first_file) > 0
    _log("E2E output: %s %s" % (first_file, os.path.getsize(first_file) if os.path.exists(first_file) else 0))
    _log("E2E RESULT: %s" % ("OK" if ok else "FAIL (no output file)"))
    _log("E2E EXPECT: %s %s" % (expect_w, expect_h))

    # M2 assertions: timeline sync (Blender->Natron) via the control channel
    try:
        tag = ll.getParam("frameTag").getValue()
        synced = ll.getParam("syncedFrame").getValue()
        ann = None
        ann_path = os.environ.get("E2E_ANN")
        if ann_path and os.path.exists(ann_path):
            with open(ann_path) as f:
                ann = json.load(f).get("frame")
        ok_sync = False
        if ann is not None and synced is not None:
            ok_sync = abs(int(synced) - int(ann)) <= 24  # ~1 s drift at 24 fps
        _log("E2E TIMELINE: %s (synced=%s frameTag=%s announced=%s)" %
             ("OK" if ok_sync else "FAIL", synced, tag, ann))
    except Exception as e:
        _log("E2E TIMELINE: error (%s)" % e)

    # Redirect the writer's output so NatronRenderer's own post-script render
    # (which re-renders the write node's frame range at the full project
    # format) cannot overwrite the verified file.
    try:
        for param_name in ("file", "filename", "outputFilename"):
            try:
                wr.getParam(param_name).setValue(out.replace("e2e_m1", "post_ignore"))
                break
            except Exception:
                continue
        _log("E2E writer output redirected for post-render")
    except Exception as e:
        _log("E2E writer redirect failed: %s" % e)
    return 0 if ok else 1


try:
    rc = main()
except Exception as e:
    import traceback
    traceback.print_exc()
    _log("E2E RESULT: FAIL (%s)" % e)
    rc = 1
try:
    sys.exit(rc)
except SystemExit:
    pass
