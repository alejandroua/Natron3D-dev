/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

#ifndef NATRON_ENGINE_READGEOIMPORT_H
#define NATRON_ENGINE_READGEOIMPORT_H

// Shared interface for the ReadGeo / ReadGeoArchive scene-format importers,
// backed by vendored third-party parsers:
//
//   glTF 2.0 / GLB -> cgltf   (libs/cgltf, MIT)  - ReadGeoArchiveGltf.cpp
//   FBX            -> ufbx    (libs/ufbx,  MIT)  - ReadGeoArchiveFbx.cpp
//
// Both formats are scene formats: they carry a node hierarchy, per-node
// transforms, per-part PBR materials, skins and animation channels. The
// parsers return the FILE'S OWN hierarchy (GeoArchiveResult below); the two
// node façades consume it:
//
//   - ReadGeoArchive (ArchiveProvider) emits every entry with its parent
//     chain intact — transforms are carried structurally, never baked;
//   - ReadGeo (MeshProvider) builds ONE MeshData per fetch: "All parts
//     (merged)" bakes each part's evaluated world matrix into the vertex
//     positions (so a multi-part asset appears assembled), single-part
//     selection keeps node-local vertices and rides the part's world matrix
//     in MeshData::transform.
//
// A single frame evaluation (GeoArchiveFrameEval) is cached per integer
// frame by GeoArchiveRuntime and shared by both façades.

#include "MeshData.h"
#include "MaterialProvider.h"

#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

NATRON_NAMESPACE_ENTER

/** Per-texture UsdUVTexture transform/mode (OpenUSD only). value = tex*scale
 *  + bias per RGBA channel, applied before channel selection; wrapS/wrapT are
 *  USD wrap tokens (empty/"repeat" = repeat; clamp/black/mirror). */
struct GeoImportTextureFx
{
    float scale[4] = { 1.f, 1.f, 1.f, 1.f };
    float bias[4] = { 0.f, 0.f, 0.f, 0.f };
    std::string wrapS;
    std::string wrapT;
    bool isIdentity() const
    {
        return scale[0] == 1.f && scale[1] == 1.f && scale[2] == 1.f &&
               scale[3] == 1.f && bias[0] == 0.f && bias[1] == 0.f &&
               bias[2] == 0.f && bias[3] == 0.f &&
               (wrapS.empty() || wrapS == "repeat") &&
               (wrapT.empty() || wrapT == "repeat");
    }
};

/** PBR material values read from the file, applied to ReadGeo's material
 *  knobs by ReadGeo::applyImportedMaterialKnobs(). Values are linear
 *  (glTF/FBX PBR factors are linear; ReadGeo/Cycles consume linear). */
