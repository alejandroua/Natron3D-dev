# Natron neutral geometry archive (`.usdarc`) v1

Produced by `usdhelper.py` (OpenUSD/pxr) and read by
`Engine/Dev/Scene3D/ReadGeoArchiveUsdNeutral.cpp`. It is the out-of-process
hand-off between pxr and Natron's `GeoArchiveResult` contract. Natron never
links pxr.

## Container

```
offset 0   : magic  = "USDARC1\n"            (8 bytes)
offset 8   : uint64  jsonLength (little-endian)
offset 16  : manifest JSON (UTF-8, jsonLength bytes)
offset 16+n: buffers blob
```

All numeric arrays live in the buffers blob and are referenced from the JSON
by `{ "offset": <bytes>, "count": <elements>, "type": "f32"|"i32"|"u32"|"f64" }`.

The engine reader memory-maps the file and decodes arrays straight from the
mapping (zero copy; `NATRON_USD_NO_MMAP=1` forces a buffered read for
diagnostics). On a cold load the helper writes the archive to stdout
(`--stdout`, no intermediate file): helper 0.23.0 uses a progressive framing
instead of emitting the complete `USDARC1` only after conversion:

```
[8]  "USDSTRM1"                       stream magic (written first)
[...] buffer bytes                     emitted as conversion produces them, in
                                       the same offset order as USDARC1's blob
[...] manifest JSON                   complete neutral manifest (same JSON)
[8]  "USDSTRM1"                       footer marker
[8]  uint64 manifestLength (LE)       trailer length
```

Helper 0.24.0 converts mesh chunks in parallel (`NATRON_USD_HELPER_THREADS`)
but emits buffers in the same deterministic traversal order and merges chunk
records identically, so the stream and `USDARC1` bytes do not depend on the
thread count.

The engine reads the stream into memory while the helper converts, splits the
trailing manifest from the leading buffer body, parses the same manifest and
body arrays directly, and only then persists a standard `USDARC1` cache in the
background (converting the framing as it writes). `USDARC1` remains the on-disk
cache and `--out` format. GUI loads prefetch asynchronously and adopt the
cached archive on a timer (`NATRON_USD_ASYNC_LOAD=0` disables; headless runs
are synchronous).

## Manifest

```jsonc
{
  "format": "natron-geoarchive",
  "version": 1,
  "generator": { "name": "usdhelper", "version": "0.2.0", "usd": "26.11" },
  "source": "C:/.../scene.usd",
  "upAxis": "Y" | "Z",
  "metersPerUnit": 1.0,
  "timeCodeUsed": 184.0,            // null = default time
  "timeCodesPerSecond": 24.0,
  "rootMatrix": [16 floats],        // Natron column-major, mpu + upAxis baked
  "animTimeBegin": 0.0,             // v1 is static
  "animTimeEnd": 0.0,
  "reverseWinding": false,
  "nodes":  [ ... ],
  "meshes": [ ... ],
  "materials": [ ... ],
  "instancers": [ ... ],
  "sceneObjects": [ ... ],
  "cameras": [ ... ],
  "lights": [ ... ]
}
```

### nodes[]

Parents-before-children. `parent` indexes `nodes`, -1 = root.

```jsonc
{
  "path": "/World/Geom/Cube",
  "name": "Cube",
  "parent": 3,
  "isMesh": false,
  "meshIndex": -1,
  "isInstancer": false,
  "instancerIndex": -1,
  "role": "",                  // "prototype" for hidden instancer prototypes
  "hasTrs": false,
  "matrix": [16 floats],       // rest local, Natron column-major
  "chanTr": -1, "chanRot": -1, "chanSc": -1, "chanWeights": -1,
  "anim": {                    // OPTIONAL: xform time samples
    "times": [0.0417, 1.0],    // absolute source seconds (timeCode / tps)
    "matrices": {offset,count,type:"f32"}   // N*16, column-major
  }
}
```

Node `anim.matrices` are the composed local matrix at each authored xformOp
time code. The frame evaluator linearly interpolates between samples; integer
frames land exactly on a sample for normal frame-rate playback.

### meshes[]

Vertex arrays are in the mesh prim's local frame (prototype meshes are baked
into their instancer's local frame).

