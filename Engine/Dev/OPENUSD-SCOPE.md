# OpenUSD import scope (ReadGeo)

_Status: scope started 2026-12-05. Follow-up to the "OpenUSD decision (2026-12-05)" in
`RESEARCH_GAFFER_REUSE.md` (workspace root). This document scopes the work; it is not the
implementation. **Status 2026-12-15: complete — the native OpenUSD helper is the sole USD
import path; the frozen tinyusdz bridge and the `NATRON_HAVE_USD` build gate have been
removed (§11.6).**_

## 1. Decision summary

- **Backend:** OpenUSD (`pxr`) becomes the USD import engine for `ReadGeo`.
- **Delivery:** an **out-of-process pxr helper**. Natron never links `pxr`.
- **Helper runtime:** an **official CPython 3.14 embeddable** distribution plus the
  **`usd-core` wheel** (`usd_core-26.11-cp314-none-win_amd64.whl`, 13.7 MB). The MSYS2
  Python cannot load this MSVC wheel (it links `python314.dll`, MSYS2 ships
  `libpython3.14.dll`), hence the separate embeddable runtime.
- **Native helper (2026-12-07):** a small MSVC `usdhelper_native.exe` now links the
  wheel's `usd_ms.dll` and writes the same neutral archive for static mesh scenes
  (hierarchy, transforms, materials, UVs, cameras, lights). It exits 3 for instancers,
  curves, skinning, or animation so `ReadGeo` falls back to the Python helper. MooreLane
  buffer output is byte-identical to the Python helper. Build/stage notes are in
  `Natron/tools/usdhelper/README.md`.
  **Superseded 2026-12-08/13:** the native helper is now the **sole** import path
  (0.4.1) and covers instancers, curves, animation, skinning and blend shapes; the
  Python helper is a dev/parity wrapper and is not staged. The "exit 3" fallback
  described above is historical.
  **Verified 2026-12-07:** `usd_read_test` 18/18 (native static legs, Python fallback for
  the animated fixture); `4004MooreLane_Assembly.usda` native vs Python `.usdarc`
  byte-identical (SHA-256 match, 922,818,770 bytes; Natron loads `707 parts, 10417179
  verts, 10619777 faces` through the native helper) and `Kitchen_set.usd` likewise;
  classroom, city and humanfemale exit 3 and fall back to Python as designed;
  `usd_camlight_test` DONE_OK (native archive carries 1 camera / 4 lights).
- **Output:** the helper emits a **neutral archive directly** against the
  `GeoArchiveResult` / `GeoArchiveFrameEval` contract (decided 2026-12-05). No
  flatten-to-`.usdc` intermediate; `ReadGeo` no longer re-parses through tinyusdz on the
  OpenUSD path.
- **Instancing:** PointInstancer is carried as a **native instancer provider** consumed
  by SceneGraph/ScanlineRender/Cycles (decided 2026-12-05), not baked to duplicate meshes.
- **Start point:** the parity harness already proves the pipeline â€”
  `Natron/tools/usd-scene-tests/scripts/flatten_usd.py` runs `pxr` out-of-process under
  Blender and already composes references/payloads, deinstances, bakes time samples,
  resolves inherited material bindings and rewrites texture paths. The production helper
  is that script hardened and packaged.

## 2. Why out-of-process (and not link / C-shim)

`pxr` on Windows is built with MSVC (`usd_ms.dll` + TBB etc.) and cannot link into the
MSYS2/MinGW Natron build. Options considered (from the strategy note):

| Option | ABI risk | Build cost | Verdict |
|---|---|---|---|
| Out-of-process pxr helper | none (separate process) | low | **chosen** |
| C-ABI shim DLL around MSVC `pxr` | medium (stable C surface + MSVC runtime shipping) | medium/high | defer; only if helper IPC/disk cost is unacceptable |
| Link `pxr` into Natron | high (needs MinGW build of USD, or MSVC pipeline move) | very high | reject for now |

On-machine evidence gathered for this scope (2026-12-05):

- Blender 5.2 ships **OpenUSD 0.26.3** (`pxr`, Python 3.13) and `usd_ms.dll` (47 MB).
- `usd-core` **26.11** has a **cp314 Windows** wheel (13.7 MB) â€” matches Natron's bundled
  Python 3.14, so no extra interpreter is required to ship the helper.
- The harness already runs every `pxr` operation as `blender -b --factory-startup
  --python <script>` (composition, flatten, deinstance, time bake), i.e. the exact
  architecture we would ship, just with Blender as the host.

The helper process boundary keeps the MinGW/MSVC C++ ABI question entirely out of Natron:
Natron only spawns a process, reads its files, and parses a manifest. It also isolates
crashes and USD version drift.

## 3. Gap inventory (measured this session, `pxr` probes)

| Scene / feature | Current tinyusdz behaviour | Root cause |
|---|---|---|
| `city` (`UsdGeom.PointInstancer`) | black render | no PointInstancer expansion; probe: 8 prototypes, **40,000 instances** at time code **184**, `mpu=0.01`, Z-up |
| `moorelane` (13.0 M verts) | parse fails | time-sampled enum (`visibility`); pxr resolves natively, and the instancer data only exists at the authored start time code |
| `classroom` authored | depth_rel 0.264 | **112 `UsdGeom.BasisCurves`** unsupported; also **52 `GeomSubset`**, **8 `SkelRoot`/`Skeleton`** |
| `humanfemale` (`UsdSkel`) | rest pose OK (harness flattens) | ~~no skinning/morph evaluation~~ FIXED 2026-12-13: native helper bakes skinning + blend shapes per frame |
| all assemblies | needs external flatten | no references/payloads/variants composition |
| materials | displayColor + single texture traversal | deeper `UsdShade` (multi-texture remaps, primvars beyond displayColor) |

Note: `city`'s instancer has time samples only at `startTimeCode` (184), so the helper must
sample at the stage default/start time (not time 0) when baking.

## 4. Helper design and contract

### Invocation (Natron -> helper)

```
usdhelper --input <source.usd*> --out <temp.usdc> --time <default|frame> \
          --report <manifest.json> [--options <json>]
```

- Runs under `Natron-install/bin/usdhelper/python` (staged official CPython 3.14
  embeddable + `usd-core`); never `Blender`.
- Emits progress lines on stderr; `ReadGeo` forwards them to `progressStart/Update` and
  kills the child on cancel.
- Exit code + manifest (`source`, `helperVersion`, `usdVersion`, counts, warnings,
  baked features) drives the node's status message and cache key.

### Phase 1 output (recommended first)

- `pxr` opens and composes the full stage, samples at the requested time code,
  deinstances `instanceable` prims, and writes a **self-contained `.usdc`**.
- `ReadGeoArchiveUsd.cpp` keeps its existing tinyusdz read of that `.usdc` â€” the frozen
  reader is retained purely as the final flatten-parser, exactly as today's harness does.
- Closes: references/payloads/variants, `instanceable`, time-sampled enums, inherited
  material bindings, absolute/relative texture paths, `metersPerUnit`/`upAxis`
  normalization.
- Does **not** by itself close PointInstancer, curves, skinning or GeomSubset â€” those
  must be baked to meshes by the helper (Phase 2) or read natively (Phase 3).

### Phase 2 output (geometry bakers, still flattened `.usdc`)

- **PointInstancer** -> real meshes (apply prototypes x instance transforms; 40k city
  instances must be budgeted), or later a native instancer provider.
- **BasisCurves / Curves / NurbsCurves** -> tessellated `UsdGeom.Mesh` (approximate).
- **GeomSubset** -> per-subset material splits -> multiple mesh/material entries.
- **UsdSkel** -> bake per-frame skinned + blend-shape points into meshes (done
  2026-12-13 in the native helper; see Â§11.1).
- Cameras/lights are already imported; the helper keeps them in the flattened output.

### Phase 3 output (neutral archive)

- Emit the `GeoArchiveResult` contract directly (nodes / meshes / materials / anim
  samplers) as JSON or a small binary blob, so `ReadGeo` skips a second full tinyusdz
  parse (important for 13 M-vertex scenes) and can carry primvars/subsets/instancing
  without lossy USD round-trips.

### Natron-side wiring

- `GeoArchiveRuntime::loadFile` and `ReadGeo::loadGeoFromFile` route `.usd*` through the
  helper when available; fall back to the current direct tinyusdz read (legacy) with a
  clear status message when the helper is missing.
- Cache the flattened result keyed by `(source path, mtime, size, options, helper/usd
  version)` under a temp dir; delete on project close / LRU bound.
- Sequence handling: one helper run per resolved sequence frame (the existing
  `ensureSequenceFrameArch` LRU already provides the frame model).

## 5. Phases and acceptance

**Phase 0 - scope (this document).** Approve architecture and output mode.

**Phase 1 - composition helper + packaging.**
- Production helper (extend `flatten_usd.py`), bundled `usd-core`, `06-install` staging,
  `07-verify` round-trip, `ReadGeo` invocation + cache.
- Acceptance: `moorelane` loads (time-sampled enum + start-time sampling); `kitchen`,
  `kitchen_instanced`, `fullscene`, `humanfemale` parity unchanged or better; clean
  PATH headless `07-verify` DONE_OK.

**Phase 2 - geometry bakers.**
- PointInstancer, curves/NURBS tessellation, GeomSubset splits, UsdSkel rest/animation.
- Acceptance: `city` renders (compare to Blender, IoU/EV); `classroom` authored
  `depth_rel` drops from 0.264 toward 0 (curves present); no regression on Tier-1 calib.

**Phase 3 - neutral archive + fidelity.**
- Direct `GeoArchiveResult` output, deeper `UsdShade`/primvars, time-sampled animation.
- Acceptance: single parse per file (no double read); material parity on classroom /
  humanfemale; animation frame tests (`probe_usd_anim.py` equivalent).

**Phase 4 - hardening.**
- Cancellation, partial-failure UX, disk/temp limits, Linux/macOS pxr story, docs.

## 6. Packaging and build integration

- Vendor/pin `usd-core` (26.11, cp314) + `python-3.14.0-embed-amd64.zip` under
  `Natron/tools/usdhelper/vendor/` (gitignored); `06-install` unpacks them into
  `Natron-install/bin/usdhelper/`. Do **not** depend on Blender at runtime.
- Track the helper under `Natron/tools/usdhelper/`; install to
  `Natron-install/bin/usdhelper/` with `python/python.exe` + `usdhelper.py`.
- `ReadGeo` auto-discovers `<exe>/../bin/usdhelper`; `NATRON_USD_OPENUSD` /
  `NATRON_USD_HELPER_PY` / `NATRON_USD_HELPER_SCRIPT` remain as overrides.
- `06-install` stages the runtime + script; `07-verify` runs `usdhelper --version` and a
  minimal USD round-trip, and confirms `ReadGeo` still loads the existing USD fixtures.
- Keep tinyusdz and the `NATRON_HAVE_USD` gate as the fallback until the helper bundle
  ships everywhere.

## 7. Risks / mitigations

- **Size/perf**: `moorelane` (13 M verts) and `city` (40k instances) can make large temp
  `.usdc` files and slow expansion. Mitigate with scoped baking, budgeted expansion,
  native instancer later, and the Phase-3 single-parse archive.
- **Temp disk**: stream to a managed cache with LRU cleanup.
- **Version drift**: pin `usd-core`; helper reports its USD version in the manifest.
- **Lossy bakes**: curves/skinning become meshes (acceptable for import; document it).
- **Portability**: OpenUSD on macOS/ARM and Linux needs its own packaging decision
  (follow-up; the out-of-process boundary makes it a per-platform helper, not a Natron
  build change).
- **Licensing**: OpenUSD is Apache-2.0; compatible with Natron. Do not lift Blender's
  binaries; ship the `usd-core` wheel.

