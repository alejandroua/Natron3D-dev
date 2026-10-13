# Manual MVP checklist — Blender → Natron LiveLink

Autonomous coverage runs via `python tools\livelink\tests\e2e_autotest.py
[--with-reconnect]` (from the workspace root). Everything NOT covered by the
e2es is listed here with its manual procedure. Two-running-apps checks assume
the staged install (`Natron-install\`) and Blender 5.x with the addon
installed (`bl_session.py` installs it, or enable the zip from M3-4).

## A. Pairing & streaming (scripted: e2e_addon.py)

- [x] Natron node auto-connects to a running Blender session within ~2 s
- [x] Real viewport pixels stream into the node (frameTag tracks Blender's
      timeline under auto-scrub)
- [x] Tier A streams CONTINUOUSLY (~30 Hz) even when nothing moves: a
      redraw-driving timer tags the viewport so the draw handler publishes
- [x] Node holds the last frame with the stream paused (static viewport)

NOTE: the battery assumes no OTHER LiveLink sessions are alive — a
manually-launched Blender (no startup script, not killed by the cleanup)
with a connected addon will win the auto-connect race and starve the test.

## B. Two-way timeline (scripted: e2e_addon.py)

- [x] Blender scrub → Natron playhead follows (Follow Timeline on)
- [x] Natron scrub → Blender frame_set (Send Timeline to Blender on)
- [x] Alternating scrubs settle without oscillation (echo suppression on
      both sides; ~60 s stress: run `e2e_addon.py --duration 60`)

Manual extras:
- [ ] Natron playback (viewer play button) drives Blender continuously
- [ ] Follow Timeline OFF stops applying Blender announcements
- [ ] Send Timeline OFF stops forwarding Natron scrubs

## C. Bit depth (scripted: e2e_addon.py --bit-depth RGBA16F)

- [x] Tier A (RGBA8) streams the display-referred viewport framebuffer
- [x] Tier B (RGBA16F) re-renders offscreen; float precision verified
      (747 distinct values vs the 8-bit 256 ceiling; HDR > 1.5 survives)
- [ ] RGBA32F spot check (same path as RGBA16F; spot-check in the GUI: pick
      32-bit in the addon panel, watch Status show the format change)

## D. Resolution & format awareness (scripted: e2e_m1 headless)

- [x] Resolution Mode "Project format": stream scaled to fit, letterboxed
- [x] Resolution Mode "Stream": 1:1 output
- [x] Mismatch warning + explicit adapt buttons; nothing changes implicitly

Manual extras:
- [ ] Switch Resolution Mode in the GUI and watch the viewer letterbox
- [ ] Adapt Project Format / Adapt Project FPS buttons update the project

## E. Multi-instance (manual — needs two interactive Blenders)

- [ ] Launch two Blender instances with different scenes; both appear in the
      node's Session dropdown as `scene [ENGINE] · pid N` entries
- [ ] Select + Connect attaches to the chosen one; Disconnect detaches
- [ ] Connect to the second instance mid-stream; the first keeps streaming
      (its control channel just loses this node)

## F. Robustness

- [x] Sender killed mid-stream → node holds the last frame, Status shows
      "sender lost, holding last frame", and a NEW Blender session is picked
      up automatically (scripted: e2e_reconnect.py --with-reconnect)
- [x] Sender appears AFTER the node (2 s reconnect scan)
- [x] Viewport resize → the addon re-creates the session; the node swaps to
      it within ~5 s (implemented in the addon tick; manual spot check:
      resize the Blender window mid-stream and watch Status)
- [x] Idle-but-alive sender is NOT misjudged as dead (heartbeat refreshed by
      the addon's control tick, not only by publishes)
- [ ] .blend reload → meta re-handshake (load_post → meta; manual: open a
      different .blend in the streaming Blender and watch Status)
- [ ] Engine switch keeps streaming (meta re-sent on change; manual: switch
      the viewport shading Solid → Material → Rendered and watch it stream)
- [x] Blender quits cleanly on `bye reason=shutdown` (auto-quit; exercised
      when the harness tears down)

## G. Node UX

- [x] Status knob: format, fps, stream frame, seq, engine, session id,
      sender-lost marker
- [x] frameTag/syncedFrame hidden probes
- [ ] Dock the node in a viewer pane and confirm the auto-refresh does not
      starve UI interaction at Max Refresh Rate 30

## H. Failure modes (covered by design, spot-check manually)

- [ ] Both apps start out of order (Natron first, Blender first)
- [ ] Two Natron nodes pairing with the same session (last attach wins; the
      loser shows "waiting for sender pixels")
- [ ] Registry with stale entries from crashed sessions (heartbeat-filtered)