```jsonc
{
  "material": 2,               // index into materials[], -1 = none
  "skin": -1,
  "numVertices": 8,
  "numFaces": 6,
  "vertices":    {offset,count,type:"f32"},   // x,y,z
  "faceIndices": {offset,count,type:"i32"},
  "faceCounts":  {offset,count,type:"i32"},
  "uvs":         {offset,count,type:"f32"},   // per-corner u,v (optional)
  "hasUVs": true,
  "texCoordComponents": 2,
  "uvLayers": [                // optional: extra named per-corner UV channels
    { "name": "UVL0_emissive", "uvs": {offset,count,type:"f32"} }
  ],
  "primvars": [                // optional (helper 0.25.0): graph primvar channels
    { "name": "ao", "comps": 1, "values": {offset,count,type:"f32"} }
  ],
  "vertexColors": {offset,count,type:"f32"},  // per-corner r,g,b (optional)
  "hasVertexColors": false,
  "vertexColorsAreMaterial": false,
  "normals":     {offset,count,type:"f32"},   // per-corner x,y,z (optional, helper 0.12.0)
  "hasNormals":  false,
  "anim": {                    // OPTIONAL: point (vertex) time samples
    "times": [0.0417, 1.0],
    "points": {offset,count,type:"f32"},    // N * numVertices * 3
    "normals": {offset,count,type:"f32"}    // optional (helper 0.13.0): N * numCorners * 3
  }
}
```

Mesh `anim` carries per-time vertex positions (same vertex count, so topology,
UVs and vertex colors are reused). Topology animation is not carried. Animated
PointInstancer transforms are carried per prototype in
`instancers[].prototypes[].anim` (see below). `anim.normals` (native helper
0.13.0) carries per-frame authored per-corner normals for animated / skinned
meshes, parallel to `faceIndices` (one block per `times` entry); the engine
samples it in `evaluateUsdNeutralArchiveFrame` and renormalises. Helper 0.17.0
also uses this mesh schema for tessellated curve entries: curve `normals` holds
per-corner shading normals (analytic radial normals for round tubes, geometric
`cross(side, tangent)` for ribbons), and animated/skinned/blended curves emit
per-frame `anim.normals` alongside `anim.points`.

`normals` + `hasNormals` (native helper 0.12.0) carry the mesh's authored
`UsdGeomPointBased.normals` converted to face-corner order parallel to
`faceIndices` (interpolation `vertex`, `faceVarying`, `uniform` and `constant`
are expanded; `leftHanded` winding reversal also reorders the corners; skinned
vertices use the skin normal matrix at the export time code; prototype bake
transforms apply their inverse-transpose). They are emitted for non-subdivided
meshes (level 0) — including animated/skinned ones, where they are the rest
sample and `anim.normals` holds the per-frame deformation (each frame's skin
normal matrix); topology is NOT split in the archive — `CyclesRenderer`
duplicates vertices in its own Cycles mesh when a vertex's corner normals
disagree beyond 1e-3, and smooth corners share a vertex.

Native helper 0.14.0 also applies `UsdSkel` blend-shape normal offsets
(including inbetweens, with sparse `pointIndices` resolved through
`ComputeSubShapeWeights`) to `vertex`/`varying` authored normals before
skinning and normalises, matching OpenUSD's `ComputeDeformedNormals` /
`BakeSkinning` deformation order. `faceVarying`, `uniform` and `constant`
normals skip blend-shape normal offsets, matching OpenUSD's own `BakeSkinning`
limitation.

A mesh with `familyName=materialBind` face `GeomSubset`s is emitted as several
`meshes[]` entries, one per subset plus a synthetic `__remaining` entry when
some faces are unassigned. The entries **share** the vertex and per-frame point
buffers (identical `offset`/`count` refs); their `faceIndices`/`faceCounts` and
per-corner `uvs`/`vertexColors`/`normals` are sliced per subset, and each
carries its own bound material. The split is taken after subdivision, so
refined faces keep their cage face's subset assignment. The mesh prim itself
is a plain group node whose children are the subset mesh nodes (`path` = subset
prim path).

`UsdSkel` skinning and blend shapes are **baked into `anim.points` at export
time** (the helper evaluates the skeleton + morph targets at every time code),
so the archive has no joint palette or engine-side skinning. A skinned mesh with
no authored animation keeps its rest/bind pose in `vertices` only. With
subdivision enabled the native helper applies blend -> subdivide -> skin; the
Python parity helper deforms the cage and then subdivides (skin-then-subdivide),
which is a documented approximation. On curves the helper applies blend shapes
(helper 0.17.0; point offsets and normal offsets, including inbetweens and
sparse `pointIndices`) to the control points and authored normals, then joint
skinning, before basis evaluation and emits the result as per-frame
`anim.points` + `anim.normals`. Non-skinned curves resolve blend weights from
the inherited SkelAnimation source and remap the animation's `blendShapes`
order to the prim's `skel:blendShapes` order; skinned curves use the skinning
query's blend-shape mapper.

