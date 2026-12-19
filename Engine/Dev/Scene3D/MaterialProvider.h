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

#ifndef NATRON_ENGINE_MATERIALPROVIDER_H
#define NATRON_ENGINE_MATERIALPROVIDER_H

#include <array>
#include <map>
#include <string>
#include <vector>

/**
 * @brief Interface for nodes that provide Principled BSDF material parameters.
 *
 * Implemented by geometry nodes (Sphere3D, Card3D, etc.) for inline materials,
 * and by Material3D for standalone reusable materials.
 *
 * CyclesRenderer queries this interface to create per-object ccl::Shader instances.
 */
class MaterialProvider
{
public:
    virtual ~MaterialProvider() {}

    virtual void getMaterialBaseColor(double time, double& r, double& g, double& b) const = 0;
    virtual double getMaterialRoughness(double time) const = 0;
    virtual double getMaterialMetallic(double time) const = 0;
    virtual double getMaterialSpecular(double time) const = 0;
    /** Cycles Specular Tint color (UsdPreviewSurface specularColor). */
    virtual void getMaterialSpecularTint(double /*time*/, double& r, double& g,
                                         double& b) const
    { r = 1.0; g = 1.0; b = 1.0; }
    virtual void getMaterialEmission(double time, double& r, double& g, double& b, double& strength) const = 0;
    virtual double getMaterialTransmission(double time) const = 0;
    virtual double getMaterialIOR(double time) const = 0;
    virtual std::string getMaterialTextureFile() const = 0;

    /**
     * @brief Base color comes from the mesh's per-corner "geo_face_color"
     * attribute (a USD displayColor primvar), not the scalar/texture above.
     * File importers that support primvar-driven UsdPreviewSurface inputs set
     * this; consumers link the mesh attribute instead of a flat color. */
    virtual bool getMaterialBaseColorFromVertexColor() const { return false; }

    // The material's own name when it came from a file (glTF / FBX material name), for the
    // Cryptomatte material layer. Empty: a node material, named after its node instead.
    virtual std::string getMaterialName() const { return std::string(); }

    /**
     * @brief Hash of the connected 2D input chains (Read -> Grade -> ... into
     * the Diffuse/Roughness/... inputs) at `time`. 0 when nothing is connected.
     *
     * CyclesRender folds this into its scene hash. Hashing the texture PATH is
     * not enough for connected inputs: those are baked to a temp file named
     * after the node, so the path is byte-identical no matter what the upstream
     * nodes do — grading the albedo would leave the hash unchanged and the
     * render cache would serve the previous frame.
     */
    virtual unsigned long long getMaterialInputsHash(double /*time*/) const { return 0; }

    // PBR texture map slots (default: empty = no texture, use scalar value)
    virtual std::string getMaterialNormalMapFile() const { return std::string(); }
    virtual std::string getMaterialRoughnessMapFile() const { return std::string(); }
    virtual std::string getMaterialMetallicMapFile() const { return std::string(); }
    /** Channel carrying roughness/metallic in those map files (0=R,1=G,2=B). */
    virtual int getMaterialRoughnessMapChannel() const { return 1; }
    virtual int getMaterialMetallicMapChannel() const { return 2; }
    virtual std::string getMaterialEmissionMapFile() const { return std::string(); }
    /** UsdPreviewSurface specularColor color map -> Cycles Specular Tint color. */
    virtual std::string getMaterialSpecularTintMapFile() const { return std::string(); }
    virtual std::string getMaterialTransmissionMapFile() const { return std::string(); }
    virtual double getMaterialNormalStrength(double /*time*/) const { return 1.0; }

    // Per-map UV channel (see GeoImportMaterial::*UVLayer). Empty = the mesh's
    // standard `uvs` channel. Only the OpenUSD importer fills these today;
    // every other provider keeps the default so their textures stay on `uvs`.
    virtual std::string getMaterialDiffuseUVLayer() const { return std::string(); }
    virtual std::string getMaterialRoughnessUVLayer() const { return std::string(); }
    virtual std::string getMaterialMetallicUVLayer() const { return std::string(); }
    virtual std::string getMaterialNormalUVLayer() const { return std::string(); }
    virtual std::string getMaterialEmissionUVLayer() const { return std::string(); }
    virtual std::string getMaterialOpacityUVLayer() const { return std::string(); }
    virtual std::string getMaterialSpecularTintUVLayer() const { return std::string(); }
    virtual std::string getMaterialDisplacementUVLayer() const { return std::string(); }
    virtual std::string getMaterialSpecularUVLayer() const { return std::string(); }
    virtual std::string getMaterialTransmissionUVLayer() const { return std::string(); }
    virtual std::string getMaterialTranslucencyUVLayer() const { return std::string(); }