struct GeoImportMaterial
{
    bool present = false;   // the part actually had a material in the file
    std::string name;       // the file's own material name ("Paint"); empty when it has none.
                            // Cycles names the shader after it, so the Cryptomatte material
                            // layer keys per file material instead of one "file_material".
    double baseColor[3] = { 0.8, 0.8, 0.8 };
    double roughness = 0.5;
    double metallic = 0.0;
    double specular = 0.5;
    // UsdPreviewSurface specularColor (color3, specular workflow) -> Cycles
    // Specular Tint. Constant tint plus optional texture map (helper 0.18.0).
    float specularTint[3] = { 1.f, 1.f, 1.f };
    double emission[3] = { 1.0, 1.0, 1.0 };
    double emissionStrength = 0.0;
    double transmission = 0.0;
    double ior = 1.45;
    std::string diffuseMapPath;   // resolved texture file path (empty = none)
    // Opacity (alpha cutout). FBX: the legacy TransparentColor texture (Mixamo
    // serializes its "..._Opacity" masks there; white = opaque — the same
    // legacy convention that gives TransparencyFactor 1.0 = opaque, so the
    // mask is NOT inverted). glTF: alpha lives in the diffuse texture's own
    // alpha channel (alphaMode BLEND/MASK) plus the baseColorFactor alpha;
    // those arrive as textureUsesAlpha + opacity (no separate map file).
    std::string opacityMapPath;
    double opacity = 1.0;         // scalar alpha, 1 = opaque
    // True when the base-color texture carries an alpha channel that Cycles
    // should link to Principled Alpha (glTF alphaMode != OPAQUE). Off for
    // FBX: JPEG albedos have no alpha (their opacity is the mask file above).
    bool textureUsesAlpha = false;
    // glTF metallicRoughness texture (R=AO unused, G=roughness, B=metallic) and
    // normal texture, staged into the .glm side folder like the diffuse map.
    // Empty = the file carries none (FBX imports leave these unset).
    std::string metallicRoughnessMapPath;
    // Which channel of metallicRoughnessMapPath carries the value (0=R, 1=G,
    // 2=B). glTF packs G=roughness/B=metallic; USD/Gltf may connect any
    // `outputs:r/g/b` channel, so the importer records it per input.
    int roughnessMapChannel = 1;
    int metallicMapChannel = 2;
    std::string normalMapPath;
    // Emission color texture (UsdPreviewSurface emissiveColor -> UsdUVTexture).
    // Empty = the file carries none (emission is the scalar/color above).
    std::string emissiveMapPath;
    // UsdPreviewSurface specularColor texture (color; helper 0.18.0) and
    // displacement height texture (helper 0.18.0). Empty = none.
    std::string specularTintMapPath;
    std::string displacementMapPath;
    // Displacement mapping parameters (helper 0.18.0). USD textures map their
    // scale/bias to Displacement Scale/Midlevel and use Both (move + bump),
    // matching Blender's USD importer. Defaults mirror MaterialProvider's
    // Bump/0.1/0.5 for older archives.
    double displacementScale = 0.1;
    double displacementMidlevel = 0.5;
    int displacementMethod = 0;  // MaterialProvider::MaterialDisplacementMethod
    // Per-map UV channels (OpenUSD only). The mesh's standard `uvs` channel is
    // baked from the DIFFUSE map's uv set + UsdTransform2d; a map whose set or
    // transform differs carries the name of an extra MeshData::uvLayers channel
    // here (empty = use `uvs`). Cycles binds the named channel per texture.
    std::string diffuseUVLayer;
    std::string metallicRoughnessUVLayer;
    std::string opacityUVLayer;
    std::string emissiveUVLayer;
    std::string normalUVLayer;
    std::string specularTintUVLayer;
    std::string displacementUVLayer;
    // Per-map UsdUVTexture scale/bias/wrap (OpenUSD). Roughness/metallic are
    // tracked separately even though they usually share one packed file.
    // Displacement uses only wrapS/wrapT here (scale/bias are folded into
    // displacementScale/Midlevel above, matching Blender's USD importer).
    GeoImportTextureFx diffuseFx;
    GeoImportTextureFx roughnessFx;
    GeoImportTextureFx metallicFx;
    GeoImportTextureFx opacityFx;
    GeoImportTextureFx emissiveFx;
    GeoImportTextureFx normalFx;
    GeoImportTextureFx specularTintFx;
    GeoImportTextureFx displacementFx;
    // Texture expression DAGs (OpenUSD helper 0.22.0): arithmetic over
    // textures and multi-texture Combine. Empty for legacy single-texture
    // materials.
    ::MaterialProvider::MaterialTextureGraph diffuseGraph;
    ::MaterialProvider::MaterialTextureGraph roughnessGraph;
    ::MaterialProvider::MaterialTextureGraph metallicGraph;
    ::MaterialProvider::MaterialTextureGraph opacityGraph;
    ::MaterialProvider::MaterialTextureGraph emissiveGraph;
    ::MaterialProvider::MaterialTextureGraph normalGraph;
    ::MaterialProvider::MaterialTextureGraph specularTintGraph;
    ::MaterialProvider::MaterialTextureGraph displacementGraph;
    // UsdPreviewSurface diffuseColor driven by a UsdPrimvarReader_float3
    // (varname="displayColor"): the base color is the mesh's per-corner
    // displayColor primvar, NOT the scalar above. Cycles links the mesh's
    // "geo_face_color" attribute instead (matching Blender's ATTRIBUTE node);
    // the scalar is set to white so it never tints the vertex colors.
    bool baseColorFromVertexColor = false;
    // Whether metallicRoughnessMapPath's BLUE channel may drive the metallic
    // input. glTF says yes (the file guarantees B is metallic); FBX texture
    // conventions do NOT — for FBX builtin Phong ufbx fills the ORM slot from
    // the legacy gloss/shininess map, whose baked channels mean gloss, not
    // metalness (metalness_feature off in the material), so reading B would
    // shade the surface half-metal. FBX imports leave this false: roughness
    // still comes from the ORM file's GREEN channel, metallic stays the
    // scalar value.
    bool ormMetallicEnabled = true;
};

// --- Archive import (hierarchy-preserving) ----------------------------------
//
// The parsers return the FILE'S OWN hierarchy: node entries (parents before
// children) + mesh entries (one per glTF primitive / FBX material part,
// attached to their owning node), rest-pose vertex data in the node-local
// frame, per-part materials, skins (joint node indices + inverse bind
// matrices) and animation channels as plain data. Animation evaluation
// happens at render time (evaluateXxxArchiveFrame below) so scrubbing never
// re-parses the file.

/** Animation channel target paths (bitmask for node channels; WEIGHTS is a
 *  standalone path — morph target weights — not part of the TRS bitmask). */
enum GeoArchiveChannelPath {
    GEO_ARCHIVE_CHAN_TRANSLATION = 1,
    GEO_ARCHIVE_CHAN_ROTATION = 2,
    GEO_ARCHIVE_CHAN_SCALE = 4,
    GEO_ARCHIVE_CHAN_WEIGHTS = 8,
};

/** Animation keyframe interpolation. */
enum GeoArchiveInterpolation {
    GEO_ARCHIVE_INTERP_LINEAR = 0,
    GEO_ARCHIVE_INTERP_STEP = 1,
    GEO_ARCHIVE_INTERP_CUBICSPLINE = 2,
};