### materials[]

Mirrors `GeoImportMaterial` (see `ReadGeoImport.h`): `present`, `name`,
`baseColor[3]`, `roughness`, `metallic`, `specular`, `specularTint[3]`,
`specularTintMapPath`, `emission[3]`, `emissionStrength`, `transmission`,
`ior`, `diffuseMapPath`, `opacityMapPath`, `opacity`, `textureUsesAlpha`,
`metallicRoughnessMapPath`, `roughnessMapChannel`, `metallicMapChannel`,
`normalMapPath`, `displacementMapPath`, `displacementScale`,
`displacementMidlevel`, `displacementMethod`, `baseColorFromVertexColor`,
`ormMetallicEnabled`. Constant-only arithmetic shader networks feeding
UsdPreviewSurface inputs are evaluated by the helper and baked into these
scalar/color fields (helper 0.20.0); archive schema is unchanged.

Deeper-UsdShade fields (native helper 0.6.0, optional):

- `baseColorPrimvar` - name of the float3 primvar feeding `diffuseColor`
  (`displayColor`, `Col`, ...). When non-empty the mesh entry's `vertexColors`
  carry that primvar's values and `baseColorFromVertexColor` is true.
- `<map>UVSet` / `<map>UVTransform` for `diffuse`, `metallicRoughness`,
  `opacity`, `normal`, `emissive`, `specularTint` and `displacement` - the
  texture-coordinate set name
  (omitted for `st`) and the 2x3 affine `[a,b,c,d,e,f]` (`u' = a*u + b*v + c`,
  `v' = d*u + e*v + f`), resolved from `UsdPrimvarReader_float2.varname` and
  `UsdTransform2d` (scale, then rotation, then translation).
- `<map>UVLayer` (helper 0.10.0) - name of the mesh entry's extra UV channel
  (`uvLayers[]`) carrying that map's set+transform, e.g. `UVL0_emissive`.
  The primary `uvs` stay the diffuse set/transform (baked), so consumers with
  one UV channel (viewport, ScanlineRender) keep working. A map whose
  (set, transform) matches the diffuse map has no `UVLayer` and reads `uvs`
  directly. Layers are per-corner, parallel to `faceIndices`, and only
  emitted for non-subdivided meshes (the helper guard compares cage vs
  refined corner counts).
- `<map>Scale[4]` / `<map>Bias[4]` / `<map>WrapS` / `<map>WrapT` (helper
  0.11.0) - per-texture `UsdUVTexture` FX for `diffuse`, `roughness`,
  `metallic`, `opacity`, `emissive`, `normal`. Value = tex*scale + bias per
  RGBA channel (the sampled channel uses its own component); wrap tokens are
  `clamp`/`black`/`mirror` (repeat and `useMetadata` are the defaults and
  omitted). Only non-default fields are emitted; scale defaults
  `[1,1,1,1]`, bias `[0,0,0,0]`. `Separate`/`Combine` node chains are
  resolved while chasing a map's texture (ids containing lowercase
  `separate`/`combine`), so the recorded channel and leaf path follow the
  routed texture; per-input differing scale/bias and a Combine over multiple
  textures are not representable.
- `specularTint[3]` (helper 0.18.0) - UsdPreviewSurface `specularColor`
  constant (default `[1,1,1]`) carried to Cycles' **Specular Tint** color.
- `specularTintMapPath` / `specularTintUVSet` / `specularTintUVTransform` /
  `specularTintUVLayer` / `specularTintScale/Bias/WrapS/WrapT` (helper 0.18.0)
  - `specularColor` connected to a `UsdUVTexture`; routed per-map like the
  other texture slots (the map overrides the constant tint in Cycles).
- `displacementMapPath` / `displacementUVSet` / `displacementUVTransform` /
  `displacementUVLayer` / `displacementWrapS` / `displacementWrapT` /
  `displacementScale` / `displacementMidlevel` / `displacementMethod` (helper
  0.18.0) - UsdPreviewSurface `displacement` height texture. Scale/Midlevel are
  scalars derived from the texture's `scale`/`bias` RGB averages (`avg(scale)`,
  `-avg(bias)/avg(scale)`), and `displacementMethod = 2` (move + bump), matching
  Blender's USD importer; wrapS/wrapT are tokens applied to the image lookup.