    /** Texture slots for getMaterialTextureFx. */
    enum MaterialTextureSlot {
        eMaterialTextureDiffuse = 0,
        eMaterialTextureRoughness = 1,
        eMaterialTextureMetallic = 2,
        eMaterialTextureNormal = 3,
        eMaterialTextureEmission = 4,
        eMaterialTextureOpacity = 5,
        eMaterialTextureSpecularTint = 6,
        eMaterialTextureDisplacement = 7,
        eMaterialTextureSpecular = 8,
        eMaterialTextureTransmission = 9,
        eMaterialTextureTranslucency = 10
    };
    /** Per-texture UsdUVTexture scale/bias (RGBA) + USD wrap modes ("clamp",
     *  "black", "mirror"; empty = repeat). */
    struct MaterialTextureFx {
        float scale[4];
        float bias[4];
        std::string wrapS;
        std::string wrapT;
        MaterialTextureFx()
            : scale{1.f, 1.f, 1.f, 1.f}, bias{0.f, 0.f, 0.f, 0.f} {}
    };
    /** Returns false when the slot has no non-default transform/wrap. */
    virtual bool getMaterialTextureFx(int /*slot*/, MaterialTextureFx& /*out*/) const { return false; }

    /** Normalized texture expression DAG (OpenUSD helper 0.22.0). Slots whose
     *  network is arithmetic over textures or a multi-texture Combine use this
     *  instead of the one-file-per-slot legacy fields above. Nodes are in
     *  topological order (inputs reference earlier nodes); `root` is the output
     *  node. */
    struct MaterialTextureGraphNode {
        enum NodeType {
            eNodeTex = 0,
            eNodeConst = 1,
            eNodeChannel = 2,
            eNodeCombine = 3,
            eNodeOp = 4,
            eNodePrimvar = 5,
            eNodeProc = 6
        };
        enum ValueKind {
            eValueFloat = 0,
            eValueColor = 1
        };
        NodeType type = eNodeConst;
        ValueKind kind = eValueColor;
        std::string path;
        std::string name;
        std::string uvLayer;
        // Procedural source node (helper 0.26.0): noise|fractal|cell|worley|
        // checker|ramp_lr|ramp_tb|ramp_4|split_lr|split_tb; dims 2|3; coord
        // "uv" (uses uvLayer) or "object" (with optional coordScale/Offset);
        // numeric parameters in `params`; value/color inputs in `inputs`.
        std::string proc;
        std::string procOut;  // flake: id | rand | presence | flakenormal
        int dims = 2;
        std::string coord;
        float coordScale[3] = {1.f, 1.f, 1.f};
        float coordOffset[3] = {0.f, 0.f, 0.f};
        std::map<std::string, float> params;
        std::map<std::string, std::array<float, 3>> vparams;  // vec2 params (x,y[,z=0])
        float scale[4] = {1.f, 1.f, 1.f, 1.f};
        float bias[4] = {0.f, 0.f, 0.f, 0.f};
        std::string wrapS;
        std::string wrapT;
        float value[4] = {0.f, 0.f, 0.f, 0.f};
        std::vector<int> inputs;
        int channel = 0;
        // Canonical op name: arithmetic (multiply/add/subtract/divide/mix/
        // multiply_add/negate/invert), unary/binary functions (abs/sqrt/power/
        // exp/log/sin/cos/tan/asin/acos/atan/atan2/floor/ceil/round/fract/
        // trunc/sign/modulo/min/max/clamp/saturate/smoothstep/remap/step) and
        // vector ops (luminance/dot/cross/normalize/length/distance).
        std::string op;
    };
    struct MaterialTextureGraph {
        bool valid = false;
        std::vector<MaterialTextureGraphNode> nodes;
        int root = -1;
        bool empty() const { return !valid || root < 0 || nodes.empty(); }
    };
    virtual bool getMaterialTextureGraph(int /*slot*/, MaterialTextureGraph& /*out*/) const { return false; }