/** One node (transform) or mesh piece of the archive hierarchy. Entries are
 *  parents-before-children, so parentIndex always refers backwards. */
struct GeoArchiveNodeData
{
    std::string fullPath;   // "/Car/Body" — as shown in the Object tree
    std::string name;       // leaf name, "Body"
    int parentIndex = -1;   // index into nodes[]; -1 = archive root
    bool isMesh = false;    // true => a mesh piece (meshIndex valid)
    int meshIndex = -1;     // index into meshes[]
    // Native instancer node (OpenUSD PointInstancer): carries an instancer
    // record instead of a mesh. Prototype meshes are normal meshes[] entries
    // referenced by the instancer (the OpenUSD helper emits them without an
    // owning node); isInstancerPrototype is reserved for formats that do emit
    // prototype nodes so consumers can skip drawing them standalone.
    bool isInstancer = false;
    int instancerIndex = -1;
    bool isInstancerPrototype = false;

    // Rest local transform. For transform nodes: TRS when hasTrs, else the
    // raw composed matrix in localMatrix. glTF/FBX nodes authored as a bare
    // matrix (hasTrs == false) cannot receive TRS animation channels in
    // stage 2 — they stay static.
    bool hasTrs = false;
    float translation[3] = { 0.f, 0.f, 0.f };
    float rotation[4] = { 0.f, 0.f, 0.f, 1.f };   // x,y,z,w
    float scale[3] = { 1.f, 1.f, 1.f };
    float localMatrix[16];                        // column-major rest matrix

    // Animation: sampler index per channel path into anims[0].samplers
    // (translation / rotation / scale / morph weights), -1 = not animated.
    // WEIGHTS targets the node's mesh morph targets (glTF "weights" path;
    // FBX weights are evaluated live inside ufbx instead).
    int chanTr = -1, chanRot = -1, chanSc = -1, chanWeights = -1;

    // OpenUSD neutral-archive path: composed local-matrix time samples for this
    // node's xform animation, in ABSOLUTE source seconds (timeCode / tps).
    // Empty = static (use localMatrix). Num samples = animTimes.size().
    std::vector<double> animTimes;
    std::vector<float> animMatrices;   // animTimes.size() * 16, column-major
};

/** One morph target (glTF morph target / FBX blend shape) of a mesh piece:
 *  position deltas relative to the piece's rest vertices. Storage is sparse
 *  (parallel arrays: vertex index + xyz delta) — a glTF target's dense
 *  accessor set is expanded to indices 0..numVerts-1 at parse. An empty
 *  target (no position deltas, e.g. normals-only) stays in the list to keep
 *  weight indexing aligned but applies nothing. */
struct GeoMorphTarget
{
    std::string name;
    std::vector<unsigned int> indices;   // into the piece's vertices
    std::vector<float> deltas;           // indices.size() * 3
};

/** The morph targets of one source mesh. FBX: built once per ufbx mesh and
 *  SHARED by its material pieces; the FBX per-frame evaluator re-derives the
 *  per-target weights live from ufbx (same deformer/channel walk, same skip
 *  rule as the parse — targets and weights zip by order). glTF: one set per
 *  primitive; weights come from the owning node's chanWeights sampler or
 *  restWeights. `id` is assigned by the parser (one id per distinct set,
 *  shared pieces included) — the stable key user weight overrides map on
 *  (GeoMorphSet pointers dangle across rt.clear(), ids don't). */
struct GeoMorphSet
{
    std::vector<GeoMorphTarget> targets;
    std::vector<float> restWeights;   // targets.size() (may be empty = all 0)
    int id = -1;                      // parse-assigned distinct-set id
};

struct GeoArchiveMeshData
{
    MeshDataPtr mesh;                     // rest pose, node-local frame
    int materialIndex = -1;               // index into materials[]
    int skinIndex = -1;                   // index into skins, -1 = rigid

    // glTF skinning: per-vertex joint node indices + weights (4 per vertex,
    // parallel to mesh->numVertices). ufbx files leave these empty — their
    // skinning is evaluated inside ufbx instead.
    std::vector<unsigned int> joints;     // numVerts * 4
    std::vector<float> weights;           // numVerts * 4

    // Morph targets (shape keys) when the source mesh carries any. Shared
    // pointer: FBX material pieces of one node mesh share one set.
    std::shared_ptr<GeoMorphSet> morphs;
    // glTF only: entry index of the owning transform node — morph weight
    // animation channels bind there (a skinned mesh entry attaches to the
    // archive root, so parentIndex can't reach the owner).
    int morphNodeIndex = -1;