- `<slot>Graph` (helper 0.22.0, generalized 0.25.0) - normalized
  expression DAG emitted for `diffuse`, `roughness`, `metallic`, `opacity`,
  `emissive`, `normal`, `specularTint` and `displacement` when the input is an
  expression over textures, primvar readers and/or procedural nodes beyond a
  single direct texture/primvar (single-leaf/map-chain inputs keep the legacy
  fields above; constant-only networks still fold into scalar/color fields).
  Shape:
  `{ "nodes": [...], "root": <index> }`; nodes are topologically sorted and
  reference earlier nodes.
  - Every node has `type` (`tex`, `primvar`, `proc`, `const`, `channel`,
    `combine`, `op`) and `kind` (`float` or `color`).
  - `tex`: `path`, optional `uvSet`, `uvTransform` (`[a,b,c,d,e,f]` as above),
    optional `uvLayer`, and optional nested `fx` (`scale[4]`, `bias[4]`,
    `wrapS`, `wrapT`, non-default fields only). The primary diffuse leaf keeps
    an empty `uvLayer` (it uses the mesh entry's standard `uvs`); every other
    leaf gets `UVL<matIdx>_<slot>_<ordinal>` and a corresponding `uvLayers[]`
    entry carrying its baked set+transform.
  - `primvar` (helper 0.25.0): `name` of a `UsdPrimvarReader_float` (kind
    `float`) or `UsdPrimvarReader_float3`/`geompropvalue` (kind `color`)
    leaf. The mesh entry carries the per-corner values in `primvars[]`
    (`name`, `comps` 1 or 3, `values` buffer ref); Cycles binds them as
    `AttributeNode("usd_<name>")`.
- `proc` (helper 0.26.0, shape nodes 0.27.0, unifiednoise/flake 0.28.0, exact noise/flake 0.29.0): procedural source node. Fields:
  `proc` (`noise`, `fractal`, `cell`, `worley`, `checker`, `ramp_lr`,
  `ramp_tb`,   `ramp_4`, `split_lr`, `split_tb`; shape nodes `line`, `circle`,
  `cloverleaf`, `hexagon`, `grid`, `crosshatch`, `tiledcircles`,
  `tiledcloverleafs`, `tiledhexagons`; `unifiednoise` (2D/3D); `flake`
  (2D/3D)), `dims` (2 or 3), `coord` (`uv` or `object`), optional `procOut`
  (`flakenormal`, `presence`, `rand`, `id` for `flake`), optional
  `coordScale[3]` / `coordOffset[3]` for object-space coordinate transforms,
  optional `params` (numeric `amplitude`, `pivot`, `octaves`, `lacunarity`,
  `diminish`, `jitter`, `style`, `radius`, `thickness`, `size`, `center`,
  `staggered` as 0/1; `unifiednoise`: `type`, `style`, `jitter`, `octaves`,
  `lacunarity`, `diminish`, `outmin`, `outmax`, `clampoutput`; `flake`:
  `size`, `roughness`, `coverage`), optional `vparams` (3-element `[x,y,z]`
  arrays: shape `center`/`point1`/`point2`, `unifiednoise` `freq`/`offset`,
  and `noise`/`fractal` `amplitude` (vector amplitude, scalar replicated)),
  optional `inputs` (node indices: checker `[color1, color2]`; ramps
  `[valuel, valuer]`, `[valueb, valuet]` or
  `[valuetl, valuetr, valuebl, valuebr]`). UV-based proc nodes carry the
  same `uvSet`/`uvTransform`/`uvLayer` fields as `tex` leaves and always get
  their own `UVL...` layer; their `uvTransform` already includes
  `place2d`/`texcoord`/vector2 math and the tiled/pattern inputs
  (`checkerboard`, `grid`, `crosshatch`, `tiled*` fold `uvtiling` and
  `-uvoffset`, i.e. `uv = texcoord * uvtiling - uvoffset`). 3D proc nodes
  (including `unifiednoise3d`, `flake3d`) use object coordinates and have no
  UV fields; 2D `unifiednoise2d`/`flake2d` use UV layers. `unifiednoise`
  `freq`/`offset` are applied in Cycles after the layer's base affine;
  `flake` outputs share `procOut` while color `flakenormal` is kind `color`.
  - `const`: `value` (number for `float`, 4-element array for `color`).
  - `channel`: `input` (node index) and `channel` (0..3).
  - `combine`: `inputs` = `[r, g, b]` node indices (color output).
  - `op` (helper 0.25.0 expands the vocabulary): `op` plus `inputs` in the
    canonical order below; `mix` = `[a, b, factor]`, `multiply_add` =
    `[a, b, c]` (`a*b+c`), `clamp`/`smoothstep` = `[x, low, high]`,
    `remap` = `[x, inLow, inHigh, outLow, outHigh]`, `step` = `[x, edge]`,
    unary = `[x]`, binary/vector ops = `[a, b]`.
    - arithmetic: `multiply`, `add`, `subtract`, `divide`, `mix`,
      `multiply_add`, `negate`, `invert`
    - unary math: `abs`, `sqrt`, `exp`, `log`, `sin`, `cos`, `tan`, `asin`,
      `acos`, `atan`, `floor`, `ceil`, `round`, `fract`, `trunc`, `sign`
    - binary/ternary: `power`, `atan2`, `modulo`, `min`, `max`, `clamp`,
      `saturate`, `step`, `smoothstep`, `remap`
    - vector/color: `luminance`, `dot`, `cross`, `normalize`, `length`,
      `distance` (`length`/`distance`/`dot`/`luminance` output `float`;
      `normalize`/`cross` output `color`).
    MaterialX `ND_*`, `UsdMath*` and `mx_*` node ids are tokenized to these
    canonical names; constant-only new-function networks fold into scalar or
    color material fields instead of emitting a graph.
  - When a graph owns `diffuse`/`emissive`/`displacement`, the helper sets the
    corresponding scalar fields neutral (`baseColor=[1,1,1]` or
    `emission=[1,1,1]`, `emissionStrength=1`; `displacementScale=1`,
    `displacementMidlevel=0`, `displacementMethod=2`) so legacy consumers do
    not multiply the graph twice. Roughness/metallic graph slots leave the
    neutral scalar defaults. Legacy `<map>MapPath`/FX fields are still filled
    from the first texture leaf for UI display, but the engine prefers the
    graph whenever present.

### instancers[]  (native instancing)

One record per `UsdGeom.PointInstancer`. Each prototype group lists the mesh
indices it instantiates (a USD prototype may be a multi-mesh subtree) plus the
per-instance column-major transforms for the instances that use it. Instance
transforms exclude the prototype's own xform (it is baked into the prototype
meshes). Each prototype also carries its USD prim path/name, the per-mesh
prim paths/names (parallel to `meshIndices`), and the number of instances using
it, so the Archive Contents tree and the material-override picker can address
prototypes by their real USD paths.