## 8. Decisions taken (2026-12-05)

1. **Output = neutral archive directly** (not a flattened `.usdc`). The helper writes
   `GeoArchiveResult`-shaped data; `ReadGeo` consumes it and skips the tinyusdz parse.
2. **PointInstancer = native instancer provider** in the engine (no mesh duplication).
3. **Build Phase 1 now.**

Remaining defaults unless changed: **skinning + blend shapes baked per frame
(done 2026-12-13)**; curves tessellated approximately; helper preferred for `.usd*`
with tinyusdz fallback on failure.

## 9. Immediate next actions (after approval)

1. Approve the architecture + output mode (decisions in section 8).
2. Build the Phase-1 helper (harden `flatten_usd.py`), stage `usd-core` cp314, wire the
   `ReadGeo` invocation + cache.
3. Run the harness on `moorelane`, `kitchen_instanced`, `humanfemale` and a Tier-1 calib
   regression; record results in `tools/usd-scene-tests/PROGRESS.md`.
4. Then start the Phase-2 geometry bakers (PointInstancer + curves first, since those are
   the two visible classroom/city gaps).

## 10. Implementation status (2026-12-05)

Shipped this session (opt-in, tinyusdz fallback intact):

- **`tools/usdhelper/usdhelper.py`** â€” pxr helper: opens/composes the stage, samples a
  time code, deinstances `instanceable`, emits the hierarchy + meshes (per-corner `st`
  and `displayColor`, orientation flip) + `UsdPreviewSurface` materials + **native
  `PointInstancer` records** + cameras/lights metadata; tessellates
  `BasisCurves`/`NurbsCurves` to 4-sided tubes.
- **`tools/usdhelper/NEUTRAL-ARCHIVE.md`** â€” `.usdarc` format (magic + JSON manifest +
  buffers blob).
- **`Engine/Dev/Scene3D/ReadGeoArchiveUsdNeutral.cpp`** â€” process launcher
  (`CreateProcess`, clears inherited `PYTHONHOME/PYTHONPATH`, redirected log) + neutral
  archive parser into `GeoArchiveResult`.
- **`ReadGeoImport.h/.cpp`** â€” `GeoArchiveInstancerData`/`GeoArchiveInstancerPrototype`,
  node `isInstancer`/`instancerIndex`/`isInstancerPrototype`, per-frame
  `instancerTransforms`, and the opt-in dispatch in `GeoArchiveRuntime::loadFile`
  (`NATRON_USD_OPENUSD=1`; fallback to tinyusdz on any failure).

Verified end-to-end (helper enabled): `usd_read_test.py` 17/18 (only the animation leg
fails â€” v1 is static); `city` loads 8 prototype meshes + 1 instancer / 40,000 instances;
`classroom` 894 meshes (incl. 112 curves) / 609,142 verts single; `humanfemale` 89 parts /
73,664 verts (exact truth match).

**Not yet done (next):**
1. ~~Consumer-side native instancer rendering~~ **DONE 2026-12-06**: `ArchiveProvider`
   gained `isInstancerAt`/`getInstancerAt`/`getMeshDataByMeshIndex`/
   `getMeshMaterialProviderByMeshIndex` (implemented by ReadGeo over the visible idx
   space; prototype meshes keyed by archive mesh index). SceneGraph emits
   `eSceneNodeInstancer`; Cycles builds one shared `ccl::Mesh` per prototype mesh index
   plus one `ccl::Object` per instance transform; ScanlineRender shares the VBO and
   draws once per instance (`GeoData::instanceTransforms`); Viewport3D draws prototype
   meshes per instance. Also fixed `tools/usd-scene-tests/scripts/flatten_usd.py`
   erasing PointInstancer arrays (it copied the empty default instead of the time
   sample). Verified: `city` rig IoU 0.998â€“0.9998, EV Â±0.03, PSNR ~72 dB vs Blender.
   **Prototype rows + overrides DONE 2026-12-07**: the helper emits each
   prototype's USD prim path/name, per-mesh prim paths/names and instance count;
   the neutral parser stores them on `GeoArchiveInstancerPrototype`;
   `ReadGeo::getEntryTree()` synthesizes prototype-root + prototype-mesh rows
   (real prim paths), and ArchiveTreeWidget marks the instancer rows (type
   "instancer", instance-count column) and lists prototypes as browse-only rows
   (their mesh rows are addressable by `GeoMaterialOverride`). `SceneGraph`
   resolves per-prototype overrides against prototype/mesh paths (exact,
   ancestor, or bare leaf) into `SceneNode::instancerPrototypeMaterial`, and
   Cycles builds a separate shared mesh per (prototype mesh, override) so one
   prototype can be re-shaded without touching the others. Verified with a
   2-prototype PointInstancer fixture (`usd_instancer_override.usda`):
   deterministic no-override renders are hash-identical, overriding
   `prototype_0/mesh_0` turns only its instances blue (avg R 0.52->0.30, B
   0.29->0.51) and `prototype_1` only its own (G 0.51->0.29); city reports
   `prototypes=8 instances=40000 first='/MediterraneanHills/Buildings/Prototypes/prototype_0'`.
   **Single-mesh mode** now flattens every instance into the merged mesh
   (`instancerWorld * instanceTransform` applied per copy; prototype material
   colors baked as face colors) instead of erroring "no triangle geometry
   found" when the file has only PointInstancer geometry. Verified: city single
   mode reports `0 parts, 80360000 verts, 24380000 faces | 1 instancer, 40000
   instances`, and the 4-instance fixture renders its two red + two green cubes
   at the authored positions.
2. ~~`listUsdSceneObjects` (Import Cameras/Lights) still uses tinyusdz~~ **DONE
   2026-12-06**: the helper now emits full `cameras[]`/`lights[]` records (rest world
   matrix with rootMatrix baked, authored-only lens/light values matching the tinyusdz
   leg) and `listUsdSceneObjectsViaHelper()` consumes them, reusing the geometry-load
   `.usdarc` when present; tinyusdz remains the fallback. `usd_camlight_test.py`
   DONE_OK on both paths.
3. ~~Animation samplers (xform/points time samples)~~ **DONE 2026-12-06**: the helper
   emits per-node composed-local-matrix samples (`anim.matrices`) and per-mesh point
   samples (`anim.points`) at authored time codes (absolute seconds); the neutral
   archive stores them on `GeoArchiveNodeData`/`GeoArchiveMeshData` and
   `evaluateUsdNeutralArchiveFrame()` interpolates them in-process (no pxr at render
   time). `usd_anim_cube` renders pixel-identical to the tinyusdz path and the smoke
   suite is 18/18 DONE_OK.
4. ~~`usd-core` staging + default helper~~ **DONE 2026-12-06**: `06-install` stages an
   official CPython 3.14 embeddable + `usd-core` 26.11 cp314 wheel at
   `Natron-install/bin/usdhelper/` (the MSYS2 Python cannot load the MSVC wheel:
   `python314.dll` vs `libpython3.14.dll`); `07-verify` runs `usdhelper --version` and a
   fixture round-trip. `usdOpenUsdHelperEnabled()` now defaults ON when a staged bundle
   or explicit env vars are present (`NATRON_USD_OPENUSD=0` forces the tinyusdz path);
   the dev `build-qt6` tree without a staged bundle still falls back to tinyusdz.

**2026-12-06 material fixes (helper parity):** once the helper became the default,
classroom rendered plain white. Three helper bugs were fixed in `usdhelper.py`:
(1) an unauthored/connected `emissiveColor` yielded `None`, and
`to_float3(None, [1,1,1])` enabled white emission on every material â€” only a real
value may enable emission now; (2) newer `pxr` returns a `UsdShade.ConnectableAPI`
from `GetConnectedSource()`, so `GetIdAttr()` threw and **all** texture maps were
dropped â€” the source is now normalized to a `UsdShade.Shader` (classroom textures
resolve again); (3) `inputs:normal` is filtered to real normal-map filenames (the
classroom asset wires AO/albedo images there). Also the helper cache key now includes
the helper script's size/mtime so a helper upgrade invalidates old `.usdarc` files.
Classroom authored now matches Blender's brightness (RGB avg 0.00166 vs 0.0019;
white before), humanfemale rig IoU 1.0, `usd_read_test` 18/18, camlight DONE_OK.

**2026-12-06 performance (MooreLane assembly):** `4004MooreLane_Assembly.usda` is10.4M verts / 10.6M faces / 707 meshes / 1144 nodes and is entirely left-handed.
Fixes: (1) helper NumPy path - pxr Vt arrays convert to NumPy with zero copy, the
left-handed winding flip is a vectorized per-face permutation, and buffer writing
uses `array` (helper 129 s -> ~5 s; NumPy shipped in `tools/usdhelper/vendor` and
staged by `06-install`); (2) the `.usdarc` is reused when the normalized source path + helper
content hash match (cold load ~6 s, reload ~0.6 s; GUI/Renderer share it; the
`%TEMP%` cache is bounded to ~4 GB); (3) multi-emit no longer bakes
mesh vertices per frame (that re-transformed 10.4M vertices on every frame
change); (4) SceneGraph caches local AABBs and the pivot pass no longer scans
every vertex per paint; (5) edge-index building is lazy/budgeted; (6) the 3D
viewport draws real geometry from a compact retained VBO above 2.5M triangles
(the AABB proxy stopgap was removed); (7) the helper wait and
neutral parse expose cancellable progress that pumps the GUI event loop. Parity
on classroom/kitchen/humanfemale/city is unchanged. The AABB proxy is a temporary
stopgap; see **`USD-PERFORMANCE-PLAN.md`** for the compiled-helper, GPU-VBO viewport,
retained SceneGraph and persistent-Cycles-sync plan (with Blender/Gaffer/Hydra
research).

## 11. Outstanding work â€” second-priority plan (2026-12-13, below ViewerPlus)

User decision 2026-12-13: the outstanding USD items below are the project's **second
priority** (user decision 2026-12-21: **ViewerPlus is now FIRST PRIORITY**, ahead of these USD tasks); the general perf work (persistent Cycles sync, retained/dirty SceneGraph)
continues after these phases. Order is value/dependency-driven: character rigging first
(the largest functional gap), then material/geometry fidelity, then native-helper
coverage and loading, cleanup last. Phase 1 shipped 2026-12-13 (Â§11.1).

| # | Feature | Size | Depends on |
|---|---|---|---|
| 1 | UsdSkel skinning + blend shapes | L (8â€“12 d) | **DONE 2026-12-13** (helper-baked, native 0.4.1) |
| 2 | GeomSubset multi-material splits | M (3â€“5 d) | **DONE 2026-12-13** (helper, native 0.5.0) |
| 3 | Deeper UsdShade (UV sets/transforms, channel routing, primvars) | M (4â€“6 d) | **DONE 2026-12-16** (primvar base color + per-map UV layers + texture scale/bias/wrap + Separate/Combine routing; native 0.11.0) |
| 4 | Subdivision surfaces + NURBS/curve fidelity | M/L (5â€“10 d, spike-gated) | **DONE 2026-12-13** (curve basis/NURBS evaluation + 12-sided tubes; native 0.7.0) |
| 5 | Native-helper coverage + load perf | M (5â€“8 d) | 1â€“4 (so the native path is not behind) — **coverage DONE, zero-copy reader DONE 2026-12-13, streaming/async DONE 2026-12-14; single-mesh OOM guard DONE 2026-12-15; progressive stream conversion DONE 2026-12-18 (0.23.0); parallel mesh conversion DONE 2026-12-18 (0.24.0); general shader networks DONE 2026-12-19 (0.25.0); procedural nodes DONE 2026-12-19 (0.26.0); shape-pattern nodes DONE 2026-12-19 (0.27.0); unifiednoise/flake DONE 2026-12-19 (0.28.0); exact MaterialX noise/flake parity DONE 2026-12-19 (0.29.0)** |
| 6 | Remove the frozen tinyusdz USD fallback | S (1â€“2 d) | **DONE 2026-12-15** (reader + `NATRON_HAVE_USD` gate removed; native helper is the sole path; `07-verify` green without overrides) |