    // OpenUSD neutral-archive path: per-time vertex samples (absolute seconds,
    // parallel to `mesh->numVertices`). Empty = static. Topology animation is
    // not carried in v1.
    std::vector<double> animTimes;
    std::vector<float> animPoints;     // animTimes.size() * numVertices * 3
    // Per-frame authored per-corner normals (helper 0.13.0): parallel to
    // faceIndices, one block per animTimes sample. Empty = use rest normals
    // (or derived normals).
    std::vector<float> animNormals;    // animTimes.size() * numCorners * 3
};

/** One prototype group of a native instancer: the mesh entries it
 *  instantiates plus, per instance using this prototype, its local
 *  column-major transform (N*16 floats). Native instancers are produced by the
 *  OpenUSD helper for UsdGeomPointInstancer; consumers share one mesh per
 *  prototype mesh index and create one object per transform. */
struct GeoArchiveInstancerPrototype
{
    // USD prim path/name of the prototype root (e.g.
    // "/MediterraneanHills/Buildings/Prototypes/prototype_0"). Empty for
    // older archives; the UI then falls back to synthesized labels.
    std::string fullPath;
    std::string name;
    // Number of instances using this prototype (0 = derived from the
    // transform count / unknown for older archives).
    int instanceCount = 0;
    std::vector<int> meshIndices;      // into meshes[]
    // Per-mesh prim paths/names, parallel to meshIndices. Used by the
    // Archive Contents tree rows and by GeoMaterialOverride matching.
    std::vector<std::string> meshPaths;
    std::vector<std::string> meshNames;
    std::vector<float> restTransforms; // N*16 column-major; empty = none
    // Animated PointInstancer instance transforms (helper 0.17.0): per-time
    // blocks of the prototype's N instances, frame-major (times.size()*N*16
    // floats, same N as restTransforms). Empty = static package.
    std::vector<double> animTimes;
    std::vector<float> animTransforms;
    // Optional per-time instance counts (helper 0.19.0): parallel to
    // animTimes; animTransforms is the concatenation of each time's
    // count*16 transforms. Empty = fixed membership (restTransforms count).
    std::vector<int> animCounts;
};

/** A native instancer record attached to a node (node.isInstancer). */
struct GeoArchiveInstancerData
{
    std::string name;
    std::string fullPath;
    std::vector<GeoArchiveInstancerPrototype> prototypes;
};

struct GeoArchiveAnimSamplerData
{
    std::vector<double> times;   // seconds, ascending
    std::vector<float> values;   // times.size() * nComp
    int nComp = 0;               // 3 (translation/scale) or 4 (rotation)
    int interpolation = GEO_ARCHIVE_INTERP_LINEAR;
};

struct GeoArchiveAnimChannelData
{
    int nodeIndex = -1;          // index into nodes[]
    int path = GEO_ARCHIVE_CHAN_TRANSLATION;  // GeoArchiveChannelPath bits (single)
    int sampler = -1;            // index into the owning anim's samplers[]
};

struct GeoArchiveAnimData
{
    std::string name;
    std::vector<GeoArchiveAnimSamplerData> samplers;
    std::vector<GeoArchiveAnimChannelData> channels;
};

/** One evaluated frame: per-node local matrices + per-mesh deformed payloads.
 *  Filled by evaluateGltfArchiveFrame / evaluateFbxArchiveFrame at render
 *  time; cached per integer frame by the node. */
struct GeoArchiveFrameEval
{
    std::vector<float> nodeLocals;    // nodes.size() * 16, column-major
    std::vector<MeshDataPtr> deformed; // meshes.size() entries (may alias rest)
    // Per-instancer instance transforms for this frame, parallel to
    // GeoArchiveResult::instancers: all prototypes' transforms concatenated in
    // prototype order (each prototype contributes N*16 column-major floats,
    // matching its restTransforms size). Empty entries fall back to the
    // instancer's restTransforms (static scenes).
    std::vector<std::vector<float>> instancerTransforms;
    // Per-instancer, per-prototype instance counts for this frame (parallel
    // to instancerTransforms; empty for static instancers). A prototype's
    // transforms occupy counts[p] * 16 floats in prototype order.
    std::vector<std::vector<int>> instancerCounts;
};

/** One non-geometry scene object (camera / light) discovered in the file, kept
 *  only so the Archive Contents tree can list it (they are not emitted as
 *  geometry). `type` is the authored prim type ("Camera", "SphereLight", ...). */
struct GeoArchiveSceneObject
{
    std::string path;   // full prim path ("/root/Camera_002")
    std::string name;   // leaf name (or prim type when the parser left it empty)
    std::string type;   // prim type name
};

