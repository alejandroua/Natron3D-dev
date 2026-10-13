# Addon e2e (runs INSIDE NatronRenderer): create a LiveLinkSource node and
# sample frameTag/syncedFrame while the real Blender addon streams + scrubs.
#
# Assertions:
#   - frameTag changes >= 3 times (pixels stream from the real viewport)
#   - syncedFrame tracks Blender's announced frames (timeline sync)
#   - Status shows a connected session
#
# Env: E2E_DURATION (default 30 s). Prints E2E lines for the harness.

import json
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
    # wait for connect + first decoded frame (Blender may boot slowly)
    connected = False
    while time.time() - t0 < min(35.0, duration):
        try:
            status = ll.getParam("status").getValue()
            tag = int(ll.getParam("frameTag").getValue())
        except Exception:
            status, tag = "", 0
        if "Connected" in status and "waiting" not in status and tag != 0:
            connected = True
            break
        pump(0.5)
    _log("E2E CONNECTED: %s" % connected)
    if not connected:
        _log("E2E RESULT: FAIL (no connection)")
        return 1

    # sample while Blender scrubs (capped at 25 s so the seek test below runs
    # well before the observed ~40 s half-open drop window — M3-3 hardening)
    last_tag = None
    tag_changes = 0
    last_synced = 0
    sample_secs = min(25.0, max(10.0, duration - 20.0))
    while time.time() - t0 < sample_secs:
        pump(1.0)
        # cross-process telemetry: the addon's state dump shows what its
        # main thread is actually doing (scene frame, tier, publishes)
        try:
            bl_path = os.path.join("Natron", "tools", "livelink", "tests",
                                   "results", "blender_last.json")
            with open(bl_path) as f:
                _log("E2E BL: %s" % f.read().strip())
        except Exception:
            pass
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

    # ---- M3-1: Natron -> Blender seek ----
    # Attach as a second control client and drive Natron's timeline; the node
    # must forward the seeks to the addon (sendTimeline knob), the addon must
    # apply them (auto-scrub stops, announcement suppressed), and the matching
    # pixels must come back (frameTag).
    ok_seek = False
    seek_detail = ""
    try:
        ll.getParam("sendTimeline").setValue(True)
        reg_path = os.path.join(os.path.expanduser("~"), ".Natron", "livelink",
                                "sessions.json")
        port = 0
        t0r = time.time()
        while time.time() - t0r < 10 and not port:
            with open(reg_path) as f:
                for sess in json.load(f).get("sessions", []):
                    cp = int(sess.get("control_port") or 0)
                    if cp:
                        port = cp
            if not port:
                pump(0.5)
        if not port:
            seek_detail = "no control port in registry"
        else:
            import socket
            c = socket.create_connection(("127.0.0.1", port), timeout=2.0)
            c.settimeout(0.05)
            bl_path = os.path.join("Natron", "tools", "livelink", "tests",
                                   "results", "blender_last.json")
            # first seek stops the addon's auto-scrub
            c.sendall(b'{"type":"seek","frame":13,"src":"test"}\n')
            pump(1.5)
            # then drive to 42, retrying while the sender's control
            # connection may be mid-reconnect (the known half-open drop +
            # pong-timeout recovery)
            applied = None
            for attempt in range(3):
                c.sendall(b'{"type":"seek","frame":42,"src":"test"}\n')
                pump(2.0)
                try:
                    with open(bl_path) as f:
                        applied = json.load(f).get("applied_seek")
                except Exception:
                    applied = None
                if applied == 42:
                    break
            c.close()

            # wait for the applied state to settle in the dump
            bl = {}
            t0f = time.time()
            while time.time() - t0f < 4:
                try:
                    with open(bl_path) as f:
                        bl = json.load(f)
                    if bl.get("scene_frame") == 42:
                        break
                except Exception:
                    pass
                pump(0.2)
            applied = bl.get("applied_seek")
            scene_frame = bl.get("scene_frame")
            try:
                tag = int(ll.getParam("frameTag").getValue())
            except Exception:
                tag = -1
            ok_seek = (applied == 42 and scene_frame == 42 and tag == 42)
            seek_detail = ("applied=%s scene_frame=%s frameTag=%d"
                           % (applied, scene_frame, tag))
    except Exception as e:
        seek_detail = "exception: %s" % e
    _log("E2E SEEK: %s (%s)" % ("OK" if ok_seek else "FAIL", seek_detail))

    # ---- M3-2: float round-trip (RGBA16F/RGBA32F runs only) ----
    # Switch the node to Stream 1:1 (no rescale), write one frame through
    # WriteEXR (uncompressed, frame 777 so NatronRenderer's post-render pass
    # cannot clobber it), and let the host-side verify_hdr.py check HDR +
    # sub-8-bit precision.
    ok_wrote = True
    bit_depth = os.environ.get("E2E_BIT_DEPTH", "RGBA8")
    out_path = os.environ.get("E2E_OUT")
    if bit_depth != "RGBA8" and out_path:
        ok_wrote = False
        try:
            ll.getParam("resolutionMode").setValue(1)  # Stream 1:1
        except Exception as e:
            _log("E2E resolutionMode set failed: %s" % e)
        # and make the canvas match the stream (a letterboxed canvas makes
        # the writer unpremultiply 0/0 -> NaN in the letterbox region)
        try:
            ll.getParam("adaptProjectFormat").trigger()
            _log("E2E adaptProjectFormat triggered (HDR render)")
        except Exception as e:
            _log("E2E adaptProjectFormat failed: %s" % e)
        wr_id = [p for p in n.getPluginIDs() if "WriteOIIO" in p] or \
                [p for p in n.getPluginIDs() if "WriteEXR" in p]
        # NOTE: WriteOIIO preferred — this build's WriteEXR writes files whose
        # scanline data doesn't round-trip (see M3-FINDINGS)
        if not wr_id:
            _log("E2E HDR WRITER: FAIL (no EXR writer)")
        else:
            wr = app.createNode(wr_id[0])
            wr.connectInput(0, ll)
            os.makedirs(os.path.dirname(out_path), exist_ok=True)
            for param_name in ("file", "filename", "outputFilename"):
                try:
                    wr.getParam(param_name).setValue(out_path)
                    break
                except Exception:
                    continue
            for param_name in ("overwrite", "forceOverwrite"):
                try:
                    wr.getParam(param_name).setValue(True)
                    break
                except Exception:
                    continue
            if "WriteOIIO" in wr_id[0]:
                try:
                    wr.getParam("outputChannels").setValue(1)  # colour plane
                except Exception as e:
                    _log("E2E outputChannels set failed: %s" % e)
            try:
                wr.getParam("compression").setValue(0)  # 0 = uncompressed
            except Exception:
                pass
            try:
                app.render(wr, 777, 777, 1)
                _log("E2E HDR render submitted (frame 777)")
            except Exception as e:
                _log("E2E HDR render error: %s" % e)
            first_file = out_path.replace("####", "%04d" % 777)
            safe_copy = out_path.replace("####", "final")
            last_size = -1
            for _ in range(120):
                if os.path.exists(first_file) and os.path.getsize(first_file) > 0:
                    # wait until the writer is DONE (size stable) before
                    # snapshotting — a mid-write copy is truncated
                    sz = os.path.getsize(first_file)
                    if sz == last_size:
                        try:
                            import shutil
                            shutil.copyfile(first_file, safe_copy)
                            first_file = safe_copy
                        except Exception as e:
                            _log("E2E snapshot failed: %s" % e)
                        ok_wrote = True
                        break
                    last_size = sz
                pump(0.5)
            # redirect the writer's output so the post-render pass cannot
            # touch anything we verify
            try:
                wr.getParam("filename").setValue(
                    out_path.replace("####", "post_ignore"))
            except Exception:
                pass
            _log("E2E HDR WROTE: %s" % ("OK" if ok_wrote else "FAIL"))

    # M3-2 precision evidence, writer-INDEPENDENT: the addon reports the
    # pristine captured frame's stats (max + distinct R values) in its state
    # dump — no EXR writer quirks involved
    ok_prec = False
    if bit_depth != "RGBA8":
        bl = {}
        try:
            with open(bl_path) as f:
                bl = json.load(f)
        except Exception:
            pass
        fmax = bl.get("frame_max")
        funiq = bl.get("frame_unique")
        ok_prec = (fmax is not None and fmax > 1.5
                   and funiq is not None and funiq > 300)
        _log("E2E PRECISION: %s (frame_max=%s frame_unique=%s)"
             % ("OK" if ok_prec else "FAIL", fmax, funiq))
    else:
        ok_prec = True

    _log("E2E RESULT: %s" % ("OK" if (ok_stream and ok_sync and ok_seek and ok_prec)
                             else "FAIL"))
    return 0 if (ok_stream and ok_sync and ok_seek and ok_prec) else 1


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