```jsonc
{
  "name": "Buildings",
  "path": "/MediterraneanHills/Buildings",
  "prototypes": [
    {
      "path": "/MediterraneanHills/Buildings/Prototypes/prototype_0",
      "name": "prototype_0",
      "instanceCount": 5000,
      "meshIndices": [4],
      "meshPaths": ["/MediterraneanHills/Buildings/Prototypes/prototype_0/mesh_0"],
      "meshNames": ["mesh_0"],
      "transforms": {offset,count,type:"f32"},  // N*16 rest sample, optional
      "anim": {                                 // optional (helper 0.17.0+)
        "times": [0.0417, 0.4583],              // seconds, ascending
        "counts": [5000, 5200],                 // optional (helper 0.19.0): per-time N
        "transforms": {offset,count,type:"f32"} // sum(counts) * 16, frame-major blocks
      }
    }
  ]
}
```

When any of the PointInstancer's `positions`, `orientations`, `scales` or
`protoIndices` has more than one authored time sample, each prototype with
instances emits `anim`. `times` is the union of all four attributes' authored
time samples (divided by `timeCodesPerSecond`). Helper 0.19.0 emits `counts`
(per time, allowing animated `protoIndices` membership); `transforms` stores
each sample as a frame-major block of that time's `counts[t]` column-major
instance transforms (`sum(counts) * 16` floats). Older archives without
`counts` use the fixed rest count (`times.size() * N * 16`). The neutral
evaluator samples each prototype (linear interpolation when the bracketing
per-time counts match, else nearest frame) and concatenates prototypes in
order into `GeoArchiveFrameEval::instancerTransforms`, with per-prototype
counts in `GeoArchiveFrameEval::instancerCounts`; consumers use
`ArchiveProvider::getInstancerAtTime(idx, time, out)`, whose prototype
`restTransforms` are replaced/resized by that frame's slice. For sub-frame
times with equal counts, the provider linearly interpolates between the
integer frame evaluations.