struct GeoArchiveResult
{
    bool ok = false;
    std::string error;
    std::vector<GeoArchiveNodeData> nodes;
    std::vector<GeoArchiveMeshData> meshes;
    std::vector<GeoImportMaterial> materials;
    // Distinct morph-set counter: parsers assign GeoMorphSet::id from it
    // (0, 1, 2, ... one id per distinct set; shared FBX sets keep one id).
    int numMorphSets = 0;
    // Per skin: joint node indices + inverse bind matrices (16 floats each).
    // FBX only: the ufbx root node's transform — the file's unit/axes
    // normalization (e.g. 0.01 compensating cm-authored x100 node scales).
    // The hierarchy walk starts from the root's children, so this matrix
    // must be folded into every root-level local by the frame evaluation
    // (ensureFrameState does); empty = identity (glTF, no normalization).
    std::vector<float> rootMatrix;                // 16 floats when present
    // FBX only: index into ufbx_scene::anim_stacks of the animation stack the
    // frame evaluator drives — ufbx's scene->anim is the DEFAULT stack, which
    // Mixamo files ship EMPTY (the real clip lives in a second "mixamo.com"
    // stack), so the loader picks the stack with actual channel content.
    // -1 = evaluate the default scene->anim (no non-empty stack found).
    int fbxAnimStack = -1;
    std::vector<std::vector<int>> skinJoints;
    std::vector<std::vector<float>> skinIBMs;
    std::vector<GeoArchiveAnimData> anims;
    // Cameras / lights present in the file (listed in the Archive Contents tree;
    // not emitted as geometry). Empty for formats without the concept.
    std::vector<GeoArchiveSceneObject> sceneObjects;
    // Native instancers (OpenUSD PointInstancer path). Referenced by node
    // entries carrying isInstancer/instancerIndex. Other formats leave empty.
    std::vector<GeoArchiveInstancerData> instancers;
    double animTimeBegin = 0.0;   // source-space seconds of anims[0]
    double animTimeEnd = 0.0;
    // True when the loader flipped every rest mesh's winding (reverseWinding
    // knob). The per-frame evaluators rebuild deformed payloads from source
    // data, so they must apply the same flip to stay consistent with the
    // rest meshes (USD topology-rebuild path; glTF/FBX inherit it via the
    // copied rest mesh).
    bool reverseWinding = false;
};

/** glTF 2.0 archive import via cgltf. Implemented in ReadGeoArchiveGltf.cpp. */
GeoArchiveResult loadGltfArchiveImport(const std::string& path);

/** User morph-weight override handed to the frame evaluators: when enabled,
 *  the per-target weights of every morph set present in the map replace the
 *  file's animated/rest weights for that set. Keyed by GeoMorphSet::id;
 *  sets without an entry keep their file-driven weights. The map is owned by
 *  GeoArchiveRuntime (guarded by the owning node's data mutex); the
 *  evaluators only read it. */
struct GeoArchiveMorphOverride
{
    bool enabled = false;
    const std::map<int, std::vector<float>>* weights = NULL;
};

/** Evaluate one frame of the glTF archive: per-node local matrices from the
 *  animation channels (linear/step/cubic-spline) + skinned vertex positions.
 *  Thread-safe (reads only the const parse result). Same file. When
 *  morphOverride is non-NULL and enabled, its weights replace the file's
 *  morph weights per set. */
void evaluateGltfArchiveFrame(const GeoArchiveResult& data,
                              double srcTime,
                              GeoArchiveFrameEval& out,
                              const GeoArchiveMorphOverride* morphOverride = NULL);

/** FBX archive import via ufbx. Implemented in ReadGeoArchiveFbx.cpp.
 *  On success *outScene receives the live ufbx_scene — the archive node owns
 *  it (free with freeFbxArchiveScene) because per-frame animation evaluation
 *  (ufbx_evaluate_scene with CPU skinning) runs against it at render time. */
GeoArchiveResult loadFbxArchiveImport(const std::string& path, void** outScene);

/** Evaluate one frame of the FBX archive via ufbx_evaluate_scene (with CPU
 *  skinning). Returns false on evaluation failure (err filled). When
 *  morphOverride is non-NULL and enabled, its weights replace the file's
 *  blend-shape weights per set. */
bool evaluateFbxArchiveFrame(void* scene,
                             const GeoArchiveResult& data,
                             double srcTime,
                             GeoArchiveFrameEval& out,
                             std::string& err,
                             const GeoArchiveMorphOverride* morphOverride = NULL);

/** Free a scene handed out by loadFbxArchiveImport. Implemented in
 *  ReadGeoArchiveFbx.cpp (keeps ufbx.h out of this header). */
void freeFbxArchiveScene(void* scene);

// USD (.usd / .usda / .usdc / .usdz) is imported exclusively through the
// OpenUSD out-of-process helper (see below). There is no in-process USD reader.

/** Evaluate one frame of a USD archive loaded through the OpenUSD helper
 *  (neutral `.usdarc`, no live Stage / no USD library). Uses the per-node matrix
 *  samples and per-mesh point samples carried in the archive; static entries
 *  replay their rest pose. `srcTime` is relative to `data.animTimeBegin` and
 *  the samples are in absolute source seconds. Implemented in
 *  ReadGeoArchiveUsdNeutral.cpp. */
bool evaluateUsdNeutralArchiveFrame(const GeoArchiveResult& data,
                                    double srcTime,
                                    GeoArchiveFrameEval& out,
                                    std::string& err,
                                    const GeoArchiveMorphOverride* morphOverride = NULL);