### 11.1 UsdSkel skinning + blend shapes

Status 2026-12-13: **DONE in the native helper** (`usdhelper_native 0.4.1`).
Skinning was already implemented in 0.4.0 (per-frame LBS baked into
`anim.points`, subdivide-then-skin order for subdivision meshes); 0.4.1 adds
**blend shapes** (`UsdSkelBlendShapeQuery`: `skel:blendShapeTargets`, animated
`blendShapeWeights` mapped through the skinning query, applied to the cage
before subdivision/skinning). The engine needs no skin evaluation: the neutral
archive carries final per-frame vertex positions, so `evaluateUsdNeutralArchiveFrame`
interpolates them like any mesh animation. A skinned stage with no animation
keeps its rest/bind pose. The Python parity helper keeps an equivalent
`UsdSkel.BakeSkinning` path (dev/parity wrapper only).

Fixtures: `usd_skel_cube.usda` (2-joint column, 90 deg tip rotation frames
1-11) and `usd_skel_morph.usda` (static pose + `Bulge` blend shape 0->1),
both authored by `tools/usd-samples/make_usd_skel_sample.py`; both legs are in
`usd_read_test.py` via the local manifest (22/22 PASS). Verified on
`HumanFemale.walk.usd`: native bakes 89/89 meshes x 29 frames (139 MB archive,
anim range 101-129 @24fps) and `ReadGeo` reports `89 parts, 322005 verts,
320499 faces | USD | UVs | anim`.

Acceptance (2026-12-13, parity policy): render parity is only measured on the
feature intersection of the two importers; features Blender does not implement
are validated against the **USD standard** (pxr), never against Blender. See
`tools/usd-scene-tests/README.md`. `tools/usd-samples/usd_skel_numeric_test.py`
compares the neutral archive against a pxr reference generated by
`usd_skel_pxr_ref.py`: for the fixtures, `UsdSkel.BakeSkinning` (which applies
blend shapes) at all 11 time codes; for `HumanFemale.walk.usd`, the per-prim
`UsdSkel.SkinningQuery.ComputeSkinnedPoints` path plus the skeleton-space â†’
mesh-local conversion (`skelWorld * inv(meshWorld)`), because BakeSkinning does
not bake meshes whose `skel:skeleton` binding is inherited (eyes/nails/hair stay
in bind pose). PASS: cube/morph bbox+probes at 11 codes, walk 89 meshes /
73664 cage verts Ã— 4 frames (bbox, coord sums, vertex counts). Blender is not a
valid reference for this rig (negative-determinant bone matrices; its importer
skips the skeletal animation). `humanfemale_walk` is therefore `parity:
"exclude"` in the render harness, and `humanfemale` (whose harness beauty has
always rendered near-black) is `parity: "geometry"` (depth/silhouette only).

Inbetween blend shapes' point and normal offsets are consumed (meshes helper
0.14.0, curves 0.17.0); curves apply blend shapes before skinning and basis
evaluation — see §11.14. Remaining limit: arbitrary non-offset inbetween
channels do not exist in the UsdSkel schema.


### 11.2 GeomSubset multi-material splits

Status 2026-12-13: **DONE in the native helper** (`usdhelper_native 0.5.0`).

- For each `UsdGeom.Mesh` with `GeomSubset` children (`elementType=face`,
  `familyName=materialBind`) the helper emits one mesh entry per subset, each
  bound to the subset's `material:binding`. The vertex, UV, vertex-color and
  per-frame point buffers are computed once and **shared** by every entry; only
  the face lists are sliced. The split is taken **after** subdivision by
  mapping each refined face back to its cage face through the Catmull-Clark
  levels (`advanceFaceParent`), so subset material boundaries follow the limit
  surface instead of re-refining each subset separately. Faces not covered by
  any material subset are emitted as a synthetic `__remaining` entry bound to
  the mesh's own material. The mesh prim becomes a plain group node and the
  subset prims become its mesh children (entry tree keeps them grouped under
  the parent mesh path; no faces render twice). Other subset families
  (`elementType != face` or `familyName != materialBind`) stay in the parent
  entry.
- **Acceptance**: new tracked fixture `usd_subset_cube.usda` (2 red +
  4 blue faces, distinct materials) generated by
  `tools/usd-samples/make_usd_subset_sample.py`; `usd_subset_test.py` PASS -
  2 mesh entries share the point buffer, disjoint face sets cover all 6 faces,
  materials `Red`/`Blue` bound per subset, merged single-mesh mode still loads.
  Classroom: `1861 entries (1001 xform + 860 mesh)`, 77 materials, 22 mesh
  parents now carry multiple subset children with distinct materials (e.g.
  `base_metal` vs `base_PlastiqueNoir`). Parity draft re-run: classroom
  authored IoU 1.0, EV **-0.431 -> -0.286**, PSNR 41.07; rig unchanged
  (the classroom residual is the known BasisCurves tessellation gap, Â§11.4).
  `usd_read_test` 22/22 and the skinning numeric acceptance remain green.

### 11.3 Deeper UsdShade

Status 2026-12-18: **DONE in the native helper** (`usdhelper_native 0.22.0`,
built up in increments 0.6.0 / 0.10.0 / 0.11.0 / 0.22.0); the helper bakes the
material's UV choice into the mesh entry, and the engine consumes per-map UV
layers, texture FX and normalized texture-expression graphs through
`MaterialProvider` / `CyclesRenderer`. `Material3D` exposes matching UV-layer/FX
knobs for its texture inputs (§11.19).

- **Base color from any float3 primvar**: `diffuseColor` connected to
  `UsdPrimvarReader_float3` now records the primvar name
  (`baseColorPrimvar`) instead of special-casing `displayColor`; the mesh
  entry emits that primvar as vertex colors (`Col` is used by 6 classroom
  materials / 136 meshes). Falls back to `displayColor` when the named primvar
  is absent.
- **UV set + `UsdTransform2d`**: `UsdUVTexture.inputs:st` is followed through
  an optional `UsdTransform2d` (scale -> rotation -> translation) to a
  `UsdPrimvarReader_float2`; the UV set name and 2x3 affine transform are
  recorded per texture input (`diffuse`/`metallicRoughness`/`opacity`/`normal`).
  The **diffuse** set/transform is baked into each mesh entry's UVs, which is
  exact because a `materialBind` subset already owns its own entry (and the
  classroom corpus shares one transform across all maps of a material).
- **Acceptance**: new fixture `usd_shade_cube.usda` +
  `tools/usd-samples/usd_shade_test.py` PASS - the `Col` primvar becomes vertex
  colors, `st2` is selected, and `scale=(2,3)/translate=(0.1,0.2)` shows up in
  the baked UVs (`{(0.1,0.2),(0.1,0.95),(1.1,0.2),(1.1,0.95)}`). Classroom
  draft parity unchanged within noise (authored IoU 1.0, EV -0.286 -> -0.288,
  PSNR 41.07 -> 41.02; the `Col` meshes contribute little at this camera and
  Blender also honours them). `usd_read_test` 22/22, subset and skinning
  numeric acceptance green.
