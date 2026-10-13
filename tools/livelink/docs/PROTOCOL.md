# LiveLink protocol v1 — SHM pixel channel

Shared contract between the Blender addon (sender) and the Natron `LiveLinkSource`
node (receiver). Mirrored from `Natron/Engine/Dev/LiveLink/LiveLinkProtocol.h`.
Anything here is normative; keep both sides in sync (proto_version bump on change).

## Topology

- **Natron = server/owner.** Creates the TCP control listener and is the natural
  creator of the shared-memory section — but the mapping is *create-or-open* on
  both platforms, so either side may come up first.
- **Blender addon = pure client.** Attaches to the named section by name from the
  session registry, connects to the control port as a TCP client.
- **Discovery:** `~/.Natron/livelink/sessions.json` (see below). Heartbeat ≤ 5 s
  keeps an entry "alive".
- **MVP pairing:** 1 Blender ↔ 1 Natron node.

## Shared-memory segment

Name: `Local\natron-livelink-<uuid>` (Windows `Local\` namespace, per logon
session, no admin needed). Linux: file `natron-livelink-<uuid>` under `/dev/shm`.
Size: reservation ≥ `3840*2160*16 + 256 + 1MB` (sparse; pages commit on touch).

```
[0 .. 256)                     header (little-endian)
[256 .. 256 + 3*stride)        3 pixel slots, stride = align256(32 + w*h*bpp)
```

Slot layout:

```
[0 .. 16)                      head:  t_ready_ns u64, frame_id u64
[16 .. 16 + w*h*bpp)           pixels (bottom-up rows, RGBA)
[16 + w*h*bpp .. +16)          footer: frame_id u64, checksum u32, pad u32
```

### Header fields

| off | field | type | notes |
|---|---|---|---|
| 0   | magic | u32 | `0x4E4C4C31` "NLL1" |
| 4   | proto_version | u32 | 1 |
| 8   | header_size | u32 | 256 |
| 12  | format | u32 | 0=RGBA8, 1=RGBA16, 2=RGBA16F, 3=RGBA32F |
| 16  | width | u32 | |
| 20  | height | u32 | |
| 24  | bytes_per_pixel | u32 | 4 / 8 / 8 / 16 |
| 28  | slot_count | u32 | 3 |
| 32  | slots_offset | u64 | 256 |
| 40  | slot_stride | u64 | align256(32 + w*h*bpp) |
| 48  | seq | u64 | publish counter — **written last, commit point** |
| 56  | published_slot | u32 | latest complete slot index |
| 60  | slot_state[3] | u32 | 0=free 1=writing 2=readable 3=reading |
| 72  | slot_lease_ms[3] | u64 | wall-clock ms at reader claim; stale (>250 ms) `reading` may be reclaimed by the writer |
| 96  | blender_frame | u32 | Blender frame number at last publish |
| 100 | fps_num | u32 | fps = num/den |
| 104 | fps_den | u32 | |
| 108 | frame_start | u32 | |
| 112 | frame_end | u32 | |
| 116 | scene_flags | u32 | bit0: scene dirty (depsgraph changed) |
| 120 | view_transform[32] | char | "AgX", "Filmic", "Standard", … |
| 152 | color_space[32] | char | display space of the pixels, e.g. "sRGB" |
| 184 | writer_pid | u32 | |
| 188 | scale_pct | u32 | 100 = full res (proxy support later) |
| 192 | heartbeat_ms | u64 | writer UTC ms |
| 200 | session_id[40] | char | uuid4 |

### Publish (writer)

1. Claim a slot whose state is `free` (or `reading` with a lease older than
   250 ms — crashed-reader reclaim). If none: **drop the frame** (never block).
2. `slot_state = writing` → write head marker, pixels, footer →
   `slot_state = readable` → `published_slot = slot` → `seq += 1`.

### Read (reader, seqlock)

1. `s0 = seq`; if unchanged since last read → nothing new.
2. `slot = published_slot`; require `slot_state == readable`.
3. `slot_state = reading` (+ lease ms) → copy pixels → `slot_state = free`.
4. Re-read `seq` and `published_slot`: accept only if both unchanged, else retry
   (torn read under a hot writer; the *newer* frame wins, this one is dropped).

Pixel content: rows **bottom-up** (row 0 = image bottom — GL convention, same as
bpy images and Natron `Image` rows). Color convention depends on the format:

- **RGBA8 / RGBA16 (integer)**: display-referred — Blender's view transform
  (e.g. AgX) is already applied, then the device encoding (sRGB). The receiver
  undoes the device encoding only (sRGB → linear); the view-transform "look"
  stays baked in, so Natron's viewer round-trips to what Blender showed.
- **RGBA16F / RGBA32F (float)**: scene-linear, no device encoding and no view
  transform applied (the sender's offscreen path renders with
  `do_color_management=False`). The receiver passes the values through
  unchanged — HDR (>1.0) values survive the round trip.

## Sessions registry

`~/.Natron/livelink/sessions.json`:

```json
{ "sessions": [
  { "session_id": "<uuid4>",
    "created_ms": 0, "last_heartbeat_ms": 0,
    "shm_name": "Local\\natron-livelink-<uuid>",
    "control_port": 52134,
    "sender":   { "app": "blender", "version": "5.2.0", "pid": 1234,
                  "scene": "shot_010", "engine": "CYCLES" },
    "receiver": { "app": "natron", "pid": 5678, "node": "LiveLinkSource1" } }
] }
```

- `receiver` is `null` until a Natron node pairs (registry is written by the
  sender; the node updates it on pair/unpair).
- Atomic write: temp file + `os.replace`.
- Both sides ignore entries whose heartbeat is stale (> 5 s).

## Control channel (TCP, JSON-lines UTF-8, `\n`-terminated)

Natron listens on an ephemeral localhost port (announced in the registry entry
via `control_port` — the node adds its own entry/update on pair).

| type | dir | fields |
|---|---|---|
| `hello` | both→ | `proto, role: sender\|receiver, session, app, version, pid, caps[]` |
| `hello_ack` | server→client | `accepted, node_name` |
| `meta` | sender→ | `w, h, format, fps:[n,d], frame_start, frame_end, engine, scene, view_transform, color_space, scale_pct` |
| `frame` | sender→ | `frame, src:"blender"` |
| `seek` | receiver→sender | `frame, src:"natron", msg_id` |
| `project` | receiver→sender | `path` — the saved Natron project (.ntp) this session streams into; sent on connect and whenever the project is saved under a new path. The sender stores it (in the .blend) and can relaunch Natron with it. |
| `resized` | sender→receiver | `reason` — the sender re-created its session (viewport resize / bit-depth change); the receiver detaches and re-scans immediately instead of waiting for heartbeat staleness |
| `dirty` | sender→ | `what:"scene"\|"engine"\|"res"` |
| `slot` | sender→ | `seq, slot, frame` (optional publish hint) |
| `ping` / `pong` | both | `t_client` |
| `bye` | both | `reason` — `reason:"shutdown"` = stop capture (and, if harness-launched, quit Blender) |

Timeline semantics: two-way, last-writer-wins, echo suppression on both sides
(a seek applied from remote does not bounce back).

Details (M3-1):
- The node forwards Natron timeline changes (`TimeLine::frameChanged`) as
  `seek` to **all** connected clients, gated by the `sendTimeline` knob. The
  echo guard: when the node itself seeks because a sender `frame` was applied,
  `inFlightSeek` holds that frame and is consumed (exchange) by the
  synchronous `frameChanged` handler — that echo is not re-sent.
- A `seek` received **by the node** from any control client is an automation
  hook: it seeks Natron's timeline like a user scrub (no echo guard set), so
  it propagates to the sender when `sendTimeline` is on. This is how the test
  harness drives the two-way loop headlessly.
- The sender applies a remote seek with `frame_set` and suppresses its own
  `frame` announcements for 0.5 s (pixels still publish — the receiver shows
  the seeked frame). A sender-side playback loop (auto-scrub) stops when a
  remote seek arrives: the remote timeline wins.
- Multiple control clients are supported on one node's server (the addon is
  the primary; automation may attach as extra clients). Seeks/pings are
  broadcast; only the `bye` sender's socket is closed.