// --- OpenUSD out-of-process helper (Engine/Dev/OPENUSD-SCOPE.md) -----------
//
// The pxr-backed helper (tools/usdhelper, compiled native helper preferred)
// composes the stage, samples the requested time, expands PointInstancer into
// native instancer records and writes a neutral `.usdarc`
// (tools/usdhelper/NEUTRAL-ARCHIVE.md). Natron parses that into
// GeoArchiveResult; it never links pxr and has no other USD reader.
//
// The helper is located from NATRON_USD_HELPER_NATIVE (or a bundled
// <exe>/../bin/usdhelper). NATRON_USD_OPENUSD=0 forces the "helper
// unavailable" error.

/** True when an OpenUSD helper is staged/configured. */
bool usdOpenUsdHelperEnabled();

/** Run the helper on `sourcePath` and load its neutral archive. Returns
 *  ok=false with `err` set on any failure (missing helper, process error,
 *  malformed archive). Implemented in ReadGeoArchiveUsdNeutral.cpp. */
GeoArchiveResult loadUsdArchiveViaOpenUsdHelper(const std::string& sourcePath,
                                                std::string& err,
                                                const std::function<bool(double)>* progress = nullptr);

/** Parse an existing neutral archive file into GeoArchiveResult (no helper
 *  process). Exposed for tests/tools. `progress` receives 0..1 and returns
 *  false to cancel. */
GeoArchiveResult loadUsdNeutralArchive(const std::string& neutralPath,
                                       std::string& err,
                                       const std::function<bool(double)>* progress = nullptr);

/** GUI async USD prefetch: true when the cached .usdarc already exists. */
bool usdArchiveCacheExists(const std::string& sourcePath);
/** Start (or join) a background helper run that writes the cache archive. */
void usdPrefetchArchive(const std::string& sourcePath);
/** Poll a prefetch: done/failed/err. Returns false when never requested. */
bool usdPrefetchStatus(const std::string& sourcePath, bool& done, bool& failed,
                       std::string& err);

// --- USD cameras & lights (ReadGeo "Import Cameras" / "Import Lights") -----
//
// A separate read-only pass over the same USD hierarchy that collects the
// UsdGeomCamera / UsdLux light prims the geometry import deliberately prunes.
// Each object carries its REST world matrix with the stage's metersPerUnit +
// upAxis normalization already baked in (rootMatrix * parent chain), in
// Natron's meters / Y-up convention — so ReadGeo can drop the decomposed
// T/R straight onto a Camera3D / Light3D node and have it match the imported
// geometry exactly. Lens/light attributes are sampled at the static rest time.

enum GeoArchiveLightKind {
    GEO_ARCHIVE_LIGHT_POINT = 0,
    GEO_ARCHIVE_LIGHT_DISTANT = 1,
    GEO_ARCHIVE_LIGHT_SPOT = 2,
    GEO_ARCHIVE_LIGHT_AREA = 3,
    GEO_ARCHIVE_LIGHT_DOME = 4,
};

struct GeoArchiveCameraData
{
    std::string path;        // prim full path ("/World/Camera")
    std::string name;        // leaf name
    float world[16];         // column-major rest world matrix (rootMatrix baked)
    double focalLength = 50.0;   // mm
    double hAperture = 20.955;   // mm (UsdGeomCamera default)
    double vAperture = 15.2908;  // mm
    double nearClip = 0.1;
    double farClip = 1000000.0;
    bool orthographic = false;
    // Normalized lens shift (apertureOffset / aperture) and sensor fit
    // (0=Independent, 1=Horizontal, 2=Vertical; Blender's USD import uses H).
    double shiftX = 0.0;
    double shiftY = 0.0;
    int sensorFit = 0;
    // Depth of field (UsdGeomCamera fStop / focusDistance). 0 = not authored.
    double fStop = 0.0;
    double focusDistance = 0.0;
    // Panoramic (VR) camera from custom `cycles:*` attributes on the prim.
    // panoType < 0 = not authored (perspective/orthographic). Type is the
    // Camera3D panoramaType UI index; angles in radians, lens in mm (Cycles
    // socket units).
    int panoType = -1;
    double fisheyeFov = 3.14159265358979323846;
    double fisheyeLens = 10.5;
    double latitudeMin = -1.5707963267948966;
    double latitudeMax = 1.5707963267948966;
    double longitudeMin = -3.14159265358979323846;
    double longitudeMax = 3.14159265358979323846;
    double fisheyePolyK[5] = { 0.0, 0.0, 0.0, 0.0, 0.0 };
    double cylUMin = -3.14159265358979323846;
    double cylUMax = 3.14159265358979323846;
    double cylVMin = -1.0;
    double cylVMax = 1.0;
    double cylRadius = 1.0;
    double interocular = 0.065;
    double convergence = 1.95;
    int convergenceMode = 0;   // 0 off-axis, 1 parallel
    bool poleMerge = false;
    double poleMergeFrom = 1.0471975511965976;   // 60 deg
    double poleMergeTo = 1.3089969389957472;     // 75 deg
};