    // Specular level + height map. How the height map is applied is the
    // material's choice (see getMaterialDisplacementMethod): Bump perturbs the
    // shading normal only; True moves the mesh's existing vertices (real
    // silhouette + self-shadowing, so it needs dense geometry — a scan, not a
    // 2-triangle card: the mesh sync emits no subdivision faces yet); Both does
    // the two together, which Blender's "Displacement and Bump" recommends for
    // detail finer than the vertex spacing.
    virtual std::string getMaterialSpecularMapFile() const { return std::string(); }

    // Foliage pair. Opacity drives Principled's Alpha (atlas cutout); the
    // translucency map is mixed in as a Translucent BSDF for backlit thin
    // surfaces — deliberately not subsurface, which is noisy and slow on the
    // single-sided cards Megascans plants are built from.
    virtual std::string getMaterialOpacityMapFile() const { return std::string(); }
    // Some libraries ship the mask inverted and call it "Transparency".
    virtual bool getMaterialOpacityInvert() const { return false; }
    virtual std::string getMaterialTranslucencyMapFile() const { return std::string(); }
    virtual double getMaterialTranslucencyStrength(double /*time*/) const { return 1.0; }
    /**
     * @brief Scalar opacity (1 = opaque) multiplied into Principled's Alpha.
     *
     * glTF baseColorFactor alpha (BLEND with rgba<1) and similar per-material
     * alpha factors. Applied when no opacity MAP is set and the base texture
     * doesn't drive alpha through getMaterialTextureUsesAlpha(): the scalar
     * multiplies whatever alpha source is connected; with no alpha source at
     * all it sets Principled's Alpha directly. 1.0 = fully opaque (the
     * default for every material without an explicit alpha factor).
     */
    virtual double getMaterialOpacity(double /*time*/) const { return 1.0; }
    virtual std::string getMaterialDisplacementMapFile() const { return std::string(); }
    virtual double getMaterialDisplacementScale(double /*time*/) const { return 0.1; }
    virtual double getMaterialDisplacementMidlevel(double /*time*/) const { return 0.5; }
    enum MaterialDisplacementMethod {
        eMaterialDisplacementBump = 0,   // shading normals only (default, legacy behaviour)
        eMaterialDisplacementTrue = 1,   // move vertices
        eMaterialDisplacementBoth = 2    // move vertices + bump for sub-vertex detail
    };
    virtual MaterialDisplacementMethod getMaterialDisplacementMethod() const { return eMaterialDisplacementBump; }

    // Texture colorspace (for color textures — diffuse, emission)
    // Returns Cycles-compatible colorspace string: "sRGB", "Linear", "ACEScg", "Raw", "Non-Color"
    virtual std::string getMaterialDiffuseColorspace() const { return "sRGB"; }
    /** True when the base-color texture's own alpha should cut the surface out
     *  (Cycles links the image node's Alpha output to Principled Alpha). Off by
     *  default: a JPEG albedo has no alpha and a PNG albedo with an alpha channel
     *  should not silently punch holes in a mesh. Card3D turns it on for the
     *  image it bakes from its img input, which is the whole point of a card. */
    virtual bool getMaterialTextureUsesAlpha() const { return false; }
    /** Alpha INTERPRETATION of the base-color image when Alpha is linked
     *  (getMaterialTextureUsesAlpha true): true = PREMULTIPLIED (Card3D's
     *  baked img input carries comp RGBA — Cycles must un-premultiply the
     *  color once alpha is used); false = STRAIGHT alpha, the default for
     *  every file-borne texture (glTF/FBX albedos, user file knobs). */
    virtual bool getMaterialTextureAlphaPremultiplied() const { return false; }
    /** Called once per Cycles render request (CyclesPassRender) before the
     *  scene is built: shapes whose texture comes from an img input bake it to
     *  a file here (see MaterialTextureBake.h). No-op for file-based providers. */
    virtual void bakeImageInput(double /*time*/) {}
    virtual std::string getMaterialEmissionColorspace() const { return "sRGB"; }

    /** @brief Whether this node has a Material3D connected to its material input. */
    virtual bool hasMaterialInput() const { return false; }

    /** @brief Get the connected Material3D provider (if any). */
    virtual MaterialProvider* getConnectedMaterial() const { return nullptr; }
};

#endif // NATRON_ENGINE_MATERIALPROVIDER_H
