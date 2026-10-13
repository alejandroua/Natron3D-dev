# M1 manual verification — LiveLink pixel path

Prerequisites: Natron built with the LiveLink node (`build.cmd 04-natron`,
dev binary `Natron/build-qt6/App/Natron.exe`).

## A. Node exists

1. Launch `Natron\build-qt6\App\Natron.exe`.
2. Add node: Tab → type "LiveLink" → **LiveLinkSource** (group "Other").
3. Expected: node created; Settings page shows Session / Refresh Sessions /
   Connect / Disconnect / Auto-connect / Stream Format / Refresh Now / Status.

## B. Fake sender pairing (Python↔C++ IPC contract)

1. In a terminal:
   ```
   python Natron\tools\livelink\tests\fake_sender.py --w 1280 --h 720 --format RGBA8 --fps 24
   ```
   (runs until Ctrl+C; registers itself in ~/.Natron/livelink/sessions.json)
2. In Natron: on the LiveLinkSource node press **Refresh Sessions**.
   Expected: the Session dropdown lists "fake_scene [FAKE]".
3. Select it and press **Connect**.
   Expected: Status shows `Connected: 1280x720 RGBA8 · 24/1 fps · Blender frame N · seq M`.
4. Press **Refresh Now**.
   Expected: viewer shows a animated moving gradient pattern (fake sender's
   synthetic frames), updating each time you press Refresh while the sender runs.

## C. Auto-connect

1. Disconnect, create a second LiveLinkSource node.
2. Expected: Status becomes "Connected…" automatically (Auto-connect default on
   pairs with the first live sender).

## D. Cache correctness while scrubbing

1. With the sender running and the node connected, connect the node to a Viewer.
2. Scrub Natron's timeline.
3. Expected: each frame renders the newest stream content (frames differ from
   each other; the hidden ImageKey changes per time so nothing stale is reused).

## E. Disconnect behavior

1. Stop the sender (Ctrl+C).
2. Expected: viewer keeps showing the last frame; Status keeps the last known
   connection info. Press Refresh Now → still renders the held frame (the ring
   is detached on Disconnect only).

## F. Bit-depth ladder (smoke)

```
python Natron\tools\livelink\tests\fake_sender.py --format RGBA16F --fps 12 --duration 30
```
Repeat B-2..B-4 → same behavior; Stream Format knob (if set to a specific
format in M2) is informational in M1.

## Known M1 limits (expected, not bugs)

- Viewer does NOT auto-update when Blender publishes — press **Refresh Now**
  (automation is M2: seq → main thread → renderAllViewers with throttle).
- Timeline does not sync yet (M2/M3).
- Format-mismatch warnings not yet (M2).
- Pixel colors: fake sender writes synthetic patterns, so color correctness is
  only verifiable with the real Blender addon (M2+) — what is checked here is
  the transport, decode path selection, and cache behavior.

## G. Automated headless e2e (Windows, staged install)

Verifies the full pipeline fake-sender → SHM → LiveLinkSource decode → engine
render → WriteEXR file, plus the M2 control channel and timeline sync.

```
# terminal 1 (leave running):
python Natron\tools\livelink\tests\fake_sender.py --w 1280 --h 720 --format RGBA8 --fps 6 --duration 300 --frame-start 1 --frame-end 60

# terminal 2:
cmd /c "set E2E_OUT=Natron\tools\livelink\tests\results\e2e_m1.####.exr&& set E2E_ANN=Natron\tools\livelink\tests\results\last_announced.json&& Natron-install\Renderer\NatronRenderer.exe Natron\tools\livelink\tests\e2e_m1_headless.py > Natron\tools\livelink\tests\results\e2e_run.log 2>&1"
python Natron\tools\livelink\tests\verify_exr.py "Natron\tools\livelink\tests\results\e2e_m1.0777.exr" 1280 720
```

Expected: `E2E RESULT: OK`, `E2E TIMELINE: OK (synced=N frameTag=N announced=M)`
(within ~1 s of the sender's announcements), and the decode probe lines
(`[RGBA8]: decoded ... -> first px ...`) matching the sender's sRGB→linear math.

Note: the e2e pumps NatronRenderer's Qt event loop (`PySide6 QCoreApplication
processEvents`) — a one-shot script otherwise starves every main-thread
callback (auto-refresh posts, control-channel sockets, timeline seeks).

## H. M2 additions visible in the GUI

- **Auto-refresh** (M2-1): with a sender connected, the viewer follows the
  stream without pressing Refresh Now. Max Refresh Rate knob (default 30 Hz,
  0 = off). frameTag (hidden knob) records the Blender frame of the last
  decoded frame and bumps the node hash on content change.
- **Resolution mode** (M2-2): "Project format" (default — stream scaled to fit,
  aspect preserved, centered) | "Stream" (1:1). Resolution/FPS mismatch shows a
  warning line in Status; **Set Project Format to Stream** / **Set Project FPS**
  buttons apply it on explicit click only (never automatic).
- **Follow Timeline** (M2-3): the fake sender (and the real addon) announces
  `frame` messages over the control channel; Natron's playhead follows
  (last-writer-wins). The fake sender connects to the node's TCP server
  automatically via the registry (`control_port` + `receiver` fields).
- **Send Timeline to Blender** is present but inert until M3.
