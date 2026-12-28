# usdhelper Ã¢â‚¬â€ OpenUSD (pxr) Ã¢â€ â€™ Natron neutral archive

Out-of-process OpenUSD importer for `ReadGeo`. It opens a USD stage with `pxr`,
composes references/payloads/variants, samples a time code, expands
`UsdGeomPointInstancer` into native instancer records, tessellates curves, and
writes a self-contained neutral archive that Natron reads into its
`GeoArchiveResult` contract. Natron never links `pxr`.

- Format spec: [`NEUTRAL-ARCHIVE.md`](NEUTRAL-ARCHIVE.md)
- Scope/roadmap: [`../../Engine/Dev/OPENUSD-SCOPE.md`](../../Engine/Dev/OPENUSD-SCOPE.md)

## Run

```powershell
# Production helper (staged by 06-install): MSVC + the wheel's usd_ms.dll.
Natron-install\bin\usdhelper\usdhelper_native.exe `
  --input scene.usd --out scene.usdarc --report scene.report.json

# Development: the Python parity wrapper (not staged; needs Blender's Python
# or any Python with usd-core).
& "C:\Program Files\Blender Foundation\Blender 5.2\5.2\python\bin\python.exe" `
  usdhelper.py --input scene.usd --out scene.usdarc --report scene.report.json
```

Options: `--time <code>` (default: authored start / default), `--widths-scale`,
`--report <json>`, `--stdout`, `--version`.

## Natron integration

The native helper is **on by default** when a staged bundle exists and is the
**only** USD import path (there is no in-process reader). `06-install` stages
the `usdhelper_native.exe` plus the `usd_ms.dll`/`tbb*` runtime and the
`pxr/pluginfo` resources at `Natron-install/bin/usdhelper/` (the embeddable
Python + `usd-core` wheel supply those DLLs/resources; no interpreter is
launched). `ReadGeo` discovers `<exe>/../bin/usdhelper/usdhelper_native.exe`
automatically - no environment variables needed. `07-verify` runs
`usdhelper_native --version` and a tiny round-trip.