struct GeoArchiveLightData
{
    std::string path;
    std::string name;
    float world[16];
    int kind = GEO_ARCHIVE_LIGHT_POINT;   // GeoArchiveLightKind
    double color[3] = { 1.0, 1.0, 1.0 };
    double intensity = 1.0;
    double exposure = 0.0;         // EV
    double radius = 0.5;           // sphere / disk / cylinder (meters-ish)
    double width = 1.0;            // rect light
    double height = 1.0;           // rect light
    double length = 1.0;           // cylinder light (Y axis)
    double angle = 45.0;           // spot cone / distant angular diameter (deg)
    std::string textureFile;       // DomeLight inputs:texture:file (resolved)
    std::string iesFile;           // UsdLuxShapingAPI inputs:shaping:ies:file (resolved)
    double iesAngleScale = 0.0;    // inputs:shaping:ies:angleScale (0 = unscaled)
    bool iesNormalize = false;     // inputs:shaping:ies:normalize
};

/** Collect `sourcePath`'s UsdGeomCamera prims + UsdLux light prims. Runs (or
 *  reuses) the OpenUSD pxr helper for `sourcePath` and reads the cameras/lights
 *  it emitted, so Import Cameras/Lights matches the geometry the helper
 *  imported (composed references, deinstanced, stage-normalized). Returns false
 *  with `err` set when the helper is unavailable. Implemented in
 *  ReadGeoArchiveUsdNeutral.cpp. */
bool listUsdSceneObjectsViaHelper(const std::string& sourcePath,
                                  std::vector<GeoArchiveCameraData>* cameras,
                                  std::vector<GeoArchiveLightData>* lights,
                                  std::string& err);

/** Best-effort available physical memory in bytes (0 when unknown). Used to
 *  gate the single-mesh flatten of huge instanced USD scenes before it hits
 *  std::bad_alloc. Implemented in ReadGeoMemory.cpp. */
std::size_t geoAvailableMemoryBytes();

// --- shared per-frame runtime (GeoArchiveRuntime, ReadGeoImport.cpp) -------
//
// Both ReadGeo and ReadGeoArchive embed one: the parsed archive, the live
// ufbx scene, animation flags, the lazily-filled per-frame evaluation cache
// and the time-mapping helpers. Locking discipline: the frame cache has its
// own mutex (frameMutex); the archive data (data / fbxScene / isFbx /
// animation flags) is guarded by the OWNING NODE's data mutex — every
// method that reads `data` requires the caller to hold it. ReadGeoArchive
// holds its archiveMutex for the duration of loadArchiveFile and around
// every accessor; ReadGeo holds its _meshMutex (its load path and
// getMeshData already serialise on it).

struct GeoArchiveRuntime
{
    // Archive data + format backend. Guarded by the owning node's data mutex.
    GeoArchiveResult data;
    void* fbxScene = NULL;    // live ufbx_scene when the file is .fbx (owned)
    bool isFbx = false;
    bool isUsd = false;       // file is .usd/.usda/.usdc/.usdz
    bool hasAnimation = false;
    double animTimeBegin = 0.0;
    double animTimeEnd = 0.0;

    // When true, every evaluated mesh payload is baked through its entry's
    // world matrix (chain-composed from the frame's node locals) so the mesh
    // data is already in world space; the archive node then parents mesh
    // entries to the archive root and reports identity entry world matrices.
    // The "escape hatch" for files whose hierarchy doesn't compose correctly,
    // and for a guaranteed-assembled look at load. Rigid sub-frame matrix
    // interpolation is lost for baked meshes (verts snap per frame, like the
    // skinned payloads). Set by the node at load / knob-toggle time.
    bool bakeMeshWorld = false;

    // User morph-weight override (ReadGeo / ReadGeoArchive "Morph Weights"
    // knobs). When enabled, the evaluators take each set's per-target weights
    // from this map (keyed by GeoMorphSet::id) instead of the file's
    // animated/rest weights; sets without an entry keep file weights.
    // Guarded by the owning node's data mutex like the members above; the
    // node fills it under that lock right before ensureFrameState, and
    // clearFrameCache() must follow every edit.
    bool morphOverrideEnabled = false;
    std::map<int, std::vector<float>> morphOverrideWeights;

    GeoArchiveRuntime();
    ~GeoArchiveRuntime();
    GeoArchiveRuntime(const GeoArchiveRuntime&) = delete;
    GeoArchiveRuntime& operator=(const GeoArchiveRuntime&) = delete;

    /** Free the ufbx scene, reset the parsed data, flags and frame cache. */
    void clear();

    /** Drop the cached frame evaluations (call after changing a flag that
     *  alters what a frame evaluates to, e.g. bakeMeshWorld). */
    void clearFrameCache();

    /** Frame state for integer cache key `key` (frame 1 = key 0;
     *  srcTime = key / fps). Filled lazily on first request and kept for the
     *  session. Caller holds the data guard. */
    std::shared_ptr<const GeoArchiveFrameEval>
    ensureFrameState(double fps, int key) const;