Prototype meshes are emitted as ordinary `meshes[]` entries only (the helper bakes
the prototype subtree's local-to-instancer transform into their vertices) and are
referenced by `prototypes[].meshIndices`; they have no owning node, so consumers
draw them only through the instancer. `GeoArchiveNodeData::isInstancerPrototype`
exists as a reserved flag for formats that do emit prototype nodes. Older
archives without `path`/`name`/`meshPaths`/`meshNames`/`instanceCount` still
load; the tree then falls back to synthesized labels.

### sceneObjects[]

`{ "path", "name", "type" }` for cameras/lights (Archive Contents tree).

### cameras[] / lights[]

Full rest-pose data for ReadGeo's **Import Cameras / Import Lights** buttons
(consumed via `listUsdSceneObjectsViaHelper`). Matrices are the composed world
matrix with `rootMatrix` (upAxis + metersPerUnit) baked in, Natron
column-major. Lens/light attributes are sampled at `timeCodeUsed` and only when
authored, matching the tinyusdz `listUsdSceneObjects` leg.

```jsonc
// cameras[]
{
  "path": "/World/Camera", "name": "Camera",
  "world": [16 floats],
  "focalLength": 50.0, "hAperture": 20.955, "vAperture": 15.2908,  // mm
  "nearClip": 0.1, "farClip": 1000000.0,
  "orthographic": false,
  "shiftX": 0.0, "shiftY": 0.0,   // apertureOffset / aperture
  "sensorFit": 1                   // 0 Independent, 1 Horizontal, 2 Vertical
}

// lights[]   kind: 0 Point, 1 Distant, 2 Spot, 3 Area, 4 Dome
{
  "path": "/World/Key", "name": "Key", "type": "RectLight",
  "world": [16 floats],
  "kind": 3,
  "color": [1.0, 1.0, 1.0],
  "intensity": 1.0, "exposure": 0.0,
  "radius": 0.5,                   // sphere/disk/cylinder
  "width": 1.0, "height": 1.0,     // RectLight
  "length": 1.0,                   // CylinderLight
  "angle": 1.06,                   // DistantLight: 2 * authored angle (deg)
  "textureFile": "C:/.../env.exr", // DomeLight HDRI (optional)
  "iesFile": "C:/.../light.ies",   // UsdLuxShapingAPI IES profile (helper 0.21.0, optional)
  "iesAngleScale": 0.75,           // optional (helper 0.21.0): inputs:shaping:ies:angleScale (non-zero only)
  "iesNormalize": true             // optional (helper 0.21.0): inputs:shaping:ies:normalize
}
```

## v1 limits

Xform + mesh-point animation samplers are carried (absolute-time seconds); the
neutral evaluator interpolates them. UsdSkel skinning/blend shapes are baked to
per-frame points by the helper (see above); inbetween blend shapes' point and
normal offsets are consumed. PointInstancer transforms are carried per prototype
with static instance membership (animated member counts are skipped). Not
carried: topology animation. Native curves evaluate their basis (linear, cubic
Bezier/B-spline/Catmull-Rom, periodic BasisCurves wrap, rational/non-rational
NURBS via de Boor including periodic NURBS per the USD extrapolated-knot
convention and authored NURBS `ranges` domain narrowing) into
`NATRON_USD_CURVE_SIDES`-sided tubes (default 12) with
`NATRON_USD_CURVE_SEGMENTS` samples per cubic span plus per-span adaptive
refinement (`NATRON_USD_CURVE_ADAPTIVE_TOL`, default 0.075, `0` disables;
`NATRON_USD_CURVE_ADAPTIVE_DEPTH`, default 4); widths interpolate linearly
along each span; curve entries carry per-corner `normals` (round tubes analytic
radial normals, ribbons geometric `cross(side, tangent)`); skinned/blended
curves bake blend shapes + joint skinning of the control points (and authored
ribbon normals) into per-frame `anim.points` + `anim.normals` with the same
flat F32 layout as mesh tracks; deeper `UsdShade` deferred. See
`Engine/Dev/OPENUSD-SCOPE.md`.