**Linux / macOS (parity):** `tools/linux/package.sh` and `tools/mac-build/`
stage the same helper built by `native/build-posix.sh` against the usd-core
26.11 wheel for that platform (`libusd_ms` + TBB + `pluginfo`), plus the
platform libpython it needs: Linux `Natron-<...>/bin/usdhelper/usdhelper_native`
(staged in the install tree / AppImage `usr/bin/usdhelper/`), macOS
`Natron.app/Contents/Resources/usdhelper/usdhelper_native` (self-contained,
`@loader_path` rpaths, signed with the app's nested code). `ReadGeo` looks for
`<exe dir>/usdhelper/usdhelper_native` there and sets `PXR_PLUGINPATH_NAME` to
the staged `pluginfo` on POSIX too (`setenv` in the helper child's environment).
The parity manifest records `usd_helper.present/pluginfo/version` on all three
platforms and the comparator requires them identical.

Environment overrides (development / custom builds):

```powershell
$env:NATRON_USD_HELPER_NATIVE = "...\usdhelper_native.exe"  # explicit helper
$env:NATRON_USD_HELPER_PY = "<python.exe>"                  # dev parity wrapper only
$env:NATRON_USD_HELPER_SCRIPT = "...\Natron\tools\usdhelper\usdhelper.py"
$env:NATRON_DEBUG_GEOIO = "1"   # optional: prints the helper's report
```

When no helper is staged/configured (e.g. a dev `build-qt6` tree without one),
`ReadGeo` reports the USD import as unavailable; there is no fallback reader.
The vendored runtime/wheel live in `tools/usdhelper/vendor/` (gitignored);
`06-install` skips the helper with a warning when they are absent.

**Import Cameras / Import Lights** also go through the helper: the archive
carries full `cameras[]`/`lights[]` records (see `NEUTRAL-ARCHIVE.md`) and
`ReadGeo` reuses the already-written `.usdarc`, so the buttons do not re-parse.

The `.usdarc` is cached in `%TEMP%` keyed by the normalized absolute source path
(size/mtime) and a hash of the helper script content, so a **reload or reopen
skips the helper process** and the GUI and Renderer share the same cache
(copying an identical helper during install does not invalidate it). The cache
is bounded to ~4 GB (old `natron_usd_*.usdarc` files are evicted). The helper
wait pumps the GUI event loop and supports **Cancel**; a cancelled run deletes
its partial archive.

## Verification (2026-12-05)

Through Natron (helper enabled):

| Scene | Result |
|---|---|
| `usd_cube.*` fixtures | all static legs pass (17/18; only the anim leg fails Ã¢â‚¬â€ v1 is static) |
| `city` (PointInstancer) | `nodes=2 meshes=8`, `instancers=1`, `instances=40000`, info `USD` |
| `classroom` | `nodes=1869 meshes=894`; single `894 parts, 609142 verts` (incl. 112 curves) |
| `humanfemale` | `89 parts, 73664 verts` (exact match to Blender truth) |
| `city` (PointInstancer) | `8 meshes, 1 instancer / 40000 instances`; Cycles native instancing renders it Ã¢â‚¬â€ rig IoU 0.998Ã¢â‚¬â€œ0.9998, EV Ã‚Â±0.03, PSNR ~72 dB vs Blender |

## Performance (2026-12-06)

`4004MooreLane_Assembly.usda` (10.4M verts / 10.6M faces, 707 meshes, 1144
nodes, all left-handed):

- Helper: **129 s -> ~3.4 s Python / ~1.4â€“2.5 s native** standalone. NumPy makes pxr Vt arrays zero-copy;
  left-handed winding is reversed with a vectorized per-face permutation;
  buffers are written with `array` instead of `struct.pack`.
- Natron cold load: **~4 s** (helper + neutral parse); reload/reopen with
  the cached archive: **~0.6 s** (was 34 s when the helper re-ran).
- Multi-emit no longer bakes per frame (it re-transformed 10.4M vertices on
  every frame change); the SceneGraph pivot pass uses cached local AABBs
  instead of scanning every vertex per paint.
- Wire edges are built lazily (and skipped above a face budget). Meshes use the
  viewport's retained GPU mesh cache; above 2.5M triangles a compact
  vertex+index VBO path (positions/normals/indices) draws the **real geometry**
  (the temporary AABB proxy is gone). Set `NATRON_VP3D_NO_FASTPATH=1` to force
  the immediate-mode path (slow).
- USD loads show a cancellable progress panel that pumps the GUI while the
  helper runs and while the archive parses.

## Native helper â€” sole path (2026-12-08)

The C++ helper (`native/usdhelper_native.cpp`) links the `usd_ms.dll` shipped by
the usd-core wheel and is now the **only** import path; the Python helper script
(`usdhelper.py`) and the CPython-based fallback have been removed from staging
and from `ReadGeo`. Like Blender, `usd_ms.dll` still imports `python314.dll`
(a DLL dependency, not a running interpreter), so `bin/usdhelper/` ships
`usdhelper_native.exe`, `usd_ms.dll`, `python314.dll`, `tbb*`, `msvcp140` and the
`pxr/pluginfo` resources â€” but no `python.exe`/script is used.

Native coverage (v0.21.0): hierarchy, transforms, materials, UVs/vertex colors,
cameras, lights, **Catmull-Clark subdivision**, **curves** (BasisCurves linear
polylines plus cubic Bezier / B-spline / Catmull-Rom evaluation, periodic wrap,
per-point/per-curve widths; **rational + non-rational NURBS** via de Boor,
including **periodic NURBS** and NURBS **`ranges`** domain narrowing;
per-span adaptive midpoint refinement; 12-sided round tubes with
rotation-minimizing frames by default and analytic radial **per-corner
normals**, or authored-normal **ribbon** profiles with geometric normals),
**PointInstancer** (prototype bake + instance transforms, including
**animated per-prototype instance transforms**),
**xform + mesh-point animation**, **per-frame subdivided animation**,
**UsdSkel** (baked per frame via pxr `ComputeSkinnedPoints`, so skinned
meshes and curves deform correctly), **blend shapes** (`UsdSkelBlendShapeQuery`:
`skel:blendShapeTargets` + animated `blendShapeWeights`, applied to the cage
before subdivision/skinning, and to curve control points/normals before basis
evaluation/skinning; non-skinned curves resolve weights via the inherited
animation source and `skel:blendShapes` order; inbetween point + normal offsets
consumed), **GeomSubset multi-material splits**
(`familyName=materialBind`, face subsets become one mesh entry each sharing the
point/UV/animation buffers; the split is taken after subdivision by mapping
each refined face back to its cage face), and **deeper UsdShade**: base color
driven by any `UsdPrimvarReader_float3` primvar (not just `displayColor`),
texture UV-set selection via `UsdPrimvarReader_float2.varname`, and
`UsdTransform2d` (scale/rotate/translate) baked into the entry's UVs.
PointInstancer/curve/animation/skinning/subset no longer trigger any fallback.
Fidelity batch (2026-12-15): subtrees with purpose `proxy`/`guide` or inherited
visibility `invisible` are skipped; **primitive gprims** (UsdGeomSphere/Cube/
Cylinder/Cone/Capsule/Plane) are tessellated helper-side into mesh entries with
UVs; **UsdGeomPoints** become an octahedron-splat mesh (per-point `widths`,
fallback width 0.01); **emissiveColor textures** resolve to `emissiveMapPath`
(GeoImportMaterial -> MaterialProvider -> Cycles emission map, emissionStrength
1.0); and **camera DoF** carries `fStop` + `focusDistance` (meters, mpu-scaled)
into Camera3D's knobs.

Archive transport: `--out <path>` writes a `.usdarc` file (tool/fallback
mode); `--stdout` uses a progressive pipe framing: the helper emits the stream
magic first, writes each binary buffer chunk as conversion produces it, and
appends the manifest plus a footer with its length (helper 0.23.0). The engine
reads the split body/manifest directly from memory for parsing and converts it
to a normal `USDARC1` archive when persisting the cache in the background, so
the cold path never waits for the whole archive in the helper or writes an
intermediate file.

Curve knobs / report: `NATRON_USD_CURVE_SIDES` (3..16, default 12) sets the
round tube cross-section and `NATRON_USD_CURVE_SEGMENTS` (1..32, default 8) the
samples per cubic span. Per-span adaptive refinement compares each span
midpoint against its chord and recursively splits while the deviation exceeds
`NATRON_USD_CURVE_ADAPTIVE_TOL` (default 0.075, relative to chord length; `0`
disables) up to `NATRON_USD_CURVE_ADAPTIVE_DEPTH` (default 4, 0..8); the
default leaves every test fixture curve count unchanged and refines highly
curved spans. `NATRON_USD_CURVE_PROFILE` = `auto` (default: ribbon when the
curve carries authored normals, else round), `round` or `ribbon`.
The `--report` JSON records `curvePrims`, `curveControlPoints`,
`curveOutputPoints`, `curveSides`, `curveSegmentsPerSpan`,
`curveAdaptiveTolerance`, `curveAdaptiveDepth`, `curveAdaptiveSplits`,
`curveProfile` and `curveRibbons` so tessellation error is observable.

- Build (Windows): `powershell -File Natron/tools/usdhelper/native/build-msvc.ps1`
  (set `OPENUSD_SRC`/`TBB_INCLUDE` to reuse downloads). Output:
  `native/build/usdhelper_native.exe` plus the matching x64 MSVC CRT redist
  DLLs (`msvcp140*`/`vcruntime140*`/`concrt140`, which override the older
  embeddable-Python copies). `06-install` stages them under `bin/usdhelper/`;
  `NATRON_USD_HELPER_NATIVE` overrides the path.
- Build (Linux/macOS): `tools/usdhelper/native/build-posix.sh` downloads the
  pinned usd-core 26.11 wheel into `vendor/` if absent (checksum verified),
  fetches the OpenUSD v26.11.1 headers + oneTBB v2021.12.0 headers into
  `.deps/`, links `usdhelper_native` with the system/conda Python 3.13 shared
  library (`USDHELPER_PYTHON` to pick it; Linux `python3.13`, macOS conda
  `$CONDA_ENV/bin/python3`), and stages `build/stage-posix/` (helper, wheel
  libs, the resolved libpython real file e.g. `libpython3.13.so.1.0` and a
  `lib/` mirror of libtbb for libusd_ms's `$ORIGIN/lib` runpath, `pluginfo/`). `tools/linux/package.sh` copies it to
  `bin/usdhelper/`; `tools/mac-build/05-plugins.sh` builds it and
  `06-bundle.sh` passes it to `macos-bundle.py --usdhelper`.
- Parity vs the old Python helper (byte-identical vertices/topology, diff 0
  except float epsilon): cubes (smooth/creased/`none`), a level-2 mesh with
  `faceVarying` UVs + `vertex` colors (98v/96f), `mr_elephant` (348 meshes /
  5.35M verts, via curves), and `PointInstancedMedCity` (8 proto meshes, 40k
  instances). Animation and skinning were validated structurally (anim ranges,
  per-frame arrays) and against pxr `ComputeSkinnedPoints` (skinned meshes,
  maxdiff 0).
- Note: `usd_ms.dll` resolves its plugin search path at DLL-load time, so
  `PXR_PLUGINPATH_NAME` must point at `python/Lib/site-packages/pxr/pluginfo`
  (POSIX: the staged `pluginfo/` next to the helper) **before** the process
  starts. `ReadGeo`'s `runNativeHelper`/`runNativeHelperStream` sets it in the
  child env on Windows (`_putenv_s`) and POSIX (`setenv`); standalone runs must
  set it (and `ARCH_AVOID_JIT=1` to get a crash report instead of an OpenUSD
  `ArchDebuggerAttach` trap if plugins are missing).
- Skinned curves (helper 0.15.0): joint skinning is applied to the control
  points before basis evaluation and emitted as per-frame `anim.points`;
  authored ribbon normals are skinned too. Curve blend shapes (helper 0.17.0)
  are applied to the control points and authored normals before skinning, for
  skinned and non-skinned curves alike.
- Curves: cubic bases and NURBS are evaluated (not just the control polygon).
  The round profile is an n-gon (default 12) with a rotation-minimizing frame
  rather than an exact circle; a curve with authored `normals` uses the flat
  ribbon profile by default (`NATRON_USD_CURVE_PROFILE` overrides). Widths are
  interpolated linearly along each span (control indices mapped by
  `j - degree`). NURBS honour per-point `pointWeights` (rational) and the USD
  periodic knot convention (extrapolated open ends; domain
  `[knots[order-1], knots[numPoints]]`, closing seam without an extra
  duplicate ring). An authored NURBS `ranges` attribute narrows the sampled
  domain (each curve's `(vmin, vmax)` clamped to the valid domain; the initial
  ring radius comes from the span containing the clipped start). Cubic bases
  and NURBS use per-span adaptive midpoint refinement
  (`NATRON_USD_CURVE_ADAPTIVE_TOL/DEPTH`); the evaluated start of non-periodic
  basis curves/NURBS is emitted first rather than the raw first control point.
  Curve mesh entries carry per-corner `normals`/`hasNormals`: round tubes use
  analytic radial normals for smooth shading, ribbons use the geometric
  `cross(side, tangent)` normal. Animated/skinned/blended curves emit
  per-frame `anim.normals` alongside `anim.points`.
- Deeper UsdShade: the **diffuse** texture's UV set and `UsdTransform2d` are
  baked into each mesh entry's primary `uvs`. A map with a different UV
  set/transform (metallicRoughness, opacity, emissive, normal) gets its own
  named per-corner channel in `meshes[].uvLayers[]` (baked set+transform) and
  the material records `<map>UVLayer = "UVL<mat>_<slot>"` (helper 0.10.0);
  `MeshData::uvLayers` + `CyclesRenderer`'s `UVMapNode` bind it to that map's
  `ImageTexture.vector`. Helper 0.18.0 adds UsdPreviewSurface `specularColor`
  and `displacement` maps to that per-map UV/FX machinery (`specularTint` and
  `displacement` slots). Subdivided meshes skip the extra layers; the viewport
  and ScanlineRender only consume `uvs`. Full schema: `NEUTRAL-ARCHIVE.md`.
  `UsdUVTexture.inputs:scale`/`bias` and `wrapS`/`wrapT` (`repeat`/`clamp`/
  `mirror`/`black`) are recorded per map as `<map>Scale/Bias/WrapS/WrapT`
  (helper 0.11.0) and applied by Cycles (VectorMath multiply/add, texture
  extension); `Separate`/`Combine` chains are resolved while chasing the
  texture, so the map channel and leaf path follow the routed texture.
  `specularColor` (constant color or texture) drives Cycles' **Specular Tint**
  color, matching Blender's USD importer rather than discarding it.
  `displacement` height textures map their `UsdUVTexture` scale/bias to the
  Cycles Displacement node Scale/Midlevel (`avg(scale)`, `-avg(bias)/avg(scale)`)
  with displacement method **Both** (move + bump), like Blender's USD reader.
  Helper 0.20.0 evaluates constant-only arithmetic shader networks
  (`multiply`/`divide`/`subtract`/`add`/`mix`/`lerp`, scalar or color3) feeding
  any UsdPreviewSurface input and folds them into scalar/color material fields.
  Helper 0.21.0 reads `UsdLuxShapingAPI` `inputs:shaping:ies:file`,
  `angleScale` and `normalize` into `lights[].iesFile` /
  `iesAngleScale` / `iesNormalize`; Import Lights sets Light3D's **IES
  Profile** / **IES Angle Scale** / **IES Normalize** knobs and Cycles wires
  `ccl::IESLightNode` into the light emission strength. Cycles' IES node
  currently consumes the profile file only; `angleScale`/`normalize` are
  carried to Light3D knobs but not yet applied by the Cycles IES sampler.
  Helper 0.23.0 streams buffer chunks over the `--stdout` pipe as they are
  converted (manifest at the end; engine splits body/manifest and writes the
  cache as standard `USDARC1` in the background).
  Helper 0.24.0 converts top-level prim subtrees in parallel: independent
  `Emitter` chunks run on a `std::thread` pool and the parent merges them back
  in DFS order (materials deduped by bound-material path, `<map>UVLayer` names
  remapped, buffer refs rebased, instancers/meshes re-indexed, curves
  deduplicated by a prescan), so the bytes are identical at every thread count.
  `NATRON_USD_HELPER_THREADS` sets the worker count (`1` = sequential
  reference; `0`/unset = hardware concurrency capped at 32). Large transient
  buffers and output chunks come from a shared size-class pool (32 KiB -
  128 MiB) so workers reuse hot pages instead of page-faulting fresh
  megabytes. Measured on synthetic fixtures: 83 MB / 120 meshes x 57.6k verts
  conversion 0.25 s sequential -> 0.084 s at 8 threads (~3.0x); 700-mesh
  fixture 0.39 s -> 0.12 s. `usd_helper_threads_test.py` verifies
  byte-identity across thread counts (archive + streaming);
  `NATRON_USD_HELPER_TRACE=1` prints a `[perf]` line with per-phase times,
  CPU utilization, summed task/merge wall and task count.
  Helper 0.22.0 emits normalized `<slot>Graph` texture-expression DAGs for
  arithmetic over textures (`UsdUVTexture` leaves + math/`Separate`/`Combine`
  nodes with per-leaf FX and UV layers) on diffuse, roughness, metallic,
  opacity, emissive, normal, specularTint and displacement inputs; Cycles
  compiles the DAG into its shader graph. Schema: `NEUTRAL-ARCHIVE.md`
  (`<slot>Graph`).
  Helper 0.25.0 generalizes those networks: expression graphs also resolve
  function nodes (`clamp`/`saturate`, `min`/`max`, `abs`, `sqrt`, `power`,
  `exp`, `log`, `sin`/`cos`/`tan`/`asin`/`acos`/`atan`/`atan2`,
  `floor`/`ceil`/`round`/`fract`/`trunc`/`sign`/`modulo`,
  `step`/`smoothstep`/`remap`, `invert`/`negate`, `multiply_add`, `mix`,
  `luminance`, `dot`, `cross`, `normalize`, `length`/`magnitude`, `distance`),
  `ND_constant_*`/`ND_convert_*`/`ND_swizzle_*` nodes, `UsdShadeNodeGraph`
  outputs (including nested/interface paths) and `UsdPrimvarReader_float` /
  `UsdPrimvarReader_float3` leaves (plus MaterialX `geompropvalue` /
  `ND_image_*` texture aliases). Primvar leaves are emitted into
  `meshes[].primvars[]` per face corner and bound by Cycles through
  `AttributeNode("usd_<name>")`; constant-only networks using the new
   functions still fold into scalar/color material fields. Per-leaf UV layers
   and the primary-diffuse standard `uvs` rule are unchanged.
   Helper 0.26.0 executes procedural source nodes: MaterialX `noise2d`/`3d`,
   `fractal2d`/`3d`, `cellnoise2d`/`3d`, `worleynoise2d`/`3d` (float and
   color/vector outputs), `checkerboard`, and `ramplr`/`ramptb`/`ramp4`/
   `splitlr`/`splittb`. Their `texcoord` chains resolve `ND_texcoord_vector2`
   (`index` 0 -> `st`, N -> `stN`), `place2d` (SRT/TRS, pivot/scale/rotate/
   offset), `UsdTransform2d` and constant vector2 multiply/add/subtract;
   `position` chains resolve `position` and constant vector3 multiply/add/
   subtract. UV-based proc leaves get per-leaf UV layers/transforms like
   texture leaves; 3D nodes read object coordinates. Cycles compiles proc
   nodes to `NoiseTextureNode` (noise/fractal), `WhiteNoiseTextureNode`
   (cell), `VoronoiTextureNode` (worley) and `CheckerTextureNode`, with
   `Mix`/`Math`/`SeparateXYZ` nodes for ramps/splits; MaterialX Perlin noise
   and `amplitude`/`pivot` mapping are approximated by Cycles' normalized
   noise plus a linear remap.
   Helper 0.27.0 executes MaterialX shape-pattern nodes: `line`, `circle`,
   `cloverleaf`, `hexagon`, `grid`, `crosshatch`, `tiledcircles`,
   `tiledcloverleafs`, `tiledhexagons` (`center`/`point1`/`point2` vec2
   params under `vparams`, scalar `radius`/`thickness`/`size`/`staggered`
   under `params`). Their `texcoord` chains reuse the same UV affine; for
   `grid`/`crosshatch`/`tiled*` the `uvtiling`/`uvoffset` inputs are folded
   into the UV layer as `uv = texcoord * uvtiling - uvoffset` (MaterialX
   convention; `checkerboard` now also subtracts `uvoffset`). Cycles builds
   the shape formulas as math/vector math/mix graphs: line-segment SDF,
   circle, four-circle cloverleaf, hexagon SDF, grid line mask, two diagonal
   line crosshatch and the regular/staggered hexagonal-lattice tilings
   (`1.73205`/`0.866025`/`0.5` periods).
   Helper 0.28.0 adds `unifiednoise2d`/`unifiednoise3d` and
   `flake2d`/`flake3d`. Unified noise follows the MaterialX node graph:
   `coord * freq + offset`, jitter-driven `rotate2d`/`rotate3d` (degrees),
   `type` 0 Perlin / 1 Cell / 2 Worley (`style`, `jitter`) / 3 Fractal
   (`octaves`, `lacunarity`, `diminish`), then the output range remap
   (`outmin`/`outmax`, optional `clampoutput`); 2D coordinates use the UV
   layer, 3D coordinates use object space (or a `position` chain). Flakes
   return `presence`, `rand`, `id` (float) or `flakenormal` (color) via
   `procOut`.
   Helper 0.29.0 replaces the Cycles noise approximations with exact
   MaterialX algorithms. `noise`/`fractal` proc nodes additionally emit
   `vparams.amplitude` (vec3 amplitude, scalar inputs replicated); the engine
   routes `noise`/`fractal`/`cell`/`worley`, `unifiednoise` and `flake` to a
   Cycles `MatXProcNode` whose SVM kernel executes the `mx_noise.glsl`
   routines verbatim (Perlin 2D/3D float/vec3 with Bob Jenkins hash, cell
   noise 2D/3D/4D, fractal 2D/3D, Worley 2D/3D float/vec3 with metric/style)
   and `mx_flake.glsl` (cell-hash gate, fitted coverage probability,
   3x3x3 priority search, Arvo rotation, GGX flake normal). Flake normal gets
   the MaterialX world normal and UV-mapped tangent (Cycles `TangentNode`
   UV_MAP) with `bitangent = normal x tangent`. Unified-noise jitter
   rotation, type dispatch and range remap stay in the engine graph; exact
   parity is checked against `tools/usd-samples/matx_noise_ref.py` by the
   render parity tests. Remaining: viewport/Scanline file-texture sampling.
- Authored normals (helper 0.12.0, animated/skinned 0.13.0, blend-shape
  offsets 0.14.0): `UsdGeomPointBased.normals` (`vertex`, `faceVarying`,
  `uniform`, `constant`) are emitted per face corner as `meshes[].normals`
  (parallel to `faceIndices`; left-handed corner order, static skinned pose
  and prototype bake transforms applied). Not emitted for subdivided meshes
  (Cycles derives those); animated/skinned meshes carry per-frame normals in
  `anim.normals`. Helper 0.14.0 applies blend-shape normal offsets (including
  inbetweens and sparse `pointIndices`) to `vertex`/`varying` normals before
  skinning; `faceVarying`/`uniform`/`constant` skip normal offsets (OpenUSD
  `BakeSkinning` limitation). `MeshData::normals`
  keeps the topology untouched; `CyclesRenderer` expands vertices only in its
  local Cycles mesh where corner normals disagree (hard edges), while smooth
  faceVarying normals stay un-split. The viewport and ScanlineRender still
  derive normals from winding.
- GeomSubset splitting handles `elementType=face` + `familyName=materialBind`
  only; other subset families stay in the parent entry, and faces not covered
  by any material subset are emitted as a synthetic `__remaining` entry bound
  to the mesh's own material.
- UsdShade PBR polish (helper 0.18.0): `specularColor` constants and
  `UsdUVTexture` maps are carried as `materials[].specularTint` /
  `specularTintMapPath` (+ `specularTintUVSet`/`UVTransform`/`UVLayer` and
  `specularTintScale`/`Bias`/`WrapS`/`WrapT`); `displacement` textures are
  carried as `displacementMapPath` (+ `displacementUVSet`/`UVTransform`/
  `UVLayer`, `displacementWrapS`/`WrapT`, scalar `displacementScale` /
  `displacementMidlevel`, `displacementMethod`). Cycles wires the specular
  color map to Specular Tint and the displacement map to Displacement/Height
  with `UVMapNode` per-map lookup and wrap modes.
- Blend shapes deform skinned/animated meshes and curves (helper 0.17.0; a
  morph-only mesh/curve with no `SkelRoot` animation source is not applied);
  blend-shape point and `vertex`/`varying` normal offsets (including inbetweens
  and sparse `pointIndices`) are applied; `faceVarying`/`uniform`/`constant`
  normals skip the normal offsets. Curves apply point/normal offsets to control
  points before basis evaluation and (ribbon) skinning. Non-skinned curves
  resolve weights from the inherited animation source, remapping the
  animation's `blendShapes` order to the prim's `skel:blendShapes` order.
- PointInstancer animation (helper 0.17.0, variable membership 0.19.0): if any
  of `positions`, `orientations`, `scales` or `protoIndices` has more than one
  authored time sample, each prototype with instances emits `anim.times`,
  per-time `anim.counts`, and concatenated `anim.transforms` blocks
  (`sum(counts) * 16` floats). Sample times are the union of all four
  attributes' authored time samples; per-prototype counts may change over time
  (animated `protoIndices`) and the engine resizes each prototype's active
  instances per frame.
- Set `NATRON_USD_NATIVE_TRACE=1` to print `[trace]` timing marks (main,
  stage open/opened) from the native helper â€” useful when diagnosing slow or
  hung USD opens.

## Subdivision surfaces (2026-12-08)

Meshes with `subdivisionScheme` = `catmullClark` (or `loop`) are refined
Catmull-Clark levels before export. `refineLevel` is not an authored USD
attribute, so the level is a loader choice: `NATRON_USD_SUBDIV_LEVEL` (default
1, capped at 3); `NATRON_USD_SUBDIV=0` disables refinement. Fully sharp creases
(`creaseSharpnesses >= 1`) use the sharp-edge (midpoint) and crease/corner
vertex rules; sub-1 semi-sharp creases are approximated as smooth, and
`NATRON_USD_SUBDIV_CREASES=0` ignores creases entirely. Per-corner UVs and
`displayColor` are refined bilinearly; left-handed winding is preserved.

Native implementation (`subdivOnce`). Meshes that are **both** animated and
subdivision-surface are refined **per frame** (the cage is sampled at each time,
then subdivided), so their `anim.points` carry refined vertex counts. The
earlier Python helper skipped point animation on subdivided meshes; native does
the correct per-frame refinement.

**Skinned subdivision surfaces use the correct deformer order: subdivide â†’
skin.** The unskinned cage is refined (positions + a dense per-joint weight
channel, same Catmull-Clark topology), each refined vertex keeps its top-4
subdivided influences, and LBS is applied to the refined vertices. Skinning the
cage then subdividing (the old order) makes each part's limit surface drift
relative to its neighbours and z-fight; that is why body/garment/shoe surfaces
previously separated and flickered under animation.

Refinement is skipped scene-wide when the summed catmullClark cage exceeds
`NATRON_USD_SUBDIV_MAX_CAGE` faces (default 2,000,000) so very dense scenes do
not explode in memory (e.g. the 8.9M-face `pavillon_barcelone` stays a cage,
while barbershop/elephant/classroom/Kitchen_set refine normally).

Note: the wheel's `usd_ms.dll` resolves its plugin search path at DLL-load time,
so `PXR_PLUGINPATH_NAME` must point at `python/Lib/site-packages/pxr/pluginfo`
**before** the helper process starts â€” both the C++ importer (`runNativeHelper`)
and the Python helper's `_try_native` set it in the parent env. Running the exe
standalone without that env var fails with "Failed to find the plugInfo.json â€¦
for ArDefaultResolver" (OpenUSD traps into `ArchDebuggerAttach`).

## v1 limits

Xform and mesh-point animation are carried as time samples and evaluated
in-process by the neutral path (`evaluateUsdNeutralArchiveFrame`); verified on
`usd_anim_cube.usda`. `UsdSkel`
skinning and blend shapes are baked into the mesh `anim.points` at export
(native), so the engine needs no skin evaluation. Not carried: topology
animation, deeper `UsdShade`. Native instancer data is parsed into
`GeoArchiveResult::instancers` and rendered with Cycles/Scanline/Viewport native
instancing; animated PointInstancer transforms are carried as per-prototype
`anim` blocks (static instance membership only) and evaluated by
`evaluateUsdNeutralArchiveFrame`; per-time counts support animated
`protoIndices` membership.

Curves are tessellated: round tubes use an n-gon cross-section (default 12
sides, rotation-minimizing frames) or, when authored `normals` exist, the flat
ribbon profile; NURBS are rational when `pointWeights` are authored and honor
authored `ranges`; curve mesh entries carry per-corner normals (analytic radial
for round tubes, geometric `cross(side, tangent)` for ribbons). Mesh-archive
materials also carry UsdPreviewSurface `specularColor` (constant + texture) and
`displacement` maps; the engine's `Material3D` exposes matching per-map UV/FX
knobs for all ten map slots. The
authored `CurveWidths` are
clamped to half the median point spacing so exported hair/guide curves (wide
`width` on densely sampled points) no longer blow up into metre-scale blobs;
exact co-located duplicate curve prims (`/root/X/<Curve>` and an identical
`/root/X/X_0/<Curve>`, common in Sketchfab conversions) are collapsed so they
no longer double the tube geometry and z-fight.

Texture resolution: a package-relative `./textures/foo.png` that does not sit
beside the `.usdc` falls back to a basename search over the file's directory,
its ancestors' `textures/` folders, and `NATRON_USD_TEXTURE_PATH`
(`;`/`os.pathsep` separated). This avoids the magenta missing-texture color when
only the `.usdc` was copied out of a texture package.

Helper geometry: rig-widget proxies whose prim name starts with `WGT_` and
fog/atmosphere domain boxes named `*fog*` are skipped (they are authoring aids
that otherwise render as a scatter of overlapping shapes or a giant opaque
slab). Set `NATRON_USD_KEEP_GUIDES=1` to keep them. The same filter skips
`purpose=proxy` / `purpose=guide` subtrees (also disabled by KEEP_GUIDES) and
any subtree whose inherited `visibility` is `invisible` (always honored).

## Material fixes (2026-12-06)

- Only a real `emissiveColor` value enables emission (a `None` from an
  unauthored/connected input previously produced white emission on every
  material Ã¢â‚¬â€ the "classroom renders white" bug).
- `GetConnectedSource()` is normalized to `UsdShade.Shader` (newer `pxr`
  returns a `ConnectableAPI`), restoring texture-map resolution.
- `inputs:normal` accepts only real normal-map filenames; classroom wires
  AO/albedo images there.
- The `.usdarc` cache key includes the helper script's size/mtime, so upgrading
  the helper invalidates stale archives.

