# LiveLink M0 spike

Pre-implementation probes for the Blender → Natron LiveLink bridge (plan:
`blender-natron-livelink.md`, cards M0-1 / M0-1b / M0-2). Everything here is
throwaway measurement tooling — no dependency on Natron.

## Files

| file | card | what it does |
|---|---|---|
| `bl_capture_probe.py` | M0-1 | Runs inside Blender: measures `GPUFrameBuffer.read_color` per-frame cost in a live POST_PIXEL draw handler across shading modes (Solid / Material / EEVEE / Cycles), alternating UBYTE and FLOAT reads; determines returned-buffer row order via red/blue plane test. Self-quits, writes JSON. |
| `depth_probe.py` | M0-1b | Runs inside Blender: (A) does FLOAT read from the *display* framebuffer carry more info than UBYTE (banding/unique-value test on smooth sky); (B) `GPUOffScreen` precision + cost per format (RGBA8/16F/32F) with a gradient drawn via builtin shader; (C) `draw_view3d` per-engine cost (Workbench/EEVEE/Cycles); (D) API introspection of the installed Blender. |
| `shm_ring_probe.py` | M0-2 | Pure-Python cross-process SHM ring probe: writer + reader processes over a Windows named mapping (`mmap tagname` ≈ `CreateFileMappingW`) — triple-buffered seqlock, latest-wins; measures publish cost, reader latency, torn frames, integrity (checksum) for all four pixel formats. |
| `gpu_api_introspect.py` | — | Dumps the installed Blender's `gpu` API surface (helped pin the 5.x `read_color(x,y,w,h,channels,slot,format)` signature). |
| `results/*.json` | — | Raw measurement output. |
| `RESULTS.md` | — | Filled verdict: numbers + go/no-go. |

## How to run

```bat
REM capture probe (~45 s, GUI window appears and closes by itself)
"C:\Program Files\Blender Foundation\Blender 5.2\blender.exe" --factory-startup ^
  --window-geometry 60 40 1600 1000 ^
  --python bl_capture_probe.py -- --duration 34 --out results\capture_probe.json

REM depth probe (~60 s)
"C:\Program Files\Blender Foundation\Blender 5.2\blender.exe" --factory-startup ^
  --window-geometry 60 40 1600 1000 ^
  --python depth_probe.py -- --duration 45 --out results\depth_probe.json

REM shm ring (headless, ~30 s)
python shm_ring_probe.py
```

## Pinned Blender 5.2 API facts (from gpu_api.json)

* Type name is `gpu.types.GPUFrameBuffer` (capital B).
* `read_color(x, y, xsize, ysize, channels, slot, format, *, data=None)` — a
  framebuffer **slot** argument was added in 5.x; formats: `FLOAT, INT, UINT,
  UBYTE, UINT_24_8, 10_11_11_REV`.
* `draw_view3d(scene, view_layer, view3d, region, view_matrix, projection_matrix,
  *, do_color_management=False, draw_background=True)` — matrices required.
* `gpu.state.active_framebuffer_get()` for the currently bound framebuffer;
  there is no `gpu.framebuffer` submodule in 5.2.
* `GPUOffScreen(width, height, format=...)` accepted; `.texture_color.read()` available.