    /** The entry's node-local matrix at Natron `time` — frameOffset applied,
     *  linearly interpolated between the bracket frames for sub-frame
     *  sampling (motion blur). Caller holds the data guard. */
    void nodeLocalAt(int nodeIdx, double time, double fps, int frameOffset,
                     float out[16]) const;

    /** The entry's world matrix: its parent chain composed root -> ... ->
     *  entry (parents filtered out of the node's visible list still
     *  contribute — they remain in data.nodes). Caller holds the data guard. */
    void worldMatrixAt(int nodeIdx, double time, double fps, int frameOffset,
                       float out[16]) const;

    /** Parse + store `path` (extension dispatch: .glb/.gltf via cgltf, .fbx
     *  via ufbx). Flips every rest mesh's winding when reverseWinding.
     *  Detects animation into hasAnimation / animTimeBegin / animTimeEnd
     *  (channel bindings, skinned payloads, or an FBX animation stack).
     *  Caller holds the data guard. Returns false with `err` filled when
     *  the file cannot be read or parsed. */
    bool loadFile(const std::string& path, bool reverseWinding, std::string& err,
                  const std::function<bool(double)>* progress = nullptr);

private:
    mutable std::mutex frameMutex;
    mutable std::map<int, std::shared_ptr<const GeoArchiveFrameEval>> frameCache;
    // Serializes the ACTUAL evaluation (not just the cache map). The GUI
    // (viewport) and the render thread can request the same/other frames at
    // the same time; the underlying evaluators (glTF samplers,
    // ufbx_evaluate_scene) are NOT thread-safe, so two concurrent evaluations
    // on one runtime crashed. Order: acquire evalMutex first, then re-check
    // frameMutex/cache (never the other way round).
    mutable std::mutex evalMutex;
};

// --- helpers shared by the importers (ReadGeoImport.cpp) -------------------

/** One user-addressable morph target: the parse-side identity (set id +
 *  target index within the set's target order) plus the display label and
 *  rest weight. The node façades enumerate these at load for the per-target
 *  weight knobs; the serialized knob list carries them so
 *  onKnobsAboutToBeLoaded can recreate the knobs before loadKnobs (saved
 *  values + keyframes then restore by knob name). */
struct GeoMorphTargetRef
{
    int setId = -1;
    int targetIdx = -1;
    std::string label;
    float restWeight = 0.0f;
};

/** Encode/decode the ordered morph-target list for the `morphNames` string
 *  knob: one line per target, "<setId>|<targetIdx>|<label>". Labels are
 *  sanitized ('|' -> '/', newlines/tabs -> space). Decode returns false on a
 *  malformed line (the list is then treated as empty). */
std::string geoArchiveEncodeMorphList(const std::vector<GeoMorphTargetRef>& targets);
bool geoArchiveDecodeMorphList(const std::string& s, std::vector<GeoMorphTargetRef>* out);

/** Transform every xyz position in `verts` in place by the column-major 4x4
 *  matrix `m` (bakes the file-authored node transform into the vertices). */
void importBakeXform(std::vector<float>& verts, const float m[16]);

/** Add morph target deltas to `mesh`'s vertices in place:
 *  v += weights[t] * delta_t(v) for every target. Vertex indices past
 *  mesh->numVertices (trimmed FBX pieces) are skipped. Both sparse and dense
 *  (indices empty) targets are handled. */
void applyGeoMorphSet(MeshData& mesh, const GeoMorphSet& morphs,
                      const float* weights);

/** Rebuild mesh->edgeIndices from faceIndices/faceCounts (wireframe). */
void importBuildEdgeIndices(MeshData* mesh);

/** Write an embedded texture blob (raw PNG/JPEG bytes) to
 *  <TEMP>/natron_<tag>_<fnv1a-hash>.<ext>, sniffing the type from the magic
 *  bytes. Returns the path, or empty on failure. Reuses an existing file for
 *  identical content so repeated loads don't rewrite the temp file.
 *  When outDir is non-empty, the blob is staged there as
 *  <outDir>/<outName>_<fnv1a-hash>.<ext> instead (same-named side folder next
 *  to the source file, like DCCs' auto-extract folders, e.g. mything.fbm) —
 *  created on demand; on any failure the TEMP path above is used as before.
 *  outName is sanitized to a safe file prefix and deduped by the content hash
 *  so two source files with the same embedded texture share one staged file. */
std::string importWriteEmbeddedTexture(const void* bytes, std::size_t size, const char* tag,
                                       const std::string& outDir = std::string(),
                                       const std::string& outName = std::string());

// --- small math helpers shared by the archive parsers/evaluators -----------

void geoArchiveMatIdentity(float m[16]);
void geoArchiveMatMul(const float a[16], const float b[16], float out[16]);
void geoArchiveComposeTRS(const float t[3], const float q[4], const float s[3], float out[16]);

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_READGEOIMPORT_H
