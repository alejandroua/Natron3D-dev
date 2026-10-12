# M0 spike results — verdict: **GO**

Date: 2026-10-12 · Machine: dev workstation · Blender 5.2.0 LTS · Python 3.14 / numpy 2.5.3
Raw data: `results/*.json` (capture_probe, depth_a/b/c, shm_ring_results, gpu_api).
This is card M0-3 of the plan (`blender-natron-livelink.md`) — the gate for starting M1.

## 1. Viewport readback (M0-1, `capture_probe.json`)

`GPUFrameBuffer.read_color` in a live `POST_PIXEL` draw handler, region 1311×861
(1.13 MP), normalized to 1080p (2.07 MP). Mean of 45–70 samples per bucket.

| phase | UBYTE read | UBYTE est@1080p | FLOAT read | FLOAT est@1080p |
|---|---|---|---|---|
| Solid (Workbench)   | 1.21 ms | **2.22 ms** | 3.9 ms | 7.2 ms |
| Material preview    | 1.17 ms | **2.15 ms** | 5.8 ms | 10.6 ms |
| EEVEE (rendered)    | 1.20 ms | **2.21 ms** | 5.7 ms | 10.4 ms |
| Cycles (rendered)   | 3.6 ms  | **6.7 ms**  | 10.9 ms | 20.1 ms (p95 39.7) |
| Solid again (check) | 1.25 ms | **2.30 ms** | — | — |

* numpy conversion of the returned buffer: **0.01–0.02 ms** (buffer protocol works).
* Cycles numbers include GPU contention with the concurrent viewport render
  (progressive tiles/denoise); Solid-again control run proves the device did not
  slow down — treat Cycles readback as "3–15 ms depending on viewport activity".
* **Acceptance (≤6 ms mean @1080p 8-bit): PASSED with ~3× headroom** (2.2 ms).
* Row order test (drawn rects, read-back): **row 0 = bottom (GL), row index rises
  upward** — same convention as bpy images and as Natron's `Image` rows
  (bottom-up), so no flip is expected on the Natron side (M1 verifies end-to-end).

## 2. Bit-depth (M0-1b, `depth_a/b/c.json`)

* **Display framebuffer is 8-bit, full stop.** FLOAT reads of the display fb return
  identical unique-value counts to UBYTE (119/119, 142/142) and exactly 256
  distinct values per channel. `read_color(..., 'FLOAT')` on the display fb only
  upsamples. → Tier A (live scrubbing) is display-referred 8-bit, as planned.
* **`GPUOffScreen` float capture works** (`depth_b.json`): all of RGBA8/RGBA16F/
  RGBA32F accepted via `GPUOffScreen(w, h, format=...)`; `texture_color.read()`
  lengths confirm true per-channel depths (4/8/16 bytes). A gradient drawn via the
  `SMOOTH_COLOR` builtin shader read back as:
  | offscreen format | unique R values in midband | verdict |
  |---|---|---|
  | RGBA8   | 128 | 8-bit quantized (expected) |
  | RGBA16F | 640 | **float precision survived** |
  | RGBA32F | 640 | **float precision survived** |
  Draw+read cost at 1280×720: ~3.2 / 5.7 / 4.0 ms mean → **Tier B is realtime-feasible**.
* **`draw_view3d` per engine** (`depth_c.json`, 960×540, 6 samples each):
  Workbench **4.8 ms**, Cycles **9.2 ms** (progressive render per call),
  EEVEE **49 ms** (p95 207 ms — TAA re-render cost). Offscreen engine re-renders
  are viable for Workbench/Cycles at low sample counts; EEVEE is the heavy one.
* ⚠ **`draw_view3d()` must never be called from inside a draw handler** — it
  re-enters the draw manager and deadlocks Blender (observed). In the addon,
  Tier-B re-renders must run from `bpy.app.timers` callbacks. (Parts a–c of the
  depth probe run as separate jobs with incremental result save for this reason.)

## 3. SHM ring (M0-2, `shm_ring_results.json`)

Cross-process, Windows named mapping (`mmap tagname` ≙ `CreateFileMappingW`),
1080p, triple-buffered seqlock, latest-wins; writer + reader as separate
processes. Zero bad payloads (checksummed), zero writer drops in all runs;
`torn` counts (4–15 per 120–240 frames) are seqlock *retries* under load, not
corruption.

| format | writer publish (memcpy+markers) | reader copy | reader latency mean | p95 |
|---|---|---|---|---|
| RGBA8   | 0.79 ms | 1.61 ms | **2.40 ms** | 2.99 ms |
| RGBA16  | 1.56 ms | 3.22 ms | 4.76 ms | 6.37 ms |
| RGBA16F | 1.52 ms | 3.21 ms | 4.72 ms | 5.75 ms |
| RGBA32F | 3.27 ms | 6.31 ms | 9.50 ms | 11.65 ms |

Max-rate mode: writer sustained ~95+ fps at 1080p RGBA8 including synthetic data
generation. **Acceptance (≤4 ms 8-bit end-to-end IPC): PASSED.**

## 4. API facts pinned for the addon (Blender 5.2.0 LTS)

* `gpu.types.GPUFrameBuffer` (capital B); `read_color(x, y, xsize, ysize, channels,
  slot, format, *, data=None)` — **slot argument added in 5.x**; formats
  `FLOAT, INT, UINT, UBYTE, UINT_24_8, 10_11_11_REV`.
* `gpu.state.active_framebuffer_get()` — no `gpu.framebuffer` submodule in 5.2.
* `GPUOffScreen(width, height, format='RGBA8'|'RGBA16F'|'RGBA32F')`;
  `.bind()` context manager; `.texture_color.read()`.
* `draw_view3d(scene, view_layer, view3d, region, view_matrix, projection_matrix,
  *, do_color_management=False, draw_background=True)` — matrices required;
  `RegionView3D.window_matrix` is a **property** in 5.2 (not callable).
* `gpu.state` for state; builtin shaders use 4.x+ names (`SMOOTH_COLOR`,
  `UNIFORM_COLOR` — old `3D_*` names gone); `batch_for_shader` lives directly in
  `gpu_extras.batch`.
* Engine enum in 5.2: `BLENDER_EEVEE`, `BLENDER_WORKBENCH`, `CYCLES` (no
  `BLENDER_EEVEE_NEXT`).
* `Material.use_nodes` / `World.use_nodes` deprecated (removal planned 6.0) —
  the addon must not rely on node material creation (the row-test probes did;
  final addon never needs it).

## 5. End-to-end latency budget (measured components)

Scrub in Blender → Natron viewer, 1080p RGBA8:

| stage | measured |
|---|---|
| viewport readback (UBYTE) | 1.2–3.6 ms |
| numpy view/copy | ~0.1 ms |
| shm publish (memcpy+markers) | 0.8 ms |
| reader wake + copy | 2.4 ms |
| Natron `render()` copy into `Image` | est. 1–2 ms (M1 will measure) |
| **total pipeline** | **~6–9 ms** before Natron viewer/OFX cost |

Budget target (≤16 ms @1080p 8-bit): **comfortably met** — remaining headroom
absorbs Natron's viewer redraw and one OFX node.

## 6. Consequences for M1+ design

1. Format ladder unchanged: RGBA8 default; RGBA16/16F/32F via Tier-B offscreen
   path (realtime-feasible per §2).
2. No row flip between Blender capture and Natron images.
3. Tier-B offscreen re-renders run from timers, never inside draw handlers.
4. IPC protocol §4.1 validated as-is (offsets, seqlock, triple buffer).
5. Cycles live capture will show progressive refinement — throttle/republish
   logic stays as planned (M2).
