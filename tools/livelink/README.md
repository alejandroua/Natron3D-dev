# Natron LiveLink — Blender viewport streaming into Natron

Streams the Blender 3D viewport into a Natron **LiveLinkSource** node in
near-realtime over shared memory, with **two-way timeline sync**, and is
built into the Niik-l Natron 2.6 fork (`Engine/Dev/LiveLink/`). The Blender
side is a pure-client addon: it captures the viewport, writes frames into a
shared-memory ring, and talks to Natron over a localhost control channel.

```
Blender viewport ──▶ POST_PIXEL fb read / GPUOffScreen re-render
                  ──▶ SHM ring (3 slots, seqlock, latest-wins)
                  ──▶ LiveLinkSource worker ──▶ node output ──▶ viewer
Blender timeline ◀── control channel (TCP, JSON-lines) ──▶ Natron timeline
```

## Install

### Natron side
Nothing to install — `LiveLinkSource` is a built-in node of this fork
(create it from the node graph like any other node). The staged install is
`Natron-install\` (run `build.cmd 06-install` after building).

### Blender side (GUI)
1. Build the addon zip:
   `python Natron\tools\livelink\blender_addon\make_zip.py`
   → `Natron\tools\livelink\blender_addon\dist\natron_livelink.zip`
2. Blender → Edit > Preferences > Add-ons > **Install from disk…** → pick
   the zip → enable **Natron LiveLink**.
3. In the 3D viewport open the sidebar (N) → **Natron Link** → Connect.

### Blender side (agent mode)
`tools\livelink\tests\bl_session.py` installs the addon, launches GUI
Blender with agent-mode properties (auto-connect, bit depth, auto-scrub,
auto-quit) and runs it unattended for a bounded duration:

```
python Natron\tools\livelink\tests\bl_session.py --duration 60 --auto-scrub
```

## Quick start

1. Blender: **Natron Link** panel → *Connect* (the panel shows the session
   status; a session id appears).
2. Natron: create a **LiveLinkSource** node — with *Auto-connect* on it
   pairs with the first available session within ~2 s; the viewer shows the
   Blender viewport.
3. Scrub Blender's timeline → Natron's playhead follows (*Follow Timeline*).
   Scrub Natron's timeline → Blender follows (*Send Timeline to Blender*).

## Key knobs

| Node knob | Meaning |
|---|---|
| Session / Refresh Sessions / Connect / Disconnect | session browser (registry entries show `scene [ENGINE] · pid N`) |
| Auto-connect | pair with the first available sender; also re-attaches after sender death |
| Stream Format | Auto (follow stream), RGBA8, RGBA16, RGBA16F, RGBA32F |
| Resolution Mode | *Project format* (scaled fit, centered, letterboxed) or *Stream* (1:1); mismatches show a ⚠ + explicit adapt buttons — nothing ever changes implicitly |
| Max Refresh Rate | auto-refresh throttle (Hz) while streaming |
| Follow Timeline / Send Timeline to Blender | the two timeline-sync directions (echo-suppressed both ways) |
| frameTag / syncedFrame (hidden) | probes: Blender frame of the last decoded frame / last frame applied to the timeline |

| Addon property | Meaning |
|---|---|
| Bit depth | RGBA8 = live viewport framebuffer (display-referred, Tier A); RGBA16F/RGBA32F = offscreen re-render (scene-linear, real float depth, Tier B) |
| Min publish interval | capture throttle (ms) |
| Auto-scrub / Auto-quit on bye / Auto-connect | agent-mode behaviors |

## Pixel formats & color

- **RGBA8** (default): display-referred — Blender's view transform is baked
  in; the node undoes only the sRGB device encoding, so Natron's viewer
  shows what Blender showed.
- **RGBA16F / RGBA32F**: scene-linear, no view transform — HDR (>1.0)
  survives the round trip; measured precision: 2879 distinct values in a
  gradient vs the 8-bit ceiling of 256 (no banding).
- Rows are bottom-up (GL convention) — same as Natron images.

Wire details: `docs/PROTOCOL.md`.

## Testing

```
python Natron\tools\livelink\tests\e2e_autotest.py --with-reconnect
```

runs the whole battery autonomously (NatronRenderer headless + real GUI
Blender, launched and torn down by the harness):

| Stage | Verifies |
|---|---|
| fake-sender | SHM ring + control channel + timeline sync contract (M1/M2) |
| addon RGBA8 | real viewport streaming + two-way timeline seeks |
| addon RGBA16F | Tier-B float round-trip (HDR + sub-8-bit precision) |
| reconnect | kill Blender mid-stream → node holds the last frame → auto re-attach to a new Blender |

`tests\MANUAL-MVP.md` lists the remaining manual checks (two Blender
instances, .blend reload, engine switch, GUI UX).

## Troubleshooting

| Symptom | Cause / fix |
|---|---|
| Node says "waiting for sender pixels…" | no session in the registry yet — connect Blender first, or press *Refresh Sessions*; check `~/.Natron/livelink/sessions.json` has a fresh entry |
| Status shows "sender lost, holding last frame" | the sender died or its heartbeat is stale; the node holds the last frame and re-attaches automatically when a new session appears |
| Streaming stops but Blender is alive | the control channel may be mid-reconnect (a known half-open drop self-heals via ping/pong within ~8 s); toggle the addon's Disconnect/Connect to force it |
| Viewer black + "no stream data" while the addon says connected | an old addon build without the live redraw timer (Tier A only published on viewport redraws) — reinstall the current zip and restart Blender; the panel should read "streaming N frames" |
| Colors don't match Blender (dark/tonemapped) | Tier A sends display-referred pixels; Natron's viewer re-displays them through the project's OCIO view transform — with a custom config that isn't plain sRGB the result differs. Switch the addon's **Bit depth** to RGBA16F: Tier B sends scene-linear values and the OCIO pipeline renders them correctly |
| Viewport resize mid-stream | the addon re-creates the session; the node swaps within ~5 s (holds the last frame during the swap) |
| "⚠ resolution mismatch" | the stream differs from the project format — by design nothing changes implicitly; use the adapt buttons or Resolution Mode |
| Seeks don't reach Blender | *Send Timeline to Blender* must be on; the sender applies remote seeks only when the frame differs |
| Blender quits unexpectedly | the addon auto-quits on `bye reason=shutdown` (the harness's teardown); disable *Auto-quit on bye* for interactive work |
| Two Natron nodes want the same session | last attach wins; the loser shows "waiting for sender pixels" — use the Session dropdown |

## Layout

```
Engine/Dev/LiveLink/            node + SHM ring + control server (C++)
  LiveLinkSource.{h,cpp}        node: knobs, render, auto-refresh, timeline
  LiveLinkIPC*.{h,cpp}          SHM ring + sessions registry
  LiveLinkProtocol.h            wire format (pinned v1)
tools/livelink/
  docs/PROTOCOL.md              the contract both sides implement
  blender_addon/natron_livelink the addon (pure client, main-thread only)
  blender_addon/make_zip.py     builds dist/natron_livelink.zip
  tests/                        e2e battery, bl_session launcher, verifiers
```