- **PBR polish (helper 0.18.0)**: `specularColor` (constant + texture) now
  maps to Cycles' Specular Tint color, and `displacement` height textures map
  to Cycles Displacement with texture scale/bias folded into Scale/Midlevel and
  method Both (matching Blender's USD importer). See §11.15.
- **Constant networks (helper 0.20.0)**: `multiply`/`divide`/`subtract`/`add`/
  `mix`/`lerp` arithmetic networks over constants (scalar or color3) feeding
  UsdPreviewSurface inputs are evaluated and folded into the material's fields
  (§11.17).
- **General networks DONE 2026-12-19 (helper 0.25.0, §11.21)**: function
  nodes beyond arithmetic (`clamp`/`saturate`/`min`/`max`/`abs`/`sqrt`/
  `power`/`exp`/`log`/trig/`floor`/`ceil`/`round`/`fract`/`trunc`/`sign`/
  `modulo`/`step`/`smoothstep`/`remap`/`invert`/`negate`/`multiply_add`),
  vector ops (`luminance`/`dot`/`cross`/`normalize`/`length`/`distance`),
  `UsdPrimvarReader_float`/`_float3` graph leaves (mesh `primvars[]` channels),
  `UsdShadeNodeGraph` output traversal and `ND_constant`/`ND_convert`/
  `ND_swizzle`/`ND_image_*` aliases. Procedural shader nodes are covered by
  helper 0.26.0 (§11.22) and shape patterns by 0.27.0 (§11.23); Cycles remains
  the fidelity target and viewport/Scanline still do not sample file textures. Texture arithmetic and
  multi-texture `Combine` were covered by helper 0.22.0 (§11.20).

### 11.4 Subdivision surfaces + NURBS/curve fidelity

Status 2026-12-13: **DONE in the native helper** (`usdhelper_native 0.7.0`);
periodic NURBS + adaptive sampling follow-up **DONE 2026-12-17**
(`usdhelper_native 0.16.0`, see section 11.13). Catmull-Clark subdivision was already
baked (creases, per-mesh budget, subdivideâ†’skin); the gap was **curve
evaluation**: the helper built a 4-sided tube straight through the authored
control points, so cubic bases and NURBS were imported as coarse polylines.

- **BasisCurves**: `linear` keeps the authored polyline; `cubic` is evaluated
  per basis (`bezier` control-point segments, uniform `bspline`, interpolating
  `catmullRom`) with `NATRON_USD_CURVE_SEGMENTS` samples per span (default 8,
  1..32); `periodic` wrap is supported for B-spline/Catmull-Rom. Per-point and
  per-curve `widths` interpolate linearly along each span.
- **NURBS**: de Boor evaluation from `order`/`knots`, rational when
  `pointWeights` are authored (homogeneous de Boor; a unit-circle fixture now
  lands on radius 1); sampled per non-zero knot span in the valid domain
  `[knots[order-1], knots[numPoints]]`; periodic NURBS (extrapolated open
  knots: `knots[0] != knots[1]`, `knots[-1] != knots[-2]`) are supported from
  helper 0.16.0 with the closing seam at the domain end instead of a fallback.
- **Adaptive sampling (helper 0.16.0)**: each cubic span starts with
  `NATRON_USD_CURVE_SEGMENTS` uniform intervals and recursively splits any
  interval whose midpoint deviates from its chord by more than
  `NATRON_USD_CURVE_ADAPTIVE_TOL` (relative to chord length; default 0.075,
  `0` disables) up to `NATRON_USD_CURVE_ADAPTIVE_DEPTH` (default 4, 0..8).
  The default tolerance keeps all existing fixture ring counts unchanged;
  the high-curvature teardrop gains samples.
- **Tube fidelity**: cross-section raised from 4 to `NATRON_USD_CURVE_SIDES`
  (3..16, default 12) and the round profile now uses a rotation-minimizing
  (parallel-transport) frame; a curve with authored `normals` renders as a flat
  **ribbon** by default (`NATRON_USD_CURVE_PROFILE=auto|round|ribbon`).
  `--report` records `curvePrims`, `curveControlPoints`, `curveOutputPoints`,
  `curveSides`, `curveSegmentsPerSpan`, `curveAdaptiveTolerance`,
  `curveAdaptiveDepth`, `curveAdaptiveSplits`, `curveProfile`, `curveRibbons`.
- **Acceptance**: new fixture `usd_curves.usda` (linear + Bezier + B-spline +
  Catmull-Rom + quadratic NURBS, per-point widths, rational NURBS circle and a
  normals-backed ribbon) and `usd_subdiv_cube.usda`; `usd_curve_test.py` PASS -
  per-basis ring counts, Bezier/NURBS ring centres match analytic evaluation
  (5e-4), rational circle radius 1 (3e-3), ribbon 2 verts/sample, subdiv level-1
  cage is exactly 26 verts / 24 faces. Classroom authored parity: IoU 1.0,
  **EV -0.288 -> -0.081** (4-sided -> 12-sided tubes; residual cut 3.5x),
  PSNR 41.02 -> 38.51 (brighter curves redistribute local pixels), rig IoU
  0.909/0.952/0.983 -> 0.915/0.955/0.987. Tier-1 calibration untouched;
  `usd_read_test` 22/22, subset/shade/skinning acceptance green.
- **Skinned curves (helper 0.15.0)**: joint skinning and per-frame curve
  `anim.points` DONE - see §11.12.
- **Ranges/normals/blend shapes (helper 0.17.0)**: NURBS `ranges` domain
  narrowing, analytic curve normals, and curve blend shapes are DONE - see
  §11.14.
- **Remaining**: exact circular cross-section (the n-gon is a polygon).

### 11.5 Native-helper coverage + load perf

Status 2026-12-17: **coverage DONE; load perf partial.**

- `usdhelper_native.exe` (0.18.0) covers instancers (including animated
  per-prototype instance transforms), curves (rational and periodic NURBS,
  `ranges` narrowing, adaptive sampling, round/ribbon profiles, per-corner
  normals, blend shapes), animation, skinning, blend shapes, GeomSubset splits
  and the deeper-UsdShade subset (including specularColor and displacement
  maps), so **all Tier-1 scenes load natively; there is no Python-helper
  fallback left** (the engine's USD path is native-only).
  Remaining coverage gaps: none known beyond exact circular tube silhouettes
  (documented limitation). See §11.14 for the 0.17.0 additions and §11.15 for
  the 0.18.0 polish.
- **Load perf**: the neutral-archive reader is **memory-mapped/zero-copy**
  (`NATRON_USD_NO_MMAP=1` restores the buffered path), the helper streams the
  archive over a pipe (`--stdout`) so the cold path has no intermediate write
  (the cache is persisted in the background), and the GUI load is
  **non-blocking**: a background prefetch + 150 ms timer adopts the archive
  while the previous geometry stays visible (`NATRON_USD_ASYNC_LOAD=0`
  disables; headless stays synchronous). Measured on `4004MooreLane...usda`
  (hierarchy): cold 2.83 s (streamed), warm 0.37 s; GUI `filename` setValue
  returns in ~2 ms.
- **Progressive stream conversion DONE 2026-12-18 (helper 0.23.0):** the
  `--stdout` pipe no longer waits for the entire archive. The helper writes a
  `USDSTRM1` header immediately, emits each binary buffer chunk live as the
  walk converts (no helper-side archive buffering), and appends the manifest
  plus a footer (marker + length). The engine splits body/manifest directly
  from the received stream for parsing and converts it to a normal `USDARC1`
  cache in the background; `--out` and cache files remain `USDARC1`. This
  removes the conversion-before-stream wait and the helper's full-archive
  memory copy.
- **Parallel mesh conversion DONE 2026-12-18 (helper 0.24.0):** top-level prim
  subtrees are converted concurrently by cloned `Emitter` chunks on a
  `std::thread` pool (`NATRON_USD_HELPER_THREADS`; default hardware
  concurrency capped at 32, `1` = sequential reference, `0`/unset = auto).
  The parent merges finished chunks back in DFS order (materials deduped by
  bound-material path and UV layers remapped, buffer refs rebased, nested
  instancers/meshes re-indexed), so the archive/stream bytes are identical at
  every thread count. Large transient buffers and output chunks come from a
  shared size-class pool so workers reuse hot pages instead of faulting fresh
  megabytes. Synthetic 83 MB / 120-mesh fixture: conversion 0.25 s sequential
  -> 0.084 s at 8 threads (~3.0x); before pooling 0.40 s -> 0.20 s. 700-mesh
  fixture: 0.39 s -> 0.12 s. `NATRON_USD_HELPER_TRACE=1` prints a `[perf]`
  line (per-phase times, CPU utilization, summed task/merge wall, task count).
- **Single-mesh OOM guard DONE 2026-12-15:** `ReadGeo::loadSceneGeo` estimates the
  flatten-every-instance cost (`totalVerts*12 + totalFaces*96` bytes) and, when it
  exceeds 80% of the available physical memory (`geoAvailableMemoryBytes()`, new
  `Engine/Dev/Scene3D/ReadGeoMemory.cpp`; override with `NATRON_USD_SINGLE_MAX_GB`),
  refuses the load with a persistent error telling the user to switch off
  "Output Single Mesh" (hierarchy mode), instead of exhausting RAM. Small instancer
  fixtures and hierarchy mode are unaffected.
- **Remaining**: streaming, cache conversion and parallel mesh conversion now
  overlap; the perf-plan tail (persistent Cycles sync, retained/dirty
  SceneGraph) is next.

### 11.6 Remove the frozen tinyusdz fallback

**DONE 2026-12-15.** The legacy in-process tinyusdz reader was deleted
(`Engine/Dev/Scene3D/ReadGeoArchiveUsd.cpp`) along with `NATRON_HAVE_USD` (CMake
option/define) and the tinyusdz library build/link block (`Natron/libs/CMakeLists.txt`).
The `GeoArchiveRuntime::usdStage` member and the tinyusdz entry points
(`loadUsdArchiveImport`, `freeUsdStage`, `evaluateUsdArchiveFrame`,
`listUsdSceneObjects`) are gone; USD extensions are always listed and USD dispatch
goes only through `loadUsdArchiveViaOpenUsdHelper` / `listUsdSceneObjectsViaHelper`.
The helper bridge now vendors `nlohmann/json` under
`Natron/libs/nlohmann_json/nlohmann/` (previously it came from the tinyusdz tree).
Bundles without a staged helper report USD import as unavailable; there is no
fallback reader.
- **Acceptance**: no code path imports USD through tinyusdz; `07-verify` green without
  `NATRON_USD_OPENUSD` overrides; docs/README updated. All USD test scripts
  (`usd_read_test` 24 legs, curve/subset/shade/camlight/skel-numeric) `DONE_OK`.

### 11.7 Fidelity batch (2026-12-15)

DONE: purpose proxy/guide + inherited `visibility=invisible` filtering;
primitive gprims (Sphere/Cube/Cylinder/Cone/Capsule/Plane tessellated into mesh
entries with UVs); UsdGeomPoints (octahedron-splat mesh, per-point widths);
emissive texture (`emissiveMapPath` -> `GeoImportMaterial` -> MaterialProvider
-> Cycles emission map); camera DoF (`fStop` + `focusDistance` mpu-scaled ->
Camera3D knobs). Fixture `usd_fidelity_batch.usda` + `usd_fidelity_test.py`;
all USD suites DONE_OK.

### 11.8 Per-map UV sets (2026-12-16)

DONE (helper `usdhelper_native 0.10.0`): a material texture map
(metallicRoughness / opacity / emissive / normal) whose `UsdPrimvarReader_float2`
set or `UsdTransform2d` chain differs from the diffuse map gets its own
per-corner UV layer in the archive: `meshes[].uvLayers[] = {name, uvs}` (name
`UVL<matIdx>_<slot>`) plus `materials[].<slot>UVLayer = name` (and the
diffuse layer as `diffuseUVLayer`). `MeshData::uvLayers` carries them through
the engine; `ReadGeo` merges them in single-part and merged builds
(`appendArchiveMesh`, zero-padding parts without a layer);
`MaterialProvider` exposes `getMaterial*UVLayer`; `CyclesRenderer` binds each
map's `ImageTexture.vector` through `ccl::UVMapNode(attribute=<layer>)` (no
Cycles modification needed). Primary `uvs` stay the diffuse set/transform
(viewport/Scanline unchanged; `reverseMeshWinding` swaps the layer corners).
Fixtures: `usd_shade_cube.usda` MultiUV cube + `usd_shade_test.py` archive
checks; `usd_uvlayer_render_test.py` Cycles render (emissive reads `st2` ->
green; falls back to standard `st` -> red). Helper 0.18.0 extends per-map
UV/FX layers to `specularTint` and `displacement` (see §11.15). Remaining:
subdivided meshes are skipped (guard on the cage corner count); `Material3D`
per-map inputs are now implemented (§11.19).

Deferred (not cheap): animated
PointInstancer transforms (helper samples one time code; archive has no
instancer animation channel), preserved `instanceable` native instancing
(helper deinstances by design), IES light profiles (no Light3D IES knob).
doubleSided needs no change: viewport/Scanline do not cull regular meshes and
Cycles is two-sided by default.

### 11.9 UsdUVTexture scale/bias, wrap modes, Separate/Combine routing (2026-12-16)

DONE (helper `usdhelper_native 0.11.0`):

- **Helper** (`tools/usdhelper/native/usdhelper_native.cpp`): map resolution now
  goes through a recursive `resolveTex` that follows `Separate`/`Combine` shader
  ids (matched by lowercase `"separate"` / `"combine"` in the node name) and
  component names (`r/g/b/a`, `x/y/z/w`, `outr/outg/...`, `in1..in4`). It records
  the leaf texture path, channel and per-component mapping, plus each
  `UsdUVTexture`'s `scale[4]`/`bias[4]` (float4; vec3/scalar tolerated) and
  `wrapS`/`wrapT` tokens. `TexRef` keeps the existing `st` UV-set/transform.
  The material entry gains `<prefix>Scale`/`Bias`/`WrapS`/`WrapT` for
  `diffuse|roughness|metallic|opacity|emissive|normal` (`storeFx`), emitted
  only when non-default.
- **Archive + engine**: `GeoImportTextureFx` (`ReadGeoImport.h`) and the six
  `GeoImportMaterial::*Fx` fields; `ReadGeoArchiveUsdNeutral.cpp` parses the
  fields; `MaterialProvider::getMaterialTextureFx(slot, MaterialTextureFx&)`
  (slots: diffuse/roughness/metallic/normal/emission/opacity) is implemented by
  `RGEntryMaterialAdapter` and the merged adapter (`ReadGeo.cpp`; a merged
  diffuse FX entry returns false when the merged texture is live, matching the
  map-path rule).
- **Cycles** (`CyclesRenderer.cpp`): wrap tokens map to texture extension
  (`clamp`->`EXTEND`, `black`->`CLIP`, `mirror`->`MIRROR`, else `REPEAT`);
  because Cycles has one extension per texture, a disagreement between S and T
  uses clamp > black > mirror > repeat. `scale`/`bias` become VectorMath
  MULTIPLY / ADD on the colour (`diffuse` incl. base-color/vertex-color/particle
  paths, `emissive`, `normal`) or Math MULTIPLY / ADD on the selected channel
  (`roughness`, `metallic`, `opacity`); channel 3 (alpha) samples
  `tex->output("Alpha")` since SeparateColor only exposes RGB.
- **Fixtures/tests**: `usd_shade_cube.usda` gains `FxCube`/`MatFx` (diffuse
  scale+bias+clamp/black, roughness via `Separate(outg)` on channel r, metallic
  via `Combine(in2)<-tex.r` -> `Separate(outg)`); `usd_shade_test.py` asserts
  all archive FX fields (including that identity maps omit them) and the mesh
  count (4 cubes). New `usd_shade_fx_render_test.py` renders three emission
  cubes through a repeat + clamp + scale/bias texture and checks pixel colours
  (left red, middle green, right (0.5,0.25,0)). Both DONE_OK.
- **Limitations**: the legacy single-leaf map path still cannot represent
  arithmetic over textures or a Combine over multiple textures; helper 0.22.0
  emits a normalized `<slot>Graph` DAG for those networks instead (§11.20).
  Single-leaf Combine/rewiring that fits the legacy fields remains handled as
  before. The archive-driven FX path remains separate from `Material3D`'s knobs
  (§11.19).

### 11.10 Authored normals (2026-12-16)

DONE (helper `usdhelper_native 0.12.0` static, `0.13.0` per-frame; Cycles
fidelity; Viewport3D + ScanlineRender 2026-12-18):

- **Helper** (`usdhelper_native.cpp`): reads `UsdGeomPointBased.normals` and
  `GetNormalsInterpolation()` (`vertex`, `faceVarying`, `uniform`, `constant`;
  `varying`/unknown inferred from the authored count) and emits
  `meshes[].normals` per face corner (parallel to `faceIndices`) plus
  `hasNormals`. Corner order follows the `leftHanded` cage reversal, the
  static skinned pose applies the per-vertex inverse-transpose skin normal
  matrix, and prototype bake transforms apply their inverse-transpose
  (`normalMatrixFromColumns`). Normals are normalised. Emitted for all
  non-subdivided (level 0) meshes (subdivision owns limit normals). Animated /
  skinned meshes also get `anim.normals` (helper 0.13.0): one per-corner block
  per point time sample, each frame's authored cage normals transformed by
  that frame's skin normal matrix (`skinMatricesAt` + `skinNormalMatrices`).
  Helper 0.14.0 adds blend-shape normal offsets (including inbetweens and
  sparse `pointIndices`, resolved via `ComputeSubShapeWeights`) for
  `vertex`/`varying` authored normals before skinning + renormalise, matching
  OpenUSD's `ComputeDeformedNormals` / `BakeSkinning`; `faceVarying`/`uniform`/
  `constant` normals skip the normal offsets (OpenUSD limitation). The sparse
  point-index mapping also fixes point deformation for inbetweens and
  multi-shape targets (`blendShapeIndices` vs `subShapeIndices`).
  GeomSubset entries slice the
  corner normals alongside UVs/colors.
- **Archive + engine**: `MeshData::normals` + `hasNormals` (per face corner;
  topology is NOT split, so `numVertices` / `info` counts and all consumers
  stay unchanged). `ReadGeoArchiveUsdNeutral.cpp` parses and validates the
  buffer plus `anim.normals` (`GeoArchiveMeshData::animNormals`); at each
  frame `evaluateUsdNeutralArchiveFrame` samples the corner-normal track like
  the vertex track and renormalises. `appendArchiveMesh` merges it with zero
  padding, transforms baked world matrices by inverse-transpose + renormalise,
  and the merged builder drops the whole set if any part lacks normals;
  `reverseMeshWinding` swaps the corner normals and negates them.
- **Cycles** (`CyclesRenderer.cpp`): new `splitMeshByCornerNormals` expands
  the local Cycles mesh only where a vertex's corner normals disagree
  (tolerance 1e-3, so smooth faceVarying normals stay un-split) and feeds
  `ATTR_STD_VERTEX_NORMAL`, for both the main scene-node path (including the
  merged mesh) and native PointInstancer prototype meshes. Render-time
  subdivision ignores authored normals, so splitting is skipped then.
- **ScanlineRender** (`ScanlineRender.cpp`): `buildGeoMeshFromMeshData`
  consumes `MeshData::normals` for the main geo path, instancer prototypes
  and archive entries. Shared vertices are split where corner normals differ
  (1e-3) or per-corner UVs differ (1e-5); degenerate authored normals fall
  back to the triangle geometric normal and invalid triangles to the
  winding-derived smooth path.
- **Viewport3D** (`Viewport3D.cpp`, `Viewport3DMeshCache.cpp`): the face-lit
  shader and the quantized GPU mesh cache feed per-corner authored normals
  (`u_normalMatrix` path), averaging valid corners per vertex where needed
  and falling back to the winding/face normal when all authored normals are
  degenerate or absent.
- **Fixtures/tests**: `make_usd_normals_sample.py` writes
  `usd_normals_cube.usda` (`HardCube` faceVarying flat normals on 8 verts,
  `SmoothQuad` vertex normals, `HardCubeLH` leftHanded) and
  `usd_normals_anim.usda` (`SpinQuad`: animated points + vertex normals,
  (0,0,1) at frame 1 -> (0,-1,0) at frame 11); `make_usd_skel_sample.py`
  authors radial vertex normals on the skinned column (top ring rotates with
  the Tip joint); its `Bulge` morph also carries an inbetween at weight 0.5,
  sparse `pointIndices` and `normalOffsets`; `usd_normals_test.py` checks the
  archive (including `anim.normals` for `SpinQuad`, the 11-sample skinned
  column, and morph normals at frames 1/6/11); `usd_normals_render_test.py`
  renders two lit quads with authored normals `(1,0,0)` vs `(0,0,1)` and
  asserts the dim/bright ratio; `usd_normals_scanline_test.py` renders the
  same fixture through ScanlineRender (headless OpenGL) and asserts the same
  ratio; the Viewport3D result was verified in a GUI session (left quad lit
  101 vs right 154). All 15 USD suites DONE_OK (2026-12-18).
- **Limitations**: authored normals are ignored for subdivided meshes;
  `Material3D` does not consume authored normals; `usdhelper.py` (Python
  parity helper) does not emit them; blend-shape normal offsets skip
  `faceVarying`/`uniform`/`constant` normals (same as OpenUSD `BakeSkinning`).

### 11.12 Skinned curves (2026-12-17)

DONE (helper `usdhelper_native 0.15.0`): `UsdGeom.BasisCurves`/NURBS control
points are evaluated at each skeleton time sample and emitted as per-frame curve
`anim.points`.

- **Helper** (`usdhelper_native.cpp`): `tessellateCurves` resolves
  `skinSetup`/`GetSkinningQuery`/`GetSkelQuery` and delegates to
  `buildCurveGeometryAt` per time sample. Control points are skinned with
  `ComputeSkinningTransforms` + `ComputeSkinnedPoints` in skeleton space, then
  converted to mesh-local by `skinWorld * inv(meshWorld)` (`UsdGeomXformCache`)
  before basis evaluation; ribbon authored normals go through
  `ComputeSkinnedNormals` plus the inverse-transpose skin normal matrix and are
  renormalised. Frames come from the authored stage time range (fallback: >1
  point time samples), topology is checked against the rest frame, and
  `anim.times` = `t / timeCodesPerSecond` with flat F32 `anim.points`; curve
  stats are counted once (rest frame only).
- **Fixture / acceptance**: `make_usd_curve_sample.py` writes
  `usd_skel_curves.usda` — `/SkelCurveScene` with a 2-joint `Root`/`Tip`
  skeleton, Tip rotated 90° about X at frame 11 (11 frames, 24 tps), a linear
  `Curve` (points `(0,0,0)`, `(0,1,0)`, `(0,2,0)`, joint indices `[0,0,1]`) and
  a normals-backed `Ribbon` at x=1. `usd_curve_test.py` checks rest rings, 11
  anim frames, frame-11 deformed rings (`(0,0,0)`, `(0,1,0)`, `(0,1,1)`) and
  skinned ribbon normals. All USD suites and `07-verify` DONE_OK.
- **Limitations**: blend shapes on curves are now applied (helper 0.17.0,
  §11.14); the §11.4 curve tessellation limits still apply.

### 11.13 Curve fidelity follow-up: periodic NURBS + adaptive sampling (2026-12-17)

DONE (helper `usdhelper_native 0.16.0`): periodic NURBS evaluation and per-span
adaptive midpoint refinement for cubic bases and NURBS.

- **Helper** (`usdhelper_native.cpp`): `sampleCurveGeometry` now starts from the
  evaluated domain start (`evalNurbs` at `knots[order-1]`) rather than the raw
  first control point, supports the USD periodic NURBS convention (extrapolated
  open knots, domain `[knots[order-1], knots[numPoints]]`, periodic control
  point/radius wrapping for widths) and emits the closing seam at the domain end
  without an extra duplicate ring; periodic BasisCurves also emit the evaluated
  segment start and no longer append a duplicate ring. `appendSpanSamples` /
  `appendAdaptiveInterval` recursively refine each base interval while the
  midpoint-to-chord deviation exceeds `NATRON_USD_CURVE_ADAPTIVE_TOL` relative
  to chord length (default 0.075, `0` disables), capped by
  `NATRON_USD_CURVE_ADAPTIVE_DEPTH` (default 4, 0..8). `--report` adds
  `curveAdaptiveTolerance`, `curveAdaptiveDepth`, `curveAdaptiveSplits`.
- **Fixtures / acceptance**: `usd_curves.usda` adds `NurbsPeriodic` (quadratic
  diamond, n=6, order 3, uniform knots 0..8, domain [2,6], z=5) and
  `AdaptiveBezier` (cubic teardrop with midpoint deviation above 0.075, z=6).
  `usd_curve_test.py` checks the periodic ring count, de Boor spine at the
  domain-span samples and seam closure, and that the adaptive Bezier refines
  beyond 1+STEPS rings with centres matching the recursively refined times;
  all existing fixture counts remain unchanged at the default tolerance. All
  USD suites and `07-verify` DONE_OK.

### 11.14 Curve ranges/normals/blend shapes + animated PointInstancer (2026-12-17)

DONE (helper `usdhelper_native 0.17.0`).

- **NURBS `ranges`**: `buildCurveGeometryAt` reads per-curve `(vmin, vmax)`
  pairs at the sampled time and passes the curve's pair into
  `sampleCurveGeometry`, which clamps it to the valid domain
  `[knots[order-1], knots[numPoints]]`; the initial ring is evaluated at the
  clipped domain start with the radius from the span containing that parameter
  (not control point 0). The non-periodic NURBS width mapping now uses control
  indices `j - degree` / `j - degree + 1`, matching the periodic path.
- **Curve normals**: curve entries emit `normals` + `hasNormals` per face
  corner. Round tubes carry analytic radial per-corner normals (smooth shading
  independent of the n-gon face winding); ribbons carry
  `normalize(cross(side, tangent))` geometric normals. Animated/skinned/blended
  curves emit per-frame `anim.normals` alongside `anim.points`.
- **Curve blend shapes**: `setupCurveBlend` / `CurveBlendState` resolve
  `skel:blendShapeTargets` for skinned and non-skinned curves. Skinned curves
  use `skinQuery.GetBlendShapeMapper()`; non-skinned curves fetch the inherited
  `UsdSkelAnimation` via `GetInheritedAnimationSource()` (ancestor fallback) and
  `GetAnimQuery()` without `Populate()`, mapping animation
  `blendShapeWeights` (`GetBlendShapeOrder`) to the prim's `skel:blendShapes`
  targets. Point offsets and normal offsets (inbetweens + sparse `pointIndices`
  via `ComputeSubShapeWeights`) are applied before skinning and basis
  evaluation; authored ribbon normals take blended normal offsets before
  `ComputeSkinnedNormals`. Per-frame animation is emitted when
  `skinned || blendActive`.
- **Animated PointInstancer**: the helper collects the union of authored time
  samples of `positions`, `orientations`, `scales`, `protoIndices`; when more
  than one it samples `ComputeInstanceTransformsAtTime` per time, groups by
  `protoIndices`, requires per-prototype counts to equal rest counts at every
  time (static membership; otherwise omits animation), and emits per-prototype
  `anim.times` + frame-major `anim.transforms` (`times.size()*N*16`). Engine:
  `GeoArchiveInstancerPrototype::animTimes/animTransforms`, parser,
  `evaluateUsdNeutralArchiveFrame` fills
  `GeoArchiveFrameEval::instancerTransforms` (concatenated prototypes), new
  `ArchiveProvider::getInstancerAtTime` default and `ReadGeo` override
  (replaces prototype `restTransforms` from the frame eval; sequence mode key
  0, otherwise the `frameOffset` mapping), `getMeshDataByMeshIndex` now honors
  `time` for animated/skinned prototype meshes, the flatten path uses the frame
  eval instancer transforms, and `CyclesRenderer` / `ScanlineRender` call
  `getInstancerAtTime`.
- **Fixtures / acceptance**: `make_usd_curve_sample.py` adds `NurbsRanged`
  (range `[0.5, 1.5]` clipping both spans + per-point widths) and
  `usd_skel_curve_morph.usda` (non-skinned `MorphCurve`, skinned
  `SkinnedMorphCurve`, normals-backed `MorphRibbon`; `Bulge` with inbetween
  `Mid` at weight 0.5, sparse `pointIndices`, point + normal offsets, weights
  0 -> 1 frames 1..11). New `make_usd_instancer_sample.py` +
  `usd_instancer_anim.usda` (2 prototypes, static `protoIndices [0,1,0,1,0]`,
  positions moving +1 Y at frames 1/11). `usd_curve_test.py` checks range
  centres/radii, tube radial normals, ribbon geometric normals, skinned
  curve/ribbon `anim.normals`, inbetween point offset (0.2 at frame 6, not 0.5),
  skinned morph, and ribbon normal-offset tilt. New `usd_instancer_test.py`
  checks rest grouping, animated `anim.times`/`transforms`, and a Cycles render
  of frames 1 and 11 whose lit-pixel centroid moves upward (proving
  `getInstancerAtTime` reaches the renderer). All USD suites + `07-verify`
  DONE_OK.
- **Limitations**: exact circular tube silhouette (still an n-gon);
  `getInstancerAtTime` linearly interpolates between integer frame evaluations
  for sub-frame times when membership counts match (§11.15). Animated
  membership changes are carried by helper 0.19.0 (§11.16).

### 11.15 USD polish: specularColor + displacement maps, instancer subframe (2026-12-17)

DONE (helper `usdhelper_native 0.18.0`).

- **Specular Tint**: `UsdPreviewSurface.specularColor` constants (color3 or
  scalar) are emitted as `materials[].specularTint` and wired to Cycles
  Principled's **Specular Tint** color; a connected `UsdUVTexture` is emitted
  as `specularTintMapPath` with per-map `specularTintUVSet`/`UVTransform`/
  `UVLayer` and `specularTintScale/Bias/WrapS/WrapT`. Engine plumbing:
  `GeoImportMaterial::specularTint/specularTintMapPath/specularTintUVLayer/
  specularTintFx`, `MaterialProvider::getMaterialSpecularTint` +
  `getMaterialSpecularTintMapFile/UVLayer` + `eMaterialTextureSpecularTint`,
  `ReadGeo`/archive adapters and `CyclesRenderer` wiring (raw color space,
  matching Blender's USD importer).
- **Displacement**: `UsdPreviewSurface.displacement` height `UsdUVTexture`
  maps are emitted as `materials[].displacementMapPath` with
  `displacementUVSet/UVTransform/UVLayer`, `displacementWrapS/WrapT`, scalar
  `displacementScale`/`displacementMidlevel` and `displacementMethod` (2 =
  Both). Texture RGB scale/bias averages map to Cycles Displacement Scale/
  Midlevel (`avg(scale)`, `-avg(bias)/avg(scale)`), matching Blender's USD
  importer (`MA_DISPLACEMENT_BOTH`, data colorspace). Engine plumbing mirrors
  the specular path (`GeoImportMaterial`, `MaterialProvider`,
  `eMaterialTextureDisplacement`, adapters, `CyclesRenderer` Displacement/
  Height + `UVMapNode` per-map layer).
- **Per-map UV layers / FX**: the helper's `kMapSlots` now includes
  `specularTint` and `displacement`, so each gets a named `meshes[].
  uvLayers[]` channel when its UV set/transform differs from diffuse.
- **Instancer sub-frame**: `ReadGeo::getInstancerAtTime` now linearly
  interpolates the evaluated per-instancer transforms between the bracketing
  integer frame states (same behavior as `nodeLocalAt` for motion blur),
  instead of returning the floored key only.
- **Fixtures / tests**: `make_usd_shade_sample.py` writes
  `usd_pbr_polish.usda` (`SpecCube` with specularColor texture on `st_spec`
  affine + FX and displacement map on `st_disp` + scale/bias; `ConstantTintCube`
  with constant `specularColor=(0.25,0.5,0.75)`); `usd_shade_test.py` checks
  all material fields and both UV layers/transforms. All USD suites +
  `07-verify` DONE_OK. Remaining: general arithmetic shader networks and
  multi-texture Combine; exact circular curve silhouette.

### 11.16 PointInstancer animated membership (2026-12-17)

DONE (helper `usdhelper_native 0.19.0`).

- **Helper**: `emitPointInstancer` now records per-time per-prototype counts
  (`anim.counts`) while allowing `protoIndices` to change membership over time
  (`anim.transforms` is concatenated per-time blocks, `sum(counts)*16`
  floats). Rest/static archives unchanged; old archives without `counts` keep
  fixed-N semantics.
- **Engine**: `GeoArchiveInstancerPrototype::animCounts` parsed from
  `anim.counts`; `GeoArchiveFrameEval::instancerCounts` carries per-prototype
  counts alongside flattened `instancerTransforms`. The evaluator samples
  variable-count transforms (linear interpolation when bracketing counts match,
  else nearest frame), `ReadGeo::getInstancerAtTime` resizes per-prototype
  `restTransforms`/`instanceCount` per frame (subframe interpolation only when
  counts match), and the single-mesh flatten path consumes per-frame counts.
  Cycles/Scanline consumers already size instance loops from `restTransforms`.
  `Viewport3D` now calls `getInstancerAtTime(..., currentFrame)` and
  `getMeshDataByMeshIndex(..., time)` for both retained-VBO and immediate
  instancer paths, so the viewport follows animated instance transforms and
  membership too.
- **Fixture / test**: `usd_instancer_anim.usda` now keys `protoIndices` from
  `[0,1,0,1,0]` (frame 1) to `[1,1,0,1,1]` (frame 11): counts ProtoA `[3,1]`,
  ProtoB `[2,4]`; `usd_instancer_test.py` checks counts, per-time transforms and
  the two-frame Cycles render. `usd_read_test` + all USD suites + `07-verify`
  DONE_OK.
- **Remaining instancer items**: preserved `instanceable` native instancing
  (deferred). Viewport animated instancer path is now wired (§11.18).

### 11.17 Deeper UsdShade: constant arithmetic networks (helper 0.20.0)

DONE (helper `usdhelper_native 0.20.0`).

- **Helper**: `evalConst` folds constant-only UsdShade math nodes
  (`multiply`, `divide`, `subtract`, `add`, `mix`/`lerp` scalar/color3) feeding
  UsdPreviewSurface inputs (diffuseColor, roughness, metallic, specular,
  specularColor, ior, opacity, emissiveColor). Values resolved through
  `UsdShadeInput::Get`/`readVec4`; no archive schema change needed because the
  result is a constant material field.
- **Fixture / test**: `usd_pbr_polish.usda` adds `MathCube`/`MatMath` with
  constant add/multiply networks for diffuseColor `[0.3,0.3,0.4]`, roughness
  0.3, metallic 0.3, specularTint `[0.4,0.4,0.3]`, emission
  `[0.2,0.1,0.05]`; `usd_shade_test.py` checks all folded values. All USD
  suites + `07-verify` DONE_OK.
- **Follow-up**: arithmetic over textures and multi-texture `Combine` are done
  in helper 0.22.0 (§11.20).

### 11.18 UsdLuxShapingAPI IES profiles (helper 0.21.0)

DONE (helper `usdhelper_native 0.21.0`).

- **Helper**: `collectLight` reads `inputs:shaping:ies:file` resolved against
  the file directory/texture search and emits `lights[].iesFile` when the file
  exists, plus optional `iesAngleScale` and `iesNormalize` when authored;
  `GeoArchiveLightData` carries all three through the parser.
- **Engine**: `Light3D` gains **IES Profile**, **IES Angle Scale** and **IES
  Normalize** knobs; Import Lights sets them from the archive light record.
  `CyclesRenderer` adds `ccl::IESLightNode(filename)` to the light shader graph
  and connects its `Fac` output to `EmissionNode` Strength, while the light
  object's color/intensity convention stays unchanged. Cycles' IES node
  currently consumes the profile file only; `angleScale`/`normalize` are
  preserved on Light3D but not applied by the Cycles IES sampler (kernel
  limitation).
- **Viewport instancers**: `Viewport3D` now evaluates
  `getInstancerAtTime(..., currentFrame)` and passes the current time to
  `getMeshDataByMeshIndex`, so both retained-VBO and immediate paths draw
  animated instance transforms/membership.
- **Acceptance**: new `usd_ies_render_test.py` writes an inline IES + USD
  `SphereLight` (`inputs:shaping:ies:file`, `angleScale=.75`, `normalize=1`),
  triggers Import Lights, checks the three Light3D knobs and renders a
  non-empty Cycles image; existing `usd_camlight_test.py`, all USD suites and
  `07-verify` PASS. Remaining: preserved `instanceable` native instancing;
  applying IES angleScale/normalize in Cycles requires kernel support.

### 11.19 Material3D per-map UV layer + texture FX knobs (2026-12-18)

DONE (engine + Cycles; native helper unchanged at 0.21.0).

- **Provider surface**: `MaterialProvider::MaterialTextureSlot` gains
  `eMaterialTextureSpecular=8`, `eMaterialTextureTransmission=9` and
  `eMaterialTextureTranslucency=10`; default per-map UV-layer getters added for
  those three maps. `Material3D` now overrides all ten per-map UV-layer
  getters and `getMaterialTextureFx`.
- **Material3D UI/storage**: new **Texture UV & FX** page with ten collapsed
  groups — diffuse, metallic, roughness, normal, emission, specular,
  transmission, opacity, translucency, displacement. Each group stores:
  `UVLayer` (named mesh UV set; empty = standard `st`), `Scale` (RGB 3D double)
  + `ScaleA` (alpha scalar), `Bias` (RGB) + `BiasA` (alpha), `WrapS`, `WrapT`
  (`repeat`/`clamp`/`black`/`mirror`). Knob names are `<prefix>UVLayer`,
  `<prefix>Scale`, `<prefix>ScaleA`, `<prefix>Bias`, `<prefix>BiasA`,
  `<prefix>WrapS`, `<prefix>WrapT` (e.g. `emissionUVLayer`, `emissionScale`).
  The RGB + alpha split keeps every control accessible through Natron's Python
  parameter wrappers (which expose 1D/2D/3D doubles but not 4D doubles).
  `getMaterialTextureFx()` returns identity defaults as `false`, maps `repeat`
  to empty wrap tokens, and otherwise fills `scale[4]`/`bias[4]`/wraps.
- **Cycles**: legacy specular and transmission maps now use their per-map UV
  layer (`UVMapNode`), wrap extension, and color/scalar scale+bias routing
  (red channel selected through `SeparateColor`, then `applyScalarFx`).
  Translucency uses its own UV layer/wrap and `applyColorFx` before the
  Translucent BSDF mix.
- **Acceptance**: new `usd_material3d_uvfx_render_test.py` creates a cube with
  `st` (u=0.125) and `st2` (u=1.375) and a 4x1 green/red/red/green texture,
  drives a standalone `Material3D` emission map, and checks four renders:
  empty layer -> green standard `st`; `UVL0_emissive` repeat -> red; Wrap S
  clamp -> green edge; repeat + scale `(0.5,0.5,0.5,1)` + bias `(0,0.25,0,0)` ->
  orange `(255,86,0)`. PASS (`M3DUV RESULT DONE_OK`); all 16 USD sample suites
  (`usd_*test*.py`) exit 0 with DONE_OK, and `build.cmd 06-install` is green.
- **Remaining**: `Material3D` still has no Specular Tint map file knob (the
  archive-only `specularTint` map remains on adapters); viewport/Scanline still
  do not sample file textures.

### 11.20 Deeper UsdShade: texture arithmetic + multi-texture Combine (helper 0.22.0)

DONE (helper `usdhelper_native 0.22.0` + engine/Cycles).

- **Helper graph resolver**: `resolveExpr` walks `UsdUVTexture`, `Separate`,
  `Combine` and math nodes (`multiply`/`divide`/`subtract`/`add`/`mix`/`lerp`;
  input order by base name, matching the legacy resolver) into a normalized DAG
  with `tex`/`const`/`channel`/`combine`/`op` nodes and `float`/`color` kinds.
  Each texture leaf keeps its own UV set, `UsdTransform2d`, scale/bias and
  wrap modes. The graph path runs only for expressions over textures; constant
  networks keep the 0.20.0 folding, and single-leaf chains keep the legacy map
  fields. Slots covered: diffuse, roughness, metallic, opacity, emissive,
  normal, specularTint and displacement.
- **Per-leaf UV layers**: the primary diffuse leaf uses the baked standard
  `uvs`; every other graph leaf gets `UVL<matIdx>_<slot>_<ordinal>` emitted in
  `meshes[].uvLayers`. Graph owner slots neutralize the corresponding scalar
  material fields (`baseColor`/`emission`/`displacement`) to avoid double
  application. Archive JSON schema is documented in
  `Natron/tools/usdhelper/NEUTRAL-ARCHIVE.md` (`<slot>Graph`).
- **Engine**: `ReadGeoImport.h` adds graph fields to `GeoImportMaterial`;
  `ReadGeoArchiveUsdNeutral.cpp` parses `<slot>Graph`; `MaterialProvider.h`
  adds `MaterialTextureGraphNode`/`MaterialTextureGraph` and the virtual
  `getMaterialTextureGraph(slot, out)`; `ReadGeo.cpp` adapters map entry and
  merged slots. `CyclesRenderer.cpp` compiles the DAG into Cycles shader nodes
  (texture leaves with per-leaf UV layers/FX/wrap/colorspace, constant,
  scalar/color conversions via Combine/Separate, vector/math/mix nodes,
  displacement) and prefers a graph over the legacy one-file fields for that
  slot.
- **Acceptance**: `usd_tex_graph_test.py` verifies archive graph structure,
  per-leaf UV layers and neutralized scalars for `MatGraphMul`,
  `MatGraphCombine` and `MatGraphMix`; `usd_tex_graph_render_test.py` renders
  multiply (green), Combine (red) and mix (pale green) emission cubes plus
  scalar roughness/metallic graphs, proving both graph compilation and leaf UV
  binding. Existing `usd_shade_test.py` (constant folding) and render suites
  remain green.
- **Remaining**: general UsdPreviewSurface networks beyond these math nodes
  were completed in 0.25.0 (§11.21) and procedural nodes in 0.26.0 (§11.22);
  viewport/Scanline still do not sample file textures.

### 11.21 General UsdPreviewSurface shader networks (helper 0.25.0)

DONE (helper `usdhelper_native 0.25.0` + engine/Cycles).

- **Helper vocabulary**: shader node ids are tokenized (separators + camel
  case), mapping MaterialX `ND_*`, `UsdMath*`, `mx_*` and generic names to
  canonical ops. `evalConst` folds constant-only networks using any of the new
  ops into plain scalar/color material fields; `resolveExpr` builds `<slot>Graph`
  for expressions over textures, primvar readers and procedural nodes.
- **Function nodes**: arithmetic (`multiply`/`add`/`subtract`/`divide`/`mix`,
  `multiply_add`, `negate`, `invert`), unary (`abs`, `sqrt`, `exp`, `log`,
  `sin`/`cos`/`tan`/`asin`/`acos`/`atan`, `floor`/`ceil`/`round`/`fract`/
  `trunc`/`sign`), binary/ternary (`power`, `atan2`, `modulo`, `min`/`max`,
  `clamp`/`saturate`, `step`, `smoothstep`, `remap`), vector ops (`luminance`,
  `dot`, `cross`, `normalize`, `length`/`magnitude`, `distance`) and utility
  nodes (`ND_constant_*`, `ND_convert_*`, `ND_swizzle_*`, extra
  `Separate`/`Combine` output names, MaterialX `ND_image_*` texture + address
  mode aliases).
- **Primvar graph leaves**: `UsdPrimvarReader_float` / `_float3` (and
  MaterialX `geompropvalue`) resolve to `{"type":"primvar","kind":...,"name":...}`
  nodes. Mesh entries emit `meshes[].primvars[]` (`name`, `comps` 1|3,
  `values` per face-corner, non-subdivided meshes only) for every primvar a
  material graph references; the engine parses them into `MeshData::primvars`
  (`MeshPrimvar`), merges them across parts in single-mesh mode, and
  `CyclesRenderer` uploads them as `usd_<name>` corner attributes read by
  `AttributeNode` in the compiled graph (float `Fac` / color `Color`).
- **NodeGraph traversal**: `connectedShader` follows `UsdShadeNodeGraph`
  outputs and interface inputs (up to 12 hops), so material inputs connected to
  a graph output resolve the inner producing shader.
- **Cycles compile**: `MaterialTextureGraphNode::eNodePrimvar`; scalar ops via
  `MathNode`/`ClampNode`/`MixFloatNode`/`MapRangeNode`; color ops via
  `VectorMathNode`/`MixNode`, `InvertNode`/`RGBToBWNode`, and component-wise
  scalar fallback (`SeparateColor`/`CombineColor`) for ops without direct
  vector equivalents. `luminance` → `RGBToBWNode`; `dot`/`distance`/`length` →
  `VectorMathNode` scalar outputs.
- **Fixtures / tests**: `usd_tex_graph.usda` adds `MatGraphFunc` (`FuncCube`:
  primvars `tint` color + `ao` float; diffuse = TexA x tint; roughness =
  clamp(TexA.r*2, .25,.75); metallic = power(abs(0.3-TexB.g),2); opacity =
  clamp(ao,.2,.8); emissive = Combine(smoothstep(TexA.r,.25,.75),0,.1);
  displacement = remap(TexA.r,0,1,0,.25)), `MatGraphNodeGraph` (texture x
  constant inside a `UsdShadeNodeGraph` output) and `MatGraphMath` (constant
  power/clamp/smoothstep/remap/invert_color/max_color folding).
  `usd_tex_graph_test.py` checks graph nodes/ops, per-leaf UV layers, folded
  fields and mesh `primvars[]` values. New `usd_network_render_test.py` renders
  6 emission cubes through Cycles: primvar function network (green), NodeGraph
  multiply (green), invert_color texture (red), step/round/multiply_add/min/
  clamp (magenta), luminance/length/cross/dot/normalize (white) and
  distance/invert/cos/log/exp (cyan) — `NETR RESULT DONE_OK`. All existing USD
  suites + `07-verify` green.

### 11.22 Procedural shader nodes (helper 0.26.0)

DONE (helper `usdhelper_native 0.26.0` + engine/Cycles).

- **Helper**: new graph node type `proc` for MaterialX procedural sources:
  `noise2d`/`noise3d`, `fractal2d`/`fractal3d`, `cellnoise2d`/`cellnoise3d`,
  `worleynoise2d`/`worleynoise3d` (float and color/vector outputs),
  `checkerboard` and `ramplr`/`ramptb`/`ramp4`/`splitlr`/`splittb`.
  `texcoord` chains resolve `ND_texcoord_vector2` (`index` 0 -> `st`, N ->
  `stN`), `ND_place2d_vector2` (SRT/TRS pivot/scale/rotate/offset),
  `UsdTransform2d`, and constant vector2 multiply/add/subtract; `position`
  chains resolve `ND_position_vector3` and constant vector3 multiply/add/
  subtract. UV-based proc leaves receive their own per-leaf UV layers
  (`UVL<mat>_<slot>_<ord>`, baked set + affine; checkerboard folds
  `uvtiling`/`uvoffset` into the affine) just like texture leaves; 3D nodes
  carry `coord:"object"` plus optional `coordScale`/`coordOffset`.
  `params` carry amplitude/pivot/octaves/lacunarity/diminish/jitter/style/
  center; checker `inputs` carry color1/color2 and ramps/splits carry their
  value inputs. Schema: `NEUTRAL-ARCHIVE.md` (`proc`).
- **Engine/Cycles**: `MaterialTextureGraphNode::eNodeProc` parsed from
  `type:"proc"`, `proc`, `dims`, `coord`, `coordScale`/`coordOffset`,
  `uvLayer`, `params` and `inputs`. `CyclesRenderer` compiles:
  `noise`/`fractal` -> `NoiseTextureNode` (FBM, detail/roughness/lacunarity),
  `cell` -> `WhiteNoiseTextureNode`, `worley` -> `VoronoiTextureNode`
  (F1/euclidean, randomness=jitter; style 1 float uses Color.Red), `checker`
  -> `CheckerTextureNode` (colors compiled as graph expressions), ramps/splits
  -> `Mix`/`MixFloat` + `Math(GREATER_THAN)`/`SeparateXYZ` on the UV layer.
  Noise amplitude/pivot map Cycles' normalized output through a linear
  `fac*2*amp + (pivot-amp)` remap (MaterialX Perlin/cycle noise differs from
  Cycles' noise; pattern scale/frequency is an approximation).
- **Fixtures / tests**: `usd_proc_graph.usda` (`make_usd_shade_sample.py`)
  with cards `MatProcNoise` (noise2d with place2d scale/offset, fractal2d,
  cellnoise2d), `MatProcVoronoi` (worley2d color + noise3d/worley3d/
  fractal3d/cellnoise3d object-space with vector3 scale), `MatProcChecker`
  (checkerboard tiling/offset) and `MatProcRamps` (ramplr/ramptb/splitlr/
  splittb/ramp4 on emissive/roughness/metallic/opacity/displacement).
  `usd_proc_graph_test.py` checks proc JSON, params, coordinate modes, UV
  transforms/layers, color input constants and neutralized fields.
  `usd_proc_render_test.py` renders four emission quads through Cycles:
  checkerboard red/green cells, ramplr red->blue gradient, 2D
  noise/fractal/cell RGB and 3D worley/noise/fractal RGB — varied
  non-flat/non-black output; `PROC RESULT DONE_OK`. `usd_helper_threads_test`
  includes the fixture (9/9 archive-identical across thread counts); all USD
  suites + `07-verify` green.
- **Remaining**: MaterialX shape-pattern nodes (`line`/`circle`/`cloverleaf`/
  `hexagon`/`grid`/`crosshatch`/`tiled*`) were completed in 0.27.0 (§11.23),
  `unifiednoise*`/`flake2d/3d` in 0.28.0 (§11.24), and exact MaterialX
  Perlin/fractal/cell/Worley/flake parity in 0.29.0 (§11.25); viewport/
  Scanline file-texture sampling remains.

### 11.23 MaterialX shape-pattern nodes (helper 0.27.0)

DONE (helper `usdhelper_native 0.27.0` + engine/Cycles).

- **Helper**: `proc` covers `line`, `circle`, `cloverleaf`, `hexagon`, `grid`,
  `crosshatch`, `tiledcircles`, `tiledcloverleafs`, `tiledhexagons`. Vec2
  parameters (`center`, `point1`, `point2`) are emitted in a new `vparams`
  map; scalar `radius`/`thickness`/`size` and `staggered` (0/1) go to
  `params`. `texcoord` uses the existing UV chain; `grid`/`crosshatch`/
  `tiled*` fold `uvtiling`/`uvoffset` into the UV affine as
  `uv = texcoord * uvtiling - uvoffset`. `checkerboard` was corrected to the
  same subtract-offset convention (previously additive).
- **Engine/Cycles**: `MaterialTextureGraphNode::vparams` parsed from archive
  JSON. `CyclesRenderer` builds each shape as a Cycles shader subgraph:
  `line` (segment distance + clamp), `circle` (distance), `cloverleaf`
  (four-circle union per MaterialX nodegraph), `hexagon` (IQ signed-distance
  formula with MaterialX's axis swap), `grid` (per-tile line mask with
  optional staggered rows), `crosshatch` (two diagonal line SDFs on the
  folded tile vector), and the three tiled patterns (regular recentered
  circle/cloverleaf/hexagon + staggered `1.73205`/`0.866025`/`0.5` lattice).
  All are grayscale (float shapes repeated into gray color3).
- **Fixtures / tests**: `usd_proc_graph.usda` adds `MatProcShapes` (circle,
  line, hexagon combined to emission; cloverleaf on roughness) plus
  `MatShapeGrid`, `MatShapeCross`, `MatShapeTiledCircles`,
  `MatShapeTiledClover`, `MatShapeTiledHex` cards (10 meshes total);
  `usd_proc_graph_test.py` verifies proc kinds, params/vparams, UV affines and
  layers. New `usd_shape_render_test.py` renders a 3x3 grid of quads and
  checks white coverage fractions: circle 0.385, cloverleaf 0.412, hexagon
  0.421, line 0.099, grid 0.206, crosshatch 0.312, tiledcircles 0.507,
  tiledcloverleafs 0.853, tiledhexagons 0.674 — `SHP RESULT DONE_OK`.
  `usd_helper_threads_test` includes the extended fixture (9/9 identical);
  all USD suites + `07-verify` green.

### 11.24 unifiednoise2d/3d + flake2d/3d (helper 0.28.0)

DONE (helper `usdhelper_native 0.28.0` + engine/Cycles; the 0.28 flake/noise
approximation is superseded by the exact kernel in §11.25, helper 0.29.0).

- **Helper**: `unifiednoise2d`/`3d` resolve to `proc:"unifiednoise"` with
  `params` (`type`, `style`, `jitter`, `octaves`, `lacunarity`, `diminish`,
  `outmin`, `outmax`, `clampoutput`) and `vparams` `freq`/`offset` (3-element
  arrays). `flake2d`/`3d` resolve to `proc:"flake"` with `procOut` from the
  connected output token (`flakenormal` kind color; `presence`/`rand`/`id`
  kind float) and `params` `size`, `roughness`, `coverage`. `vparams` now
  serializes 3 elements (`[x,y,z]`, z=0 for 2D shape params).
- **Unified noise (Cycles)**: coordinate = UV layer (2D) or object/position
  chain (3D); multiply `freq`, add `offset`; jitter angle
  `(jitter-1)*90000` degrees drives `rotate2d` (sin/cos math) or `rotate3d`
  (`VectorRotateNode`, axis `(0.1,1,0)` normalized); `type` dispatches to
  Perlin (`NoiseTextureNode` dims, detail 0), Cell (`WhiteNoiseTextureNode`),
  Worley (`VoronoiTextureNode`, `style 1` uses cell Color.Red, else
  Distance), or Fractal (`NoiseTextureNode` dims 3, detail/lacunarity/
  roughness; 2D uses `(x,y,jitterMult)` position, 3D rotated coordinates);
  then remap `outmin + value*(outmax-outmin)` with optional clamp to
  `[min(outmin,outmax), max(...)]`.
- **Flake (Cycles approximation)**: `VoronoiTextureNode` F1/euclidean, scale
  `1/size`, coordinates from UV layer (2D) or object space (3D). Coverage
  uses MaterialX's fitted density→probability curve; cell gate `R < prob`,
  distance gate `< 0.866`; `presence = mask*(0.1+0.9G)`, `rand = mask*B`,
  `id = mask*floor(B*16777215)`, `flakenormal = normalize(baseNormal +
  roughness*mask*(2*color-1))` (Geometry Normal base). Connected
  `normal`/`tangent`/`bitangent` inputs and the exact cell-hash/Arvo-rotation
  flake algorithm are not replicated.
- **Fixtures / tests**: `usd_proc_graph.usda` now has 12 cards adding
  `MatProcUnified` (2D unified noise types 0/1/2/3 on roughness/metallic/
  opacity/displacement with place2d; 3D types 0/1/2 in emission via scaled
  position) and `MatProcFlake` (flake2d `presence`/`rand`/`id`/
  `flakenormal`, flake3d presence on displacement); `usd_proc_graph_test.py`
  checks proc params/vparams/layers. New `usd_uni_render_test.py` renders a
  3×3 quad grid (unified2 types 0–3, unified3 Perlin/Worley, flake
  presence/rand/flakenormal): non-flat std/range per cell, 36 colors on the
  flake-normal cell — `UNI RESULT DONE_OK`. Helper threads identity 9/9; all
  USD suites + `07-verify` green.

### 11.25 Exact MaterialX Perlin/fractal/cell/Worley/flake parity (helper 0.29.0)

DONE (helper `usdhelper_native 0.29.0` + Cycles `MatXProcNode` + engine).

- **Cycles kernel**: new `cycles/src/kernel/svm/matx_proc.h` ports
  `libraries/stdlib/genglsl/lib/mx_noise.glsl` and `mx_flake.glsl` verbatim:
  Bob Jenkins 32-bit hash (`bjmix`/`bjfinal`), Perlin 2D/3D float and vec3
  gradients, cell noise 2D/3D/4D, fractal 2D/3D, Worley float/vec3 2D/3D
  with jitter/style/metric, and the flake cell-hash gate, fitted coverage
  probability, 3x3x3 priority search, Arvo rotation and GGX flake normal.
  `MatXProcNode` (`NODE_MATX_PROC` in `node_types_template.h`, `svm.h`,
  `shader_nodes.{h,cpp}`) packs kind (Perlin/Fractal/Cell/Worley/Flake),
  dims, style, metric, amplitude/pivot/amplitude3, octaves, lacunarity,
  diminish, jitter, size, roughness and coverage into SVM node data and
  exposes `Fac`, `Color`, `Rand`, `ID`.
- **Engine**: `CyclesRenderer` `ensureProc` routes direct noise/fractal/cell/
  worley and flake to `MatXProcNode`; `compileColor`/`compileFloat` read
  `Color`/`Fac`/`Rand`/`ID` (flake `procOut`); `procUnifiedNoise` dispatches
  unified types 0-3 to the same node (kind 0/2/3/1, amplitude 0.5/pivot 0.5
  for Perlin, amplitude 1 for fractal3d; 2D fractal z =
  `(jitter-1)*90000`; 3D uses the rotated coordinates; range remap/clamp
  stays in the engine). Flake normal uses the world `GeometryNode` normal
  and a Cycles `TangentNode` in UV_MAP mode for `Tworld`, with
  `Bworld = N x T`; this matches MaterialX's `Nworld`/`Tworld`/`Bworld`
  defaults (a plain `GeometryNode.Tangent` is the generated-space fallback,
  not the UV tangent, and rotates flake azimuth by ~58 degrees).
- **Helper**: `noise`/`fractal` proc nodes now also emit
  `vparams.amplitude` (3-element vector amplitude; scalar amplitude
  replicated) so the kernel's vec3 `amplitude3` matches MaterialX color/vec3
  noise; scalar `params.amplitude`/`pivot` remain. Version bumped to 0.29.0.
- **Parity tests**: new `tools/usd-samples/matx_noise_ref.py` is a pure-Python
  port of `mx_noise.glsl`/`mx_flake.glsl` (same hash, gradients, cell,
  Worley, fractal, Arvo-rotation and GGX flake); `usd_uni_render_test.py`
  compares 120 interior samples of all 9 rendered cells against it
  (sRGB-decoded PNG vs `srgb8(0.03+0.92*value)`): e.g. U2Perlin
  median 1.3 / p90 2.8, U2Cell 0.3 / 7.1, U2Worley 2.8 / 5.4, U2Fractal
  0.6 / 9.3, U3Perlin 1.1 / 2.8, U3Worley 0.4 / 10.4, FlakePresence 0.5 /
  21.6, FlakeRand 0.4 / 25.4, FlakeNormal 0.7 / 9.7 (outliers are 8-spp AA
  samples crossing cell/flake edges); `usd_proc_render_test.py` compares the
  2D noise/fractal/cell and 3D Worley/Perlin/fractal channels of its bottom
  quads (QNoise median 2.0 / p90 14.9, QNoise3D 2.7 / 7.4). Both pass
  `UNI RESULT DONE_OK` / `PROC RESULT DONE_OK`. Helper threads identity 9/9;
  all USD suites + `07-verify` green.

### Panoramic (VR) camera import (2026-12-20)

`Import Cameras` (native helper `collectCamera` -> `listUsdSceneObjectsViaHelper`
-> `ReadGeo::importUsdSceneObjects`) maps custom `cycles:*` attributes on a
`UsdGeomCamera` prim onto the Camera3D panoramic camera. Read only when
`cycles:panorama_type` is present (token/string: equirectangular /
equiangular_cubemap_face / mirrorball / fisheye_equidistant / fisheye_equisolid /
fisheye_lens_polynomial / central_cylindrical — case/separator-insensitive — or
int 0..6 = Camera3D panoramaType index); the imported camera then gets
`projectionType = panoramic` and: `cycles:fisheye_fov` (rad),
`cycles:fisheye_lens` (mm), `cycles:latitude_min/max`,
`cycles:longitude_min/max` (rad), `cycles:fisheye_polynomial_k0..k4`,
`cycles:central_cylindrical_range_u/v_min/max` (rad / raw),
`cycles:central_cylindrical_radius`, `cycles:interocular_distance`,
`cycles:convergence_distance`, `cycles:convergence_mode` (token "parallel" or
int 1), `cycles:use_pole_merge` (bool), `cycles:pole_merge_angle_from/to` (rad).
Angles convert to the Camera3D degree knobs. Without the attribute a prim stays
perspective/orthographic as before. Fixture `usd_camera_lights.usda` PanoCam +
`usd_camlight_test.py` DONE_OK (rebuild the native helper with
`tools/usdhelper/native/build-msvc.ps1`). Example prim:

```usda
def Camera "PanoCam"
{
    custom token cycles:panorama_type = "fisheye_equidistant"
    custom float cycles:fisheye_fov = 3.1415927          # radians
    custom float cycles:latitude_min = -1.5707963
    custom float cycles:latitude_max = 1.5707963
    custom float cycles:longitude_min = -3.1415927
    custom float cycles:longitude_max = 3.1415927
    # optional spherical stereo:
    #   custom float cycles:interocular_distance = 0.065
    #   custom float cycles:convergence_distance = 1.95
    #   custom token cycles:convergence_mode = "parallel"   (or "offaxis")
    #   custom bool  cycles:use_pole_merge = 1
    #   custom float cycles:pole_merge_angle_from = 1.0471976
    #   custom float cycles:pole_merge_angle_to = 1.308997
}
```

### Verification harness


Each phase lands with fixtures added to `Natron/tools/geoio-tests/` + `usd_read_test.py`
legs and a parity leg in the Blender harness (draft image, EV/PSNR thresholds as used by
the 2026-12-05 material/light work). The parity corpus (kitchen, classroom, humanfemale,
city, MooreLane) must not regress at any phase.

**Remaining polish (superseded by this plan):** remove the legacy tinyusdz USD reader once the helper bundle
ships everywhere (it is now only a fallback). Temp `.usdarc` files (hundreds of MB for large scenes) currently persist in
`%TEMP%` until the OS cleans them (bounded to ~4 GB by `cleanupArchiveCache`).

