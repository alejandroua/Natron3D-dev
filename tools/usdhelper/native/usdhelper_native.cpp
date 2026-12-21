#include "pxr/pxr.h"
#include "pxr/usd/usd/stage.h"
#include "pxr/usd/usd/primRange.h"
#include "pxr/usd/usdGeom/mesh.h"
#include "pxr/usd/usdGeom/subset.h"
#include "pxr/usd/usdGeom/camera.h"
#include "pxr/usd/usdGeom/curves.h"
#include "pxr/usd/usdGeom/pointBased.h"
#include "pxr/usd/usdGeom/basisCurves.h"
#include "pxr/usd/usdGeom/nurbsCurves.h"
#include "pxr/usd/usdGeom/pointInstancer.h"
#include "pxr/usd/usdGeom/points.h"
#include "pxr/usd/usdGeom/sphere.h"
#include "pxr/usd/usdGeom/cube.h"
#include "pxr/usd/usdGeom/cylinder.h"
#include "pxr/usd/usdGeom/cone.h"
#include "pxr/usd/usdGeom/capsule.h"
#include "pxr/usd/usdGeom/plane.h"
#include "pxr/usd/usdGeom/xformCache.h"
#include "pxr/usd/usdGeom/metrics.h"
#include "pxr/usd/usdGeom/primvarsAPI.h"
#include "pxr/usd/usdGeom/tokens.h"
#include "pxr/usd/usdGeom/xformable.h"
#include "pxr/usd/usdGeom/imageable.h"
#include "pxr/usd/usdShade/connectableAPI.h"
#include "pxr/usd/usdShade/materialBindingAPI.h"
#include "pxr/usd/usdShade/material.h"
#include "pxr/usd/usdShade/nodeGraph.h"
#include "pxr/usd/usdShade/output.h"
#include "pxr/usd/usdShade/shader.h"
#include "pxr/usd/usdShade/input.h"
#include "pxr/usd/sdf/assetPath.h"
#include "pxr/usd/usdSkel/skeleton.h"
#include "pxr/usd/usdSkel/root.h"
#include "pxr/usd/usdSkel/bindingAPI.h"
#include "pxr/usd/usdSkel/cache.h"
#include "pxr/usd/usdSkel/blendShapeQuery.h"
#include "pxr/usd/usdSkel/animMapper.h"
#include "pxr/usd/usdSkel/animation.h"
#include "pxr/usd/usdSkel/skeletonQuery.h"
#include "pxr/usd/usdSkel/skinningQuery.h"

#include "nlohmann/json.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <mutex>
#include <numeric>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#endif

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

using json = nlohmann::json;

// Effective UV chain for a material map / graph leaf: missing/empty set means
// the standard "st" primvar and a missing/null UsdTransform2d means identity.
// Two maps that resolve to the same chain read identical per-corner UVs, so
// they share one layer (or the primary `uvs` channel when the chain equals the
// material's diffuse chain).
struct UvChain {
    std::string set = "st";
    double xf[6] = {1.0, 0.0, 0.0, 0.0, 1.0, 0.0};
};

static bool
uvChainReadXf(const json& v, double out[6])
{
    if (!v.is_array() || v.size() != 6) return false;
    double tmp[6];
    for (int i = 0; i < 6; ++i) {
        if (!v[(json::size_type)i].is_number()) return false;
        tmp[i] = v[(json::size_type)i].get<double>();
    }
    for (int i = 0; i < 6; ++i) out[i] = tmp[i];
    return true;
}

static UvChain
uvChainForPrefix(const json& m, const char* prefix)
{
    UvChain c;
    if (!m.is_object()) return c;
    const std::string pre(prefix ? prefix : "");
    auto sit = m.find(pre + "UVSet");
    if (sit != m.end() && sit->is_string()) {
        const std::string s = sit->get<std::string>();
        if (!s.empty()) c.set = s;
    }
    auto xit = m.find(pre + "UVTransform");
    if (xit != m.end()) uvChainReadXf(*xit, c.xf);
    return c;
}

static UvChain
uvChainForNode(const json& node)
{
    UvChain c;
    if (!node.is_object()) return c;
    auto sit = node.find("uvSet");
    if (sit != node.end() && sit->is_string()) {
        const std::string s = sit->get<std::string>();
        if (!s.empty()) c.set = s;
    }
    auto xit = node.find("uvTransform");
    if (xit != node.end()) uvChainReadXf(*xit, c.xf);
    return c;
}

static bool
uvChainsEqual(const UvChain& a, const UvChain& b)
{
    if (a.set != b.set) return false;
    for (int i = 0; i < 6; ++i) {
        if (std::fabs(a.xf[i] - b.xf[i]) > 1e-9) return false;
    }
    return true;
}

// ---- shader-network operation vocabulary (helper 0.25.0) -------------------
// A general UsdPreviewSurface shader network connects inputs through
// MaterialX-style node definitions, DCC math nodes and UsdShade sources other
// than UsdUVTexture. Node ids are tokenized (non-alphanumeric separators plus
// camelCase boundaries), so ND_multiply_color3, UsdMathMultiply and
// mx_mul_float all normalize to "multiply". This vocabulary is shared by the
// constant folder and the texture/primvar expression resolver; the engine
// compiles the same canonical op names.
std::vector<std::string> shaderTokens(const std::string& id) {
    std::vector<std::string> out;
    std::string cur;
    for (std::size_t i = 0; i < id.size(); ++i) {
        const unsigned char ch = (unsigned char)id[i];
        if (!std::isalnum(ch)) {
            if (!cur.empty()) { out.push_back(cur); cur.clear(); }
            continue;
        }
        if (!cur.empty() && std::isupper(ch)) {
            const unsigned char prev = (unsigned char)id[i - 1];
            if (std::islower(prev) || std::isdigit(prev)) {
                out.push_back(cur);
                cur.clear();
            }
        }
        cur.push_back((char)std::tolower(ch));
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

inline bool shaderHasTok(const std::vector<std::string>& t, const char* s) {
    for (const std::string& x : t)
        if (x == s) return true;
    return false;
}

inline bool shaderHasPair(const std::vector<std::string>& t, const char* a,
                          const char* b) {
    for (std::size_t i = 0; i + 1 < t.size(); ++i)
        if (t[i] == a && t[i + 1] == b) return true;
    return false;
}

std::string shaderOpFromId(const std::string& id) {
    const std::vector<std::string> t = shaderTokens(id);
    auto has = [&](const char* s) { return shaderHasTok(t, s); };
    auto pair = [&](const char* a, const char* b) {
        return shaderHasPair(t, a, b);
    };
    if (has("smoothstep")) return "smoothstep";
    if (has("step")) return "step";
    if (has("remap") || has("maprange") || pair("map", "range")) return "remap";
    if (pair("multiply", "add") || has("multiplyadd") || has("mad") ||
        has("madd"))
        return "multiply_add";
    if (has("multiply") || has("mul")) return "multiply";
    if (has("divide") || has("div")) return "divide";
    if (has("subtract") || has("sub")) return "subtract";
    if (has("saturate")) return "saturate";
    if (has("clamp")) return "clamp";
    if (has("invert") || has("oneminus") || pair("one", "minus"))
        return "invert";
    if (has("mix") || has("lerp")) return "mix";
    if (has("luminance") || has("rgb2bw") || pair("rgb", "bw") ||
        pair("rgb", "tobw"))
        return "luminance";
    if (has("dotproduct") || pair("dot", "product") || has("dot")) return "dot";
    if (has("crossproduct") || pair("cross", "product") || has("cross"))
        return "cross";
    if (has("normalize")) return "normalize";
    if (has("magnitude") || has("length")) return "length";
    if (has("distance")) return "distance";
    if (has("absval") || has("absolute") || has("abs")) return "abs";
    if (has("sqrt")) return "sqrt";
    if (has("power") || has("pow")) return "power";
    if (has("exponent") || has("exp")) return "exp";
    if (has("logarithm") || has("log") || has("ln")) return "log";
    if (has("floor")) return "floor";
    if (has("ceil")) return "ceil";
    if (has("round")) return "round";
    if (has("fract") || has("fraction")) return "fract";
    if (has("trunc") || has("truncate")) return "trunc";
    if (has("sign")) return "sign";
    if (has("modulo") || has("mod")) return "modulo";
    if (has("arctan2") || has("atan2")) return "atan2";
    if (has("arctan") || has("atan")) return "atan";
    if (has("arcsine") || has("arcsin") || has("asin")) return "asin";
    if (has("arccosine") || has("arccos") || has("acos")) return "acos";
    if (has("sine") || has("sin")) return "sin";
    if (has("cosine") || has("cos")) return "cos";
    if (has("tangent") || has("tan")) return "tan";
    if (has("minimum") || has("min")) return "min";
    if (has("maximum") || has("max")) return "max";
    if (has("negate") || has("neg")) return "negate";
    if (has("add")) return "add";
    return "";
}

// MaterialX/DCC procedural source nodes (noise, fractal, cell, worley,
// checkerboard, ramps/splits). Returns the canonical proc kind and dims.
std::string shaderProcKindFromId(const std::string& id, int* dimsOut) {
    const std::vector<std::string> t = shaderTokens(id);
    auto has = [&](const char* s) { return shaderHasTok(t, s); };
    auto pair = [&](const char* a, const char* b) {
        return shaderHasPair(t, a, b);
    };
    auto setD = [&](int d) {
        if (dimsOut) *dimsOut = d;
    };
    if (has("unifiednoise2d")) { setD(2); return "unifiednoise"; }
    if (has("unifiednoise3d")) { setD(3); return "unifiednoise"; }
    if (has("flake2d")) { setD(2); return "flake"; }
    if (has("flake3d")) { setD(3); return "flake"; }
    if (has("fractal2d")) { setD(2); return "fractal"; }
    if (has("fractal3d")) { setD(3); return "fractal"; }
    if (has("cellnoise2d") || has("cell2d")) { setD(2); return "cell"; }
    if (has("cellnoise3d") || has("cell3d")) { setD(3); return "cell"; }
    if (has("worleynoise2d") || has("worley2d") || has("voronoi2d") ||
        has("voronoinoise2d")) {
        setD(2);
        return "worley";
    }
    if (has("worleynoise3d") || has("worley3d") || has("voronoi3d") ||
        has("voronoinoise3d")) {
        setD(3);
        return "worley";
    }
    if (has("noise2d")) { setD(2); return "noise"; }
    if (has("noise3d")) { setD(3); return "noise"; }
    if (has("checkerboard") || has("checker")) { setD(2); return "checker"; }
    if (has("ramplr") || pair("ramp", "lr")) { setD(2); return "ramp_lr"; }
    if (has("ramptb") || pair("ramp", "tb")) { setD(2); return "ramp_tb"; }
    if (has("ramp4") || pair("ramp", "4")) { setD(2); return "ramp_4"; }
    if (has("splitlr") || pair("split", "lr")) { setD(2); return "split_lr"; }
    if (has("splittb") || pair("split", "tb")) { setD(2); return "split_tb"; }
    if (has("tiledcircles") || pair("tiled", "circles")) {
        setD(2);
        return "tiledcircles";
    }
    if (has("tiledcloverleafs") || pair("tiled", "cloverleafs")) {
        setD(2);
        return "tiledcloverleafs";
    }
    if (has("tiledhexagons") || pair("tiled", "hexagons")) {
        setD(2);
        return "tiledhexagons";
    }
    if (has("crosshatch")) { setD(2); return "crosshatch"; }
    if (has("grid")) { setD(2); return "grid"; }
    if (has("cloverleaf")) { setD(2); return "cloverleaf"; }
    if (has("hexagon")) { setD(2); return "hexagon"; }
    if (has("circle")) { setD(2); return "circle"; }
    if (has("line")) { setD(2); return "line"; }
    return "";
}

bool shaderIdLooksColor(const std::string& id) {
    const std::vector<std::string> t = shaderTokens(id);
    for (const std::string& x : t) {
        if (x == "color3" || x == "color4" || x == "color3f" ||
            x == "color4f" || x == "vector3" || x == "vector4" ||
            x == "vector3f" || x == "vector4f" || x == "point3" ||
            x == "normal3" || x == "color" || x == "vector" || x == "rgb")
            return true;
    }
    return false;
}

std::string shaderNormArg(const std::string& s) {
    std::string n;
    for (char c : s)
        if (std::isalnum((unsigned char)c))
            n.push_back((char)std::tolower((unsigned char)c));
    return n;
}

// Canonical argument order for an operation, given the node's input base names
// (already gathered). Returns indices into `names`; arguments the operation
// does not need are omitted. Ordering follows the helper/engine contract:
//   clamp: [x, low, high]   smoothstep: [x, low, high]
//   remap: [x, inLow, inHigh, outLow, outHigh]   step: [x, edge]
//   mix: [a, b, factor]     multiply_add: [a, b, c]
// All other operations keep the operands sorted by base name (MaterialX
// in1/in2/... order).
std::vector<int> shaderOrderArgs(const std::string& op,
                                 const std::vector<std::string>& names) {
    std::vector<int> sorted(names.size());
    std::iota(sorted.begin(), sorted.end(), 0);
    std::stable_sort(sorted.begin(), sorted.end(), [&](int a, int b) {
        return shaderNormArg(names[(std::size_t)a]) <
               shaderNormArg(names[(std::size_t)b]);
    });
    std::vector<char> used(names.size(), 0);
    auto take = [&](std::initializer_list<const char*> keys) -> int {
        for (const char* k : keys) {
            for (int i : sorted) {
                if (used[(std::size_t)i]) continue;
                if (shaderNormArg(names[(std::size_t)i]) == k) {
                    used[(std::size_t)i] = 1;
                    return i;
                }
            }
        }
        return -1;
    };
    auto rest = [&]() -> int {
        for (int i : sorted) {
            if (!used[(std::size_t)i]) {
                used[(std::size_t)i] = 1;
                return i;
            }
        }
        return -1;
    };
    std::vector<int> out;
    auto push = [&](int i) {
        if (i >= 0) out.push_back(i);
    };
    if (op == "mix") {
        int fac = take({"fac", "factor", "mix", "alpha", "t", "f"});
        int a = rest();
        int b = rest();
        if (fac < 0) fac = rest();
        push(a);
        push(b);
        push(fac);
        return out;
    }
    if (op == "clamp" || op == "saturate") {
        int x = take({"in", "in1", "value", "x", "src", "color", "col",
                      "vector", "v", "a"});
        if (x < 0) x = rest();
        push(x);
        if (op == "saturate") return out;
        int lo = take({"low", "min", "minval", "minimum", "from", "lo",
                       "lower", "in2"});
        int hi = take({"high", "max", "maxval", "maximum", "to", "hi",
                       "upper", "in3"});
        if (lo < 0) lo = rest();
        if (hi < 0) hi = rest();
        push(lo);
        push(hi);
        return out;
    }
    if (op == "smoothstep") {
        int x = take({"in", "in1", "value", "x", "src", "v"});
        int lo = take({"low", "edge0", "edge", "min", "lo", "in2"});
        int hi = take({"high", "edge1", "max", "hi", "upper", "in3"});
        if (x < 0) x = rest();
        if (lo < 0) lo = rest();
        if (hi < 0) hi = rest();
        push(x);
        push(lo);
        push(hi);
        return out;
    }
    if (op == "remap") {
        int x = take({"in", "in1", "value", "x", "src", "v"});
        int il = take({"inlow", "frommin", "inmin", "low", "lo"});
        int ih = take({"inhigh", "frommax", "inmax", "high", "hi"});
        int ol = take({"outlow", "tomin", "outmin"});
        int oh = take({"outhigh", "tomax", "outmax"});
        if (x < 0) x = rest();
        if (il < 0) il = rest();
        if (ih < 0) ih = rest();
        if (ol < 0) ol = rest();
        if (oh < 0) oh = rest();
        push(x);
        push(il);
        push(ih);
        push(ol);
        push(oh);
        return out;
    }
    if (op == "step") {
        int x = take({"in", "in1", "value", "x", "src", "v"});
        int e = take({"edge", "edgevalue", "step"});
        if (x < 0) x = rest();
        if (e < 0) e = rest();
        push(x);
        push(e);
        return out;
    }
    return sorted;
}

inline float shaderClampf(float x, float lo, float hi) {
    if (lo > hi) std::swap(lo, hi);
    return std::min(std::max(x, lo), hi);
}

// Evaluate a canonical operation on constant RGBA operands. Scalars are
// expected replicated in all four components; color/vector operations work on
// the RGB components. `isColor` selects vector semantics for the vector ops
// (dot/length/normalize/...). Returns false for malformed argument lists.
bool shaderApplyConstOp(const std::string& op, bool isColor,
                        const std::vector<std::array<float, 4>>& a,
                        float out[4]) {
    out[0] = out[1] = out[2] = out[3] = 0.f;
    const std::size_t n = a.size();
    auto unary = [&](auto fn) -> bool {
        if (n < 1) return false;
        for (int c = 0; c < 4; ++c) out[c] = fn(a[0][(std::size_t)c]);
        return true;
    };
    auto binary = [&](auto fn) -> bool {
        if (n < 2) return false;
        for (int c = 0; c < 4; ++c)
            out[c] = fn(a[0][(std::size_t)c], a[1][(std::size_t)c]);
        return true;
    };
    if (op == "multiply" || op == "add" || op == "subtract" ||
        op == "divide" || op == "min" || op == "max") {
        if (n < 2) return false;
        for (int c = 0; c < 4; ++c) {
            float v = a[0][(std::size_t)c];
            for (std::size_t k = 1; k < n; ++k) {
                const float x = a[k][(std::size_t)c];
                if (op == "multiply") v *= x;
                else if (op == "add") v += x;
                else if (op == "subtract") v -= x;
                else if (op == "divide") v = (std::abs(x) > 1e-20f) ? v / x : 0.f;
                else if (op == "min") v = std::min(v, x);
                else v = std::max(v, x);
            }
            out[c] = v;
        }
        return true;
    }
    if (op == "multiply_add") {
        if (n < 3) return false;
        for (int c = 0; c < 4; ++c)
            out[c] = a[0][(std::size_t)c] * a[1][(std::size_t)c] +
                     a[2][(std::size_t)c];
        return true;
    }
    if (op == "mix") {
        if (n < 3) return false;
        for (int c = 0; c < 4; ++c) {
            const float f = a[2][(std::size_t)c];
            out[c] = a[0][(std::size_t)c] * (1.f - f) +
                     a[1][(std::size_t)c] * f;
        }
        return true;
    }
    if (op == "clamp" || op == "saturate") {
        if (n < 1) return false;
        for (int c = 0; c < 4; ++c) {
            float lo = 0.f, hi = 1.f;
            if (op == "clamp") {
                if (n >= 2) lo = a[1][(std::size_t)c];
                if (n >= 3) hi = a[2][(std::size_t)c];
            }
            out[c] = shaderClampf(a[0][(std::size_t)c], lo, hi);
        }
        return true;
    }
    if (op == "smoothstep") {
        if (n < 3) return false;
        for (int c = 0; c < 4; ++c) {
            const float x = a[0][(std::size_t)c];
            const float lo = a[1][(std::size_t)c];
            const float hi = a[2][(std::size_t)c];
            float t = (std::abs(hi - lo) > 1e-20f) ? (x - lo) / (hi - lo)
                                                   : (x >= hi ? 1.f : 0.f);
            t = shaderClampf(t, 0.f, 1.f);
            out[c] = t * t * (3.f - 2.f * t);
        }
        return true;
    }
    if (op == "remap") {
        if (n < 5) return false;
        for (int c = 0; c < 4; ++c) {
            const float x = a[0][(std::size_t)c];
            const float il = a[1][(std::size_t)c];
            const float ih = a[2][(std::size_t)c];
            const float ol = a[3][(std::size_t)c];
            const float oh = a[4][(std::size_t)c];
            float t = (std::abs(ih - il) > 1e-20f) ? (x - il) / (ih - il) : 0.f;
            t = shaderClampf(t, 0.f, 1.f);
            float v = ol + t * (oh - ol);
            out[c] = shaderClampf(v, std::min(ol, oh), std::max(ol, oh));
        }
        return true;
    }
    if (op == "step") {
        if (n < 2) return false;
        for (int c = 0; c < 4; ++c)
            out[c] = (a[0][(std::size_t)c] < a[1][(std::size_t)c]) ? 0.f : 1.f;
        return true;
    }
    if (op == "invert") return unary([](float x) { return 1.f - x; });
    if (op == "negate") return unary([](float x) { return -x; });
    if (op == "abs") return unary([](float x) { return std::abs(x); });
    if (op == "sqrt") return unary([](float x) { return std::sqrt(std::max(0.f, x)); });
    if (op == "exp") return unary([](float x) { return std::exp(x); });
    if (op == "log")
        return unary([](float x) { return std::log(std::max(1e-20f, x)); });
    if (op == "sin") return unary([](float x) { return std::sin(x); });
    if (op == "cos") return unary([](float x) { return std::cos(x); });
    if (op == "tan") return unary([](float x) { return std::tan(x); });
    if (op == "asin") return unary([](float x) { return std::asin(std::min(1.f, std::max(-1.f, x))); });
    if (op == "acos") return unary([](float x) { return std::acos(std::min(1.f, std::max(-1.f, x))); });
    if (op == "atan") return unary([](float x) { return std::atan(x); });
    if (op == "atan2") return binary([](float y, float x) { return std::atan2(y, x); });
    if (op == "power")
        return binary([](float x, float e) { return (x < 0.f) ? 0.f : std::pow(x, e); });
    if (op == "floor") return unary([](float x) { return std::floor(x); });
    if (op == "ceil") return unary([](float x) { return std::ceil(x); });
    if (op == "round") return unary([](float x) { return std::floor(x + 0.5f); });
    if (op == "fract") return unary([](float x) { return x - std::floor(x); });
    if (op == "trunc") return unary([](float x) { return std::trunc(x); });
    if (op == "sign") return unary([](float x) { return (x > 0.f) ? 1.f : (x < 0.f ? -1.f : 0.f); });
    if (op == "modulo")
        return binary([](float x, float y) {
            if (std::abs(y) < 1e-20f) return 0.f;
            return x - y * std::floor(x / y);
        });
    if (op == "luminance") {
        if (n < 1) return false;
        const float y = 0.2126729f * a[0][0] + 0.7151522f * a[0][1] +
                        0.0721750f * a[0][2];
        for (int c = 0; c < 4; ++c) out[c] = y;
        return true;
    }
    if (op == "dot" || op == "distance" || op == "length" ||
        op == "normalize" || op == "cross") {
        if (op == "normalize" || op == "length") {
            if (n < 1) return false;
            if (!isColor) {
                const float x = a[0][0];
                const float v = (op == "length") ? std::abs(x)
                                                 : ((x > 0.f) ? 1.f : (x < 0.f ? -1.f : 0.f));
                for (int c = 0; c < 4; ++c) out[c] = v;
                return true;
            }
            const float x = a[0][0], y = a[0][1], z = a[0][2];
            const float len = std::sqrt(x * x + y * y + z * z);
            if (op == "length") {
                for (int c = 0; c < 4; ++c) out[c] = len;
                return true;
            }
            out[0] = (len > 1e-20f) ? x / len : 0.f;
            out[1] = (len > 1e-20f) ? y / len : 0.f;
            out[2] = (len > 1e-20f) ? z / len : 0.f;
            out[3] = 0.f;
            return true;
        }
        if (n < 2) return false;
        if (!isColor) {
            const float x = a[0][0], y = a[1][0];
            const float v = (op == "dot") ? x * y
                            : (op == "distance") ? std::abs(x - y) : 0.f;
            for (int c = 0; c < 4; ++c) out[c] = v;
            return true;
        }
        const float ax = a[0][0], ay = a[0][1], az = a[0][2];
        const float bx = a[1][0], by = a[1][1], bz = a[1][2];
        if (op == "dot") {
            const float v = ax * bx + ay * by + az * bz;
            for (int c = 0; c < 4; ++c) out[c] = v;
            return true;
        }
        if (op == "distance") {
            const float dx = ax - bx, dy = ay - by, dz = az - bz;
            const float v = std::sqrt(dx * dx + dy * dy + dz * dz);
            for (int c = 0; c < 4; ++c) out[c] = v;
            return true;
        }
        if (op == "cross") {
            out[0] = ay * bz - az * by;
            out[1] = az * bx - ax * bz;
            out[2] = ax * by - ay * bx;
            out[3] = 0.f;
            return true;
        }
    }
    return false;
}

// ---- pooled allocator for large transient buffers --------------------------
// Worker threads convert meshes concurrently. Handing megabyte-sized scratch
// buffers back to the OS on every mesh and re-allocating them on the next one
// serialises the workers: malloc/free of large blocks contends on the process
// heap + address-space locks, and the zero-page faults for the fresh pages
// turn into a cross-thread bottleneck (measured ~3x inflation of the summed
// per-task conversion time at 8 threads). Keeping freed blocks in a shared
// size-class pool keeps the pages mapped, faulted in and warm so workers
// reuse them without touching the kernel. Blocks travel freely between
// threads (chunk output buffers are produced by workers and released by the
// merge/main thread), hence a single process-wide pool; a lock per block is
// negligible next to the multi-megabyte buffers it guards. Blocks below
// 32 KiB are not pooled (the CRT low-fragmentation heap already handles them).
namespace usdpool {
constexpr std::size_t kMinBytes = 32 * 1024;
constexpr int kMaxClasses = 23;  // 32 KiB << 22 = 128 MiB
constexpr std::size_t kMaxPoolBytes = kMinBytes << (kMaxClasses - 1);
constexpr std::size_t kMaxCachedBytes = 384ull * 1024 * 1024;
constexpr int kMaxPerClass = 16;
constexpr std::size_t kDirect = ~std::size_t(0);

struct Header {
    std::size_t cls;    // size class, or kDirect for plain malloc blocks
    std::size_t bytes;  // block capacity (size class upper bound)
};
static_assert(sizeof(Header) == 16, "pool header must keep 16-byte alignment");

struct Pool {
    std::mutex m;
    void* list[kMaxClasses][kMaxPerClass] = {};
    int count[kMaxClasses] = {};
    std::size_t cachedBytes = 0;
};

inline Pool& pool() {
    // Intentionally leaked: blocks may be released from static destructors
    // after a function-local static Pool would already be destroyed.
    static Pool* p = new Pool();
    return *p;
}

inline void* allocate(std::size_t bytes) {
    if (bytes > (std::numeric_limits<std::size_t>::max)() - sizeof(Header))
        throw std::bad_alloc();
    int cls = -1;
    std::size_t cap = bytes;
    if (bytes >= kMinBytes && bytes <= kMaxPoolBytes) {
        cap = kMinBytes;
        cls = 0;
        while (cap < bytes) {
            cap <<= 1;
            ++cls;
        }
        Pool& pl = pool();
        std::lock_guard<std::mutex> lk(pl.m);
        if (pl.count[cls] > 0) {
            void* raw = pl.list[cls][--pl.count[cls]];
            pl.cachedBytes -= cap;
            return reinterpret_cast<char*>(raw) + sizeof(Header);
        }
    }
    void* raw = std::malloc(cap + sizeof(Header));
    if (!raw) throw std::bad_alloc();
    Header* h = reinterpret_cast<Header*>(raw);
    h->cls = (cls >= 0) ? static_cast<std::size_t>(cls) : kDirect;
    h->bytes = cap;
    return reinterpret_cast<char*>(raw) + sizeof(Header);
}

inline void release(void* p) noexcept {
    if (!p) return;
    char* raw = reinterpret_cast<char*>(p) - sizeof(Header);
    Header* h = reinterpret_cast<Header*>(raw);
    if (h->cls != kDirect) {
        const int cls = static_cast<int>(h->cls);
        const std::size_t cap = h->bytes;
        Pool& pl = pool();
        std::lock_guard<std::mutex> lk(pl.m);
        if (pl.count[cls] < kMaxPerClass &&
            pl.cachedBytes + cap <= kMaxCachedBytes) {
            pl.list[cls][pl.count[cls]++] = raw;
            pl.cachedBytes += cap;
            return;
        }
    }
    std::free(raw);
}
}  // namespace usdpool

template <class T>
struct PoolAlloc {
    using value_type = T;
    PoolAlloc() noexcept = default;
    template <class U>
    PoolAlloc(const PoolAlloc<U>&) noexcept {}
    T* allocate(std::size_t n) {
        if (n > (std::numeric_limits<std::size_t>::max)() / sizeof(T))
            throw std::bad_alloc();
        return reinterpret_cast<T*>(usdpool::allocate(n * sizeof(T)));
    }
    void deallocate(T* p, std::size_t) noexcept { usdpool::release(p); }
    template <class U>
    struct rebind {
        using other = PoolAlloc<U>;
    };
    bool operator==(const PoolAlloc&) const noexcept { return true; }
    bool operator!=(const PoolAlloc&) const noexcept { return false; }
};

template <class T>
using PVec = std::vector<T, PoolAlloc<T>>;
using PoolString =
    std::basic_string<char, std::char_traits<char>, PoolAlloc<char>>;

struct Buffers {
    std::vector<PoolString> chunks;
    std::uint64_t size = 0;
    // When set (helper --stdout), buffer chunks are written as soon as they
    // are produced instead of being accumulated for the post-conversion file
    // write. Offsets are identical either way.
    std::ostream* sink = nullptr;
    bool failed = false;

    void emit(const char* data, std::size_t bytes) {
        if (!data || bytes == 0) return;
        if (sink) {
            sink->write(data, (std::streamsize)bytes);
            if (!*sink) failed = true;
        } else {
            chunks.emplace_back(data, bytes);
        }
        size += bytes;
    }

    json addF32(const float* data, std::size_t count) {
        if (!data || count == 0) return json{{"offset", 0}, {"count", 0}, {"type", "f32"}};
        const std::uint64_t off = size;
        emit(reinterpret_cast<const char*>(data), count * sizeof(float));
        return json{{"offset", off}, {"count", count}, {"type", "f32"}};
    }

    json addI32(const int* data, std::size_t count) {
        if (!data || count == 0) return json{{"offset", 0}, {"count", 0}, {"type", "i32"}};
        const std::uint64_t off = size;
        emit(reinterpret_cast<const char*>(data), count * sizeof(int));
        return json{{"offset", off}, {"count", count}, {"type", "i32"}};
    }

    void writeTo(std::ostream& out) const {
        if (sink) return;
        for (const PoolString& c : chunks) out.write(c.data(), (std::streamsize)c.size());
    }
};

float identityValue(int i) { return (i % 5 == 0) ? 1.0f : 0.0f; }

void matColMajor(const GfMatrix4d& m, float out[16]) {
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) out[i * 4 + j] = (float)m[i][j];
    }
}

void matIdentity(float out[16]) {
    for (int i = 0; i < 16; ++i) out[i] = identityValue(i);
}

void matMul(const float a[16], const float b[16], float out[16]) {
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            float s = 0.0f;
            for (int k = 0; k < 4; ++k) s += a[k * 4 + row] * b[col * 4 + k];
            out[col * 4 + row] = s;
        }
    }
}

void rootMatrix(const std::string& upAxis, double metersPerUnit, float out[16]) {
    const float s = (metersPerUnit > 1e-12) ? (float)metersPerUnit : 1.0f;
    if (upAxis == "Z") {
        const float z[16] = { s, 0, 0, 0, 0, 0, -s, 0, 0, s, 0, 0, 0, 0, 0, 1 };
        std::memcpy(out, z, sizeof(z));
        return;
    }
    const float y[16] = { s, 0, 0, 0, 0, s, 0, 0, 0, 0, s, 0, 0, 0, 0, 1 };
    std::memcpy(out, y, sizeof(y));
}

std::string normSlashes(std::string s) {
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
}

std::string absolutePath(const std::string& p) {
    std::error_code ec;
    std::filesystem::path a = std::filesystem::absolute(std::filesystem::path(p), ec);
    if (ec) return normSlashes(p);
    return normSlashes(a.string());
}

std::string lowerStr(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}

std::vector<std::string> g_texRoots;
std::unordered_map<std::string, std::string> g_texIndex;
std::atomic<bool> g_texBuilt{false};
std::mutex g_texMutex;

void texAddDir(const std::string& dir) {
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) return;
    for (std::filesystem::directory_iterator it(dir, ec), end; it != end; it.increment(ec)) {
        if (ec) break;
        std::error_code ec2;
        if (it->is_regular_file(ec2)) {
            g_texIndex.emplace(lowerStr(it->path().filename().string()),
                               normSlashes(it->path().string()));
        }
    }
}

void texScanDirs(const std::string& root, int depth, std::set<std::string>& seen) {
    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec)) return;
    const std::string key = lowerStr(std::filesystem::absolute(root, ec).string());
    if (!seen.insert(key).second) return;
    for (std::filesystem::directory_iterator it(root, ec), end; it != end; it.increment(ec)) {
        if (ec) break;
        std::error_code ec2;
        if (!it->is_directory(ec2)) continue;
        const std::string nm = lowerStr(it->path().filename().string());
        if (nm == "textures") texAddDir(it->path().string());
        else if (depth < 2) texScanDirs(it->path().string(), depth + 1, seen);
    }
}

void buildTextureIndex() {
    if (g_texBuilt.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lk(g_texMutex);
    if (g_texBuilt.load(std::memory_order_relaxed)) return;
    std::set<std::string> seen;
    for (const std::string& r : g_texRoots) {
        if (r.empty()) continue;
        texAddDir(r);
        texAddDir((std::filesystem::path(r) / "textures").string());
        texScanDirs(r, 0, seen);
    }
    g_texBuilt.store(true, std::memory_order_release);
}

std::string lookupTexture(const std::string& basename) {
    if (basename.empty()) return std::string();
    buildTextureIndex();
    auto it = g_texIndex.find(lowerStr(std::filesystem::path(basename).filename().string()));
    return (it != g_texIndex.end()) ? it->second : std::string();
}

void configureTextureSearch(const std::string& inputPath) {
    g_texRoots.clear();
    g_texIndex.clear();
    g_texBuilt.store(false, std::memory_order_relaxed);
    std::error_code ec;
    std::filesystem::path abs = std::filesystem::absolute(std::filesystem::path(inputPath), ec);
    std::filesystem::path base = abs.parent_path();
    if (!base.empty()) g_texRoots.push_back(base.string());
    std::filesystem::path parent = base.parent_path();
    if (!parent.empty() && parent != base) g_texRoots.push_back(parent.string());
    const char* env = std::getenv("NATRON_USD_TEXTURE_PATH");
    if (env && *env) {
        std::string e(env);
#ifdef _WIN32
        const char sep = ';';
#else
        const char sep = ':';
#endif
        std::string cur;
        for (char c : e) {
            if (c == sep) {
                if (!cur.empty()) g_texRoots.push_back(cur);
                cur.clear();
            } else {
                cur.push_back(c);
            }
        }
        if (!cur.empty()) g_texRoots.push_back(cur);
    }
}

std::string resolveAsset(const std::string& p, const std::string& baseDir) {
    if (p.empty()) return std::string();
    std::filesystem::path path(p);
    if (path.is_relative()) path = std::filesystem::path(baseDir) / path;
    std::error_code ec;
    std::filesystem::path n = std::filesystem::weakly_canonical(path, ec);
    if (ec) n = path.lexically_normal();
    std::error_code ex;
    if (std::filesystem::exists(n, ex)) return normSlashes(n.string());
    const std::string hit = lookupTexture(path.filename().string());
    if (!hit.empty()) return hit;
    return normSlashes(n.string());
}

bool numFromValue(const VtValue& v, double& out) {
    if (v.IsHolding<float>()) { out = v.UncheckedGet<float>(); return true; }
    if (v.IsHolding<double>()) { out = v.UncheckedGet<double>(); return true; }
    if (v.IsHolding<int>()) { out = (double)v.UncheckedGet<int>(); return true; }
    if (v.IsHolding<unsigned int>()) { out = (double)v.UncheckedGet<unsigned int>(); return true; }
    return false;
}

bool hasNormalToken(const std::string& file) {
    std::string b = std::filesystem::path(file).filename().string();
    std::transform(b.begin(), b.end(), b.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return b.find("normal") != std::string::npos || b.find("_nrm") != std::string::npos ||
           b.find("norm_") != std::string::npos || b.find("_norm") != std::string::npos ||
           b.find("bump") != std::string::npos;
}

bool envFalse(const char* name) {
    const char* v = std::getenv(name);
    if (!v || !*v) return false;
    std::string s(v);
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    return s == "0" || s == "off" || s == "none" || s == "false" || s == "no";
}

int envInt(const char* name, int def) {
    const char* v = std::getenv(name);
    if (!v || !*v) return def;
    try { return std::stoi(std::string(v)); } catch (...) { return def; }
}

double envDouble(const char* name, double def) {
    const char* v = std::getenv(name);
    if (!v || !*v) return def;
    try { return std::stod(std::string(v)); } catch (...) { return def; }
}

std::string envStr(const char* name, const char* def) {
    const char* v = std::getenv(name);
    if (!v || !*v) return def;
    std::string s(v);
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}

// Inverse-transpose of the 3x3 linear map whose columns are c0,c1,c2, stored
// column-major (out[0..2]=col0, out[3..5]=col1, out[6..8]=col2). Returns false
// for a singular map (caller leaves the normal unchanged / normalized).
static bool normalMatrixFromColumns(const double c0[3], const double c1[3],
                                    const double c2[3], double out[9]) {
    const double a0[3] = { c1[1]*c2[2] - c1[2]*c2[1],
                           c1[2]*c2[0] - c1[0]*c2[2],
                           c1[0]*c2[1] - c1[1]*c2[0] };
    const double a1[3] = { c2[1]*c0[2] - c2[2]*c0[1],
                           c2[2]*c0[0] - c2[0]*c0[2],
                           c2[0]*c0[1] - c2[1]*c0[0] };
    const double a2[3] = { c0[1]*c1[2] - c0[2]*c1[1],
                           c0[2]*c1[0] - c0[0]*c1[2],
                           c0[0]*c1[1] - c0[1]*c1[0] };
    const double det = c0[0]*a0[0] + c0[1]*a0[1] + c0[2]*a0[2];
    if (std::abs(det) < 1e-30) return false;
    const double inv = 1.0 / det;
    out[0] = a0[0]*inv; out[1] = a0[1]*inv; out[2] = a0[2]*inv;
    out[3] = a1[0]*inv; out[4] = a1[1]*inv; out[5] = a1[2]*inv;
    out[6] = a2[0]*inv; out[7] = a2[1]*inv; out[8] = a2[2]*inv;
    return true;
}

static void applyNormalMatrix(const double m[9], float n[3]) {
    const double x = n[0], y = n[1], z = n[2];
    n[0] = (float)(x*m[0] + y*m[3] + z*m[6]);
    n[1] = (float)(x*m[1] + y*m[4] + z*m[7]);
    n[2] = (float)(x*m[2] + y*m[5] + z*m[8]);
}

static void normalizeNormal3(float n[3]) {
    const double len = std::sqrt((double)n[0]*n[0] + (double)n[1]*n[1] +
                                 (double)n[2]*n[2]);
    if (len > 1e-12) {
        const double inv = 1.0 / len;
        n[0] = (float)(n[0] * inv);
        n[1] = (float)(n[1] * inv);
        n[2] = (float)(n[2] * inv);
    }
}

struct SubdivMesh {
    PVec<double> verts;
    PVec<int> cv;
    PVec<int> fsize;
    PVec<double> cuv;
    PVec<double> ccol;
    // Optional dense per-vertex skin weights (N * wdim). Refined through the
    // same Catmull-Clark topology rules as the positions so a subdivision
    // surface can be skinned on its REFINED vertices (subdivide -> skin),
    // which is the correct deformer order for UsdSkel + subdivision.
    PVec<double> w;
    int wdim = 0;
};

void subdivOnce(SubdivMesh& m, const std::unordered_set<std::uint64_t>* sharp) {
    const int N = (int)(m.verts.size() / 3);
    const int C = (int)m.cv.size();
    const int F = (int)m.fsize.size();
    if (N <= 0 || C <= 0 || F <= 0) return;

    std::vector<int> cstart((std::size_t)F, 0);
    std::vector<int> fofc((std::size_t)C, 0);
    {
        int off = 0;
        for (int f = 0; f < F; ++f) {
            cstart[f] = off;
            const int c = m.fsize[f];
            for (int k = 0; k < c && off < C; ++k) fofc[off++] = f;
        }
    }

    std::vector<double> fp((std::size_t)F * 3, 0.0);
    for (int i = 0; i < C; ++i) {
        const int v = m.cv[i];
        double* p = &fp[(std::size_t)fofc[i] * 3];
        p[0] += m.verts[(std::size_t)v * 3 + 0];
        p[1] += m.verts[(std::size_t)v * 3 + 1];
        p[2] += m.verts[(std::size_t)v * 3 + 2];
    }
    for (int f = 0; f < F; ++f) {
        const double inv = 1.0 / (double)std::max(1, m.fsize[f]);
        fp[(std::size_t)f * 3 + 0] *= inv;
        fp[(std::size_t)f * 3 + 1] *= inv;
        fp[(std::size_t)f * 3 + 2] *= inv;
    }

    struct EdgeRef { std::uint64_t key; int corner; };
    std::vector<EdgeRef> refs((std::size_t)C);
    for (int i = 0; i < C; ++i) {
        const int f = fofc[i];
        const int c = m.fsize[f];
        const int within = i - cstart[f];
        const int nxt = cstart[f] + ((within + 1 >= c) ? 0 : within + 1);
        const int v0 = m.cv[i];
        const int v1 = m.cv[nxt];
        const int lo = std::min(v0, v1);
        const int hi = std::max(v0, v1);
        refs[i].key = (std::uint64_t)lo * (std::uint64_t)N + (std::uint64_t)hi;
        refs[i].corner = i;
    }
    std::sort(refs.begin(), refs.end(),
              [](const EdgeRef& a, const EdgeRef& b) { return a.key < b.key; });

    std::vector<int> edgeOf((std::size_t)C, 0);
    std::vector<int> ea, eb, ecount;
    std::vector<double> fps;
    std::vector<std::uint64_t> ekey;
    ea.reserve((std::size_t)C);
    eb.reserve((std::size_t)C);
    ecount.reserve((std::size_t)C);
    fps.reserve((std::size_t)C * 3);
    ekey.reserve((std::size_t)C);
    for (std::size_t s = 0; s < refs.size();) {
        std::size_t e = s;
        while (e < refs.size() && refs[e].key == refs[s].key) ++e;
        const std::uint64_t key = refs[s].key;
        const int eid = (int)ea.size();
        ea.push_back((int)(key / (std::uint64_t)N));
        eb.push_back((int)(key % (std::uint64_t)N));
        ecount.push_back((int)(e - s));
        ekey.push_back(key);
        fps.push_back(0.0);
        fps.push_back(0.0);
        fps.push_back(0.0);
        double* dst = &fps[(std::size_t)eid * 3];
        for (std::size_t t = s; t < e; ++t) {
            const int i = refs[t].corner;
            edgeOf[i] = eid;
            const double* pf = &fp[(std::size_t)fofc[i] * 3];
            dst[0] += pf[0];
            dst[1] += pf[1];
            dst[2] += pf[2];
        }
        s = e;
    }
    const int E = (int)ea.size();

    std::vector<char> esharp((std::size_t)E, 0);
    std::vector<double> ep((std::size_t)E * 3, 0.0);
    for (int ed = 0; ed < E; ++ed) {
        const double* va = &m.verts[(std::size_t)ea[ed] * 3];
        const double* vb = &m.verts[(std::size_t)eb[ed] * 3];
        const double mx = (va[0] + vb[0]) * 0.5;
        const double my = (va[1] + vb[1]) * 0.5;
        const double mz = (va[2] + vb[2]) * 0.5;
        double x, y, z;
        if (ecount[ed] == 2) {
            const double* pf = &fps[(std::size_t)ed * 3];
            x = (pf[0] + va[0] + vb[0]) * 0.25;
            y = (pf[1] + va[1] + vb[1]) * 0.25;
            z = (pf[2] + va[2] + vb[2]) * 0.25;
        } else if (ecount[ed] <= 1) {
            x = mx; y = my; z = mz;
        } else {
            const double den = (double)ecount[ed] + 2.0;
            const double* pf = &fps[(std::size_t)ed * 3];
            x = (pf[0] + va[0] + vb[0]) / den;
            y = (pf[1] + va[1] + vb[1]) / den;
            z = (pf[2] + va[2] + vb[2]) / den;
        }
        if (sharp && sharp->find(ekey[ed]) != sharp->end()) {
            esharp[ed] = 1;
            x = mx; y = my; z = mz;
        }
        ep[(std::size_t)ed * 3 + 0] = x;
        ep[(std::size_t)ed * 3 + 1] = y;
        ep[(std::size_t)ed * 3 + 2] = z;
    }

    PVec<double> newV = m.verts;
    std::vector<double> sumFp((std::size_t)N * 3, 0.0);
    std::vector<double> sumMid((std::size_t)N * 3, 0.0);
    std::vector<double> bsum((std::size_t)N * 3, 0.0);
    std::vector<double> ssum((std::size_t)N * 3, 0.0);
    std::vector<double> cntFp((std::size_t)N, 0.0);
    std::vector<double> cntMid((std::size_t)N, 0.0);
    std::vector<double> bcount((std::size_t)N, 0.0);
    std::vector<double> scount((std::size_t)N, 0.0);

    for (int i = 0; i < C; ++i) {
        const int v = m.cv[i];
        const double* pf = &fp[(std::size_t)fofc[i] * 3];
        sumFp[(std::size_t)v * 3 + 0] += pf[0];
        sumFp[(std::size_t)v * 3 + 1] += pf[1];
        sumFp[(std::size_t)v * 3 + 2] += pf[2];
        cntFp[v] += 1.0;
    }
    for (int ed = 0; ed < E; ++ed) {
        const int a = ea[ed];
        const int b = eb[ed];
        const double* va = &m.verts[(std::size_t)a * 3];
        const double* vb = &m.verts[(std::size_t)b * 3];
        const double mx = (va[0] + vb[0]) * 0.5;
        const double my = (va[1] + vb[1]) * 0.5;
        const double mz = (va[2] + vb[2]) * 0.5;
        for (int pass = 0; pass < 2; ++pass) {
            const int v = pass == 0 ? a : b;
            const double* other = pass == 0 ? vb : va;
            sumMid[(std::size_t)v * 3 + 0] += mx;
            sumMid[(std::size_t)v * 3 + 1] += my;
            sumMid[(std::size_t)v * 3 + 2] += mz;
            cntMid[v] += 1.0;
            if (ecount[ed] <= 1) {
                bsum[(std::size_t)v * 3 + 0] += other[0];
                bsum[(std::size_t)v * 3 + 1] += other[1];
                bsum[(std::size_t)v * 3 + 2] += other[2];
                bcount[v] += 1.0;
            }
            if (esharp[ed]) {
                ssum[(std::size_t)v * 3 + 0] += other[0];
                ssum[(std::size_t)v * 3 + 1] += other[1];
                ssum[(std::size_t)v * 3 + 2] += other[2];
                scount[v] += 1.0;
            }
        }
    }

    for (int v = 0; v < N; ++v) {
        const double px = m.verts[(std::size_t)v * 3 + 0];
        const double py = m.verts[(std::size_t)v * 3 + 1];
        const double pz = m.verts[(std::size_t)v * 3 + 2];
        if (cntMid[v] > 0.0 && bcount[v] == 0.0) {
            const double n = cntMid[v];
            const double invCf = 1.0 / std::max(1.0, cntFp[v]);
            const double qx = sumFp[(std::size_t)v * 3 + 0] * invCf;
            const double qy = sumFp[(std::size_t)v * 3 + 1] * invCf;
            const double qz = sumFp[(std::size_t)v * 3 + 2] * invCf;
            const double rx = sumMid[(std::size_t)v * 3 + 0] / n;
            const double ry = sumMid[(std::size_t)v * 3 + 1] / n;
            const double rz = sumMid[(std::size_t)v * 3 + 2] / n;
            newV[(std::size_t)v * 3 + 0] = (qx + 2.0 * rx + (n - 3.0) * px) / n;
            newV[(std::size_t)v * 3 + 1] = (qy + 2.0 * ry + (n - 3.0) * py) / n;
            newV[(std::size_t)v * 3 + 2] = (qz + 2.0 * rz + (n - 3.0) * pz) / n;
        }
        if (bcount[v] == 2.0) {
            newV[(std::size_t)v * 3 + 0] = 0.75 * px + 0.125 * bsum[(std::size_t)v * 3 + 0];
            newV[(std::size_t)v * 3 + 1] = 0.75 * py + 0.125 * bsum[(std::size_t)v * 3 + 1];
            newV[(std::size_t)v * 3 + 2] = 0.75 * pz + 0.125 * bsum[(std::size_t)v * 3 + 2];
        } else if (bcount[v] == 1.0) {
            newV[(std::size_t)v * 3 + 0] = 0.5 * px + 0.5 * bsum[(std::size_t)v * 3 + 0];
            newV[(std::size_t)v * 3 + 1] = 0.5 * py + 0.5 * bsum[(std::size_t)v * 3 + 1];
            newV[(std::size_t)v * 3 + 2] = 0.5 * pz + 0.5 * bsum[(std::size_t)v * 3 + 2];
        }
        if (scount[v] == 2.0) {
            newV[(std::size_t)v * 3 + 0] = 0.75 * px + 0.125 * ssum[(std::size_t)v * 3 + 0];
            newV[(std::size_t)v * 3 + 1] = 0.75 * py + 0.125 * ssum[(std::size_t)v * 3 + 1];
            newV[(std::size_t)v * 3 + 2] = 0.75 * pz + 0.125 * ssum[(std::size_t)v * 3 + 2];
        } else if (scount[v] >= 3.0) {
            newV[(std::size_t)v * 3 + 0] = px;
            newV[(std::size_t)v * 3 + 1] = py;
            newV[(std::size_t)v * 3 + 2] = pz;
        }
    }

    PVec<double> allv;
    allv.reserve(((std::size_t)N + (std::size_t)E + (std::size_t)F) * 3);
    allv.insert(allv.end(), newV.begin(), newV.end());
    allv.insert(allv.end(), ep.begin(), ep.end());
    allv.insert(allv.end(), fp.begin(), fp.end());

    PVec<int> ncv((std::size_t)C * 4, 0);
    for (int i = 0; i < C; ++i) {
        const int f = fofc[i];
        const int c = m.fsize[f];
        const int within = i - cstart[f];
        const int prv = cstart[f] + ((within - 1 < 0) ? (c - 1) : (within - 1));
        ncv[(std::size_t)i * 4 + 0] = m.cv[i];
        ncv[(std::size_t)i * 4 + 1] = N + edgeOf[i];
        ncv[(std::size_t)i * 4 + 2] = N + E + f;
        ncv[(std::size_t)i * 4 + 3] = N + edgeOf[prv];
    }
    PVec<int> nfsize((std::size_t)C, 4);

    PVec<double> nuv;
    if (!m.cuv.empty()) {
        std::vector<double> fuv((std::size_t)F * 2, 0.0);
        for (int i = 0; i < C; ++i) {
            const int f = fofc[i];
            fuv[(std::size_t)f * 2 + 0] += m.cuv[(std::size_t)i * 2 + 0];
            fuv[(std::size_t)f * 2 + 1] += m.cuv[(std::size_t)i * 2 + 1];
        }
        for (int f = 0; f < F; ++f) {
            const double inv = 1.0 / (double)std::max(1, m.fsize[f]);
            fuv[(std::size_t)f * 2 + 0] *= inv;
            fuv[(std::size_t)f * 2 + 1] *= inv;
        }
        nuv.assign((std::size_t)C * 8, 0.0);
        for (int i = 0; i < C; ++i) {
            const int f = fofc[i];
            const int c = m.fsize[f];
            const int within = i - cstart[f];
            const int nxt = cstart[f] + ((within + 1 >= c) ? 0 : within + 1);
            const int prv = cstart[f] + ((within - 1 < 0) ? (c - 1) : (within - 1));
            const double* uv = &m.cuv[(std::size_t)i * 2];
            const double* uvn = &m.cuv[(std::size_t)nxt * 2];
            const double* uvp = &m.cuv[(std::size_t)prv * 2];
            double* o = &nuv[(std::size_t)i * 8];
            o[0] = uv[0];
            o[1] = uv[1];
            o[2] = (uv[0] + uvn[0]) * 0.5;
            o[3] = (uv[1] + uvn[1]) * 0.5;
            o[4] = fuv[(std::size_t)f * 2 + 0];
            o[5] = fuv[(std::size_t)f * 2 + 1];
            o[6] = (uvp[0] + uv[0]) * 0.5;
            o[7] = (uvp[1] + uv[1]) * 0.5;
        }
    }

    PVec<double> ncol;
    if (!m.ccol.empty()) {
        std::vector<double> fcl((std::size_t)F * 3, 0.0);
        for (int i = 0; i < C; ++i) {
            const int f = fofc[i];
            fcl[(std::size_t)f * 3 + 0] += m.ccol[(std::size_t)i * 3 + 0];
            fcl[(std::size_t)f * 3 + 1] += m.ccol[(std::size_t)i * 3 + 1];
            fcl[(std::size_t)f * 3 + 2] += m.ccol[(std::size_t)i * 3 + 2];
        }
        for (int f = 0; f < F; ++f) {
            const double inv = 1.0 / (double)std::max(1, m.fsize[f]);
            fcl[(std::size_t)f * 3 + 0] *= inv;
            fcl[(std::size_t)f * 3 + 1] *= inv;
            fcl[(std::size_t)f * 3 + 2] *= inv;
        }
        ncol.assign((std::size_t)C * 12, 0.0);
        for (int i = 0; i < C; ++i) {
            const int f = fofc[i];
            const int c = m.fsize[f];
            const int within = i - cstart[f];
            const int nxt = cstart[f] + ((within + 1 >= c) ? 0 : within + 1);
            const int prv = cstart[f] + ((within - 1 < 0) ? (c - 1) : (within - 1));
            const double* col = &m.ccol[(std::size_t)i * 3];
            const double* coln = &m.ccol[(std::size_t)nxt * 3];
            const double* colp = &m.ccol[(std::size_t)prv * 3];
            double* o = &ncol[(std::size_t)i * 12];
            for (int k = 0; k < 3; ++k) {
                o[k] = col[k];
                o[3 + k] = (col[k] + coln[k]) * 0.5;
                o[6 + k] = fcl[(std::size_t)f * 3 + k];
                o[9 + k] = (colp[k] + col[k]) * 0.5;
            }
        }
    }

    // Dense skin weights: refine with the SAME topology/order as positions.
    PVec<double> newW;
    const int WD = m.wdim;
    if (WD > 0 && m.w.size() == (std::size_t)N * (std::size_t)WD) {
        std::vector<double> fw((std::size_t)F * (std::size_t)WD, 0.0);
        for (int i = 0; i < C; ++i) {
            const int v = m.cv[i];
            const std::size_t f = (std::size_t)fofc[i];
            for (int d = 0; d < WD; ++d)
                fw[f * WD + d] += m.w[(std::size_t)v * WD + d];
        }
        for (int f = 0; f < F; ++f) {
            const double inv = 1.0 / (double)std::max(1, m.fsize[f]);
            for (int d = 0; d < WD; ++d) fw[(std::size_t)f * WD + d] *= inv;
        }
        std::vector<double> fwEdge((std::size_t)E * (std::size_t)WD, 0.0);
        for (int i = 0; i < C; ++i) {
            const int ed = edgeOf[i];
            const std::size_t f = (std::size_t)fofc[i];
            for (int d = 0; d < WD; ++d)
                fwEdge[(std::size_t)ed * WD + d] += fw[f * WD + d];
        }
        std::vector<double> ew((std::size_t)E * (std::size_t)WD, 0.0);
        std::vector<double> midW((std::size_t)E * (std::size_t)WD, 0.0);
        for (int ed = 0; ed < E; ++ed) {
            const std::size_t ai = (std::size_t)ea[ed] * WD;
            const std::size_t bi = (std::size_t)eb[ed] * WD;
            for (int d = 0; d < WD; ++d) {
                const double wa = m.w[ai + d];
                const double wb = m.w[bi + d];
                const double mid = (wa + wb) * 0.5;
                midW[(std::size_t)ed * WD + d] = mid;
                double x;
                if (ecount[ed] == 2) {
                    x = (fwEdge[(std::size_t)ed * WD + d] + wa + wb) * 0.25;
                } else if (ecount[ed] <= 1) {
                    x = mid;
                } else {
                    x = (fwEdge[(std::size_t)ed * WD + d] + wa + wb) /
                        ((double)ecount[ed] + 2.0);
                }
                ew[(std::size_t)ed * WD + d] = x;
            }
        }
        std::vector<double> newVw(m.w.begin(), m.w.end());
        std::vector<double> sumFpW((std::size_t)N * (std::size_t)WD, 0.0);
        std::vector<double> sumMidW((std::size_t)N * (std::size_t)WD, 0.0);
        std::vector<double> bsumW((std::size_t)N * (std::size_t)WD, 0.0);
        std::vector<double> cntFpW((std::size_t)N, 0.0);
        std::vector<double> cntMidW((std::size_t)N, 0.0);
        std::vector<double> bcountW((std::size_t)N, 0.0);
        for (int i = 0; i < C; ++i) {
            const int v = m.cv[i];
            const std::size_t f = (std::size_t)fofc[i];
            for (int d = 0; d < WD; ++d)
                sumFpW[(std::size_t)v * WD + d] += fw[f * WD + d];
            cntFpW[v] += 1.0;
        }
        for (int ed = 0; ed < E; ++ed) {
            const int a = ea[ed];
            const int b = eb[ed];
            for (int pass = 0; pass < 2; ++pass) {
                const int v = pass == 0 ? a : b;
                const int o = pass == 0 ? b : a;
                for (int d = 0; d < WD; ++d) {
                    sumMidW[(std::size_t)v * WD + d] += midW[(std::size_t)ed * WD + d];
                    if (ecount[ed] <= 1)
                        bsumW[(std::size_t)v * WD + d] += m.w[(std::size_t)o * WD + d];
                }
                cntMidW[v] += 1.0;
                if (ecount[ed] <= 1) bcountW[v] += 1.0;
            }
        }
        for (int v = 0; v < N; ++v) {
            const std::size_t vi = (std::size_t)v * WD;
            const double pw0 = cntMidW[v];
            if (pw0 > 0.0 && bcountW[v] == 0.0) {
                const double invCf = 1.0 / std::max(1.0, cntFpW[v]);
                for (int d = 0; d < WD; ++d) {
                    const double q = sumFpW[vi + d] * invCf;
                    const double r = sumMidW[vi + d] / pw0;
                    newVw[vi + d] = (q + 2.0 * r + (pw0 - 3.0) * m.w[vi + d]) / pw0;
                }
            }
            if (bcountW[v] == 2.0) {
                for (int d = 0; d < WD; ++d)
                    newVw[vi + d] = 0.75 * m.w[vi + d] + 0.125 * bsumW[vi + d];
            } else if (bcountW[v] == 1.0) {
                for (int d = 0; d < WD; ++d)
                    newVw[vi + d] = 0.5 * m.w[vi + d] + 0.5 * bsumW[vi + d];
            }
        }
        newW.resize(((std::size_t)N + (std::size_t)E + (std::size_t)F) * WD);
        std::copy(newVw.begin(), newVw.end(), newW.begin());
        std::copy(ew.begin(), ew.end(),
                  newW.begin() + (std::size_t)N * WD);
        std::copy(fw.begin(), fw.end(),
                  newW.begin() + ((std::size_t)N + (std::size_t)E) * WD);
    }

    m.verts.swap(allv);
    m.cv.swap(ncv);
    m.fsize.swap(nfsize);
    m.cuv.swap(nuv);
    m.ccol.swap(ncol);
    if (!newW.empty()) m.w.swap(newW);
}

// Track the parent cage face of every output face through Catmull-Clark
// levels. subdivOnce emits one quad per input corner, in corner order, so the
// mapping composes as newFace[i] = oldFace[cornerFace[i]].
template <class FSizeVec, class ParentVec>
void advanceFaceParent(const FSizeVec& oldFsize, ParentVec& faceParent) {
    std::vector<int> fofc;
    fofc.reserve(faceParent.size());
    for (std::size_t f = 0; f < oldFsize.size(); ++f) {
        for (int k = 0; k < oldFsize[f]; ++k) fofc.push_back((int)f);
    }
    if (fofc.size() != faceParent.size()) {
        faceParent.assign(fofc.size(), 0);
        return;
    }
    ParentVec np(fofc.size(), 0);
    for (std::size_t i = 0; i < fofc.size(); ++i) np[i] = faceParent[fofc[i]];
    faceParent.swap(np);
}

// Reduce a dense per-vertex weight matrix (n * J) to the top-4 influences,
// normalized. Deterministic tie-break by joint index.
template <class WVec>
void denseTop4(const WVec& W, int n, int J,
               std::vector<int>& idx4, std::vector<float>& wt4) {
    idx4.assign((std::size_t)std::max(0, n) * 4, 0);
    wt4.assign((std::size_t)std::max(0, n) * 4, 0.0f);
    if (J <= 0 || n <= 0) return;
    std::vector<std::pair<double, int>> cand;
    cand.reserve((std::size_t)J);
    for (int v = 0; v < n; ++v) {
        cand.clear();
        const std::size_t base = (std::size_t)v * (std::size_t)J;
        double sum = 0.0;
        for (int j = 0; j < J; ++j) {
            const double w = W[base + j];
            if (w > 0.0) { cand.push_back(std::make_pair(w, j)); sum += w; }
        }
        if (sum <= 0.0) continue;
        std::partial_sort(cand.begin(),
                          cand.begin() + std::min<std::size_t>(4, cand.size()),
                          cand.end(),
                          [](const std::pair<double, int>& a,
                             const std::pair<double, int>& b) {
                              if (a.first != b.first) return a.first > b.first;
                              return a.second < b.second;
                          });
        const std::size_t k = std::min<std::size_t>(4, cand.size());
        for (std::size_t t = 0; t < k; ++t) {
            idx4[(std::size_t)v * 4 + t] = cand[t].second;
            wt4[(std::size_t)v * 4 + t] = (float)(cand[t].first / sum);
        }
    }
}

// Linear blend skinning of refined points: p' = sum_k w_k * X[j_k] * (G * p),
// then convert skeleton space -> mesh local. xord is in binding-joint order,
// matching the indices from ComputeVaryingJointInfluences.
template <class PVecT>
void skinRefinedVerts(PVecT& P, int n,
                      const std::vector<int>& idx4, const std::vector<float>& wt4,
                      const std::vector<GfMatrix4d>& xord, const GfMatrix4d& G,
                      const GfMatrix4d& conv) {
    if (n <= 0) return;
    const int nj = (int)xord.size();
    for (int v = 0; v < n; ++v) {
        const GfVec3d p0 = G.TransformAffine(
            GfVec3d(P[(std::size_t)v * 3 + 0], P[(std::size_t)v * 3 + 1],
                    P[(std::size_t)v * 3 + 2]));
        GfVec3d acc(0.0);
        double ws = 0.0;
        for (int k = 0; k < 4; ++k) {
            const float w = wt4[(std::size_t)v * 4 + k];
            if (w <= 0.0f) continue;
            const int j = idx4[(std::size_t)v * 4 + k];
            if (j < 0 || j >= nj) continue;
            acc += xord[(std::size_t)j].TransformAffine(p0) * (double)w;
            ws += (double)w;
        }
        if (ws > 1e-8 && std::abs(ws - 1.0) > 1e-4) acc /= ws;
        const GfVec3d q = conv.Transform(acc);
        P[(std::size_t)v * 3 + 0] = q[0];
        P[(std::size_t)v * 3 + 1] = q[1];
        P[(std::size_t)v * 3 + 2] = q[2];
    }
}

// Minimal work-stealing-free task pool: waiting threads run queued tasks
// themselves so nested waits (a chunk waiting for its own sub-chunks) can
// never deadlock even when every worker is waiting on a nested job.
class TaskPool {
public:
    explicit TaskPool(int threads) : nThreads_(std::max(1, threads)) {
        for (int i = 1; i < nThreads_; ++i)
            workers_.emplace_back([this] { workerLoop(); });
    }
    ~TaskPool() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            stop_ = true;
        }
        cv_.notify_all();
        for (std::thread& t : workers_) {
            if (t.joinable()) t.join();
        }
    }
    TaskPool(const TaskPool&) = delete;
    TaskPool& operator=(const TaskPool&) = delete;

    int threads() const { return nThreads_; }

    void submit(std::function<void()> fn) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            queue_.push_back(std::move(fn));
        }
        cv_.notify_one();
    }

    void wake() { cv_.notify_all(); }

    template <class Pred>
    void waitUntil(Pred pred) {
        for (;;) {
            if (pred()) return;
            std::function<void()> fn;
            {
                std::unique_lock<std::mutex> lk(mu_);
                if (!queue_.empty()) {
                    fn = std::move(queue_.front());
                    queue_.pop_front();
                } else {
                    cv_.wait_for(lk, std::chrono::milliseconds(5),
                                 [&] { return pred() || !queue_.empty() || stop_; });
                }
            }
            if (fn) runTask(std::move(fn));
            else if (pred()) return;
        }
    }

private:
    void workerLoop() {
        for (;;) {
            std::function<void()> fn;
            {
                std::unique_lock<std::mutex> lk(mu_);
                cv_.wait(lk, [this] { return stop_ || !queue_.empty(); });
                if (queue_.empty()) {
                    if (stop_) return;
                    continue;
                }
                fn = std::move(queue_.front());
                queue_.pop_front();
            }
            runTask(std::move(fn));
        }
    }
    static void runTask(std::function<void()> fn) {
        try {
            fn();
        } catch (...) {
        }
    }
    int nThreads_ = 1;
    std::vector<std::thread> workers_;
    std::deque<std::function<void()>> queue_;
    std::mutex mu_;
    std::condition_variable cv_;
    bool stop_ = false;
};

// State shared between the root emitter and the per-chunk child emitters.
struct SharedCtx {
    std::mutex mu;
    std::map<std::string, std::shared_ptr<UsdSkelCache>> skelCaches;
    // Parallel mode: curve prim path -> skip (duplicate of an earlier curve in
    // walk order), precomputed on the root emitter before the walk.
    std::unordered_set<std::string> curveSkip;
    // Diagnostics (NATRON_USD_HELPER_TRACE): total wall time spent inside
    // chunk tasks / merges, summed across threads.
    std::atomic<long long> taskWallNs{0};
    std::atomic<long long> mergeWallNs{0};
    std::atomic<long long> taskCount{0};
};

struct Emitter {
    UsdStageRefPtr stage;
    UsdTimeCode tc;
    std::string baseDir;
    std::string upAxis = "Y";
    double metersPerUnit = 1.0;
    double tps = 24.0;
    Buffers buffers;

    json nodes = json::array();
    json meshes = json::array();
    json materials = json::array();
    json cameras = json::array();
    json lights = json::array();
    json sceneObjects = json::array();
    std::unordered_map<std::string, int> matByPath;
    // Bound-material path per appended `materials` entry (parallel merge).
    std::vector<std::string> matPaths;
    TaskPool* pool = nullptr;
    std::shared_ptr<SharedCtx> shared;

    json instancers = json::array();

    float localMatrix[16];
    bool localMatrixValid = false;
    bool subdivEnabled = true;
    bool keepGuides = false;
    std::set<std::string> protoRoots;
    std::unordered_set<std::size_t> curveSigs;
    int curvePrims = 0;
    long long curveControlPts = 0;
    long long curveOutPts = 0;
    long long curveAdaptiveSplits = 0;
    int curveSides = 12;
    int curveSegSamples = 8;
    int curveAdaptiveDepth = 4;
    double curveAdaptiveTol = 0.075;
    int curveRibbons = 0;
    std::string curveProfile = "round";
    std::vector<double> allAnimTimes;

    void loadLocalMatrix(const UsdPrim& prim) {
        matIdentity(localMatrix);
        UsdGeomXformable x(prim);
        if (x) {
            GfMatrix4d m;
            bool resets = false;
            if (x.GetLocalTransformation(&m, &resets, tc)) matColMajor(m, localMatrix);
        }
        localMatrixValid = true;
    }

    bool isPrimitiveGprim(const UsdPrim& prim) {
        return prim.IsA<UsdGeomSphere>() || prim.IsA<UsdGeomCube>() ||
               prim.IsA<UsdGeomCylinder>() || prim.IsA<UsdGeomCone>() ||
               prim.IsA<UsdGeomCapsule>() || prim.IsA<UsdGeomPlane>();
    }

    bool subtreeHasGeo(const UsdPrim& prim) {
        if (prim.IsA<UsdGeomMesh>() || prim.IsA<UsdGeomPointInstancer>() ||
            prim.IsA<UsdGeomBasisCurves>() || prim.IsA<UsdGeomNurbsCurves>() ||
            prim.IsA<UsdGeomPoints>() || isPrimitiveGprim(prim)) {
            return true;
        }
        for (const UsdPrim& c : prim.GetChildren()) {
            if (subtreeHasGeo(c)) return true;
        }
        return false;
    }

    json buildNodeAnim(const UsdPrim& prim, bool& ok) {
        ok = false;
        UsdGeomXformable x(prim);
        if (!x) return json();
        std::set<double> tset;
        bool resets = false;
        for (const UsdGeomXformOp& op : x.GetOrderedXformOps(&resets)) {
            std::vector<double> s;
            op.GetAttr().GetTimeSamples(&s);
            tset.insert(s.begin(), s.end());
        }
        if (tset.size() < 2) return json();
        std::vector<double> times(tset.begin(), tset.end());
        const double tps_ = (tps > 1e-9) ? tps : 24.0;
        std::vector<float> mats;
        mats.reserve(times.size() * 16);
        for (double t : times) {
            GfMatrix4d m;
            bool r = false;
            if (!x.GetLocalTransformation(&m, &r, UsdTimeCode(t))) return json();
            float c[16];
            matColMajor(m, c);
            for (int i = 0; i < 16; ++i) mats.push_back(c[i]);
        }
        json a;
        a["times"] = json::array();
        for (double t : times) {
            a["times"].push_back(t / tps_);
            allAnimTimes.push_back(t / tps_);
        }
        a["matrices"] = buffers.addF32(mats.data(), mats.size());
        ok = true;
        return a;
    }

    int addNode(const UsdPrim& prim, int parent, bool isMesh = false,
                int meshIndex = -1, bool isInstancer = false,
                int instancerIndex = -1,
                const std::string& role = std::string()) {
        loadLocalMatrix(prim);
        json n;
        n["path"] = prim.GetPath().GetString();
        n["name"] = prim.GetName().GetString();
        n["parent"] = parent;
        n["isMesh"] = isMesh;
        n["meshIndex"] = meshIndex;
        n["isInstancer"] = isInstancer;
        n["instancerIndex"] = instancerIndex;
        n["role"] = role;
        n["hasTrs"] = false;
        n["matrix"] = json::array();
        for (int i = 0; i < 16; ++i) n["matrix"].push_back(localMatrix[i]);
        n["chanTr"] = -1;
        n["chanRot"] = -1;
        n["chanSc"] = -1;
        n["chanWeights"] = -1;
        bool hasAnim = false;
        json anim = buildNodeAnim(prim, hasAnim);
        if (hasAnim) n["anim"] = anim;
        nodes.push_back(n);
        return (int)nodes.size() - 1;
    }

    int materialFor(const UsdPrim& prim) {
        UsdShadeMaterial mat;
        try {
            UsdShadeMaterialBindingAPI binding(prim);
            mat = binding.ComputeBoundMaterial();
        } catch (...) {
            mat = UsdShadeMaterial();
        }
        if (!mat) return -1;
        const std::string key = mat.GetPrim().GetPath().GetString();
        auto it = matByPath.find(key);
        if (it != matByPath.end()) return it->second;

        json m;
        m["present"] = true;
        m["name"] = mat.GetPrim().GetName().GetString();
        m["baseColor"] = json::array({0.8, 0.8, 0.8});
        m["roughness"] = 0.5;
        m["metallic"] = 0.0;
        m["specular"] = 0.5;
        m["specularTint"] = json::array({1.0, 1.0, 1.0});
        m["emission"] = json::array({1.0, 1.0, 1.0});
        m["emissionStrength"] = 0.0;
        m["transmission"] = 0.0;
        m["ior"] = 1.45;
        m["opacity"] = 1.0;
        m["textureUsesAlpha"] = false;
        m["baseColorFromVertexColor"] = false;
        m["roughnessMapChannel"] = 1;
        m["metallicMapChannel"] = 2;
        m["ormMetallicEnabled"] = true;
        // Optional deeper-UsdShade info: the primvar that drives base color
        // (empty = scalar), and the texture-coordinate set/affine transform
        // per texture input. The mesh entry bakes the chosen UV set and the
        // diffuse transform into its UVs, since the neutral archive has one
        // UV channel per mesh entry (each materialBind subset gets its own
        // entry, so per-material UVs are exact there).
        m["baseColorPrimvar"] = "";

        UsdShadeShader shader;
        try {
            shader = mat.ComputeSurfaceSource();
        } catch (...) {
            shader = UsdShadeShader();
        }
        if (shader) {
            auto hasConnection = [&](UsdShadeInput in) -> bool {
                if (!in) return false;
                UsdShadeConnectableAPI source;
                TfToken sourceName;
                UsdShadeAttributeType sourceType;
                return in.GetConnectedSource(&source, &sourceName, &sourceType);
            };
            // Resolve a connection to the producing shader, following
            // UsdShadeNodeGraph outputs / interface inputs (nested networks).
            auto connectedShader = [&](UsdShadeInput in, UsdShadeShader& src, TfToken& outName) -> bool {
                if (!in) return false;
                UsdShadeConnectableAPI source;
                UsdShadeAttributeType sourceType;
                if (!in.GetConnectedSource(&source, &outName, &sourceType)) return false;
                for (int hop = 0; hop < 12 && source; ++hop) {
                    UsdPrim sp = source.GetPrim();
                    if (!sp) return false;
                    if (sp.IsA<UsdShadeNodeGraph>()) {
                        UsdShadeNodeGraph ng(sp);
                        UsdShadeConnectableAPI next;
                        TfToken nextName;
                        UsdShadeAttributeType nextType;
                        bool ok = false;
                        if (sourceType == UsdShadeAttributeType::Output) {
                            UsdShadeOutput o = ng.GetOutput(outName);
                            ok = o && o.GetConnectedSource(&next, &nextName,
                                                           &nextType);
                        } else if (sourceType == UsdShadeAttributeType::Input) {
                            UsdShadeInput i = ng.GetInput(outName);
                            ok = i && i.GetConnectedSource(&next, &nextName,
                                                           &nextType);
                        }
                        if (!ok) return false;
                        source = next;
                        outName = nextName;
                        sourceType = nextType;
                        continue;
                    }
                    src = UsdShadeShader(sp);
                    return (bool)src;
                }
                return false;
            };
            auto lowerCopy = [](std::string s) {
                for (char& c : s)
                    c = (char)std::tolower((unsigned char)c);
                return s;
            };
            // Component index from a UsdShade output/input name: r/g/b/a
            // (Separate/Combine), outr/outg/outb/outa (MaterialX NodeDefs),
            // x/y/z/w (CombineXYZ/SeparateXYZ) and in1..in4 (combine inputs).
            auto componentIndex = [](const std::string& raw) -> int {
                std::string n;
                for (char c : raw)
                    n.push_back((char)std::tolower((unsigned char)c));
                if (n == "r" || n == "red" || n == "outr" || n == "out_r" ||
                    n == "outx" || n == "x" || n == "in1" || n == "inr")
                    return 0;
                if (n == "g" || n == "green" || n == "outg" || n == "out_g" ||
                    n == "outy" || n == "y" || n == "in2" || n == "ing")
                    return 1;
                if (n == "b" || n == "blue" || n == "outb" || n == "out_b" ||
                    n == "outz" || n == "z" || n == "in3" || n == "inb")
                    return 2;
                if (n == "a" || n == "alpha" || n == "outa" || n == "out_a" ||
                    n == "outw" || n == "w" || n == "in4" || n == "ina")
                    return 3;
                return -1;
            };
            auto readVec4 = [&](UsdShadeInput vi, const float dflt[4],
                                float dst[4]) -> bool {
                if (!vi) return false;
                VtValue vv;
                if (!vi.Get(&vv, tc)) return false;
                if (vv.IsHolding<GfVec4f>()) {
                    const GfVec4f& c = vv.UncheckedGet<GfVec4f>();
                    for (int i = 0; i < 4; ++i) dst[i] = c[i];
                    return true;
                }
                if (vv.IsHolding<GfVec3f>()) {
                    const GfVec3f& c = vv.UncheckedGet<GfVec3f>();
                    for (int i = 0; i < 3; ++i) dst[i] = c[i];
                    dst[3] = dflt[3];
                    return true;
                }
                if (vv.IsHolding<GfVec2f>()) {
                    const GfVec2f& c = vv.UncheckedGet<GfVec2f>();
                    dst[0] = c[0];
                    dst[1] = c[1];
                    dst[2] = dflt[2];
                    dst[3] = dflt[3];
                    return true;
                }
                double d = 0.0;
                if (numFromValue(vv, d)) {
                    for (int i = 0; i < 4; ++i) dst[i] = (float)d;
                    return true;
                }
                return false;
            };
            auto readStringInput = [&](UsdShadeInput vi, std::string& out) -> bool {
                if (!vi) return false;
                VtValue vv;
                if (!vi.Get(&vv, tc)) return false;
                if (vv.IsHolding<std::string>()) {
                    out = vv.UncheckedGet<std::string>();
                    return true;
                }
                if (vv.IsHolding<TfToken>()) {
                    out = vv.UncheckedGet<TfToken>().GetString();
                    return true;
                }
                return false;
            };
            // Constant-only shader graph folding (helper 0.20.0, generalized
            // in 0.25.0): any network whose leaves are constants (arithmetic,
            // unary/binary functions, vector ops, separate/combine, constant
            // and conversion nodes) is reduced to a constant RGBA value so it
            // can feed UsdPreviewSurface inputs as a plain scalar/color.
            std::function<bool(UsdShadeInput, float[4], int)> evalConst;
            evalConst = [&](UsdShadeInput in, float out[4], int depth) -> bool {
                if (!in || depth > 24) return false;
                UsdShadeShader src;
                TfToken outName;
                if (!connectedShader(in, src, outName)) {
                    const float zero[4] = {0.f, 0.f, 0.f, 0.f};
                    return readVec4(in, zero, out);
                }
                TfToken id;
                if (!src.GetIdAttr().Get(&id)) return false;
                const std::string rawId = id.GetString();
                const std::string idl = lowerCopy(rawId);
                const std::vector<std::string> toks = shaderTokens(rawId);
                if (idl.find("primvarreader") != std::string::npos ||
                    idl.find("geompropvalue") != std::string::npos ||
                    shaderHasTok(toks, "texcoord"))
                    return false;
                if (shaderHasTok(toks, "constant")) {
                    const float zero[4] = {0.f, 0.f, 0.f, 0.f};
                    float v[4];
                    if (!readVec4(src.GetInput(TfToken("value")), zero, v))
                        return false;
                    for (int c = 0; c < 4; ++c) out[c] = v[c];
                    return true;
                }
                if (shaderHasTok(toks, "convert")) {
                    UsdShadeInput ci = src.GetInput(TfToken("in"));
                    if (!ci) ci = src.GetInput(TfToken("in1"));
                    if (!ci) return false;
                    if (hasConnection(ci)) return evalConst(ci, out, depth + 1);
                    const float zero[4] = {0.f, 0.f, 0.f, 0.f};
                    return readVec4(ci, zero, out);
                }
                if (shaderHasTok(toks, "swizzle")) {
                    UsdShadeInput si = src.GetInput(TfToken("in"));
                    if (!si) si = src.GetInput(TfToken("in1"));
                    if (!si) return false;
                    float v[4];
                    if (hasConnection(si)) {
                        if (!evalConst(si, v, depth + 1)) return false;
                    } else {
                        const float zero[4] = {0.f, 0.f, 0.f, 0.f};
                        if (!readVec4(si, zero, v)) return false;
                    }
                    std::string sw;
                    if (!readStringInput(src.GetInput(TfToken("swizzle")), sw))
                        readStringInput(src.GetInput(TfToken("channels")), sw);
                    std::vector<int> chs;
                    for (char c : sw) {
                        const int k = componentIndex(std::string(1, c));
                        if (k >= 0 && k < 4) chs.push_back(k);
                    }
                    if (chs.empty()) {
                        for (int c = 0; c < 4; ++c) out[c] = v[c];
                        return true;
                    }
                    if (chs.size() == 1) {
                        for (int c = 0; c < 4; ++c) out[c] = v[chs[0]];
                        return true;
                    }
                    for (int c = 0; c < 4; ++c)
                        out[c] = (c < (int)chs.size()) ? v[chs[(std::size_t)c]]
                                                      : (c == 3 ? 1.f : 0.f);
                    return true;
                }
                if (shaderHasTok(toks, "separate")) {
                    UsdShadeInput si = src.GetInput(TfToken("in"));
                    if (!si) si = src.GetInput(TfToken("in1"));
                    if (!si) si = src.GetInput(TfToken("color"));
                    if (!si) si = src.GetInput(TfToken("vector"));
                    if (!si) {
                        for (UsdShadeInput ci : src.GetInputs())
                            if (hasConnection(ci)) { si = ci; break; }
                    }
                    float v[4];
                    if (!si || !evalConst(si, v, depth + 1)) return false;
                    const int k = componentIndex(outName.GetString());
                    const float s = (k >= 0 && k < 4) ? v[k] : v[0];
                    for (int c = 0; c < 4; ++c) out[c] = s;
                    return k >= 0;
                }
                if (shaderHasTok(toks, "combine")) {
                    float r[4] = {0.f, 0.f, 0.f, 0.f};
                    float g[4] = {0.f, 0.f, 0.f, 0.f};
                    float b[4] = {0.f, 0.f, 0.f, 0.f};
                    for (UsdShadeInput ci : src.GetInputs()) {
                        const int k =
                            componentIndex(ci.GetBaseName().GetString());
                        if (k < 0 || k > 2) continue;
                        float v[4];
                        if (hasConnection(ci)) {
                            if (!evalConst(ci, v, depth + 1)) return false;
                        } else {
                            const float zero[4] = {0.f, 0.f, 0.f, 0.f};
                            if (!readVec4(ci, zero, v)) continue;
                        }
                        if (k == 0) std::memcpy(r, v, sizeof(r));
                        else if (k == 1) std::memcpy(g, v, sizeof(g));
                        else std::memcpy(b, v, sizeof(b));
                    }
                    out[0] = r[0]; out[1] = g[0]; out[2] = b[0]; out[3] = 1.f;
                    return true;
                }
                const std::string op = shaderOpFromId(rawId);
                if (op.empty()) return false;
                const bool isColor = shaderIdLooksColor(rawId);
                struct Operand {
                    std::string name;
                    float v[4];
                };
                std::vector<Operand> ops;
                for (UsdShadeInput ci : src.GetInputs()) {
                    float v[4] = {0.f, 0.f, 0.f, 0.f};
                    if (hasConnection(ci)) {
                        if (!evalConst(ci, v, depth + 1)) return false;
                    } else {
                        const float zero[4] = {0.f, 0.f, 0.f, 0.f};
                        if (!readVec4(ci, zero, v)) return false;
                    }
                    Operand o;
                    o.name = ci.GetBaseName().GetString();
                    for (int c = 0; c < 4; ++c) o.v[c] = v[c];
                    ops.push_back(o);
                }
                if (ops.empty()) return false;
                std::vector<std::string> names;
                for (const Operand& o : ops) names.push_back(o.name);
                const std::vector<int> order = shaderOrderArgs(op, names);
                std::vector<std::array<float, 4>> args;
                for (int idx : order) {
                    if (idx < 0 || idx >= (int)ops.size()) continue;
                    std::array<float, 4> av = {ops[(std::size_t)idx].v[0],
                                               ops[(std::size_t)idx].v[1],
                                               ops[(std::size_t)idx].v[2],
                                               ops[(std::size_t)idx].v[3]};
                    args.push_back(av);
                }
                if (op == "clamp" && (args.size() == 1 || args.size() == 2)) {
                    if (args.size() == 1) {
                        std::array<float, 4> z{};
                        args.push_back(z);
                    }
                    std::array<float, 4> one;
                    one.fill(1.f);
                    args.push_back(one);
                }
                return shaderApplyConstOp(op, isColor, args, out);
            };
            auto constVec = [&](UsdShadeInput in, float out[3], int depth = 0) -> bool {
                float v[4] = {0.f, 0.f, 0.f, 0.f};
                if (!evalConst(in, v, depth)) return false;
                out[0] = v[0]; out[1] = v[1]; out[2] = v[2];
                return true;
            };
            auto constScalar = [&](UsdShadeInput in, double& out, int depth = 0) -> bool {
                float v[4] = {0.f, 0.f, 0.f, 0.f};
                if (!evalConst(in, v, depth)) return false;
                out = (double)v[0];
                return true;
            };

            // Texture expression graph (helper 0.22.0): unlike resolveTex,
            // which can represent at most one UsdUVTexture per material input,
            // this resolves arithmetic over textures and multi-texture Combine
            // into a small normalized DAG. The DAG keeps each texture leaf's
            // own UV set/transform, scale/bias and wrap mode. Per-leaf UV
            // layers are assigned after all material inputs are parsed.
            enum { kExprFloat = 1, kExprColor = 2 };
            struct ExprNode {
                std::string type;  // tex | primvar | const | channel | combine | op
                int kind = kExprColor;
                std::string path;
                std::string name;  // primvar leaf name
                std::string uvSet;
                bool hasUvXf = false;
                float uvXf[6] = {1.f, 0.f, 0.f, 0.f, 1.f, 0.f};
                std::string uvLayer;
                float scale[4] = {1.f, 1.f, 1.f, 1.f};
                float bias[4] = {0.f, 0.f, 0.f, 0.f};
                std::string wrapS;
                std::string wrapT;
                float value[4] = {0.f, 0.f, 0.f, 0.f};
                std::vector<int> inputs;
                int channel = 0;
                std::string op;
                // Procedural source node (type == "proc").
                std::string proc;  // noise|fractal|cell|worley|checker|ramp_*|shape...|unifiednoise|flake
                std::string procOut;  // flake output: id|rand|presence|flakenormal
                int dims = 2;
                std::string coord;  // "uv" | "object"
                float coordScale[3] = {1.f, 1.f, 1.f};
                float coordOffset[3] = {0.f, 0.f, 0.f};
                std::map<std::string, float> params;
                std::map<std::string, std::array<float, 4>> vparams;
            };
            struct ExprGraph {
                std::vector<ExprNode> nodes;
                int root = -1;
                int add(const ExprNode& n) {
                    nodes.push_back(n);
                    return (int)nodes.size() - 1;
                }
                int addConst(const float v[4], int kind) {
                    ExprNode n;
                    n.type = "const";
                    n.kind = kind;
                    if (kind == kExprFloat) {
                        for (int i = 0; i < 4; ++i) n.value[i] = v[0];
                    } else {
                        for (int i = 0; i < 4; ++i) n.value[i] = v[i];
                    }
                    return add(n);
                }
            };
            auto exprLeafFx = [](const ExprNode& n) -> json {
                json f = json::object();
                bool scaleNonDefault = false;
                bool biasNonZero = false;
                for (int i = 0; i < 4; ++i) {
                    if (n.scale[i] != 1.f) scaleNonDefault = true;
                    if (n.bias[i] != 0.f) biasNonZero = true;
                }
                if (scaleNonDefault)
                    f["scale"] = json::array({n.scale[0], n.scale[1],
                                              n.scale[2], n.scale[3]});
                if (biasNonZero)
                    f["bias"] = json::array({n.bias[0], n.bias[1],
                                             n.bias[2], n.bias[3]});
                if (!n.wrapS.empty()) f["wrapS"] = n.wrapS;
                if (!n.wrapT.empty()) f["wrapT"] = n.wrapT;
                return f;
            };
            auto graphFirstTex = [](const ExprGraph& g) -> const ExprNode* {
                for (const ExprNode& n : g.nodes)
                    if (n.type == "tex") return &n;
                return nullptr;
            };
            auto graphToJson = [](const ExprGraph& g) -> json {
                json j = json::object();
                json arr = json::array();
                for (const ExprNode& n : g.nodes) {
                    json o = json::object();
                    o["type"] = n.type;
                    o["kind"] = (n.kind == kExprFloat) ? "float" : "color";
                    if (n.type == "primvar") {
                        o["name"] = n.name;
                    } else if (n.type == "proc") {
                        o["proc"] = n.proc;
                        if (!n.procOut.empty()) o["procOut"] = n.procOut;
                        o["dims"] = n.dims;
                        if (!n.coord.empty()) o["coord"] = n.coord;
                        if (n.coordScale[0] != 1.f || n.coordScale[1] != 1.f ||
                            n.coordScale[2] != 1.f)
                            o["coordScale"] = json::array(
                                {n.coordScale[0], n.coordScale[1], n.coordScale[2]});
                        if (n.coordOffset[0] != 0.f || n.coordOffset[1] != 0.f ||
                            n.coordOffset[2] != 0.f)
                            o["coordOffset"] = json::array(
                                {n.coordOffset[0], n.coordOffset[1], n.coordOffset[2]});
                        if (!n.uvSet.empty()) o["uvSet"] = n.uvSet;
                        if (n.hasUvXf)
                            o["uvTransform"] = json::array(
                                {n.uvXf[0], n.uvXf[1], n.uvXf[2],
                                 n.uvXf[3], n.uvXf[4], n.uvXf[5]});
                        if (!n.uvLayer.empty()) o["uvLayer"] = n.uvLayer;
                        if (!n.params.empty()) {
                            json po = json::object();
                            for (const auto& kv : n.params)
                                po[kv.first] = kv.second;
                            o["params"] = po;
                        }
                        if (!n.vparams.empty()) {
                            json vo = json::object();
                            for (const auto& kv : n.vparams)
                                vo[kv.first] = json::array(
                                    {kv.second[0], kv.second[1], kv.second[2]});
                            o["vparams"] = vo;
                        }
                        if (!n.inputs.empty()) o["inputs"] = n.inputs;
                    } else if (n.type == "tex") {
                        o["path"] = n.path;
                        if (!n.uvSet.empty()) o["uvSet"] = n.uvSet;
                        if (n.hasUvXf)
                            o["uvTransform"] = json::array(
                                {n.uvXf[0], n.uvXf[1], n.uvXf[2],
                                 n.uvXf[3], n.uvXf[4], n.uvXf[5]});
                        if (!n.uvLayer.empty()) o["uvLayer"] = n.uvLayer;
                        json f = json::object();
                        bool scaleNonDefault = false;
                        bool biasNonZero = false;
                        for (int i = 0; i < 4; ++i) {
                            if (n.scale[i] != 1.f) scaleNonDefault = true;
                            if (n.bias[i] != 0.f) biasNonZero = true;
                        }
                        if (scaleNonDefault)
                            f["scale"] = json::array({n.scale[0], n.scale[1],
                                                      n.scale[2], n.scale[3]});
                        if (biasNonZero)
                            f["bias"] = json::array({n.bias[0], n.bias[1],
                                                     n.bias[2], n.bias[3]});
                        if (!n.wrapS.empty()) f["wrapS"] = n.wrapS;
                        if (!n.wrapT.empty()) f["wrapT"] = n.wrapT;
                        if (!f.empty()) o["fx"] = f;
                    } else if (n.type == "const") {
                        if (n.kind == kExprFloat)
                            o["value"] = n.value[0];
                        else
                            o["value"] = json::array({n.value[0], n.value[1],
                                                      n.value[2], n.value[3]});
                    } else if (n.type == "channel") {
                        o["input"] = n.inputs.empty() ? -1 : n.inputs[0];
                        o["channel"] = n.channel;
                    } else if (n.type == "combine") {
                        o["inputs"] = n.inputs;
                    } else if (n.type == "op") {
                        o["op"] = n.op;
                        o["inputs"] = n.inputs;
                    }
                    arr.push_back(o);
                }
                j["nodes"] = arr;
                j["root"] = g.root;
                return j;
            };
            auto coerceExpr = [](ExprGraph& g, int idx, int want,
                                 int scalarChannel) -> int {
                if (idx < 0 || idx >= (int)g.nodes.size()) return -1;
                if (want == 0 || g.nodes[(std::size_t)idx].kind == want)
                    return idx;
                ExprNode n;
                if (want == kExprFloat) {
                    n.type = "channel";
                    n.kind = kExprFloat;
                    n.channel = scalarChannel;
                    n.inputs.push_back(idx);
                } else {
                    n.type = "combine";
                    n.kind = kExprColor;
                    n.inputs.push_back(idx);
                    n.inputs.push_back(idx);
                    n.inputs.push_back(idx);
                }
                return g.add(n);
            };
            auto tokenComps = [](const std::vector<std::string>& t) -> int {
                for (const std::string& x : t) {
                    if (x == "float2" || x == "color2" || x == "vector2" ||
                        x == "half2")
                        return 2;
                    if (x == "float3" || x == "color3" || x == "color3f" ||
                        x == "vector3" || x == "vector3f" || x == "point3" ||
                        x == "normal3" || x == "point3f" || x == "normal3f")
                        return 3;
                    if (x == "float4" || x == "color4" || x == "color4f" ||
                        x == "vector4" || x == "vector4f")
                        return 4;
                }
                return 1;
            };
            auto evalConstVec2 = [&](UsdShadeInput vi, float out[2],
                                     const float dflt[2]) -> bool {
                if (!vi) return false;
                if (hasConnection(vi)) {
                    float v[4] = {0.f, 0.f, 0.f, 0.f};
                    if (evalConst(vi, v, 0)) {
                        out[0] = v[0];
                        out[1] = v[1];
                        return true;
                    }
                }
                VtValue vv;
                if (!vi.Get(&vv, tc)) return false;
                (void)dflt;
                if (vv.IsHolding<GfVec2f>()) {
                    const GfVec2f& c = vv.UncheckedGet<GfVec2f>();
                    out[0] = c[0];
                    out[1] = c[1];
                    return true;
                }
                if (vv.IsHolding<GfVec3f>()) {
                    const GfVec3f& c = vv.UncheckedGet<GfVec3f>();
                    out[0] = c[0];
                    out[1] = c[1];
                    return true;
                }
                double d = 0.0;
                if (numFromValue(vv, d)) {
                    out[0] = out[1] = (float)d;
                    return true;
                }
                return false;
            };
            auto evalConstVec3 = [&](UsdShadeInput vi, float out[3],
                                     const float dflt[3]) -> bool {
                if (!vi) return false;
                if (hasConnection(vi)) {
                    float v[4] = {0.f, 0.f, 0.f, 0.f};
                    if (evalConst(vi, v, 0)) {
                        out[0] = v[0];
                        out[1] = v[1];
                        out[2] = v[2];
                        return true;
                    }
                }
                VtValue vv;
                if (!vi.Get(&vv, tc)) return false;
                (void)dflt;
                if (vv.IsHolding<GfVec3f>()) {
                    const GfVec3f& c = vv.UncheckedGet<GfVec3f>();
                    out[0] = c[0];
                    out[1] = c[1];
                    out[2] = c[2];
                    return true;
                }
                if (vv.IsHolding<GfVec4f>()) {
                    const GfVec4f& c = vv.UncheckedGet<GfVec4f>();
                    out[0] = c[0];
                    out[1] = c[1];
                    out[2] = c[2];
                    return true;
                }
                double d = 0.0;
                if (numFromValue(vv, d)) {
                    out[0] = out[1] = out[2] = (float)d;
                    return true;
                }
                return false;
            };
            using Aff2 = std::array<float, 6>;
            auto affCompose = [](const Aff2& o, const Aff2& i) -> Aff2 {
                return {(float)(o[0] * i[0] + o[1] * i[3]),
                        (float)(o[0] * i[1] + o[1] * i[4]),
                        (float)(o[0] * i[2] + o[1] * i[5] + o[2]),
                        (float)(o[3] * i[0] + o[4] * i[3]),
                        (float)(o[3] * i[1] + o[4] * i[4]),
                        (float)(o[3] * i[2] + o[4] * i[5] + o[5])};
            };
            auto affTranslate = [](float x, float y) -> Aff2 {
                return {1, 0, x, 0, 1, y};
            };
            auto affScale = [](float x, float y) -> Aff2 {
                return {x, 0, 0, 0, y, 0};
            };
            auto affRotate = [](float deg) -> Aff2 {
                const float r = deg * 3.14159265358979323846f / 180.f;
                const float ca = std::cos(r), sa = std::sin(r);
                return {ca, -sa, 0, sa, ca, 0};
            };
            // Trace a texture-coordinate chain (MaterialX texcoord/place2d and
            // vector2 multiply/add constants, UsdPrimvarReader_float2 /
            // UsdTransform2d) to a UV set name + affine [a,b,c,d,e,f].
            auto traceUvCoord = [&](UsdShadeInput in, std::string& set,
                                    float xf[6]) -> bool {
                set = "st";
                Aff2 T = {1, 0, 0, 0, 1, 0};
                auto finish = [&]() -> bool {
                    for (int i = 0; i < 6; ++i)
                        xf[i] = T[(std::size_t)i];
                    return true;
                };
                if (!in || !hasConnection(in)) return finish();
                auto readSet = [&](UsdShadeShader& node) -> void {
                    std::string vn;
                    if (readStringInput(node.GetInput(TfToken("varname")), vn) &&
                        !vn.empty()) {
                        set = vn;
                        return;
                    }
                    double idx = 0.0;
                    UsdShadeInput ii = node.GetInput(TfToken("index"));
                    if (ii) {
                        VtValue vv;
                        if (ii.Get(&vv, tc) && numFromValue(vv, idx) &&
                            idx >= 0.0)
                            set = (idx <= 0.0)
                                      ? "st"
                                      : ("st" + std::to_string((int)idx));
                    }
                };
                UsdShadeInput cur = in;
                for (int hop = 0; hop < 16; ++hop) {
                    UsdShadeShader node;
                    TfToken tok;
                    if (!connectedShader(cur, node, tok)) return false;
                    TfToken id;
                    if (!node.GetIdAttr().Get(&id)) return false;
                    const std::string raw = id.GetString();
                    const std::string idl = lowerCopy(raw);
                    const std::vector<std::string> toks = shaderTokens(raw);
                    if (idl.find("primvarreader") != std::string::npos ||
                        shaderHasTok(toks, "texcoord") ||
                        shaderHasTok(toks, "texcoordinate")) {
                        readSet(node);
                        return finish();
                    }
                    if (id == TfToken("UsdTransform2d")) {
                        float sc[2] = {1, 1}, tr[2] = {0, 0};
                        const float d1[2] = {1, 1}, d0[2] = {0, 0};
                        evalConstVec2(node.GetInput(TfToken("scale")), sc, d1);
                        evalConstVec2(node.GetInput(TfToken("translation")), tr, d0);
                        float rv[4] = {0, 0, 0, 0};
                        UsdShadeInput ri = node.GetInput(TfToken("rotation"));
                        if (ri) evalConst(ri, rv, 0);
                        const float r = rv[0] * 3.14159265358979323846f / 180.f;
                        const float ca = std::cos(r), sa = std::sin(r);
                        Aff2 t = {ca * sc[0], -sa * sc[1], tr[0],
                                  sa * sc[0], ca * sc[1], tr[1]};
                        T = affCompose(T, t);
                        cur = node.GetInput(TfToken("in"));
                        if (!cur) return false;
                        continue;
                    }
                    if (idl.find("place2d") != std::string::npos ||
                        shaderHasTok(toks, "place2d")) {
                        const float d0[2] = {0, 0}, d1[2] = {1, 1};
                        float pivot[2] = {0, 0}, sc[2] = {1, 1};
                        float off[2] = {0, 0};
                        UsdShadeInput vi = node.GetInput(TfToken("pivot"));
                        if (vi) evalConstVec2(vi, pivot, d0);
                        vi = node.GetInput(TfToken("scale"));
                        if (vi) evalConstVec2(vi, sc, d1);
                        vi = node.GetInput(TfToken("offset"));
                        if (vi) evalConstVec2(vi, off, d0);
                        float rv[4] = {0, 0, 0, 0}, ov[4] = {0, 0, 0, 0};
                        vi = node.GetInput(TfToken("rotate"));
                        if (vi) evalConst(vi, rv, 0);
                        vi = node.GetInput(TfToken("operationorder"));
                        if (vi) evalConst(vi, ov, 0);
                        const Aff2 P = affTranslate(pivot[0], pivot[1]);
                        const Aff2 Pn = affTranslate(-pivot[0], -pivot[1]);
                        const Aff2 S = affScale(sc[0], sc[1]);
                        const Aff2 R = affRotate(rv[0]);
                        const Aff2 O = affTranslate(off[0], off[1]);
                        Aff2 t;
                        if ((int)ov[0] == 1)
                            t = affCompose(P, affCompose(S, affCompose(
                                       R, affCompose(O, Pn))));
                        else
                            t = affCompose(P, affCompose(O, affCompose(
                                       R, affCompose(S, Pn))));
                        T = affCompose(T, t);
                        cur = node.GetInput(TfToken("texcoord"));
                        if (!cur) cur = node.GetInput(TfToken("in"));
                        if (!cur) return false;
                        continue;
                    }
                    const std::string op = shaderOpFromId(raw);
                    if (op == "multiply" || op == "add" ||
                        op == "subtract") {
                        UsdShadeInput connIn;
                        bool haveConn = false;
                        float c[2] = {0, 0};
                        for (UsdShadeInput ci : node.GetInputs()) {
                            if (hasConnection(ci)) {
                                if (haveConn) return false;
                                connIn = ci;
                                haveConn = true;
                            } else {
                                const float d[2] = {0, 0};
                                if (!evalConstVec2(ci, c, d)) return false;
                            }
                        }
                        if (!haveConn) return false;
                        Aff2 t = {1, 0, 0, 0, 1, 0};
                        if (op == "multiply")
                            t = affScale(c[0], c[1]);
                        else if (op == "add")
                            t = affTranslate(c[0], c[1]);
                        else {
                            const std::string cn =
                                lowerCopy(connIn.GetBaseName().GetString());
                            const bool second =
                                cn.find("2") != std::string::npos ||
                                cn == "b" || cn == "y" ||
                                cn.find("second") != std::string::npos;
                            if (second)
                                t = {-1, 0, c[0], 0, -1, c[1]};
                            else
                                t = {1, 0, -c[0], 0, 1, -c[1]};
                        }
                        T = affCompose(T, t);
                        cur = connIn;
                        continue;
                    }
                    if (shaderHasTok(toks, "convert") ||
                        shaderHasTok(toks, "dot")) {
                        UsdShadeInput ci = node.GetInput(TfToken("in"));
                        if (!ci) ci = node.GetInput(TfToken("in1"));
                        if (!ci || !hasConnection(ci)) return false;
                        cur = ci;
                        continue;
                    }
                    return false;
                }
                return false;
            };
            // Trace a 3D coordinate chain (position leaf + constant vector3
            // multiply/add) to object-space scale/offset.
            auto traceObjectCoord = [&](UsdShadeInput in, float sc[3],
                                        float off[3]) -> bool {
                float curS[3] = {1, 1, 1}, curO[3] = {0, 0, 0};
                auto finish = [&]() -> bool {
                    for (int i = 0; i < 3; ++i) {
                        sc[i] = curS[i];
                        off[i] = curO[i];
                    }
                    return true;
                };
                if (!in || !hasConnection(in)) return finish();
                UsdShadeInput cur = in;
                for (int hop = 0; hop < 16; ++hop) {
                    UsdShadeShader node;
                    TfToken tok;
                    if (!connectedShader(cur, node, tok)) return false;
                    TfToken id;
                    if (!node.GetIdAttr().Get(&id)) return false;
                    const std::string raw = id.GetString();
                    const std::vector<std::string> toks = shaderTokens(raw);
                    if (shaderHasTok(toks, "position") ||
                        shaderHasTok(toks, "Pobject"))
                        return finish();
                    const std::string op = shaderOpFromId(raw);
                    if (op == "multiply" || op == "add" ||
                        op == "subtract") {
                        UsdShadeInput connIn;
                        bool haveConn = false;
                        float c[3] = {0, 0, 0};
                        for (UsdShadeInput ci : node.GetInputs()) {
                            if (hasConnection(ci)) {
                                if (haveConn) return false;
                                connIn = ci;
                                haveConn = true;
                            } else {
                                const float d[3] = {0, 0, 0};
                                if (!evalConstVec3(ci, c, d)) return false;
                            }
                        }
                        if (!haveConn) return false;
                        float nS[3], nO[3];
                        if (op == "multiply") {
                            for (int k = 0; k < 3; ++k) {
                                nS[k] = curS[k] * c[k];
                                nO[k] = curO[k];
                            }
                        } else if (op == "add") {
                            for (int k = 0; k < 3; ++k) {
                                nS[k] = curS[k];
                                nO[k] = curS[k] * c[k] + curO[k];
                            }
                        } else {
                            const std::string cn =
                                lowerCopy(connIn.GetBaseName().GetString());
                            const bool second =
                                cn.find("2") != std::string::npos ||
                                cn == "b" || cn == "y" ||
                                cn.find("second") != std::string::npos;
                            for (int k = 0; k < 3; ++k) {
                                const float st = second ? -1.f : 1.f;
                                const float ot = second ? c[k] : -c[k];
                                nS[k] = curS[k] * st;
                                nO[k] = curS[k] * ot + curO[k];
                            }
                        }
                        for (int k = 0; k < 3; ++k) {
                            curS[k] = nS[k];
                            curO[k] = nO[k];
                        }
                        cur = connIn;
                        continue;
                    }
                    if (shaderHasTok(toks, "convert") ||
                        shaderHasTok(toks, "dot")) {
                        UsdShadeInput ci = node.GetInput(TfToken("in"));
                        if (!ci) ci = node.GetInput(TfToken("in1"));
                        if (!ci || !hasConnection(ci)) return false;
                        cur = ci;
                        continue;
                    }
                    return false;
                }
                return false;
            };
            std::function<int(UsdShadeInput, ExprGraph&, int, int)> resolveExpr;
            resolveExpr = [&](UsdShadeInput in, ExprGraph& g, int want,
                              int depth) -> int {
                if (!in || depth > 32) return -1;
                UsdShadeShader src;
                TfToken outName;
                if (!connectedShader(in, src, outName)) {
                    const float zero4[4] = {0.f, 0.f, 0.f, 0.f};
                    float v[4] = {0.f, 0.f, 0.f, 0.f};
                    if (!readVec4(in, zero4, v)) return -1;
                    const int k = (want != 0) ? want : kExprColor;
                    return g.addConst(v, k);
                }
                TfToken id;
                if (!src.GetIdAttr().Get(&id)) return -1;
                const std::string rawId = id.GetString();
                const std::string idl = lowerCopy(rawId);
                const std::vector<std::string> toks = shaderTokens(rawId);
                const std::string n = outName.GetString();
                UsdShadeInput fileInput = src.GetInput(TfToken("file"));
                const bool isTextureNode =
                    id == TfToken("UsdUVTexture") ||
                    ((idl.find("image") != std::string::npos ||
                      shaderHasTok(toks, "texture")) && (bool)fileInput);
                if (isTextureNode) {
                    UsdShadeInput file = fileInput;
                    if (!file) return -1;
                    VtValue v;
                    if (!file.Get(&v, tc) || !v.IsHolding<SdfAssetPath>())
                        return -1;
                    const SdfAssetPath& a = v.UncheckedGet<SdfAssetPath>();
                    std::string p = a.GetResolvedPath();
                    if (p.empty()) p = a.GetAssetPath();
                    const std::string path = resolveAsset(p, baseDir);
                    if (path.empty()) return -1;
                    ExprNode tn;
                    tn.type = "tex";
                    tn.kind = kExprColor;
                    tn.path = path;
                    // Resolve the st chain (PrimvarReader_float2 / texcoord +
                    // optional UsdTransform2d), same rules as the legacy
                    // resolver; NodeGraph indirection is followed too.
                    double xf[6] = {1, 0, 0, 0, 1, 0};
                    bool hasXf = false;
                    std::string set;
                    UsdShadeInput stIn = src.GetInput(TfToken("st"));
                    if (!stIn) stIn = src.GetInput(TfToken("texcoord"));
                    if (!stIn) stIn = src.GetInput(TfToken("uv"));
                    UsdShadeShader node;
                    TfToken nOut;
                    bool haveSrc = connectedShader(stIn, node, nOut);
                    for (int hop = 0; hop < 6 && haveSrc; ++hop) {
                        TfToken nid;
                        if (!node.GetIdAttr().Get(&nid)) break;
                        const std::string nRaw = nid.GetString();
                        const std::string nLow = lowerCopy(nRaw);
                        if (nid == TfToken("UsdTransform2d")) {
                            double rot = 0.0;
                            GfVec2f sc(1.0f, 1.0f);
                            GfVec2f tr(0.0f, 0.0f);
                            VtValue vv;
                            UsdShadeInput oi = node.GetInput(TfToken("rotation"));
                            if (oi && oi.Get(&vv, tc)) numFromValue(vv, rot);
                            oi = node.GetInput(TfToken("scale"));
                            if (oi && oi.Get(&vv, tc) && vv.IsHolding<GfVec2f>())
                                sc = vv.UncheckedGet<GfVec2f>();
                            oi = node.GetInput(TfToken("translation"));
                            if (oi && oi.Get(&vv, tc) && vv.IsHolding<GfVec2f>())
                                tr = vv.UncheckedGet<GfVec2f>();
                            const double r =
                                rot * 3.14159265358979323846 / 180.0;
                            const double ca = std::cos(r), sa = std::sin(r);
                            xf[0] = ca * (double)sc[0];
                            xf[1] = -sa * (double)sc[1];
                            xf[2] = (double)tr[0];
                            xf[3] = sa * (double)sc[0];
                            xf[4] = ca * (double)sc[1];
                            xf[5] = (double)tr[1];
                            hasXf = true;
                            UsdShadeInput inner = node.GetInput(TfToken("in"));
                            haveSrc = inner && connectedShader(inner, node, nOut);
                            continue;
                        }
                        if (nLow.find("primvarreader") != std::string::npos) {
                            std::string vn;
                            if (readStringInput(node.GetInput(TfToken("varname")), vn) &&
                                !vn.empty())
                                set = vn;
                        } else if (shaderHasTok(shaderTokens(nRaw), "texcoord")) {
                            std::string vn;
                            if (readStringInput(node.GetInput(TfToken("varname")), vn) &&
                                !vn.empty())
                                set = vn;
                        }
                        break;
                    }
                    if (!set.empty()) tn.uvSet = set;
                    if (hasXf) {
                        tn.hasUvXf = true;
                        for (int i = 0; i < 6; ++i)
                            tn.uvXf[i] = (float)xf[i];
                    }
                    static const float one4[4] = {1.f, 1.f, 1.f, 1.f};
                    static const float zero4[4] = {0.f, 0.f, 0.f, 0.f};
                    readVec4(src.GetInput(TfToken("scale")), one4, tn.scale);
                    readVec4(src.GetInput(TfToken("bias")), zero4, tn.bias);
                    auto readWrap = [&](const char* name) -> std::string {
                        UsdShadeInput wi = src.GetInput(TfToken(name));
                        if (!wi) return std::string();
                        std::string w;
                        if (!readStringInput(wi, w)) return std::string();
                        w = lowerCopy(w);
                        if (w == "repeat" || w == "useMetadata" || w.empty() ||
                            w == "periodic")
                            return std::string();
                        if (w == "constant") return "black";
                        return w;
                    };
                    tn.wrapS = readWrap("wrapS");
                    if (tn.wrapS.empty()) tn.wrapS = readWrap("uaddressmode");
                    tn.wrapT = readWrap("wrapT");
                    if (tn.wrapT.empty()) tn.wrapT = readWrap("vaddressmode");
                    const int ti = g.add(tn);
                    const std::string nl = lowerCopy(n);
                    int ch = -1;
                    const bool floatImage =
                        shaderHasTok(toks, "float") &&
                        !shaderIdLooksColor(rawId);
                    if (nl != "rgb" && nl != "rgba" && nl != "out" &&
                        nl != "color" && nl != "vector") {
                        ch = componentIndex(n);
                        if (ch < 0 && floatImage) ch = 0;
                    } else if (nl == "out" && floatImage) {
                        ch = 0;
                    }
                    if (ch >= 0 && ch < 4) {
                        ExprNode cn;
                        cn.type = "channel";
                        cn.kind = kExprFloat;
                        cn.channel = ch;
                        cn.inputs.push_back(ti);
                        return g.add(cn);
                    }
                    return ti;
                }
                int procDims = 2;
                const std::string procKind =
                    shaderProcKindFromId(rawId, &procDims);
                if (!procKind.empty()) {
                    ExprNode pn;
                    pn.type = "proc";
                    pn.proc = procKind;
                    pn.dims = procDims;
                    const bool idColor = shaderIdLooksColor(rawId);
                    const bool floatId = shaderHasTok(toks, "float") ||
                                         shaderHasTok(toks, "float1");
                    int kind = want;
                    if (idColor) kind = kExprColor;
                    else if (floatId) kind = kExprFloat;
                    else if (kind == 0) kind = kExprFloat;
                    pn.kind = kind;
                    auto readP = [&](const char* name, float dflt) -> float {
                        UsdShadeInput vi = src.GetInput(TfToken(name));
                        if (!vi) return dflt;
                        float v[4] = {dflt, dflt, dflt, dflt};
                        if (!evalConst(vi, v, 0)) return dflt;
                        return v[0];
                    };
                    const bool rampLike =
                        procKind == "ramp_lr" || procKind == "ramp_tb" ||
                        procKind == "ramp_4" || procKind == "split_lr" ||
                        procKind == "split_tb";
                    const bool shapeSimple =
                        procKind == "line" || procKind == "circle" ||
                        procKind == "cloverleaf" || procKind == "hexagon";
                    const bool shapeTiled =
                        procKind == "grid" || procKind == "crosshatch" ||
                        procKind == "tiledcircles" ||
                        procKind == "tiledcloverleafs" ||
                        procKind == "tiledhexagons";
                    const bool uvBased = procKind == "checker" || rampLike ||
                                         shapeSimple || shapeTiled ||
                                         procKind == "noise" ||
                                         procKind == "fractal" ||
                                         procKind == "cell" ||
                                         procKind == "worley" ||
                                         procKind == "unifiednoise" ||
                                         procKind == "flake";
                    float uvXf[6] = {1, 0, 0, 0, 1, 0};
                    if (uvBased && procDims == 2) {
                        UsdShadeInput ti = src.GetInput(TfToken("texcoord"));
                        if (!ti && (rampLike || shapeSimple || shapeTiled))
                            ti = src.GetInput(TfToken("st"));
                        std::string set;
                        if (!traceUvCoord(ti, set, uvXf)) return -1;
                        pn.coord = "uv";
                        pn.uvSet = set;
                    } else if (uvBased) {
                        UsdShadeInput pi = src.GetInput(TfToken("position"));
                        float sc[3] = {1, 1, 1}, off[3] = {0, 0, 0};
                        if (!traceObjectCoord(pi, sc, off)) return -1;
                        pn.coord = "object";
                        for (int k = 0; k < 3; ++k) {
                            pn.coordScale[k] = sc[k];
                            pn.coordOffset[k] = off[k];
                        }
                    }
                    auto storeXf = [&](const float xf[6]) {
                        const bool ident = xf[0] == 1.f && xf[1] == 0.f &&
                                           xf[2] == 0.f && xf[3] == 0.f &&
                                           xf[4] == 1.f && xf[5] == 0.f;
                        if (ident) return;
                        pn.hasUvXf = true;
                        for (int i = 0; i < 6; ++i)
                            pn.uvXf[i] = xf[i];
                    };
                    if (procKind == "unifiednoise") {
                        storeXf(uvXf);
                        pn.kind = kExprFloat;
                        auto readV = [&](const char* nm, float dx, float dy,
                                         float dz) {
                            float out[3] = {dx, dy, dz};
                            UsdShadeInput vi = src.GetInput(TfToken(nm));
                            if (vi) {
                                if (procDims == 3) {
                                    const float d[3] = {dx, dy, dz};
                                    evalConstVec3(vi, out, d);
                                } else {
                                    const float d2[2] = {dx, dy};
                                    float o2[2] = {dx, dy};
                                    evalConstVec2(vi, o2, d2);
                                    out[0] = o2[0];
                                    out[1] = o2[1];
                                    out[2] = 0.f;
                                }
                            }
                            pn.vparams[nm] = {out[0], out[1], out[2], 0.f};
                        };
                        const float fd = 1.f;
                        readV("freq", fd, fd, procDims == 3 ? fd : 0.f);
                        readV("offset", 0.f, 0.f, 0.f);
                        pn.params["type"] = readP("type", 0.f);
                        pn.params["style"] = readP("style", 0.f);
                        pn.params["jitter"] = readP("jitter", 1.f);
                        pn.params["octaves"] = readP("octaves", 3.f);
                        pn.params["lacunarity"] = readP("lacunarity", 2.f);
                        pn.params["diminish"] = readP("diminish", 0.5f);
                        pn.params["outmin"] = readP("outmin", 0.f);
                        pn.params["outmax"] = readP("outmax", 1.f);
                        UsdShadeInput ci =
                            src.GetInput(TfToken("clampoutput"));
                        float cl = 1.f;
                        if (ci) {
                            VtValue vv;
                            if (ci.Get(&vv, tc) && vv.IsHolding<bool>())
                                cl = vv.UncheckedGet<bool>() ? 1.f : 0.f;
                            else {
                                float cv[4] = {1, 1, 1, 1};
                                if (evalConst(ci, cv, 0))
                                    cl = cv[0] != 0.f ? 1.f : 0.f;
                            }
                        }
                        pn.params["clampoutput"] = cl;
                        return g.add(pn);
                    }
                    if (procKind == "flake") {
                        storeXf(uvXf);
                        const std::string po = lowerCopy(outName.GetString());
                        pn.procOut = po.empty()
                                         ? (shaderIdLooksColor(rawId)
                                                ? "flakenormal" : "presence")
                                         : po;
                        const bool normalOut =
                            pn.procOut == "flakenormal" ||
                            pn.procOut.find("normal") != std::string::npos;
                        pn.kind = normalOut ? kExprColor : kExprFloat;
                        pn.params["size"] = readP("size", 0.01f);
                        pn.params["roughness"] = readP("roughness", 0.1f);
                        pn.params["coverage"] = readP("coverage", 0.5f);
                        return g.add(pn);
                    }
                    if (procKind == "noise" || procKind == "fractal" ||
                        procKind == "cell" || procKind == "worley") {
                        storeXf(uvXf);
                        if (procKind == "noise" || procKind == "fractal") {
                            pn.params["amplitude"] = readP("amplitude", 1.f);
                            pn.params["pivot"] = readP("pivot", 0.f);
                            float av[3] = {pn.params["amplitude"],
                                           pn.params["amplitude"],
                                           pn.params["amplitude"]};
                            UsdShadeInput ai = src.GetInput(TfToken("amplitude"));
                            if (ai) {
                                const float d3[3] = {1.f, 1.f, 1.f};
                                evalConstVec3(ai, av, d3);
                            }
                            pn.vparams["amplitude"] = {av[0], av[1], av[2], 0.f};
                        }
                        if (procKind == "fractal") {
                            pn.params["octaves"] = readP("octaves", 3.f);
                            pn.params["lacunarity"] = readP("lacunarity", 2.f);
                            pn.params["diminish"] = readP("diminish", 0.5f);
                        }
                        if (procKind == "worley") {
                            pn.params["jitter"] = readP("jitter", 1.f);
                            pn.params["style"] = readP("style", 0.f);
                        }
                        return g.add(pn);
                    }
                    if (procKind == "checker") {
                        float tiling[2] = {8, 8}, offs[2] = {0, 0};
                        const float dT[2] = {8, 8}, dO[2] = {0, 0};
                        evalConstVec2(src.GetInput(TfToken("uvtiling")),
                                      tiling, dT);
                        evalConstVec2(src.GetInput(TfToken("uvoffset")),
                                      offs, dO);
                        const Aff2 base = {uvXf[0], uvXf[1], uvXf[2],
                                           uvXf[3], uvXf[4], uvXf[5]};
                        // MaterialX checkerboard: uv = texcoord * uvtiling - uvoffset
                        const Aff2 chk = affCompose(
                            affTranslate(-offs[0], -offs[1]),
                            affScale(tiling[0], tiling[1]));
                        const Aff2 res = affCompose(chk, base);
                        const float rf[6] = {res[0], res[1], res[2],
                                             res[3], res[4], res[5]};
                        storeXf(rf);
                        const float white[4] = {1.f, 1.f, 1.f, 1.f};
                        const float black[4] = {0.f, 0.f, 0.f, 0.f};
                        UsdShadeInput c1 = src.GetInput(TfToken("color1"));
                        int i1 = c1 ? resolveExpr(c1, g, kExprColor, depth + 1)
                                    : -1;
                        if (i1 < 0) i1 = g.addConst(white, kExprColor);
                        UsdShadeInput c2 = src.GetInput(TfToken("color2"));
                        int i2 = c2 ? resolveExpr(c2, g, kExprColor, depth + 1)
                                    : -1;
                        if (i2 < 0) i2 = g.addConst(black, kExprColor);
                        pn.inputs = {i1, i2};
                        return g.add(pn);
                    }
                    if (shapeSimple || shapeTiled) {
                        auto readBp = [&](const char* nm, float dflt) -> float {
                            UsdShadeInput vi = src.GetInput(TfToken(nm));
                            if (!vi) return dflt;
                            VtValue vv;
                            if (vi.Get(&vv, tc)) {
                                if (vv.IsHolding<bool>())
                                    return vv.UncheckedGet<bool>() ? 1.f : 0.f;
                                double d = 0.0;
                                if (numFromValue(vv, d))
                                    return d != 0.0 ? 1.f : 0.f;
                            }
                            float v[4] = {dflt, dflt, dflt, dflt};
                            if (evalConst(vi, v, 0))
                                return v[0] != 0.f ? 1.f : 0.f;
                            return dflt;
                        };
                        auto readV2p = [&](const char* nm, float dx,
                                           float dy, const char* key) {
                            float out[2] = {dx, dy};
                            const float dflt[2] = {dx, dy};
                            UsdShadeInput vi = src.GetInput(TfToken(nm));
                            if (vi) evalConstVec2(vi, out, dflt);
                            pn.vparams[key] = {out[0], out[1], 0.f, 0.f};
                        };
                        if (shapeTiled) {
                            float tiling[2] = {1, 1}, offs[2] = {0, 0};
                            const float dT[2] = {1, 1}, dO[2] = {0, 0};
                            evalConstVec2(src.GetInput(TfToken("uvtiling")),
                                          tiling, dT);
                            evalConstVec2(src.GetInput(TfToken("uvoffset")),
                                          offs, dO);
                            const Aff2 base = {uvXf[0], uvXf[1], uvXf[2],
                                               uvXf[3], uvXf[4], uvXf[5]};
                            // MaterialX shape nodes: uv = texcoord * uvtiling - uvoffset
                            const Aff2 tf = affCompose(
                                affTranslate(-offs[0], -offs[1]),
                                affScale(tiling[0], tiling[1]));
                            const Aff2 res = affCompose(tf, base);
                            const float rf[6] = {res[0], res[1], res[2],
                                                 res[3], res[4], res[5]};
                            storeXf(rf);
                        } else {
                            storeXf(uvXf);
                        }
                        if (procKind == "line") {
                            readV2p("center", 0.f, 0.f, "center");
                            readV2p("point1", 0.25f, 0.25f, "point1");
                            readV2p("point2", 0.75f, 0.75f, "point2");
                            pn.params["radius"] = readP("radius", 0.1f);
                        } else if (procKind == "circle" ||
                                   procKind == "cloverleaf" ||
                                   procKind == "hexagon") {
                            readV2p("center", 0.f, 0.f, "center");
                            pn.params["radius"] = readP("radius", 0.5f);
                        } else if (procKind == "grid" ||
                                   procKind == "crosshatch") {
                            pn.params["thickness"] =
                                readP("thickness", 0.05f);
                            pn.params["staggered"] =
                                readBp("staggered", 0.f);
                        } else {
                            pn.params["size"] = readP("size", 0.5f);
                            pn.params["staggered"] =
                                readBp("staggered", 0.f);
                        }
                        return g.add(pn);
                    }
                    if (rampLike) {
                        storeXf(uvXf);
                        auto valIdx = [&](const char* nm) -> int {
                            UsdShadeInput vi = src.GetInput(TfToken(nm));
                            if (vi) {
                                const int r =
                                    resolveExpr(vi, g, kind, depth + 1);
                                if (r >= 0) return r;
                            }
                            const float z[4] = {0.f, 0.f, 0.f, 0.f};
                            return g.addConst(z, kind);
                        };
                        if (procKind == "ramp_lr") {
                            pn.inputs = {valIdx("valuel"), valIdx("valuer")};
                        } else if (procKind == "ramp_tb" ||
                                   procKind == "split_tb") {
                            // canonical order [bottom, top]
                            pn.inputs = {valIdx("valueb"), valIdx("valuet")};
                        } else if (procKind == "ramp_4") {
                            pn.inputs = {valIdx("valuetl"), valIdx("valuetr"),
                                         valIdx("valuebl"), valIdx("valuebr")};
                        } else {  // split_lr
                            pn.inputs = {valIdx("valuel"), valIdx("valuer")};
                        }
                        if (procKind == "split_lr" || procKind == "split_tb")
                            pn.params["center"] = readP("center", 0.5f);
                        return g.add(pn);
                    }
                    return -1;
                }
                const bool isPrimvarNode =
                    idl.find("primvarreader") != std::string::npos ||
                    idl.find("geompropvalue") != std::string::npos ||
                    shaderHasTok(toks, "vertexcolor");
                if (isPrimvarNode) {
                    std::string varName;
                    if (!readStringInput(src.GetInput(TfToken("varname")), varName))
                        readStringInput(src.GetInput(TfToken("geomprop")), varName);
                    if (varName.empty() && shaderHasTok(toks, "vertexcolor"))
                        varName = "displayColor";
                    if (varName.empty()) return -1;
                    const int comps = tokenComps(toks);
                    if (comps != 1 && comps != 3) return -1;
                    ExprNode pn;
                    pn.type = "primvar";
                    pn.kind = (comps == 1) ? kExprFloat : kExprColor;
                    pn.name = varName;
                    return g.add(pn);
                }
                if (shaderHasTok(toks, "constant")) {
                    float v[4] = {0.f, 0.f, 0.f, 0.f};
                    UsdShadeInput vi = src.GetInput(TfToken("value"));
                    const float zero4[4] = {0.f, 0.f, 0.f, 0.f};
                    if (!vi || !readVec4(vi, zero4, v)) return -1;
                    int k = (want != 0) ? want
                            : (shaderIdLooksColor(rawId) ? kExprColor
                                                         : kExprFloat);
                    return g.addConst(v, k);
                }
                if (shaderHasTok(toks, "convert")) {
                    UsdShadeInput ci = src.GetInput(TfToken("in"));
                    if (!ci) ci = src.GetInput(TfToken("in1"));
                    if (!ci) return -1;
                    return resolveExpr(ci, g, want, depth + 1);
                }
                if (idl.find("separate") != std::string::npos) {
                    UsdShadeInput si = src.GetInput(TfToken("in"));
                    if (!si) si = src.GetInput(TfToken("in1"));
                    if (!si) si = src.GetInput(TfToken("color"));
                    if (!si) si = src.GetInput(TfToken("vector"));
                    if (!si) {
                        for (UsdShadeInput ci : src.GetInputs()) {
                            if (hasConnection(ci)) { si = ci; break; }
                        }
                    }
                    const int sub = resolveExpr(si, g, 0, depth + 1);
                    if (sub < 0) return -1;
                    const int k = componentIndex(n);
                    if (k < 0) return sub;
                    if (g.nodes[(std::size_t)sub].kind == kExprFloat)
                        return sub;
                    ExprNode cn;
                    cn.type = "channel";
                    cn.kind = kExprFloat;
                    cn.channel = k;
                    cn.inputs.push_back(sub);
                    return g.add(cn);
                }
                if (shaderHasTok(toks, "swizzle")) {
                    UsdShadeInput si = src.GetInput(TfToken("in"));
                    if (!si) si = src.GetInput(TfToken("in1"));
                    const int sub = resolveExpr(si, g, kExprColor, depth + 1);
                    if (sub < 0) return -1;
                    std::string sw;
                    readStringInput(src.GetInput(TfToken("swizzle")), sw);
                    if (sw.empty())
                        readStringInput(src.GetInput(TfToken("channels")), sw);
                    std::vector<int> chs;
                    for (char c : sw) {
                        const int k = componentIndex(std::string(1, c));
                        if (k >= 0 && k < 4) chs.push_back(k);
                    }
                    if (chs.size() == 1) {
                        ExprNode cn;
                        cn.type = "channel";
                        cn.kind = kExprFloat;
                        cn.channel = chs[0];
                        cn.inputs.push_back(sub);
                        return g.add(cn);
                    }
                    if (chs.empty()) return sub;
                    ExprNode cb;
                    cb.type = "combine";
                    cb.kind = kExprColor;
                    for (int k = 0; k < 3; ++k) {
                        const int srcCh = (k < (int)chs.size()) ? chs[(std::size_t)k] : -1;
                        int e = -1;
                        if (srcCh >= 0) {
                            ExprNode cn;
                            cn.type = "channel";
                            cn.kind = kExprFloat;
                            cn.channel = srcCh;
                            cn.inputs.push_back(sub);
                            e = g.add(cn);
                        } else {
                            const float z[4] = {0.f, 0.f, 0.f, 0.f};
                            e = g.addConst(z, kExprFloat);
                        }
                        cb.inputs.push_back(e);
                    }
                    return g.add(cb);
                }
                if (idl.find("combine") != std::string::npos) {
                    UsdShadeInput comp[3];
                    for (UsdShadeInput ci : src.GetInputs()) {
                        const int k =
                            componentIndex(ci.GetBaseName().GetString());
                        if (k >= 0 && k < 3) comp[k] = ci;
                    }
                    ExprNode cn;
                    cn.type = "combine";
                    cn.kind = kExprColor;
                    const float zero4[4] = {0.f, 0.f, 0.f, 0.f};
                    for (int k = 0; k < 3; ++k) {
                        int e = -1;
                        if (comp[k]) {
                            if (hasConnection(comp[k])) {
                                e = resolveExpr(comp[k], g, kExprFloat,
                                                depth + 1);
                            } else {
                                float v[4] = {0.f, 0.f, 0.f, 0.f};
                                if (readVec4(comp[k], zero4, v))
                                    e = g.addConst(v, kExprFloat);
                            }
                        }
                        if (e < 0) {
                            float z[4] = {0.f, 0.f, 0.f, 0.f};
                            e = g.addConst(z, kExprFloat);
                        }
                        cn.inputs.push_back(e);
                    }
                    return g.add(cn);
                }
                std::string op = shaderOpFromId(rawId);
                if (op.empty()) return -1;
                const bool idColor = shaderIdLooksColor(rawId);
                const bool floatVariant = shaderHasTok(toks, "float") ||
                                          shaderHasTok(toks, "float1");
                int outKind = want;
                if (op == "luminance" || op == "dot" || op == "length" ||
                    op == "distance")
                    outKind = kExprFloat;
                else if (op == "normalize" || op == "cross")
                    outKind = idColor ? kExprColor : kExprFloat;
                else if (outKind == 0)
                    outKind = (idColor || !floatVariant) ? kExprColor
                                                         : kExprFloat;
                int opInKind = outKind;
                if (op == "luminance" || op == "dot" || op == "length" ||
                    op == "distance" || op == "normalize" || op == "cross")
                    opInKind = (idColor || !floatVariant) ? kExprColor
                                                          : kExprFloat;
                if (op == "saturate") op = "clamp";
                struct GOperand { std::string name; int expr; };
                std::vector<GOperand> ops;
                const float zero4[4] = {0.f, 0.f, 0.f, 0.f};
                for (UsdShadeInput ci : src.GetInputs()) {
                    const std::string nm = ci.GetBaseName().GetString();
                    const std::string nml = lowerCopy(nm);
                    const bool isFactor =
                        nml.find("fac") != std::string::npos ||
                        nml == "mix" || nml == "alpha" || nml == "t" ||
                        nml == "factor" || nml == "f";
                    int opWant = opInKind;
                    if (op == "mix" && isFactor) opWant = kExprFloat;
                    int e = -1;
                    if (hasConnection(ci)) {
                        e = resolveExpr(ci, g, opWant, depth + 1);
                    } else {
                        float v[4] = {0.f, 0.f, 0.f, 0.f};
                        if (readVec4(ci, zero4, v))
                            e = g.addConst(v, opWant);
                    }
                    if (e < 0) continue;
                    GOperand go;
                    go.name = nm;
                    go.expr = e;
                    ops.push_back(go);
                }
                std::vector<std::string> names;
                for (const GOperand& o : ops) names.push_back(o.name);
                const std::vector<int> order = shaderOrderArgs(op, names);
                std::vector<int> ins;
                for (int idx : order) {
                    if (idx >= 0 && idx < (int)ops.size())
                        ins.push_back(ops[(std::size_t)idx].expr);
                }
                // Optional bounds fall back to the MaterialX defaults
                // (clamp/saturate: 0..1).
                auto addDef = [&](float value) {
                    const float v4[4] = {value, value, value, value};
                    ins.push_back(g.addConst(v4, outKind));
                };
                if (op == "clamp") {
                    if (ins.empty()) return -1;
                    if (ins.size() < 2) addDef(0.f);
                    if (ins.size() < 3) addDef(1.f);
                    if (ins.size() > 3) ins.resize(3);
                }
                if (op == "smoothstep" || op == "remap" || op == "mix" ||
                    op == "multiply_add") {
                    const std::size_t need = (op == "mix" || op == "multiply_add")
                                                 ? 3 : (op == "remap" ? 5 : 3);
                    if (ins.size() < need) return -1;
                }
                if (ins.empty()) return -1;
                if ((op == "luminance" || op == "normalize" || op == "abs" ||
                     op == "sqrt" || op == "exp" || op == "log" ||
                     op == "sin" || op == "cos" || op == "tan" ||
                     op == "asin" || op == "acos" || op == "atan" ||
                     op == "floor" || op == "ceil" || op == "round" ||
                     op == "fract" || op == "trunc" || op == "sign" ||
                     op == "invert" || op == "negate" || op == "length") &&
                    ins.size() != 1)
                    return -1;
                ExprNode on;
                on.type = "op";
                on.kind = outKind;
                on.op = op;
                on.inputs = ins;
                return g.add(on);
            };

            struct TexRef {
                std::string path;
                int channel = -1;   // scalar output: texture channel (-1 = color)
                // color output: texture channel feeding each RGB[A] component
                // through any Separate/Combine rewiring (-1 = constant).
                int comp[4] = {-1, -1, -1, -1};
                std::string uvSet;
                json uvXf;
                float scale[4] = {1.f, 1.f, 1.f, 1.f};
                float bias[4] = {0.f, 0.f, 0.f, 0.f};
                std::string wrapS;
                std::string wrapT;
            };
            std::function<bool(UsdShadeInput, TexRef&, int)> resolveTex;
            resolveTex = [&](UsdShadeInput in, TexRef& out, int depth) -> bool {
                if (depth > 16) return false;
                UsdShadeShader src;
                TfToken outName;
                if (!connectedShader(in, src, outName)) return false;
                TfToken id;
                if (!src.GetIdAttr().Get(&id)) return false;
                const std::string n = outName.GetString();
                if (id == TfToken("UsdUVTexture")) {
                    UsdShadeInput file = src.GetInput(TfToken("file"));
                    if (!file) return false;
                    VtValue v;
                    if (!file.Get(&v, tc) || !v.IsHolding<SdfAssetPath>())
                        return false;
                    const SdfAssetPath& a = v.UncheckedGet<SdfAssetPath>();
                    std::string p = a.GetResolvedPath();
                    if (p.empty()) p = a.GetAssetPath();
                    out.path = resolveAsset(p, baseDir);
                    const std::string nl = lowerCopy(n);
                    out.channel = (nl == "r" || nl == "red") ? 0
                                : (nl == "g" || nl == "green") ? 1
                                : (nl == "b" || nl == "blue") ? 2
                                : (nl == "a" || nl == "alpha") ? 3 : -1;
                    if (out.channel < 0) {
                        out.comp[0] = 0;
                        out.comp[1] = 1;
                        out.comp[2] = 2;
                        out.comp[3] = (nl == "rgba") ? 3 : -1;
                    }
                    if (!out.path.empty()) {
                        // Resolve the `st` chain: PrimvarReader_float2 (UV set)
                        // and an optional UsdTransform2d (scale -> rotate ->
                        // translate).
                        double xf[6] = {1, 0, 0, 0, 1, 0};
                        bool hasXf = false;
                        std::string set;
                        UsdShadeInput stIn = src.GetInput(TfToken("st"));
                        UsdShadeConnectableAPI cs;
                        TfToken cn;
                        UsdShadeAttributeType ct;
                        bool haveSrc = stIn &&
                            stIn.GetConnectedSource(&cs, &cn, &ct) && (bool)cs;
                        for (int hop = 0; hop < 4 && haveSrc; ++hop) {
                            UsdShadeShader node(cs.GetPrim());
                            if (!node) break;
                            TfToken nid;
                            if (!node.GetIdAttr().Get(&nid)) break;
                            if (nid == TfToken("UsdTransform2d")) {
                                double rot = 0.0;
                                GfVec2f sc(1.0f, 1.0f);
                                GfVec2f tr(0.0f, 0.0f);
                                VtValue vv;
                                UsdShadeInput oi = node.GetInput(TfToken("rotation"));
                                if (oi && oi.Get(&vv, tc)) numFromValue(vv, rot);
                                oi = node.GetInput(TfToken("scale"));
                                if (oi && oi.Get(&vv, tc) && vv.IsHolding<GfVec2f>())
                                    sc = vv.UncheckedGet<GfVec2f>();
                                oi = node.GetInput(TfToken("translation"));
                                if (oi && oi.Get(&vv, tc) && vv.IsHolding<GfVec2f>())
                                    tr = vv.UncheckedGet<GfVec2f>();
                                const double r = rot * 3.14159265358979323846 / 180.0;
                                const double ca = std::cos(r), sa = std::sin(r);
                                // row-vector: u' = a*u + b*v + c, v' = d*u + e*v + f
                                xf[0] = ca * (double)sc[0];
                                xf[1] = -sa * (double)sc[1];
                                xf[2] = (double)tr[0];
                                xf[3] = sa * (double)sc[0];
                                xf[4] = ca * (double)sc[1];
                                xf[5] = (double)tr[1];
                                hasXf = true;
                                UsdShadeInput inner = node.GetInput(TfToken("in"));
                                haveSrc = inner &&
                                    inner.GetConnectedSource(&cs, &cn, &ct) && (bool)cs;
                                continue;
                            }
                            if (nid == TfToken("UsdPrimvarReader_float2")) {
                                UsdShadeInput vi = node.GetInput(TfToken("varname"));
                                VtValue vv;
                                if (vi && vi.Get(&vv, tc)) {
                                    if (vv.IsHolding<std::string>())
                                        set = vv.UncheckedGet<std::string>();
                                    else if (vv.IsHolding<TfToken>())
                                        set = vv.UncheckedGet<TfToken>().GetString();
                                }
                            }
                            break;
                        }
                        if (!set.empty()) out.uvSet = set;
                        if (hasXf) {
                            out.uvXf = json::array({xf[0], xf[1], xf[2],
                                                    xf[3], xf[4], xf[5]});
                        }
                    }
                    // UsdUVTexture scale/bias (float4, also tolerate float3 /
                    // scalar) and wrap modes. Repeat / useMetadata are the
                    // engine default and are left empty.
                    static const float one4[4] = {1.f, 1.f, 1.f, 1.f};
                    static const float zero4[4] = {0.f, 0.f, 0.f, 0.f};
                    readVec4(src.GetInput(TfToken("scale")), one4, out.scale);
                    readVec4(src.GetInput(TfToken("bias")), zero4, out.bias);
                    auto readWrap = [&](const char* name) -> std::string {
                        UsdShadeInput wi = src.GetInput(TfToken(name));
                        if (!wi) return std::string();
                        VtValue vv;
                        if (!wi.Get(&vv, tc)) return std::string();
                        std::string w;
                        if (vv.IsHolding<TfToken>())
                            w = vv.UncheckedGet<TfToken>().GetString();
                        else if (vv.IsHolding<std::string>())
                            w = vv.UncheckedGet<std::string>();
                        else
                            return std::string();
                        w = lowerCopy(w);
                        if (w == "repeat" || w == "useMetadata" || w.empty())
                            return std::string();
                        return w;
                    };
                    out.wrapS = readWrap("wrapS");
                    out.wrapT = readWrap("wrapT");
                    return !out.path.empty();
                }
                const std::string idl = lowerCopy(id.GetString());
                if (idl.find("separate") != std::string::npos) {
                    UsdShadeInput si = src.GetInput(TfToken("in"));
                    if (!si) si = src.GetInput(TfToken("in1"));
                    if (!si) si = src.GetInput(TfToken("color"));
                    if (!si) si = src.GetInput(TfToken("vector"));
                    if (!si) {
                        for (UsdShadeInput ci : src.GetInputs()) {
                            if (hasConnection(ci)) { si = ci; break; }
                        }
                    }
                    TexRef sub;
                    if (!resolveTex(si, sub, depth + 1)) return false;
                    const int k = componentIndex(n);
                    TexRef res = sub;
                    if (k >= 0) {
                        if (sub.channel >= 0) {
                            res.channel = sub.channel;  // scalar passthrough
                        } else {
                            res.channel = (k < 4) ? sub.comp[k] : -1;
                        }
                        if (res.channel < 0) return false;  // constant component
                    }
                    out = res;
                    return true;
                }
                if (idl.find("combine") != std::string::npos) {
                    TexRef merged;
                    bool have = false;
                    for (UsdShadeInput ci : src.GetInputs()) {
                        if (!hasConnection(ci)) continue;
                        TexRef sub;
                        if (!resolveTex(ci, sub, depth + 1)) return false;
                        if (!have) {
                            merged = sub;
                            merged.channel = -1;
                            for (int i = 0; i < 4; ++i) merged.comp[i] = -1;
                            have = true;
                        } else if (sub.path != merged.path ||
                                   sub.uvSet != merged.uvSet ||
                                   sub.uvXf != merged.uvXf) {
                            // A color assembled from several channels of the
                            // same texture is representable; combining
                            // different textures is not (one path per slot).
                            return false;
                        }
                        const int k =
                            componentIndex(ci.GetBaseName().GetString());
                        if (k >= 0 && k < 4) {
                            const int srcCh = (sub.channel >= 0)
                                ? sub.channel : sub.comp[k];
                            if (srcCh >= 0) merged.comp[k] = srcCh;
                        }
                    }
                    if (!have) return false;
                    out = merged;
                    return true;
                }
                return false;
            };
            auto texturePath = [&](UsdShadeInput in, std::string& out, int& channel,
                                   std::string* uvSet = nullptr,
                                   json* uvXf = nullptr,
                                   json* fx = nullptr) -> bool {
                TexRef r;
                if (!resolveTex(in, r, 0)) return false;
                out = r.path;
                channel = r.channel;
                if (uvSet && !r.uvSet.empty()) *uvSet = r.uvSet;
                if (uvXf && !r.uvXf.is_null()) *uvXf = r.uvXf;
                if (fx) {
                    json f = json::object();
                    bool scaleNonDefault = false;
                    bool biasNonZero = false;
                    for (int i = 0; i < 4; ++i) {
                        if (r.scale[i] != 1.f) scaleNonDefault = true;
                        if (r.bias[i] != 0.f) biasNonZero = true;
                    }
                    if (scaleNonDefault)
                        f["scale"] = json::array({r.scale[0], r.scale[1],
                                                  r.scale[2], r.scale[3]});
                    if (biasNonZero)
                        f["bias"] = json::array({r.bias[0], r.bias[1],
                                                 r.bias[2], r.bias[3]});
                    if (!r.wrapS.empty()) f["wrapS"] = r.wrapS;
                    if (!r.wrapT.empty()) f["wrapT"] = r.wrapT;
                    if (!f.empty()) *fx = f;
                }
                return true;
            };
            auto storeFx = [&](const char* prefix, const json& fx) {
                if (!fx.is_object()) return;
                if (fx.contains("scale"))
                    m[std::string(prefix) + "Scale"] = fx["scale"];
                if (fx.contains("bias"))
                    m[std::string(prefix) + "Bias"] = fx["bias"];
                if (fx.contains("wrapS"))
                    m[std::string(prefix) + "WrapS"] = fx["wrapS"];
                if (fx.contains("wrapT"))
                    m[std::string(prefix) + "WrapT"] = fx["wrapT"];
            };
            auto storeUV = [&](const char* prefix, const std::string& set,
                               const json& xf) {
                if (!set.empty() && set != "st")
                    m[std::string(prefix) + "UVSet"] = set;
                if (!xf.is_null())
                    m[std::string(prefix) + "UVTransform"] = xf;
            };
            auto getFloat = [&](const char* name, double& out) -> bool {
                UsdShadeInput in = shader.GetInput(TfToken(name));
                if (!in) return false;
                VtValue v;
                if (!in.Get(&v, tc)) return false;
                return numFromValue(v, out);
            };
            auto getVec3 = [&](const char* name, float out[3]) -> bool {
                UsdShadeInput in = shader.GetInput(TfToken(name));
                if (!in) return false;
                VtValue v;
                if (!in.Get(&v, tc)) return false;
                if (v.IsHolding<GfVec3f>()) {
                    const GfVec3f& c = v.UncheckedGet<GfVec3f>();
                    out[0] = c[0]; out[1] = c[1]; out[2] = c[2];
                    return true;
                }
                return false;
            };
            auto getAsset = [&](const char* name, std::string& out) -> bool {
                UsdShadeInput in = shader.GetInput(TfToken(name));
                if (!in) return false;
                VtValue v;
                if (!in.Get(&v, tc)) return false;
                if (v.IsHolding<SdfAssetPath>()) {
                    const SdfAssetPath& a = v.UncheckedGet<SdfAssetPath>();
                    std::string p = a.GetResolvedPath();
                    if (p.empty()) p = a.GetAssetPath();
                    out = resolveAsset(p, baseDir);
                    return !out.empty();
                }
                return false;
            };

            // Material inputs that resolve to a texture expression graph.
            // Filled per slot when the legacy single-texture resolver cannot
            // represent the network; finalized into `*Graph` JSON below.
            std::map<std::string, ExprGraph> graphSlots;
            auto leafUvJson = [](const ExprNode& n) -> json {
                if (!n.hasUvXf) return json();
                return json::array({n.uvXf[0], n.uvXf[1], n.uvXf[2],
                                    n.uvXf[3], n.uvXf[4], n.uvXf[5]});
            };
            auto buildExprGraph = [&](UsdShadeInput in, int want,
                                      int scalarChannel, ExprGraph& out,
                                      int& firstTexNode) -> bool {
                ExprGraph g;
                int root = resolveExpr(in, g, want, 0);
                root = coerceExpr(g, root, want, scalarChannel);
                if (root < 0) return false;
                g.root = root;
                firstTexNode = -1;
                bool hasSource = false;
                for (std::size_t i = 0; i < g.nodes.size(); ++i) {
                    if (g.nodes[i].type == "tex") {
                        if (firstTexNode < 0) firstTexNode = (int)i;
                        hasSource = true;
                    } else if (g.nodes[i].type == "primvar" ||
                               g.nodes[i].type == "proc") {
                        hasSource = true;
                    }
                }
                // Constant-only networks are folded by the legacy scalar/color
                // resolvers; graphs carry expressions over textures and/or
                // primvar readers.
                if (!hasSource) return false;
                out = std::move(g);
                return true;
            };

            UsdShadeInput diffuse = shader.GetInput(TfToken("diffuseColor"));
            UsdShadeShader diffuseSrc;
            TfToken diffuseOut;
            bool diffuseConnected = hasConnection(diffuse);
            if (diffuseConnected) connectedShader(diffuse, diffuseSrc, diffuseOut);
            bool diffuseHandled = false;
            if (diffuseConnected) {
                TfToken id;
                if (diffuseSrc.GetIdAttr().Get(&id) && id == TfToken("UsdPrimvarReader_float3")) {
                    UsdShadeInput varIn = diffuseSrc.GetInput(TfToken("varname"));
                    VtValue varVal;
                    std::string varName;
                    if (varIn && varIn.Get(&varVal, tc)) {
                        if (varVal.IsHolding<std::string>())
                            varName = varVal.UncheckedGet<std::string>();
                        else if (varVal.IsHolding<TfToken>())
                            varName = varVal.UncheckedGet<TfToken>().GetString();
                    }
                    if (!varName.empty()) {
                        // Any float3 primvar can drive base color (the corpus
                        // uses "displayColor" and "Col"); the mesh entry emits
                        // that primvar's colors as vertex colors.
                        m["baseColorFromVertexColor"] = true;
                        m["baseColorPrimvar"] = varName;
                        m["baseColor"] = json::array({1.0, 1.0, 1.0});
                        diffuseHandled = true;
                    }
                }
                if (!diffuseHandled) {
                    std::string p;
                    int ch = -1;
                    std::string uvSet;
                    json uvXf, fx;
                    if (texturePath(diffuse, p, ch, &uvSet, &uvXf, &fx)) {
                        m["diffuseMapPath"] = p;
                        m["baseColor"] = json::array({1.0, 1.0, 1.0});
                        storeUV("diffuse", uvSet, uvXf);
                        storeFx("diffuse", fx);
                        diffuseHandled = true;
                    } else {
                        ExprGraph g;
                        int firstIdx = -1;
                        if (buildExprGraph(diffuse, kExprColor, 0, g,
                                           firstIdx)) {
                            const ExprNode* first =
                                (firstIdx >= 0)
                                    ? &g.nodes[(std::size_t)firstIdx] : nullptr;
                            m["baseColor"] = json::array({1.0, 1.0, 1.0});
                            if (first) {
                                m["diffuseMapPath"] = first->path;
                                storeUV("diffuse", first->uvSet,
                                        leafUvJson(*first));
                                storeFx("diffuse", exprLeafFx(*first));
                            }
                            graphSlots["diffuse"] = std::move(g);
                            diffuseHandled = true;
                        } else {
                            float cc[3];
                            if (constVec(diffuse, cc)) {
                                m["baseColor"] =
                                    json::array({cc[0], cc[1], cc[2]});
                                diffuseHandled = true;
                            }
                        }
                    }
                }
            }
            if (!diffuseHandled && !diffuseConnected) {
                float c[3];
                if (getVec3("diffuseColor", c)) {
                    m["baseColor"] = json::array({c[0], c[1], c[2]});
                } else {
                    std::string p;
                    if (getAsset("diffuseColor", p)) {
                        m["diffuseMapPath"] = p;
                        m["baseColor"] = json::array({1.0, 1.0, 1.0});
                    }
                }
            }

            double d = 0.0;
            UsdShadeInput rough = shader.GetInput(TfToken("roughness"));
            std::string p;
            int ch = -1;
            std::string uvSet;
            json uvXf, fx;
            bool mrUVStored = false;
            fx = json();
            if (texturePath(rough, p, ch, &uvSet, &uvXf, &fx)) {
                m["metallicRoughnessMapPath"] = p;
                m["roughnessMapChannel"] = (ch >= 0) ? ch : 1;
                storeUV("metallicRoughness", uvSet, uvXf);
                storeFx("roughness", fx);
                mrUVStored = true;
            } else {
                ExprGraph g;
                int firstIdx = -1;
                if (buildExprGraph(rough, kExprFloat, 1, g, firstIdx)) {
                    const ExprNode* first =
                        (firstIdx >= 0)
                            ? &g.nodes[(std::size_t)firstIdx] : nullptr;
                    if (first) {
                        m["metallicRoughnessMapPath"] = first->path;
                        storeFx("roughness", exprLeafFx(*first));
                    }
                    graphSlots["roughness"] = std::move(g);
                } else if (constScalar(rough, d) || getFloat("roughness", d)) {
                    m["roughness"] = d;
                }
            }
            UsdShadeInput metal = shader.GetInput(TfToken("metallic"));
            uvSet.clear();
            uvXf = json();
            fx = json();
            if (texturePath(metal, p, ch, &uvSet, &uvXf, &fx)) {
                m["metallicRoughnessMapPath"] = p;
                m["metallicMapChannel"] = (ch >= 0) ? ch : 2;
                storeFx("metallic", fx);
                if (!mrUVStored) storeUV("metallicRoughness", uvSet, uvXf);
            } else {
                ExprGraph g;
                int firstIdx = -1;
                if (buildExprGraph(metal, kExprFloat, 2, g, firstIdx)) {
                    const ExprNode* first =
                        (firstIdx >= 0)
                            ? &g.nodes[(std::size_t)firstIdx] : nullptr;
                    if (first) {
                        if (!m.contains("metallicRoughnessMapPath"))
                            m["metallicRoughnessMapPath"] = first->path;
                        storeFx("metallic", exprLeafFx(*first));
                    }
                    graphSlots["metallic"] = std::move(g);
                } else if (constScalar(metal, d) || getFloat("metallic", d)) {
                    m["metallic"] = d;
                }
            }
            {
                UsdShadeInput specScalar = shader.GetInput(TfToken("specular"));
                if (constScalar(specScalar, d) || getFloat("specular", d))
                    m["specular"] = d;
            }
            {
                // UsdPreviewSurface specularColor (color3, specular workflow):
                // either a texture (mapped to Cycles' Specular Tint color, as
                // Blender's USD importer does) or a constant color.
                UsdShadeInput specIn = shader.GetInput(TfToken("specularColor"));
                if (specIn) {
                    uvSet.clear();
                    uvXf = json();
                    fx = json();
                    if (texturePath(specIn, p, ch, &uvSet, &uvXf, &fx)) {
                        m["specularTintMapPath"] = p;
                        storeUV("specularTint", uvSet, uvXf);
                        storeFx("specularTint", fx);
                    } else {
                        ExprGraph g;
                        int firstIdx = -1;
                        if (buildExprGraph(specIn, kExprColor, 0, g,
                                           firstIdx)) {
                            const ExprNode* first =
                                (firstIdx >= 0)
                                    ? &g.nodes[(std::size_t)firstIdx] : nullptr;
                            if (first) {
                                m["specularTintMapPath"] = first->path;
                                storeUV("specularTint", first->uvSet,
                                        leafUvJson(*first));
                                storeFx("specularTint", exprLeafFx(*first));
                            }
                            graphSlots["specularTint"] = std::move(g);
                        } else {
                            float sc[3];
                            if (constVec(specIn, sc) ||
                                getVec3("specularColor", sc)) {
                                m["specularTint"] =
                                    json::array({sc[0], sc[1], sc[2]});
                            } else if (constScalar(specIn, d) ||
                                       getFloat("specularColor", d)) {
                                m["specularTint"] = json::array({d, d, d});
                            }
                        }
                    }
                }
            }
            {
                UsdShadeInput iorIn = shader.GetInput(TfToken("ior"));
                if (constScalar(iorIn, d) || getFloat("ior", d)) m["ior"] = d;
            }
            UsdShadeInput opacity = shader.GetInput(TfToken("opacity"));
            uvSet.clear();
            uvXf = json();
            fx = json();
            if (texturePath(opacity, p, ch, &uvSet, &uvXf, &fx)) {
                m["opacityMapPath"] = p;
                storeUV("opacity", uvSet, uvXf);
                storeFx("opacity", fx);
            } else {
                ExprGraph g;
                int firstIdx = -1;
                if (buildExprGraph(opacity, kExprFloat, 0, g, firstIdx)) {
                    const ExprNode* first =
                        (firstIdx >= 0)
                            ? &g.nodes[(std::size_t)firstIdx] : nullptr;
                    if (first) {
                        m["opacityMapPath"] = first->path;
                        storeUV("opacity", first->uvSet, leafUvJson(*first));
                        storeFx("opacity", exprLeafFx(*first));
                    }
                    graphSlots["opacity"] = std::move(g);
                } else if (constScalar(opacity, d) || getFloat("opacity", d)) {
                    m["opacity"] = d;
                }
            }
            float c[3];
            UsdShadeInput emisIn = shader.GetInput(TfToken("emissiveColor"));
            if (constVec(emisIn, c) || getVec3("emissiveColor", c)) {
                m["emission"] = json::array({c[0], c[1], c[2]});
                if (c[0] > 0.0f || c[1] > 0.0f || c[2] > 0.0f) m["emissionStrength"] = 1.0;
            } else {
                uvSet.clear();
                uvXf = json();
                fx = json();
                if (texturePath(emisIn, p, ch, &uvSet, &uvXf, &fx)) {
                    m["emissiveMapPath"] = p;
                    m["emission"] = json::array({1.0, 1.0, 1.0});
                    m["emissionStrength"] = 1.0;
                    storeUV("emissive", uvSet, uvXf);
                    storeFx("emissive", fx);
                } else {
                    ExprGraph g;
                    int firstIdx = -1;
                    if (buildExprGraph(emisIn, kExprColor, 0, g, firstIdx)) {
                        const ExprNode* first =
                            (firstIdx >= 0)
                                ? &g.nodes[(std::size_t)firstIdx] : nullptr;
                        if (first) {
                            m["emissiveMapPath"] = first->path;
                            storeUV("emissive", first->uvSet,
                                    leafUvJson(*first));
                            storeFx("emissive", exprLeafFx(*first));
                        }
                        m["emission"] = json::array({1.0, 1.0, 1.0});
                        m["emissionStrength"] = 1.0;
                        graphSlots["emissive"] = std::move(g);
                    }
                }
            }
            std::string npath;
            int nch = -1;
            uvSet.clear();
            uvXf = json();
            fx = json();
            UsdShadeInput normalIn = shader.GetInput(TfToken("normal"));
            if (texturePath(normalIn, npath, nch, &uvSet, &uvXf, &fx) &&
                hasNormalToken(npath)) {
                m["normalMapPath"] = npath;
                storeUV("normal", uvSet, uvXf);
                storeFx("normal", fx);
            } else {
                ExprGraph g;
                int firstIdx = -1;
                if (buildExprGraph(normalIn, kExprColor, 0, g, firstIdx)) {
                    const ExprNode* first =
                        (firstIdx >= 0)
                            ? &g.nodes[(std::size_t)firstIdx] : nullptr;
                    if (first && hasNormalToken(first->path)) {
                        m["normalMapPath"] = first->path;
                        storeUV("normal", first->uvSet, leafUvJson(*first));
                        storeFx("normal", exprLeafFx(*first));
                        graphSlots["normal"] = std::move(g);
                    }
                }
            }
            {
                // UsdPreviewSurface displacement: a height texture. Blender's
                // USD importer maps the texture's scale/bias into Displacement
                // node Scale/Midlevel (scale = avg RGB scale, midlevel =
                // -avg bias / avg scale) and uses Displacement+Bump; wrap modes
                // stay on the image lookup.
                UsdShadeInput dispIn = shader.GetInput(TfToken("displacement"));
                if (dispIn) {
                    uvSet.clear();
                    uvXf = json();
                    fx = json();
                    if (texturePath(dispIn, p, ch, &uvSet, &uvXf, &fx)) {
                        double ds = 1.0, db = 0.0;
                        if (fx.is_object()) {
                            if (fx.contains("scale") && fx["scale"].is_array() &&
                                fx["scale"].size() >= 3) {
                                ds = 0.0;
                                for (int i = 0; i < 3; ++i)
                                    ds += fx["scale"][(std::size_t)i].get<double>();
                                ds /= 3.0;
                            }
                            if (fx.contains("bias") && fx["bias"].is_array() &&
                                fx["bias"].size() >= 3) {
                                db = 0.0;
                                for (int i = 0; i < 3; ++i)
                                    db += fx["bias"][(std::size_t)i].get<double>();
                                db /= 3.0;
                            }
                        }
                        m["displacementMapPath"] = p;
                        m["displacementScale"] = ds;
                        m["displacementMidlevel"] =
                            (std::abs(ds) > 1e-12) ? (-db / ds) : 0.5;
                        m["displacementMethod"] = 2;  // Both (move + bump)
                        storeUV("displacement", uvSet, uvXf);
                        if (fx.is_object()) {
                            if (fx.contains("wrapS") && fx["wrapS"].is_string())
                                m["displacementWrapS"] = fx["wrapS"];
                            if (fx.contains("wrapT") && fx["wrapT"].is_string())
                                m["displacementWrapT"] = fx["wrapT"];
                        }
                    } else {
                        ExprGraph g;
                        int firstIdx = -1;
                        if (buildExprGraph(dispIn, 0, 0, g, firstIdx)) {
                            const ExprNode* first =
                                (firstIdx >= 0)
                                    ? &g.nodes[(std::size_t)firstIdx] : nullptr;
                            if (first) {
                                m["displacementMapPath"] = first->path;
                                const json f = exprLeafFx(*first);
                                if (f.contains("wrapS") && f["wrapS"].is_string())
                                    m["displacementWrapS"] = f["wrapS"];
                                if (f.contains("wrapT") && f["wrapT"].is_string())
                                    m["displacementWrapT"] = f["wrapT"];
                            }
                            // The graph evaluates the leaves' own scale/bias, so
                            // the Displacement node itself stays neutral.
                            m["displacementScale"] = 1.0;
                            m["displacementMidlevel"] = 0.0;
                            m["displacementMethod"] = 2;  // Both
                            graphSlots["displacement"] = std::move(g);
                        }
                    }
                }
            }
            if (!graphSlots.empty()) {
                const int newIdx = (int)materials.size();
                const UvChain primaryChain = uvChainForPrefix(m, "diffuse");
                std::vector<std::pair<UvChain, std::string>> chainNames;
                chainNames.push_back({primaryChain, std::string()});
                auto nameForChain = [&](const UvChain& c,
                                        const std::string& candidate) {
                    for (const auto& p : chainNames) {
                        if (uvChainsEqual(p.first, c)) return p.second;
                    }
                    chainNames.push_back({c, candidate});
                    return candidate;
                };
                int primaryDiffuseLeaf = -1;
                auto dit = graphSlots.find("diffuse");
                if (dit != graphSlots.end()) {
                    for (std::size_t i = 0; i < dit->second.nodes.size(); ++i) {
                        if (dit->second.nodes[i].type == "tex") {
                            primaryDiffuseLeaf = (int)i;
                            break;
                        }
                    }
                }
                for (auto& kv : graphSlots) {
                    ExprGraph& g = kv.second;
                    int leafOrdinal = 0;
                    for (std::size_t i = 0; i < g.nodes.size(); ++i) {
                        ExprNode& n = g.nodes[i];
                        if (n.type == "tex") {
                            if (kv.first == "diffuse" &&
                                (int)i == primaryDiffuseLeaf) {
                                n.uvLayer.clear();
                                continue;
                            }
                        } else if (n.type == "proc") {
                            if (n.coord != "uv") continue;
                        } else {
                            continue;
                        }
                        // `uvs` only carries the primary diffuse leaf's set
                        // and transform; every other texture leaf (and every
                        // UV-based procedural leaf) reads the layer of its
                        // effective UV chain - the primary channel when the
                        // chain matches diffuse, one shared canonical layer
                        // when several leaves share a non-primary chain.
                        UvChain chain;
                        if (!n.uvSet.empty()) chain.set = n.uvSet;
                        if (n.hasUvXf) {
                            for (int k = 0; k < 6; ++k) chain.xf[k] = n.uvXf[k];
                        }
                        const std::string candidate =
                            "UVL" + std::to_string(newIdx) + "_" +
                            kv.first + "_" + std::to_string(leafOrdinal++);
                        const std::string layerName =
                            nameForChain(chain, candidate);
                        if (layerName.empty()) n.uvLayer.clear();
                        else n.uvLayer = layerName;
                    }
                    m[kv.first + "Graph"] = graphToJson(g);
                }
            }
        }

        const int idx = (int)materials.size();
        materials.push_back(m);
        matByPath[key] = idx;
        matPaths.push_back(key);
        return idx;
    }

    bool getPrimvar(const UsdPrim& prim, const char* name, VtValue& out) {
        UsdGeomPrimvarsAPI api(prim);
        UsdGeomPrimvar pv = api.GetPrimvar(TfToken(name));
        if (!pv) return false;
        return pv.ComputeFlattened(&out, tc);
    }

    int subdivLevel(const UsdGeomMesh& mesh) const {
        if (!subdivEnabled) return 0;
        TfToken scheme;
        if (!mesh.GetSubdivisionSchemeAttr().Get(&scheme, tc)) return 0;
        if (scheme != UsdGeomTokens->catmullClark && scheme != UsdGeomTokens->loop) return 0;
        if (envFalse("NATRON_USD_SUBDIV")) return 0;
        int level = envInt("NATRON_USD_SUBDIV_LEVEL", 1);
        UsdAttribute a = mesh.GetPrim().GetAttribute(TfToken("refineLevel"));
        if (a) {
            int v = 0;
            if (a.Get(&v, tc) && v > 0) level = v;
        }
        if (level < 0) level = 0;
        if (level > 3) level = 3;
        return level;
    }

    void buildSharpKeys(const UsdGeomMesh& mesh, int N,
                        std::unordered_set<std::uint64_t>& out) const {
        if (envFalse("NATRON_USD_SUBDIV_CREASES")) return;
        VtArray<int> ci, cl;
        VtArray<float> cs;
        if (!mesh.GetCreaseIndicesAttr().Get(&ci, tc) ||
            !mesh.GetCreaseLengthsAttr().Get(&cl, tc) ||
            !mesh.GetCreaseSharpnessesAttr().Get(&cs, tc)) {
            return;
        }
        std::size_t pos = 0;
        const std::size_t nc = std::min(cl.size(), cs.size());
        for (std::size_t i = 0; i < nc; ++i) {
            const int L = cl[i];
            if ((double)cs[i] >= 1.0) {
                for (int j = 0; j + 1 < L; ++j) {
                    const std::size_t p = pos + (std::size_t)j;
                    if (p + 1 >= ci.size()) break;
                    const int a = ci[p];
                    const int b = ci[p + 1];
                    if (a != b && a >= 0 && a < N && b >= 0 && b < N) {
                        const int lo = std::min(a, b);
                        const int hi = std::max(a, b);
                        out.insert((std::uint64_t)lo * (std::uint64_t)N +
                                   (std::uint64_t)hi);
                    }
                }
            }
            pos += (std::size_t)std::max(0, L);
        }
    }

    template <class FaceCounts, class Indices, class Out>
    bool emplaceCornerPrimvar(const UsdPrim& prim, const char* name, int comps,
                              bool leftHanded, std::size_t numVerts,
                              const FaceCounts& faceCounts,
                              const Indices& indices,
                              Out& out, double dflt) {
        VtValue v;
        if (!getPrimvar(prim, name, v)) return false;
        out.assign((std::size_t)indices.size() * (std::size_t)comps, dflt);
        std::size_t off = 0;
        if (comps == 1) {
            auto process = [&](const auto& vals) {
                const std::size_t n = vals.size();
                for (std::size_t f = 0; f < faceCounts.size(); ++f) {
                    const int c = faceCounts[f];
                    for (int k = 0; k < c; ++k) {
                        const std::size_t oldCorner =
                            off + (std::size_t)(leftHanded ? (c - 1 - k) : k);
                        std::size_t src = 0;
                        if (n == indices.size()) src = oldCorner;
                        else if (n == numVerts && oldCorner < indices.size())
                            src = (std::size_t)indices[oldCorner];
                        else if (n == faceCounts.size()) src = f;
                        else if (n >= 1) src = 0;
                        if (src < n)
                            out[off + (std::size_t)k] = (double)vals[src];
                    }
                    off += (std::size_t)std::max(0, c);
                }
            };
            if (v.IsHolding<VtArray<float>>())
                process(v.UncheckedGet<VtArray<float>>());
            else if (v.IsHolding<VtArray<double>>())
                process(v.UncheckedGet<VtArray<double>>());
            else if (v.IsHolding<VtArray<int>>())
                process(v.UncheckedGet<VtArray<int>>());
            else {
                out.clear();
                return false;
            }
            return true;
        }
        if (comps == 2 && v.IsHolding<VtArray<GfVec2f>>()) {
            const VtArray<GfVec2f>& vals = v.UncheckedGet<VtArray<GfVec2f>>();
            const std::size_t n = vals.size();
            for (std::size_t f = 0; f < faceCounts.size(); ++f) {
                const int c = faceCounts[f];
                for (int k = 0; k < c; ++k) {
                    const std::size_t oldCorner =
                        off + (std::size_t)(leftHanded ? (c - 1 - k) : k);
                    std::size_t src = 0;
                    if (n == indices.size()) src = oldCorner;
                    else if (n == numVerts && oldCorner < indices.size())
                        src = (std::size_t)indices[oldCorner];
                    else if (n == faceCounts.size()) src = f;
                    else if (n >= 1) src = 0;
                    if (src < n) {
                        out[(off + (std::size_t)k) * 2 + 0] = (double)vals[src][0];
                        out[(off + (std::size_t)k) * 2 + 1] = (double)vals[src][1];
                    }
                }
                off += (std::size_t)std::max(0, c);
            }
            return true;
        }
        if (comps == 3 &&
            (v.IsHolding<VtArray<GfVec3f>>() ||
             v.IsHolding<VtArray<GfVec3d>>())) {
            auto process = [&](const auto& vals) {
                const std::size_t n = vals.size();
                for (std::size_t f = 0; f < faceCounts.size(); ++f) {
                    const int c = faceCounts[f];
                    for (int k = 0; k < c; ++k) {
                        const std::size_t oldCorner =
                            off + (std::size_t)(leftHanded ? (c - 1 - k) : k);
                        std::size_t src = 0;
                        if (n == indices.size()) src = oldCorner;
                        else if (n == numVerts && oldCorner < indices.size())
                            src = (std::size_t)indices[oldCorner];
                        else if (n == faceCounts.size()) src = f;
                        else if (n >= 1) src = 0;
                        if (src < n) {
                            out[(off + (std::size_t)k) * 3 + 0] = (double)vals[src][0];
                            out[(off + (std::size_t)k) * 3 + 1] = (double)vals[src][1];
                            out[(off + (std::size_t)k) * 3 + 2] = (double)vals[src][2];
                        }
                    }
                    off += (std::size_t)std::max(0, c);
                }
            };
            if (v.IsHolding<VtArray<GfVec3f>>())
                process(v.UncheckedGet<VtArray<GfVec3f>>());
            else
                process(v.UncheckedGet<VtArray<GfVec3d>>());
            return true;
        }
        out.clear();
        return false;
    }

    template <class In, class Out>
    void pushJsonVerts(const In& v, Out& out) {
        out.resize(v.size());
        for (std::size_t i = 0; i < v.size(); ++i) out[i] = (float)v[i];
    }

    std::map<std::string, std::shared_ptr<UsdSkelCache>> skelCaches;
    // Lightweight cache for non-skinned blend-shape weight queries
    // (GetAnimQuery does not require Populate()).
    UsdSkelCache auxSkelCache;

    bool skinSetup(const UsdPrim& prim, UsdSkelSkeleton& skel,
                   UsdSkelCache** outCache) {
        UsdPrim p = prim;
        UsdPrim rootPrim;
        while (p) {
            if (p.IsA<UsdSkelRoot>()) { rootPrim = p; break; }
            p = p.GetParent();
        }
        if (!rootPrim) return false;
        // The skeleton binding is usually authored on the SkelRoot; fall back to
        // the mesh's own binding if not.
        {
            UsdSkelBindingAPI rb(rootPrim);
            if (!rb || !rb.GetSkeleton(&skel) || !skel) {
                UsdSkelBindingAPI mb(prim);
                if (!mb || !mb.GetSkeleton(&skel) || !skel) return false;
            }
        }
        const std::string rootPath = rootPrim.GetPath().GetString();
        if (shared) {
            // Workers share one UsdSkelCache per skel root (Populate fills
            // internal caches that are then read concurrently; the cache is
            // documented thread-safe, but Populate is serialized here so only
            // one copy is built per root).
            std::shared_ptr<UsdSkelCache> c;
            {
                std::lock_guard<std::mutex> lk(shared->mu);
                auto it = shared->skelCaches.find(rootPath);
                if (it != shared->skelCaches.end()) c = it->second;
            }
            if (!c) {
                auto nc = std::make_shared<UsdSkelCache>();
                nc->Populate(UsdSkelRoot(rootPrim), UsdPrimAllPrimsPredicate);
                std::lock_guard<std::mutex> lk(shared->mu);
                auto ins = shared->skelCaches.emplace(rootPath, nc);
                c = ins.first->second;
            }
            *outCache = c.get();
            return true;
        }
        auto it = skelCaches.find(rootPath);
        if (it == skelCaches.end()) {
            auto c = std::make_shared<UsdSkelCache>();
            c->Populate(UsdSkelRoot(rootPrim), UsdPrimAllPrimsPredicate);
            it = skelCaches.emplace(rootPath, c).first;
        }
        *outCache = it->second.get();
        return true;
    }

    // Blend-shape state for curves (skinned or not). Weights are resolved from
    // the SkelAnimation bound via skel:animationSource, remapped from the
    // animation's blendShapes order to the prim's skel:blendShapes order.
    struct CurveBlendState {
        bool hasBlend = false;
        bool hasBlendN = false;
        bool useMapper = false;
        UsdSkelBlendShapeQuery query;
        std::vector<VtIntArray> pointIdx;
        std::vector<VtVec3fArray> offsets;
        std::vector<VtVec3fArray> normalOffsets;
        UsdSkelAnimQuery animQuery;
        UsdSkelAnimMapperRefPtr mapper;
        VtTokenArray primOrder;

        bool subShapesAt(UsdTimeCode t, VtFloatArray& subW,
                         VtUIntArray& bsIdx, VtUIntArray& subIdx) const {
            if (!hasBlend || !animQuery) return false;
            VtFloatArray w;
            if (!animQuery.ComputeBlendShapeWeights(&w, t)) return false;
            VtFloatArray mapped = w;
            if (useMapper) {
                if (mapper && !mapper->IsIdentity()) {
                    VtFloatArray tmp;
                    if (mapper->Remap(w, &tmp)) mapped = tmp;
                }
            } else {
                const VtTokenArray order = animQuery.GetBlendShapeOrder();
                const std::size_t numBS = query.GetNumBlendShapes();
                VtFloatArray m(numBS, 0.0f);
                if (!primOrder.empty() && order != primOrder) {
                    for (std::size_t i = 0; i < numBS && i < primOrder.size(); ++i) {
                        for (std::size_t j = 0; j < order.size(); ++j) {
                            if (order[j] == primOrder[i]) {
                                if (j < w.size()) m[i] = w[j];
                                break;
                            }
                        }
                    }
                } else {
                    for (std::size_t i = 0; i < numBS && i < w.size(); ++i)
                        m[i] = w[i];
                }
                mapped.swap(m);
            }
            return query.ComputeSubShapeWeights(mapped, &subW, &bsIdx, &subIdx);
        }

        void deformPoints(std::vector<GfVec3d>& P, UsdTimeCode t) const {
            if (!hasBlend || P.empty()) return;
            VtFloatArray subW;
            VtUIntArray bsIdx, subIdx;
            if (!subShapesAt(t, subW, bsIdx, subIdx)) return;
            const int n = (int)P.size();
            for (std::size_t i = 0; i < subW.size(); ++i) {
                const float sw = subW[i];
                if (sw == 0.0f || i >= bsIdx.size() || i >= subIdx.size())
                    continue;
                const std::size_t si = (std::size_t)subIdx[i];
                if (si >= offsets.size()) continue;
                const VtVec3fArray& off = offsets[si];
                if (off.empty()) continue;
                const std::size_t bi = (std::size_t)bsIdx[i];
                const VtIntArray* pidx =
                    (bi < pointIdx.size() && !pointIdx[bi].empty())
                        ? &pointIdx[bi] : nullptr;
                const std::size_t lim = std::min(
                    pidx ? (std::size_t)pidx->size() : off.size(), off.size());
                for (std::size_t k = 0; k < lim; ++k) {
                    const int vi = pidx ? (*pidx)[k] : (int)k;
                    if (vi < 0 || vi >= n) continue;
                    P[(std::size_t)vi] +=
                        GfVec3d(off[k][0], off[k][1], off[k][2]) * (double)sw;
                }
            }
        }

        void deformNormals(std::vector<GfVec3d>& N, UsdTimeCode t) const {
            if (!hasBlend || !hasBlendN || N.empty()) return;
            VtFloatArray subW;
            VtUIntArray bsIdx, subIdx;
            if (!subShapesAt(t, subW, bsIdx, subIdx)) return;
            const int n = (int)N.size();
            for (std::size_t i = 0; i < subW.size(); ++i) {
                const float sw = subW[i];
                if (sw == 0.0f || i >= bsIdx.size() || i >= subIdx.size())
                    continue;
                const std::size_t si = (std::size_t)subIdx[i];
                if (si >= normalOffsets.size()) continue;
                const VtVec3fArray& off = normalOffsets[si];
                if (off.empty()) continue;
                const std::size_t bi = (std::size_t)bsIdx[i];
                const VtIntArray* pidx =
                    (bi < pointIdx.size() && !pointIdx[bi].empty())
                        ? &pointIdx[bi] : nullptr;
                const std::size_t lim = std::min(
                    pidx ? (std::size_t)pidx->size() : off.size(), off.size());
                for (std::size_t k = 0; k < lim; ++k) {
                    const int vi = pidx ? (*pidx)[k] : (int)k;
                    if (vi < 0 || vi >= n) continue;
                    N[(std::size_t)vi] +=
                        GfVec3d(off[k][0], off[k][1], off[k][2]) * (double)sw;
                }
            }
        }
    };

    bool setupCurveBlend(const UsdPrim& prim, bool skinned,
                         const UsdSkelSkinningQuery& skinQuery,
                         const UsdSkelSkeletonQuery& skelQuery,
                         CurveBlendState& bs) {
        bs = CurveBlendState();
        UsdSkelBindingAPI bsApi(prim);
        SdfPathVector bsTargets;
        if (!(bsApi &&
              bsApi.GetBlendShapeTargetsRel().GetTargets(&bsTargets) &&
              !bsTargets.empty())) {
            return false;
        }
        UsdSkelBlendShapeQuery q(bsApi);
        if (!(q && q.GetNumBlendShapes() > 0)) return false;
        bs.pointIdx = q.ComputeBlendShapePointIndices();
        bs.offsets = q.ComputeSubShapePointOffsets();
        bs.normalOffsets = q.ComputeSubShapeNormalOffsets();
        for (const VtVec3fArray& no : bs.normalOffsets) {
            if (!no.empty()) { bs.hasBlendN = true; break; }
        }
        if (bs.offsets.empty() && bs.normalOffsets.empty()) return false;
        bs.query = q;
        bs.hasBlend = true;
        if (skinned) {
            bs.animQuery = skelQuery.GetAnimQuery();
            bs.mapper = skinQuery.GetBlendShapeMapper();
            bs.useMapper = true;
        } else {
            UsdPrim animPrim = bsApi.GetInheritedAnimationSource();
            if (!animPrim) {
                for (UsdPrim a = prim; a && !animPrim; a = a.GetParent()) {
                    UsdSkelBindingAPI api(a);
                    if (!api) continue;
                    UsdPrim p;
                    if (api.GetAnimationSource(&p)) animPrim = p;
                }
            }
            if (animPrim) {
                UsdSkelAnimation anim(animPrim);
                if (anim) {
                    bs.animQuery = auxSkelCache.GetAnimQuery(anim);
                    bsApi.GetBlendShapesAttr().Get(&bs.primOrder);
                }
            }
        }
        return true;
    }

    int emitMeshImpl(const UsdPrim& prim, const float* bakeMatrix,
                     const std::vector<UsdPrim>* subsets = nullptr,
                     std::vector<int>* extra = nullptr) {
        UsdGeomMesh mesh(prim);
        VtArray<GfVec3f> points;
        VtArray<int> counts;
        VtArray<int> indices;
        if (!mesh.GetPointsAttr().Get(&points, tc) ||
            !mesh.GetFaceVertexCountsAttr().Get(&counts, tc) ||
            !mesh.GetFaceVertexIndicesAttr().Get(&indices, tc)) {
            return -1;
        }
        if (points.empty() || counts.empty() || indices.empty()) return -1;
        const std::size_t numVerts = points.size();
        const std::size_t cornerTotal = indices.size();
        const PVec<int> origIdx(indices.begin(), indices.end());
        // Primary material: selects the base-color primvar and the UV set /
        // texture transform that get baked into this entry's UVs.
        const int matIdx = materialFor(prim);

        bool leftHanded = false;
        TfToken orientation;
        if (mesh.GetOrientationAttr().Get(&orientation, tc)) {
            leftHanded = (orientation == UsdGeomTokens->leftHanded);
        }

        UsdSkelSkeleton skel;
        UsdSkelCache* scache = nullptr;
        bool skinned = skinSetup(prim, skel, &scache);
        UsdSkelSkinningQuery skinQuery;
        UsdSkelSkeletonQuery skelQuery;
        if (skinned) {
            skinQuery = scache->GetSkinningQuery(prim);
            skelQuery = scache->GetSkelQuery(skel);
            if (!skinQuery.HasJointInfluences()) skinned = false;
        }

        // Blend shapes: resolved per prim (skel:blendShapeTargets) and driven
        // by the SkelAnimation's blendShapeWeights. Applied to the base cage
        // before subdivision and skinning, matching UsdSkel's deform order.
        bool hasBlend = false;
        bool hasBlendN = false;
        UsdSkelBlendShapeQuery bsQuery;
        std::vector<VtIntArray> bsPointIdx;
        std::vector<VtVec3fArray> bsOffsets;
        std::vector<VtVec3fArray> bsNormalOffsets;
        if (skinned) {
            UsdSkelBindingAPI bsApi(prim);
            SdfPathVector bsTargets;
            if (bsApi &&
                bsApi.GetBlendShapeTargetsRel().GetTargets(&bsTargets) &&
                !bsTargets.empty()) {
                UsdSkelBlendShapeQuery q(bsApi);
                if (q && q.GetNumBlendShapes() > 0) {
                    bsPointIdx = q.ComputeBlendShapePointIndices();
                    bsOffsets = q.ComputeSubShapePointOffsets();
                    bsNormalOffsets = q.ComputeSubShapeNormalOffsets();
                    for (const VtVec3fArray& no : bsNormalOffsets) {
                        if (!no.empty()) { hasBlendN = true; break; }
                    }
                    if (!bsOffsets.empty() || !bsNormalOffsets.empty()) {
                        bsQuery = q;
                        hasBlend = true;
                    }
                }
            }
        }
        // Resolve the sparse sub-shape weights (inbetweens included). The
        // returned blendShapeIndices index bsPointIdx (per blend shape),
        // while subShapeIndices index the per-sub-shape offset arrays.
        auto blendSubShapesAt = [&](UsdTimeCode t, VtFloatArray& subW,
                                    VtUIntArray& bsIdx,
                                    VtUIntArray& subIdx) -> bool {
            if (!hasBlend) return false;
            UsdSkelAnimQuery aq = skelQuery.GetAnimQuery();
            if (!aq) return false;
            VtFloatArray w;
            if (!aq.ComputeBlendShapeWeights(&w, t)) return false;
            const UsdSkelAnimMapperRefPtr& mapper = skinQuery.GetBlendShapeMapper();
            VtFloatArray mapped = w;
            if (mapper && !mapper->IsIdentity()) {
                VtFloatArray tmp;
                if (mapper->Remap(w, &tmp)) mapped = tmp;
            }
            return bsQuery.ComputeSubShapeWeights(mapped, &subW, &bsIdx,
                                                  &subIdx);
        };
        auto blendDeform = [&](auto& xyz, int n, UsdTimeCode t) {
            if (!hasBlend || n <= 0) return;
            VtFloatArray subW;
            VtUIntArray bsIdx, subIdx;
            if (!blendSubShapesAt(t, subW, bsIdx, subIdx)) return;
            for (std::size_t i = 0; i < subW.size(); ++i) {
                const float sw = subW[i];
                if (sw == 0.0f || i >= bsIdx.size() || i >= subIdx.size())
                    continue;
                const std::size_t si = (std::size_t)subIdx[i];
                if (si >= bsOffsets.size()) continue;
                const VtVec3fArray& off = bsOffsets[si];
                if (off.empty()) continue;
                const std::size_t bi = (std::size_t)bsIdx[i];
                const VtIntArray* pidx =
                    (bi < bsPointIdx.size() && !bsPointIdx[bi].empty())
                        ? &bsPointIdx[bi] : nullptr;
                const std::size_t lim = std::min(
                    pidx ? (std::size_t)pidx->size() : off.size(), off.size());
                for (std::size_t k = 0; k < lim; ++k) {
                    const int vi = pidx ? (*pidx)[k] : (int)k;
                    if (vi < 0 || vi >= n) continue;
                    xyz[(std::size_t)vi * 3 + 0] += (double)sw * off[k][0];
                    xyz[(std::size_t)vi * 3 + 1] += (double)sw * off[k][1];
                    xyz[(std::size_t)vi * 3 + 2] += (double)sw * off[k][2];
                }
            }
        };
        auto blendDeformNormals = [&](auto& nxyz, int n, UsdTimeCode t) {
            if (!hasBlend || !hasBlendN || n <= 0) return;
            VtFloatArray subW;
            VtUIntArray bsIdx, subIdx;
            if (!blendSubShapesAt(t, subW, bsIdx, subIdx)) return;
            for (std::size_t i = 0; i < subW.size(); ++i) {
                const float sw = subW[i];
                if (sw == 0.0f || i >= bsIdx.size() || i >= subIdx.size())
                    continue;
                const std::size_t si = (std::size_t)subIdx[i];
                if (si >= bsNormalOffsets.size()) continue;
                const VtVec3fArray& off = bsNormalOffsets[si];
                if (off.empty()) continue;
                const std::size_t bi = (std::size_t)bsIdx[i];
                const VtIntArray* pidx =
                    (bi < bsPointIdx.size() && !bsPointIdx[bi].empty())
                        ? &bsPointIdx[bi] : nullptr;
                const std::size_t lim = std::min(
                    pidx ? (std::size_t)pidx->size() : off.size(), off.size());
                for (std::size_t k = 0; k < lim; ++k) {
                    const int vi = pidx ? (*pidx)[k] : (int)k;
                    if (vi < 0 || vi >= n) continue;
                    nxyz[(std::size_t)vi * 3 + 0] += (double)sw * off[k][0];
                    nxyz[(std::size_t)vi * 3 + 1] += (double)sw * off[k][1];
                    nxyz[(std::size_t)vi * 3 + 2] += (double)sw * off[k][2];
                }
            }
        };

        // Subdivide -> skin: obtain the joint skinning matrices in binding order
        // (indices from ComputeVaryingJointInfluences) + geomBind + the
        // mesh-local conversion for a given time.
        auto skinMatricesAt = [&](UsdTimeCode t, std::vector<GfMatrix4d>& xord,
                                  GfMatrix4d& G, GfMatrix4d& conv) -> bool {
            VtArray<GfMatrix4d> xf;
            if (!skelQuery.ComputeSkinningTransforms(&xf, t) || xf.empty()) return false;
            xord.assign(xf.begin(), xf.end());
            VtTokenArray bindOrder;
            if (skinQuery.GetJointOrder(&bindOrder) &&
                bindOrder.size() == xf.size()) {
                VtTokenArray skelJ;
                skel.GetJointsAttr().Get(&skelJ);
                if (skelJ.size() == xf.size()) {
                    std::unordered_map<std::string, int> mp;
                    for (std::size_t i = 0; i < skelJ.size(); ++i)
                        mp[skelJ[i].GetString()] = (int)i;
                    for (std::size_t b = 0; b < bindOrder.size(); ++b) {
                        std::unordered_map<std::string, int>::const_iterator it =
                            mp.find(bindOrder[b].GetString());
                        if (it != mp.end()) xord[b] = xf[it->second];
                    }
                }
            }
            G = skinQuery.GetGeomBindTransform(t);
            UsdGeomXformCache xc(t);
            const GfMatrix4d mw = xc.GetLocalToWorldTransform(prim);
            const GfMatrix4d sw = xc.GetLocalToWorldTransform(skel.GetPrim());
            // Skinned points come out of UsdSkel in SKELETON space (skel prim
            // local). To store them in the MESH's local frame (so the entry's
            // own world matrix places them correctly) we need, for USD's
            // row-vector convention (p' = p * M):
            //   q = p_skel * skelWorld * inv(meshWorld)
            // i.e. conv = skelWorld * inv(meshWorld). The old order
            // inv(meshWorld) * skelWorld only cancels when the mesh and skel
            // share a world; parts whose prim carries its own bind offset
            // (shoes/geomBind) drifted along that offset axis (sideways).
            conv = sw * mw.GetInverse();
            return true;
        };

        std::vector<GfMatrix4d> xordTc;
        GfMatrix4d gTc, convTc;
        std::vector<int> skinIdx4;
        std::vector<float> skinWt4;
        bool refinedSkin = false;

        SubdivMesh cage;
        cage.verts.resize(numVerts * 3);
        for (std::size_t i = 0; i < numVerts; ++i) {
            cage.verts[i * 3 + 0] = (double)points[i][0];
            cage.verts[i * 3 + 1] = (double)points[i][1];
            cage.verts[i * 3 + 2] = (double)points[i][2];
        }
        cage.fsize.assign(counts.begin(), counts.end());
        cage.cv.assign(indices.begin(), indices.end());
        blendDeform(cage.verts, (int)numVerts, tc);
        if (leftHanded) {
            std::size_t off = 0;
            for (std::size_t f = 0; f < cage.fsize.size(); ++f) {
                const int c = cage.fsize[f];
                if (c > 1 && off + (std::size_t)c <= cage.cv.size()) {
                    std::reverse(cage.cv.begin() + (std::ptrdiff_t)off,
                                 cage.cv.begin() + (std::ptrdiff_t)(off + (std::size_t)c));
                }
                off += (std::size_t)std::max(0, c);
            }
        }

        std::string uvName = "st";
        std::string colName = "displayColor";
        if (matIdx >= 0 && matIdx < (int)materials.size()) {
            const json& mm = materials[(std::size_t)matIdx];
            if (mm.contains("diffuseUVSet") && mm["diffuseUVSet"].is_string()) {
                const std::string s = mm["diffuseUVSet"].get<std::string>();
                if (!s.empty()) uvName = s;
            }
            if (mm.contains("baseColorPrimvar") &&
                mm["baseColorPrimvar"].is_string()) {
                const std::string s = mm["baseColorPrimvar"].get<std::string>();
                if (!s.empty()) colName = s;
            }
        }
        if (!emplaceCornerPrimvar(prim, uvName.c_str(), 2, leftHanded, numVerts,
                                 cage.fsize, origIdx, cage.cuv, 0.0) &&
            uvName != "st") {
            emplaceCornerPrimvar(prim, "st", 2, leftHanded, numVerts,
                                 cage.fsize, origIdx, cage.cuv, 0.0);
        }
        if (!emplaceCornerPrimvar(prim, colName.c_str(), 3, leftHanded, numVerts,
                                  cage.fsize, origIdx, cage.ccol, 1.0) &&
            colName != "displayColor") {
            emplaceCornerPrimvar(prim, "displayColor", 3, leftHanded, numVerts,
                                 cage.fsize, origIdx, cage.ccol, 1.0);
        }

        bool canSubdiv = cornerTotal == cage.cv.size() && numVerts > 0;
        if (canSubdiv) {
            for (std::size_t f = 0; f < cage.fsize.size(); ++f) {
                if (cage.fsize[f] < 3) { canSubdiv = false; break; }
            }
        }
        if (canSubdiv) {
            for (std::size_t i = 0; i < cage.cv.size(); ++i) {
                if (cage.cv[i] < 0 || (std::size_t)cage.cv[i] >= numVerts) {
                    canSubdiv = false;
                    break;
                }
            }
        }
        int level = canSubdiv ? subdivLevel(mesh) : 0;
        std::unordered_set<std::uint64_t> sharp;
        if (level > 0) buildSharpKeys(mesh, (int)numVerts, sharp);

        // Correct UsdSkel + subdivision order: refine the UNSKINNED cage
        // (positions + dense skin weights) and skin the REFINED vertices with
        // subdivided weights. Skinning the cage then subdividing instead makes
        // each part's limit surface drift and z-fight.
        // Output face -> cage face mapping, for materialBind GeomSubset splits.
        // Computed before the cage is moved into `sm` below.
        PVec<int> faceParent;
        if (subsets && !subsets->empty()) {
            faceParent.resize(cage.fsize.size());
            for (std::size_t i = 0; i < faceParent.size(); ++i)
                faceParent[i] = (int)i;
            PVec<int> curF = cage.fsize;
            for (int lv = 0; lv < level; ++lv) {
                advanceFaceParent(curF, faceParent);
                curF.assign(faceParent.size(), 4);
            }
        }

        SubdivMesh sm;
        if (skinned && bakeMatrix == nullptr &&
            skinMatricesAt(tc, xordTc, gTc, convTc)) {
            const int J = (int)xordTc.size();
            VtIntArray infJ;
            VtFloatArray infW;
            int numInf = 0;
            bool haveInf = false;
            if (J > 0 && numVerts > 0 &&
                skinQuery.ComputeVaryingJointInfluences(numVerts, &infJ, &infW, tc) &&
                infJ.size() == infW.size()) {
                numInf = (int)(infJ.size() / numVerts);
                haveInf = (numInf > 0);
            }
            if (haveInf) {
                PVec<double> W0((std::size_t)numVerts * (std::size_t)J, 0.0);
                for (std::size_t v = 0; v < numVerts; ++v) {
                    for (int k = 0; k < numInf; ++k) {
                        const std::size_t src = v * (std::size_t)numInf + (std::size_t)k;
                        const int j = infJ[src];
                        const double w = infW[src];
                        if (j >= 0 && j < J && w > 0.0)
                            W0[v * (std::size_t)J + (std::size_t)j] += w;
                    }
                }
                SubdivMesh rest = cage;
                rest.wdim = J;
                rest.w.swap(W0);
                for (int lv = 0; lv < level; ++lv)
                    subdivOnce(rest, (lv == 0 && !sharp.empty()) ? &sharp : nullptr);
                const int nRest = (int)(rest.verts.size() / 3);
                if (nRest > 0 &&
                    rest.w.size() == (std::size_t)nRest * (std::size_t)J) {
                    denseTop4(rest.w, nRest, J, skinIdx4, skinWt4);
                    skinRefinedVerts(rest.verts, nRest, skinIdx4, skinWt4,
                                     xordTc, gTc, convTc);
                    refinedSkin = true;
                    sm = std::move(rest);
                }
            }
        }
        const bool cageMoved = (level == 0 && !refinedSkin);
        if (!refinedSkin) {
            if (level == 0) {
                sm = std::move(cage);
            } else {
                sm = cage;
                for (int lv = 0; lv < level; ++lv) {
                    subdivOnce(sm, (lv == 0 && !sharp.empty()) ? &sharp : nullptr);
                }
            }
        }
        // Cage-level topology (always identical to `sm` when level == 0).
        const SubdivMesh& topo = cageMoved ? sm : cage;
        const int skinIdx = -1;  // UsdSkel is baked into the per-frame points
        if (bakeMatrix) {
            PVec<double> b(sm.verts.size());
            for (std::size_t v = 0; v + 2 < sm.verts.size(); v += 3) {
                const double x = sm.verts[v], y = sm.verts[v + 1], z = sm.verts[v + 2];
                b[v]     = bakeMatrix[0] * x + bakeMatrix[4] * y + bakeMatrix[8]  * z + bakeMatrix[12];
                b[v + 1] = bakeMatrix[1] * x + bakeMatrix[5] * y + bakeMatrix[9]  * z + bakeMatrix[13];
                b[v + 2] = bakeMatrix[2] * x + bakeMatrix[6] * y + bakeMatrix[10] * z + bakeMatrix[14];
            }
            sm.verts.swap(b);
        }

        // ---- shared flags (a GeomSubset split reuses these verbatim) ----
        const bool hasUVs = !sm.cuv.empty();
        const bool hasVC = !sm.ccol.empty();

        // Per-frame points are identical for every face group: compute once.
        json animJson;
        std::vector<double> animTimeCodes;   // raw USD time codes
        if (bakeMatrix == nullptr) {
            std::vector<double> ts;
            if (refinedSkin && stage->HasAuthoredTimeCodeRange() &&
                stage->GetEndTimeCode() > stage->GetStartTimeCode()) {
                for (double t = stage->GetStartTimeCode();
                     t <= stage->GetEndTimeCode() + 0.5; t += 1.0) {
                    ts.push_back(t);
                }
            } else {
                mesh.GetPointsAttr().GetTimeSamples(&ts);
            }
            if (ts.size() >= 2) {
                const int outVerts = (int)(sm.verts.size() / 3);
                std::vector<double> times;
                PVec<float> flat;
                bool ok = outVerts > 0;
                const double tps_ = (tps > 1e-9) ? tps : 24.0;
                for (double t : ts) {
                    VtArray<GfVec3f> pv;
                    if (!mesh.GetPointsAttr().Get(&pv, UsdTimeCode(t)) ||
                        pv.size() != numVerts) { ok = false; break; }
                    SubdivMesh fm;
                    fm.fsize = topo.fsize;
                    fm.cv = topo.cv;
                    fm.verts.resize(numVerts * 3);
                    for (std::size_t i = 0; i < numVerts; ++i) {
                        fm.verts[i * 3 + 0] = (double)pv[i][0];
                        fm.verts[i * 3 + 1] = (double)pv[i][1];
                        fm.verts[i * 3 + 2] = (double)pv[i][2];
                    }
                    blendDeform(fm.verts, (int)numVerts, UsdTimeCode(t));
                    for (int lv = 0; lv < level; ++lv) {
                        subdivOnce(fm, (lv == 0 && !sharp.empty()) ? &sharp : nullptr);
                    }
                    if ((int)(fm.verts.size() / 3) != outVerts) { ok = false; break; }
                    if (refinedSkin) {
                        std::vector<GfMatrix4d> xo;
                        GfMatrix4d g, cv;
                        if (!skinMatricesAt(UsdTimeCode(t), xo, g, cv)) {
                            ok = false;
                            break;
                        }
                        skinRefinedVerts(fm.verts, outVerts, skinIdx4, skinWt4,
                                         xo, g, cv);
                    }
                    for (std::size_t i = 0; i < fm.verts.size(); ++i)
                        flat.push_back((float)fm.verts[i]);
                    times.push_back(t / tps_);
                    animTimeCodes.push_back(t);
                    allAnimTimes.push_back(t / tps_);
                }
                if (ok && !times.empty()) {
                    json a;
                    a["times"] = json::array();
                    for (double t : times) a["times"].push_back(t);
                    a["points"] = buffers.addF32(flat.data(), flat.size());
                    animJson = a;
                }
            }
        }

        // ---- authored normals (per face-corner) ----------------------------
        // Stored per face-corner, parallel to faceIndices (like UVs/colors);
        // the topology is NOT split here Ã¢â‚¬â€ CyclesRenderer expands vertices in
        // its own local mesh only when a corner's normal disagrees. Emitted
        // for level==0 meshes (subdivision owns limit normals). Animated /
        // skinned meshes additionally carry per-frame normals in anim.normals:
        // the authored cage normals at each point time sample, transformed by
        // that frame's skin normal matrix.
        const int n0 = (int)(sm.verts.size() / 3);

        auto skinNormalMatrices = [&](const std::vector<GfMatrix4d>& xo,
                                      const GfMatrix4d& g,
                                      const GfMatrix4d& conv,
                                      std::vector<double>& out) {
            if (!refinedSkin || (int)skinIdx4.size() < n0 * 4) return;
            out.assign((std::size_t)n0 * 9, 0.0);
            for (int v = 0; v < n0; ++v) {
                auto sk = [&](double bx, double by, double bz) {
                    const GfVec3d p0 = g.TransformAffine(GfVec3d(bx, by, bz));
                    GfVec3d acc(0.0);
                    double ws = 0.0;
                    for (int k = 0; k < 4; ++k) {
                        const float w = skinWt4[(std::size_t)v * 4 + k];
                        if (w <= 0.0f) continue;
                        const int j = skinIdx4[(std::size_t)v * 4 + k];
                        if (j < 0 || j >= (int)xo.size()) continue;
                        acc += xo[(std::size_t)j].TransformAffine(p0) *
                               (double)w;
                        ws += (double)w;
                    }
                    if (ws > 1e-8 && std::abs(ws - 1.0) > 1e-4)
                        acc /= ws;
                    return conv.Transform(acc);
                };
                const GfVec3d o = sk(0.0, 0.0, 0.0);
                const GfVec3d ex = sk(1.0, 0.0, 0.0) - o;
                const GfVec3d ey = sk(0.0, 1.0, 0.0) - o;
                const GfVec3d ez = sk(0.0, 0.0, 1.0) - o;
                const double c0[3] = { ex[0], ex[1], ex[2] };
                const double c1[3] = { ey[0], ey[1], ey[2] };
                const double c2[3] = { ez[0], ez[1], ez[2] };
                double* m = &out[(std::size_t)v * 9];
                if (!normalMatrixFromColumns(c0, c1, c2, m)) {
                    m[0] = 1.0; m[1] = 0.0; m[2] = 0.0;
                    m[3] = 0.0; m[4] = 1.0; m[5] = 0.0;
                    m[6] = 0.0; m[7] = 0.0; m[8] = 1.0;
                }
            }
        };

        double bakeNMat[9];
        bool haveBakeN = false;
        if (bakeMatrix) {
            const double c0[3] = { bakeMatrix[0], bakeMatrix[1],
                                   bakeMatrix[2] };
            const double c1[3] = { bakeMatrix[4], bakeMatrix[5],
                                   bakeMatrix[6] };
            const double c2[3] = { bakeMatrix[8], bakeMatrix[9],
                                   bakeMatrix[10] };
            haveBakeN = normalMatrixFromColumns(c0, c1, c2, bakeNMat);
        }

        auto expandAuthoredNormals = [&](UsdTimeCode t,
                                         const std::vector<double>* skinNMat,
                                         auto& out) -> bool {
            VtArray<GfVec3f> authored;
            if (!mesh.GetNormalsAttr().Get(&authored, t) || authored.empty())
                return false;
            const std::size_t nAuth = authored.size();
            const std::string interp =
                mesh.GetNormalsInterpolation().GetString();
            int mode = -1;  // 0 vertex, 1 faceVarying, 2 uniform, 3 constant
            if (interp == "vertex") mode = 0;
            else if (interp == "faceVarying") mode = 1;
            else if (interp == "uniform") mode = 2;
            else if (interp == "constant") mode = 3;
            else if (interp == "varying") {
                mode = (nAuth == numVerts) ? 0 : 1;
            }
            if (mode < 0) {
                if (nAuth == numVerts) mode = 0;
                else if (nAuth == cornerTotal) mode = 1;
                else if (nAuth == counts.size()) mode = 2;
                else if (nAuth >= 1) mode = 3;
            }
            if (mode == 0 && nAuth != numVerts) mode = -1;
            else if (mode == 1 && (nAuth != cornerTotal ||
                                   sm.cv.size() != cornerTotal)) mode = -1;
            else if (mode == 2 && nAuth != sm.fsize.size()) mode = -1;
            else if (mode == 3 && nAuth < 1) mode = -1;
            if (mode < 0 || sm.cv.size() != cornerTotal) return false;

            // Blend-shape normal offsets are per point and only valid for
            // vertex/varying normals (same limitation as OpenUSD's own
            // BakeSkinning). Add the weighted offsets to the rest normals and
            // normalize before skinning, matching ComputeDeformedNormals().
            PVec<double> blendN;
            if (mode == 0 && hasBlend && hasBlendN) {
                blendN.assign((std::size_t)numVerts * 3, 0.0);
                blendDeformNormals(blendN, (int)numVerts, t);
            }

            // Per-corner normals in the same corner order as sm.cv
            // (leftHanded winding was already reversed on the cage).
            out.assign(cornerTotal * 3, 0.0f);
            std::size_t off = 0;
            for (std::size_t f = 0; f < sm.fsize.size(); ++f) {
                const int c = sm.fsize[f];
                for (int k = 0; k < c; ++k) {
                    const std::size_t ci = off + (std::size_t)k;
                    std::size_t src = 0;
                    if (mode == 0) {
                        const int v = sm.cv[ci];
                        src = (v >= 0 && (std::size_t)v < nAuth)
                                  ? (std::size_t)v : 0;
                    } else if (mode == 1) {
                        const std::size_t oldCorner = off +
                            (std::size_t)(leftHanded ? (c - 1 - k) : k);
                        src = oldCorner < nAuth ? oldCorner : 0;
                    } else if (mode == 2) {
                        src = f < nAuth ? f : 0;
                    }
                    out[ci * 3 + 0] = authored[src][0];
                    out[ci * 3 + 1] = authored[src][1];
                    out[ci * 3 + 2] = authored[src][2];
                }
                off += (std::size_t)std::max(0, c);
            }

            for (std::size_t ci = 0; ci < cornerTotal; ++ci) {
                float n[3] = { out[ci * 3 + 0], out[ci * 3 + 1],
                               out[ci * 3 + 2] };
                const int v = (ci < sm.cv.size()) ? sm.cv[ci] : -1;
                if (!blendN.empty() && v >= 0 &&
                    (std::size_t)v < numVerts) {
                    n[0] += (float)blendN[(std::size_t)v * 3 + 0];
                    n[1] += (float)blendN[(std::size_t)v * 3 + 1];
                    n[2] += (float)blendN[(std::size_t)v * 3 + 2];
                    normalizeNormal3(n);
                }
                if (skinNMat && !skinNMat->empty() && v >= 0 && v < n0)
                    applyNormalMatrix(&(*skinNMat)[(std::size_t)v * 9], n);
                if (haveBakeN) applyNormalMatrix(bakeNMat, n);
                normalizeNormal3(n);
                out[ci * 3 + 0] = n[0];
                out[ci * 3 + 1] = n[1];
                out[ci * 3 + 2] = n[2];
            }
            return true;
        };

        PVec<float> cornerNormals;
        if (level == 0) {
            std::vector<double> skinNMat;
            if (refinedSkin) skinNormalMatrices(xordTc, gTc, convTc, skinNMat);
            expandAuthoredNormals(tc, refinedSkin ? &skinNMat : nullptr,
                                  cornerNormals);
        }

        // ---- shared buffers (a GeomSubset split reuses these verbatim) ----
        PVec<float> vf;
        pushJsonVerts(sm.verts, vf);
        json vertsRef = buffers.addF32(vf.data(), vf.size());
        const bool hasNormals = cornerNormals.size() == sm.cv.size() * 3 &&
                                !cornerNormals.empty();

        // Per-frame normals for animated / skinned meshes: the authored cage
        // normals at each point time sample, transformed by that frame's skin
        // normal matrix. The engine samples this track in
        // evaluateUsdNeutralArchiveFrame and renormalises, so Cycles sees the
        // same per-corner authored normals as the static path.
        if (!animJson.is_null() && hasNormals && !animTimeCodes.empty()) {
            PVec<float> flatNormals;
            flatNormals.reserve(animTimeCodes.size() *
                                (std::size_t)cornerTotal * 3);
            bool okN = true;
            for (std::size_t i = 0; i < animTimeCodes.size(); ++i) {
                std::vector<double> skinNMat;
                if (refinedSkin) {
                    std::vector<GfMatrix4d> xo;
                    GfMatrix4d g, cv;
                    if (!skinMatricesAt(UsdTimeCode(animTimeCodes[i]), xo, g,
                                        cv)) {
                        okN = false;
                        break;
                    }
                    skinNormalMatrices(xo, g, cv, skinNMat);
                }
                PVec<float> cn;
                if (!expandAuthoredNormals(UsdTimeCode(animTimeCodes[i]),
                                           refinedSkin ? &skinNMat : nullptr,
                                           cn) ||
                    cn.size() != (std::size_t)cornerTotal * 3) {
                    okN = false;
                    break;
                }
                flatNormals.insert(flatNormals.end(), cn.begin(), cn.end());
            }
            if (okN && flatNormals.size() ==
                           animTimeCodes.size() *
                               (std::size_t)cornerTotal * 3) {
                animJson["normals"] =
                    buffers.addF32(flatNormals.data(), flatNormals.size());
            }
        }

        auto buildMeshJson = [&](const PVec<char>* faceKeep,
                                 int material) -> json {
            json md;
            md["material"] = material;
            md["skin"] = skinIdx;
            md["numVertices"] = (int)(sm.verts.size() / 3);
            md["vertices"] = vertsRef;

            PVec<int> fcounts, fcv;
            PVec<double> fuv, fcol;
            PVec<float> fnorm;
            if (faceKeep) {
                std::size_t corner = 0;
                for (std::size_t f = 0; f < sm.fsize.size(); ++f) {
                    const int c = sm.fsize[f];
                    if (f < faceKeep->size() && (*faceKeep)[f]) {
                        fcounts.push_back(c);
                        if (c > 0) {
                            fcv.insert(fcv.end(),
                                       sm.cv.begin() + (std::ptrdiff_t)corner,
                                       sm.cv.begin() + (std::ptrdiff_t)(corner + (std::size_t)c));
                            if (hasUVs)
                                fuv.insert(fuv.end(),
                                           sm.cuv.begin() + (std::ptrdiff_t)(corner * 2),
                                           sm.cuv.begin() + (std::ptrdiff_t)((corner + (std::size_t)c) * 2));
                            if (hasVC)
                                fcol.insert(fcol.end(),
                                            sm.ccol.begin() + (std::ptrdiff_t)(corner * 3),
                                            sm.ccol.begin() + (std::ptrdiff_t)((corner + (std::size_t)c) * 3));
                            if (hasNormals)
                                fnorm.insert(fnorm.end(),
                                             cornerNormals.begin() + (std::ptrdiff_t)(corner * 3),
                                             cornerNormals.begin() + (std::ptrdiff_t)((corner + (std::size_t)c) * 3));
                        }
                    }
                    corner += (std::size_t)std::max(0, c);
                }
            } else {
                // Direct buffer emission below; only attributes that are
                // transformed further (UVs) or converted need local storage.
                if (hasUVs) fuv.assign(sm.cuv.begin(), sm.cuv.end());
                if (hasVC) fcol.assign(sm.ccol.begin(), sm.ccol.end());
                if (hasNormals) fnorm.assign(cornerNormals.begin(), cornerNormals.end());
            }

            const std::size_t faceCountN = faceKeep ? fcounts.size() : sm.fsize.size();
            const int* faceIdxPtr = faceKeep ? fcv.data() : sm.cv.data();
            const std::size_t faceIdxN = faceKeep ? fcv.size() : sm.cv.size();
            const int* faceCntPtr = faceKeep ? fcounts.data() : sm.fsize.data();
            md["numFaces"] = (int)faceCountN;
            md["faceIndices"] = buffers.addI32(faceIdxPtr, faceIdxN);
            md["faceCounts"] = buffers.addI32(faceCntPtr, faceCountN);
            md["hasUVs"] = false;
            md["texCoordComponents"] = 0;
            md["hasVertexColors"] = false;
            md["vertexColorsAreMaterial"] = false;
            const bool entryNormals = hasNormals &&
                                      fnorm.size() == faceIdxN * 3 &&
                                      !fnorm.empty();
            md["hasNormals"] = entryNormals;
            if (entryNormals) md["normals"] = buffers.addF32(fnorm.data(), fnorm.size());
            if (hasUVs) {
                // Bake this entry's material UsdTransform2d into the UVs
                // (the archive has one UV channel per mesh entry; subset
                // entries carry their own material, so this is exact there).
                if (material >= 0 && material < (int)materials.size()) {
                    const json& mm = materials[(std::size_t)material];
                    if (mm.contains("diffuseUVTransform") &&
                        mm["diffuseUVTransform"].is_array() &&
                        mm["diffuseUVTransform"].size() == 6) {
                        const json& x = mm["diffuseUVTransform"];
                        const double a = x[0].get<double>();
                        const double b = x[1].get<double>();
                        const double c = x[2].get<double>();
                        const double d2 = x[3].get<double>();
                        const double e = x[4].get<double>();
                        const double f2 = x[5].get<double>();
                        if (!(a == 1.0 && b == 0.0 && c == 0.0 &&
                              d2 == 0.0 && e == 1.0 && f2 == 0.0)) {
                            for (std::size_t k = 0; k + 1 < fuv.size(); k += 2) {
                                const double u = fuv[k];
                                const double v = fuv[k + 1];
                                fuv[k] = a * u + b * v + c;
                                fuv[k + 1] = d2 * u + e * v + f2;
                            }
                        }
                    }
                }
                PVec<float> u;
                pushJsonVerts(fuv, u);
                md["uvs"] = buffers.addF32(u.data(), u.size());
                md["hasUVs"] = true;
                md["texCoordComponents"] = 2;
            }
            // Per-map UV channels. `uvs` above carries the DIFFUSE map's uv
            // set + UsdTransform2d (the archive's standard channel, also what
            // the 3D viewport and ScanlineRender use). A material map whose
            // set/transform differs gets its own per-corner layer plus a
            // `<map>UVLayer` name on the material so Cycles can bind it per
            // texture (ImageTexture.vector <- UVMapNode(attribute=name)).
            // Expression-graph texture leaves carry their own `uvLayer` name
            // (each leaf can use a different UV set/transform) and are emitted
            // first; the legacy one-layer-per-map loop skips graph-owned slots.
            if (material >= 0 && material < (int)materials.size()) {
                json& mm = materials[(std::size_t)material];
                auto addUvLayer = [&](const std::string& layerName,
                                      const std::string& set,
                                      const json& xf) -> bool {
                    if (md.contains("uvLayers") && md["uvLayers"].is_array()) {
                        for (const json& ex : md["uvLayers"]) {
                            if (ex.is_object() &&
                                ex.value("name", std::string()) == layerName)
                                return true;
                        }
                    }
                    PVec<double> full;
                    bool got = emplaceCornerPrimvar(prim, set.c_str(), 2,
                                                    leftHanded, numVerts,
                                                    topo.fsize, origIdx, full, 0.0);
                    if (!got && set != "st")
                        got = emplaceCornerPrimvar(prim, "st", 2, leftHanded,
                                                   numVerts, topo.fsize, origIdx,
                                                   full, 0.0);
                    if (!got || full.size() != sm.cv.size() * 2) return false;
                    if (xf.is_array() && xf.size() == 6) {
                        const double a = xf[0].get<double>();
                        const double b = xf[1].get<double>();
                        const double c = xf[2].get<double>();
                        const double d2 = xf[3].get<double>();
                        const double e = xf[4].get<double>();
                        const double f2 = xf[5].get<double>();
                        if (!(a == 1.0 && b == 0.0 && c == 0.0 &&
                              d2 == 0.0 && e == 1.0 && f2 == 0.0)) {
                            for (std::size_t k = 0; k + 1 < full.size(); k += 2) {
                                const double uu = full[k];
                                const double vv = full[k + 1];
                                full[k] = a * uu + b * vv + c;
                                full[k + 1] = d2 * uu + e * vv + f2;
                            }
                        }
                    }
                    PVec<double> kept;
                    if (faceKeep) {
                        std::size_t corner = 0;
                        for (std::size_t f = 0; f < sm.fsize.size(); ++f) {
                            const int c = sm.fsize[f];
                            if (f < faceKeep->size() && (*faceKeep)[f] && c > 0)
                                kept.insert(
                                    kept.end(),
                                    full.begin() + (std::ptrdiff_t)(corner * 2),
                                    full.begin() + (std::ptrdiff_t)((corner + (std::size_t)c) * 2));
                            corner += (std::size_t)std::max(0, c);
                        }
                    } else {
                        kept = full;
                    }
                    if (kept.empty()) return false;
                    PVec<float> lf;
                    pushJsonVerts(kept, lf);
                    if (!md.contains("uvLayers")) md["uvLayers"] = json::array();
                    json le;
                    le["name"] = layerName;
                    le["uvs"] = buffers.addF32(lf.data(), lf.size());
                    md["uvLayers"].push_back(le);
                    return true;
                };

                static const char* const kGraphSlots[] = {
                    "diffuse", "roughness", "metallic", "specularTint",
                    "opacity", "emissive", "normal", "displacement"};
                for (const char* slot : kGraphSlots) {
                    const std::string sk(slot);
                    if (!mm.contains(sk + "Graph") ||
                        !mm[sk + "Graph"].is_object() ||
                        !mm[sk + "Graph"].contains("nodes")) continue;
                    const json& nodes = mm[sk + "Graph"]["nodes"];
                    if (!nodes.is_array()) continue;
                    for (const json& node : nodes) {
                        if (!node.is_object()) continue;
                        const std::string ntype =
                            node.value("type", std::string());
                        if (ntype != "tex" && ntype != "proc") continue;
                        if (!node.contains("uvLayer") ||
                            !node["uvLayer"].is_string()) continue;
                        const std::string layerName =
                            node["uvLayer"].get<std::string>();
                        if (layerName.empty()) continue;
                        std::string set = node.value("uvSet", std::string("st"));
                        if (set.empty()) set = "st";
                        const json xf = node.contains("uvTransform")
                                            ? node["uvTransform"] : json();
                        addUvLayer(layerName, set, xf);
                    }
                }

                static const char* const kMapSlots[] = {
                    "metallicRoughness", "opacity", "emissive", "normal",
                    "specularTint", "displacement"};
                const UvChain primaryChain =
                    uvChainForPrefix(mm, "diffuse");
                // Effective chain -> canonical layer name for this material.
                // The primary diffuse chain maps to "" (the standard `uvs`
                // channel); graph leaves already carry canonical names set at
                // material build time, and legacy slots emitted by earlier
                // meshes contribute their persisted `<map>UVLayer` names.
                std::vector<std::pair<UvChain, std::string>> chainNames;
                chainNames.push_back({primaryChain, std::string()});
                auto registerChain = [&](const UvChain& c,
                                         const std::string& name) {
                    for (const auto& p : chainNames) {
                        if (uvChainsEqual(p.first, c)) return;
                    }
                    chainNames.push_back({c, name});
                };
                for (const char* slot : kGraphSlots) {
                    const std::string sk(slot);
                    if (!mm.contains(sk + "Graph") ||
                        !mm[sk + "Graph"].is_object() ||
                        !mm[sk + "Graph"].contains("nodes") ||
                        !mm[sk + "Graph"]["nodes"].is_array()) continue;
                    for (const json& node : mm[sk + "Graph"]["nodes"]) {
                        if (!node.is_object()) continue;
                        const std::string ntype =
                            node.value("type", std::string());
                        if (ntype != "tex" && ntype != "proc") continue;
                        if (!node.contains("uvLayer") ||
                            !node["uvLayer"].is_string()) continue;
                        const std::string layerName =
                            node["uvLayer"].get<std::string>();
                        if (layerName.empty()) continue;
                        registerChain(uvChainForNode(node), layerName);
                    }
                }
                for (const char* slot : kMapSlots) {
                    const std::string sk(slot);
                    if (!mm.contains(sk + "UVLayer") ||
                        !mm[sk + "UVLayer"].is_string()) continue;
                    const std::string layerName =
                        mm[sk + "UVLayer"].get<std::string>();
                    if (layerName.empty()) continue;
                    registerChain(uvChainForPrefix(mm, slot), layerName);
                }
                auto canonicalChainName = [&](const UvChain& c,
                                              const std::string& candidate,
                                              bool& isNew) {
                    for (const auto& p : chainNames) {
                        if (uvChainsEqual(p.first, c)) {
                            isNew = false;
                            return p.second;
                        }
                    }
                    isNew = true;
                    return candidate;
                };
                for (const char* slot : kMapSlots) {
                    const std::string sk(slot);
                    if (sk == "metallicRoughness") {
                        if (mm.contains("roughnessGraph") &&
                            mm.contains("metallicGraph"))
                            continue;
                    } else if (mm.contains(sk + "Graph")) {
                        continue;
                    }
                    const UvChain chain =
                        uvChainForPrefix(mm, sk.c_str());
                    if (uvChainsEqual(chain, primaryChain))
                        continue;  // already in `uvs`
                    const std::string set = chain.set;
                    const json xf = mm.contains(sk + "UVTransform")
                                        ? mm[sk + "UVTransform"] : json();
                    const std::string candidate =
                        "UVL" + std::to_string(material) + "_" + slot;
                    bool isNew = false;
                    const std::string layerName =
                        canonicalChainName(chain, candidate, isNew);
                    if (layerName.empty())
                        continue;  // primary chain (empty canonical name)
                    if (addUvLayer(layerName, set, xf)) {
                        mm[sk + "UVLayer"] = layerName;
                        if (isNew) chainNames.push_back({chain, layerName});
                    }
                }
            }
            if (hasVC) {
                PVec<float> cf;
                pushJsonVerts(fcol, cf);
                md["vertexColors"] = buffers.addF32(cf.data(), cf.size());
                md["hasVertexColors"] = true;
            }
            // Primvar channels read by this entry's material graphs
            // (UsdPrimvarReader_float / _float3 leaves): per face-corner
            // values, emitted for non-subdivided meshes (level 0 topology ==
            // cage corner order).
            if (level == 0 && material >= 0 &&
                material < (int)materials.size()) {
                const json& mm = materials[(std::size_t)material];
                static const char* const kPvGraphSlots[] = {
                    "diffuseGraph", "roughnessGraph", "metallicGraph",
                    "opacityGraph", "emissiveGraph", "normalGraph",
                    "specularTintGraph", "displacementGraph"};
                std::vector<std::pair<std::string, int>> reqPvars;
                for (const char* gsk : kPvGraphSlots) {
                    if (!mm.contains(gsk) || !mm[gsk].is_object() ||
                        !mm[gsk].contains("nodes") ||
                        !mm[gsk]["nodes"].is_array())
                        continue;
                    for (const json& jn : mm[gsk]["nodes"]) {
                        if (!jn.is_object() ||
                            jn.value("type", std::string()) != "primvar")
                            continue;
                        const std::string nm =
                            jn.value("name", std::string());
                        if (nm.empty()) continue;
                        const int comps =
                            (jn.value("kind", std::string()) == "float") ? 1 : 3;
                        bool dup = false;
                        for (const auto& rp : reqPvars) {
                            if (rp.first == nm) { dup = true; break; }
                        }
                        if (!dup) reqPvars.push_back({nm, comps});
                    }
                }
                json pvArr = json::array();
                for (const auto& rp : reqPvars) {
                    PVec<double> full;
                    if (!emplaceCornerPrimvar(
                            prim, rp.first.c_str(), rp.second, leftHanded,
                            numVerts, topo.fsize, origIdx, full,
                            rp.second == 1 ? 0.0 : 1.0) ||
                        full.empty())
                        continue;
                    PVec<double> kept;
                    const PVec<double>* src = &full;
                    if (faceKeep) {
                        std::size_t corner = 0;
                        for (std::size_t f = 0; f < topo.fsize.size(); ++f) {
                            const int c = topo.fsize[f];
                            if (f < faceKeep->size() && (*faceKeep)[f] &&
                                c > 0) {
                                kept.insert(
                                    kept.end(),
                                    full.begin() + (std::ptrdiff_t)(corner * (std::size_t)rp.second),
                                    full.begin() + (std::ptrdiff_t)((corner + (std::size_t)c) * (std::size_t)rp.second));
                            }
                            corner += (std::size_t)std::max(0, c);
                        }
                        src = &kept;
                    }
                    if (src->empty()) continue;
                    PVec<float> pf;
                    pushJsonVerts(*src, pf);
                    json pe;
                    pe["name"] = rp.first;
                    pe["comps"] = rp.second;
                    pe["values"] = buffers.addF32(pf.data(), pf.size());
                    pvArr.push_back(pe);
                }
                if (!pvArr.empty()) md["primvars"] = pvArr;
            }
            if (!animJson.is_null()) md["anim"] = animJson;
            return md;
        };

        const int firstIndex = (int)meshes.size();
        if (!subsets || subsets->empty() || faceParent.empty()) {
            meshes.push_back(buildMeshJson(nullptr, matIdx));
            return firstIndex;
        }

        // GeomSubset materialBind split: one mesh entry per subset, sharing the
        // full point buffer. Any faces not covered keep the parent material.
        const std::size_t cageFaces = topo.fsize.size();
        PVec<char> covered(faceParent.size(), 0);
        PVec<char> keep(faceParent.size(), 0);
        for (const UsdPrim& sp : *subsets) {
            UsdGeomSubset sub(sp);
            VtIntArray idx;
            sub.GetIndicesAttr().Get(&idx);
            std::vector<char> cageMask(cageFaces, 0);
            for (int fi : idx) {
                if (fi >= 0 && (std::size_t)fi < cageFaces)
                    cageMask[(std::size_t)fi] = 1;
            }
            std::fill(keep.begin(), keep.end(), 0);
            bool any = false;
            for (std::size_t f = 0; f < faceParent.size(); ++f) {
                const int pf = faceParent[f];
                if (pf >= 0 && (std::size_t)pf < cageFaces &&
                    cageMask[(std::size_t)pf]) {
                    keep[f] = 1;
                    covered[f] = 1;
                    any = true;
                }
            }
            if (any) meshes.push_back(buildMeshJson(&keep, materialFor(sp)));
        }
        PVec<char> rest(faceParent.size(), 0);
        bool hasRest = false;
        for (std::size_t f = 0; f < rest.size(); ++f) {
            if (!covered[f]) { rest[f] = 1; hasRest = true; }
        }
        if (hasRest) meshes.push_back(buildMeshJson(&rest, matIdx));
        if (extra) {
            for (int i = firstIndex + 1; i < (int)meshes.size(); ++i)
                extra->push_back(i);
        }
        return firstIndex;
    }

    int emitMesh(const UsdPrim& prim) { return emitMeshImpl(prim, nullptr); }

    void worldColMajor(const UsdPrim& prim, float out[16]) {
        matIdentity(out);
        UsdGeomImageable img(prim);
        if (img) {
            GfMatrix4d m = img.ComputeLocalToWorldTransform(tc);
            float local[16];
            matColMajor(m, local);
            float root[16];
            rootMatrix(upAxis, metersPerUnit, root);
            matMul(root, local, out);
        } else {
            rootMatrix(upAxis, metersPerUnit, out);
        }
    }

    template <typename T>
    bool attrValue(const UsdPrim& prim, const char* name, T& out) {
        UsdAttribute a = prim.GetAttribute(TfToken(name));
        if (!a || !a.IsAuthored()) return false;
        return a.Get(&out, tc);
    }

    bool attrNum(const UsdPrim& prim, const char* name, double& out) {
        UsdAttribute a = prim.GetAttribute(TfToken(name));
        if (!a || !a.IsAuthored()) return false;
        VtValue v;
        if (!a.Get(&v, tc)) return false;
        return numFromValue(v, out);
    }

    // Token / string attribute (custom cycles:* camera settings).
    bool attrText(const UsdPrim& prim, const char* name, std::string& out) {
        UsdAttribute a = prim.GetAttribute(TfToken(name));
        if (!a || !a.IsAuthored()) return false;
        VtValue v;
        if (!a.Get(&v, tc)) return false;
        if (v.IsHolding<TfToken>()) {
            out = v.UncheckedGet<TfToken>().GetString();
            return true;
        }
        if (v.IsHolding<std::string>()) {
            out = v.UncheckedGet<std::string>();
            return true;
        }
        return false;
    }

    // Camera3D panoramaType UI index from a cycles:panorama_type token/string
    // (accepts Cycles socket ids, Blender RNA enum identifiers, and no-case
    // separators: "EQUIRECTANGULAR", "fisheye_equisolid", "FISHEYE_EQUISOLID"...).
    static int panoTypeIndexFromText(const std::string& s) {
        std::string k;
        for (std::size_t i = 0; i < s.size(); ++i) {
            const char ch = s[i];
            if (ch == '_' || ch == '-' || ch == ' ' || ch == '.') continue;
            k += (ch >= 'A' && ch <= 'Z') ? (char)(ch - 'A' + 'a') : ch;
        }
        if (k == "equirectangular") return 0;
        if (k == "equiangularcubemap" || k == "equiangularcubemapface") return 1;
        if (k == "mirrorball") return 2;
        if (k == "fisheyeequidistant") return 3;
        if (k == "fisheyeequisolid") return 4;
        if (k == "fisheyelenspolynomial") return 5;
        if (k == "centralcylindrical" || k == "panoramacentralcylindrical") return 6;
        return -1;
    }

    void collectCamera(const UsdPrim& prim) {
        json c;
        c["path"] = prim.GetPath().GetString();
        c["name"] = prim.GetName().GetString();
        float world[16];
        worldColMajor(prim, world);
        c["world"] = json::array();
        for (int i = 0; i < 16; ++i) c["world"].push_back(world[i]);
        c["focalLength"] = 50.0;
        c["hAperture"] = 20.955;
        c["vAperture"] = 15.2908;
        c["nearClip"] = 0.1;
        c["farClip"] = 1000000.0;
        c["orthographic"] = false;
        c["shiftX"] = 0.0;
        c["shiftY"] = 0.0;
        c["sensorFit"] = 1;
        c["fStop"] = 0.0;
        c["focusDistance"] = 0.0;

        double focal = 0.0, ha = 0.0, va = 0.0;
        const bool af = attrNum(prim, "focalLength", focal) && focal > 1e-9;
        const bool ah = attrNum(prim, "horizontalAperture", ha) && ha > 1e-9;
        const bool av = attrNum(prim, "verticalAperture", va) && va > 1e-9;
        if (af && focal < 1.0 && ah && ha > 1e-6) {
            const double ratioF = focal / ha;
            const double ratioV = av ? (va / ha) : 0.5625;
            const double stdH = 24.576;
            c["hAperture"] = stdH;
            c["vAperture"] = stdH * ratioV;
            c["focalLength"] = stdH * ratioF;
        } else if (af && focal < 1.0) {
            c["focalLength"] = 50.0;
            c["hAperture"] = 24.576;
            c["vAperture"] = 24.576 * 0.5625;
        } else {
            if (af) c["focalLength"] = focal;
            if (ah) c["hAperture"] = ha;
            if (av) c["vAperture"] = va;
        }

        double offx = 0.0, offy = 0.0;
        if (ah && ha > 1e-9 && attrNum(prim, "horizontalApertureOffset", offx)) {
            c["shiftX"] = offx / ha;
        }
        if (av && va > 1e-9 && attrNum(prim, "verticalApertureOffset", offy)) {
            c["shiftY"] = offy / va;
        }

        GfVec2f clip;
        if (attrValue(prim, "clippingRange", clip)) {
            const double mpu = metersPerUnit > 1e-9 ? metersPerUnit : 1.0;
            if (clip[0] > 0.0f) c["nearClip"] = clip[0] * mpu;
            if (clip[1] > clip[0]) c["farClip"] = clip[1] * mpu;
        }
        TfToken projection;
        if (attrValue(prim, "projection", projection)) {
            c["orthographic"] = (projection == UsdGeomTokens->orthographic);
        }
        double fstop = 0.0, focusDist = 0.0;
        if (attrNum(prim, "fStop", fstop) && fstop > 0.0) {
            c["fStop"] = fstop;
        }
        if (attrNum(prim, "focusDistance", focusDist) && focusDist > 0.0) {
            const double mpu = metersPerUnit > 1e-9 ? metersPerUnit : 1.0;
            c["focusDistance"] = focusDist * mpu;
        }

        // Panoramic (VR) camera settings from custom `cycles:*` attributes on
        // the camera prim (angles in radians, lens in mm â€” Cycles socket units).
        // panoType < 0 = not authored: perspective / orthographic camera.
        int panoType = -1;
        {
            std::string panoText;
            double panoNum = 0.0;
            if (attrText(prim, "cycles:panorama_type", panoText)) {
                panoType = panoTypeIndexFromText(panoText);
            }
            if (panoType < 0 && attrNum(prim, "cycles:panorama_type", panoNum)) {
                const int idx = (int)panoNum;
                if (idx >= 0 && idx <= 6) panoType = idx;
            }
        }
        if (panoType >= 0) {
            c["panoType"] = panoType;
            double v = 0.0;
            if (attrNum(prim, "cycles:fisheye_fov", v) && v > 0.0) c["fisheyeFov"] = v;
            if (attrNum(prim, "cycles:fisheye_lens", v) && v > 0.0) c["fisheyeLens"] = v;
            if (attrNum(prim, "cycles:latitude_min", v)) c["latitudeMin"] = v;
            if (attrNum(prim, "cycles:latitude_max", v)) c["latitudeMax"] = v;
            if (attrNum(prim, "cycles:longitude_min", v)) c["longitudeMin"] = v;
            if (attrNum(prim, "cycles:longitude_max", v)) c["longitudeMax"] = v;
            for (int i = 0; i < 5; ++i) {
                const std::string kn = "cycles:fisheye_polynomial_k" + std::to_string(i);
                if (attrNum(prim, kn.c_str(), v)) c["fisheyeK" + std::to_string(i)] = v;
            }
            if (attrNum(prim, "cycles:central_cylindrical_range_u_min", v)) c["cylUMin"] = v;
            if (attrNum(prim, "cycles:central_cylindrical_range_u_max", v)) c["cylUMax"] = v;
            if (attrNum(prim, "cycles:central_cylindrical_range_v_min", v)) c["cylVMin"] = v;
            if (attrNum(prim, "cycles:central_cylindrical_range_v_max", v)) c["cylVMax"] = v;
            if (attrNum(prim, "cycles:central_cylindrical_radius", v) && v > 1e-9) c["cylRadius"] = v;
            if (attrNum(prim, "cycles:interocular_distance", v) && v > 0.0) c["interocular"] = v;
            if (attrNum(prim, "cycles:convergence_distance", v) && v > 0.0) c["convergence"] = v;
            bool parallel = false;
            std::string modeText;
            if (attrText(prim, "cycles:convergence_mode", modeText)) {
                std::string k;
                for (std::size_t i = 0; i < modeText.size(); ++i) {
                    const char ch = modeText[i];
                    if (ch == '_' || ch == '-' || ch == ' ' || ch == '.') continue;
                    k += (ch >= 'A' && ch <= 'Z') ? (char)(ch - 'A' + 'a') : ch;
                }
                if (k == "parallel") parallel = true;
            }
            if (attrNum(prim, "cycles:convergence_mode", v) && (int)v == 1) parallel = true;
            if (parallel) c["convergenceMode"] = 1;
            bool pm = false;
            if (attrValue(prim, "cycles:use_pole_merge", pm) && pm) c["poleMerge"] = true;
            if (attrNum(prim, "cycles:pole_merge_angle_from", v)) c["poleMergeFrom"] = v;
            if (attrNum(prim, "cycles:pole_merge_angle_to", v)) c["poleMergeTo"] = v;
        }
        cameras.push_back(c);
    }

    void collectLight(const UsdPrim& prim) {
        const std::string type = prim.GetTypeName().GetString();
        json l;
        l["path"] = prim.GetPath().GetString();
        l["name"] = prim.GetName().GetString();
        l["type"] = type;
        float world[16];
        worldColMajor(prim, world);
        l["world"] = json::array();
        for (int i = 0; i < 16; ++i) l["world"].push_back(world[i]);
        l["kind"] = 0;
        l["color"] = json::array({1.0, 1.0, 1.0});
        l["intensity"] = 1.0;
        l["exposure"] = 0.0;
        l["radius"] = 0.5;
        l["width"] = 1.0;
        l["height"] = 1.0;
        l["length"] = 1.0;
        l["angle"] = 45.0;

        GfVec3f color;
        if (attrValue(prim, "inputs:color", color)) {
            l["color"] = json::array({color[0], color[1], color[2]});
        }
        double d = 0.0;
        if (attrNum(prim, "inputs:intensity", d)) l["intensity"] = d;
        if (attrNum(prim, "inputs:exposure", d)) l["exposure"] = d;

        if (type == "RectLight") {
            l["kind"] = 3;
            if (attrNum(prim, "inputs:width", d) && d > 1e-6) l["width"] = d;
            if (attrNum(prim, "inputs:height", d) && d > 1e-6) l["height"] = d;
        } else if (type == "DistantLight") {
            l["kind"] = 1;
            if (attrNum(prim, "inputs:angle", d) && d > 0.0) l["angle"] = d * 2.0;
            else l["angle"] = 0.53 * 2.0;
        } else if (type == "DomeLight") {
            l["kind"] = 4;
            SdfAssetPath tex;
            if (attrValue(prim, "inputs:texture:file", tex)) {
                std::string p = tex.GetResolvedPath();
                if (p.empty()) p = tex.GetAssetPath();
                p = resolveAsset(p, baseDir);
                std::error_code ec;
                if (!p.empty() && std::filesystem::is_regular_file(std::filesystem::path(p), ec)) {
                    l["textureFile"] = p;
                }
            }
        } else if (type == "DiskLight") {
            if (attrNum(prim, "inputs:radius", d) && d > 1e-6) l["radius"] = d;
        } else if (type == "CylinderLight") {
            if (attrNum(prim, "inputs:radius", d) && d > 1e-6) l["radius"] = d;
            if (attrNum(prim, "inputs:length", d) && d > 1e-6) l["length"] = d;
        } else {
            if (attrNum(prim, "inputs:radius", d) && d > 1e-6) l["radius"] = d;
        }
        {
            // UsdLuxShapingAPI IES profile (inputs:shaping:ies:file) -> Light3D
            // IES knob; Cycles renders it through ccl::IESLightNode.
            VtValue v;
            UsdAttribute iesAttr = prim.GetAttribute(TfToken("inputs:shaping:ies:file"));
            if (iesAttr && iesAttr.Get(&v, tc) && v.IsHolding<SdfAssetPath>()) {
                const SdfAssetPath& ap = v.UncheckedGet<SdfAssetPath>();
                std::string ip = ap.GetResolvedPath();
                if (ip.empty()) ip = ap.GetAssetPath();
                ip = resolveAsset(ip, baseDir);
                std::error_code ec;
                if (!ip.empty() &&
                    std::filesystem::is_regular_file(std::filesystem::path(ip), ec)) {
                    l["iesFile"] = ip;
                }
            }
            if (attrNum(prim, "inputs:shaping:ies:angleScale", d) &&
                std::abs(d) > 1e-9) {
                l["iesAngleScale"] = d;
            }
            UsdAttribute normAttr = prim.GetAttribute(TfToken("inputs:shaping:ies:normalize"));
            if (normAttr) {
                bool nb = false;
                if (normAttr.Get(&nb, tc) && nb) l["iesNormalize"] = true;
            }
        }
        lights.push_back(l);
    }

    void collectSceneObjects(const UsdPrim& prim) {
        const std::string type = prim.GetTypeName().GetString();
        const bool isCamera = (type == "Camera");
        const bool isLight = !type.empty() && type.size() >= 5 &&
                             type.compare(type.size() - 5, 5, "Light") == 0;
        if (isCamera || isLight) {
            json o;
            o["path"] = prim.GetPath().GetString();
            o["name"] = prim.GetName().GetString();
            o["type"] = type;
            sceneObjects.push_back(o);
            if (isCamera) collectCamera(prim);
            else collectLight(prim);
        }
        for (const UsdPrim& c : prim.GetChildren()) collectSceneObjects(c);
    }

    bool skipGuideSubtree(const UsdPrim& prim) {
        if (!keepGuides) {
            const std::string name = lowerStr(prim.GetName().GetString());
            if (name.rfind("wgt", 0) == 0) return true;
            if (name.find("fog") != std::string::npos) return true;
        }
        if (prim.IsA<UsdGeomImageable>()) {
            UsdGeomImageable img(prim);
            if (!keepGuides) {
                TfToken purpose;
                if (img.GetPurposeAttr().Get(&purpose) &&
                    (purpose == UsdGeomTokens->proxy ||
                     purpose == UsdGeomTokens->guide)) {
                    return true;
                }
            }
            if (img.ComputeVisibility(tc) == UsdGeomTokens->invisible) return true;
        }
        return false;
    }

    double curveRadiusCap(const std::vector<GfVec3d>& poly) {
        if (poly.size() < 2) return 0.0;
        std::vector<double> segs;
        segs.reserve(poly.size() - 1);
        for (std::size_t i = 0; i + 1 < poly.size(); ++i)
            segs.push_back((poly[i + 1] - poly[i]).GetLength());
        std::sort(segs.begin(), segs.end());
        const std::size_t n = segs.size();
        const double med = (n & 1) ? segs[n / 2]
                                   : 0.5 * (segs[n / 2 - 1] + segs[n / 2]);
        return 0.5 * med;
    }

    static GfVec3d evalBezier(const GfVec3d& p0, const GfVec3d& p1,
                              const GfVec3d& p2, const GfVec3d& p3, double t) {
        const double u = 1.0 - t;
        return p0 * (u * u * u) + p1 * (3.0 * u * u * t) +
               p2 * (3.0 * u * t * t) + p3 * (t * t * t);
    }

    static GfVec3d evalCatmull(const GfVec3d& p0, const GfVec3d& p1,
                               const GfVec3d& p2, const GfVec3d& p3, double t) {
        const GfVec3d m1 = (p2 - p0) * 0.5;
        const GfVec3d m2 = (p3 - p1) * 0.5;
        const double t2 = t * t, t3 = t2 * t;
        return p1 * (2 * t3 - 3 * t2 + 1) + m1 * (t3 - 2 * t2 + t) +
               p2 * (-2 * t3 + 3 * t2) + m2 * (t3 - t2);
    }

    static GfVec3d evalBspline(const GfVec3d& p0, const GfVec3d& p1,
                               const GfVec3d& p2, const GfVec3d& p3, double t) {
        const double u = 1.0 - t;
        return (p0 * (u * u * u) + p1 * (3 * t * t * t - 6 * t * t + 4) +
                p2 * (-3 * t * t * t + 3 * t * t + 3 * t + 1) +
                p3 * (t * t * t)) / 6.0;
    }

    // De Boor evaluation. When `W` matches `P` in size the curve is rational:
    // the control points are lifted to homogeneous coordinates (w*x, w*y, w*z, w)
    // and the result is projected back by dividing by the interpolated weight.
    static GfVec3d evalNurbs(const std::vector<GfVec3d>& P,
                             const std::vector<double>& W,
                             const double* knots, int order, double u) {
        const int n = (int)P.size();
        const int deg = order - 1;
        const bool rational = (W.size() == P.size());
        int k = deg;
        for (; k < n; ++k) {
            if (u >= knots[k] && u < knots[k + 1]) break;
        }
        if (k >= n) k = n - 1;
        if (k < deg) k = deg;
        std::vector<GfVec4d> d((std::size_t)deg + 1);
        for (int j = 0; j <= deg; ++j) {
            const int idx = j + k - deg;
            const double w = rational ? W[(std::size_t)idx] : 1.0;
            const GfVec3d& p = P[(std::size_t)idx];
            d[(std::size_t)j] = GfVec4d(p[0] * w, p[1] * w, p[2] * w, w);
        }
        for (int r = 1; r <= deg; ++r) {
            for (int j = deg; j >= r; --j) {
                const int lo = j + k - deg;
                const double den = knots[j + 1 + k - r] - knots[lo];
                const double a = (den > 1e-12)
                    ? (u - knots[lo]) / den : 0.0;
                d[(std::size_t)j] = d[(std::size_t)(j - 1)] * (1.0 - a) + d[(std::size_t)j] * a;
            }
        }
        const GfVec4d& h = d[(std::size_t)deg];
        if (std::abs(h[3]) > 1e-12)
            return GfVec3d(h[0] / h[3], h[1] / h[3], h[2] / h[3]);
        return GfVec3d(h[0], h[1], h[2]);
    }

    static void appendAdaptiveInterval(
        const std::function<GfVec3d(double)>& eval,
        const std::function<double(double)>& radius,
        double t0, const GfVec3d& p0, double r0,
        double t1, const GfVec3d& p1, double r1,
        int depth, double tol, int maxDepth,
        std::vector<GfVec3d>& outP, std::vector<double>& outR,
        long long* splits) {
        if (tol > 0.0 && depth < maxDepth) {
            const double tm = 0.5 * (t0 + t1);
            const GfVec3d pm = eval(tm);
            const double rm = radius(tm);
            const GfVec3d chordMid = (p0 + p1) * 0.5;
            const double dev = (pm - chordMid).GetLength();
            const double chord = (p1 - p0).GetLength();
            if (dev > tol * std::max(chord, 1e-12)) {
                if (splits) (*splits)++;
                appendAdaptiveInterval(eval, radius, t0, p0, r0, tm, pm, rm,
                                       depth + 1, tol, maxDepth, outP, outR,
                                       splits);
                appendAdaptiveInterval(eval, radius, tm, pm, rm, t1, p1, r1,
                                       depth + 1, tol, maxDepth, outP, outR,
                                       splits);
                return;
            }
        }
        outP.push_back(p1);
        outR.push_back(r1);
    }

    // Sample one curve span on local t in [0,1] with the usual uniform
    // `segSamples` breakpoints, then recursively refine any sub-interval whose
    // midpoint deviates from its chord by more than `adaptiveTol` (relative to
    // the chord length) up to `adaptiveDepth` levels.
    static void appendSpanSamples(
        const std::function<GfVec3d(double)>& eval,
        const std::function<double(double)>& radius,
        int segSamples, double adaptiveTol, int adaptiveDepth,
        std::vector<GfVec3d>& outP, std::vector<double>& outR,
        long long* splits) {
        const int steps = std::max(1, segSamples);
        std::vector<GfVec3d> bp((std::size_t)steps + 1);
        std::vector<double> br((std::size_t)steps + 1);
        for (int k = 0; k <= steps; ++k) {
            const double t = (double)k / steps;
            bp[(std::size_t)k] = eval(t);
            br[(std::size_t)k] = radius(t);
        }
        for (int k = 1; k <= steps; ++k) {
            appendAdaptiveInterval(
                eval, radius,
                (double)(k - 1) / steps, bp[(std::size_t)(k - 1)],
                br[(std::size_t)(k - 1)],
                (double)k / steps, bp[(std::size_t)k], br[(std::size_t)k],
                0, adaptiveTol, adaptiveDepth, outP, outR, splits);
        }
    }

    // Sample a curve's control polygon into tube spine points + radii.
    // Linear polylines keep every control point; cubic bases and NURBS are
    // evaluated per span (adaptive refinement inside each span); NURBS use de
    // Boor. Periodic NURBS follow the USD knot convention with the first and
    // last order-1 control points overlapping and the domain
    // [knots[order-1], knots[numPoints]].
    void sampleCurveGeometry(const UsdPrim& prim, const std::vector<GfVec3d>& poly,
                             int segSamples,
                             const std::function<double(int)>& radiusAt,
                             std::vector<GfVec3d>& outP,
                             std::vector<double>& outR,
                             const double* knots, int knotsLen,
                             int nurbsOrder,
                             const std::vector<double>& wts,
                             const GfVec2d* range,
                             double adaptiveTol, int adaptiveDepth,
                             long long* adaptiveSplits) {
        outP.clear();
        outR.clear();
        const int n = (int)poly.size();
        if (n < 2) return;
        auto push = [&](const GfVec3d& p, double r) {
            outP.push_back(p);
            outR.push_back(r);
        };
        auto lerpR = [&](int a, int b, double t) {
            return radiusAt(a) * (1.0 - t) + radiusAt(b) * t;
        };
        const int steps = std::max(1, segSamples);

        if (prim.IsA<UsdGeomNurbsCurves>()) {
            if (knots && knotsLen >= n + nurbsOrder && nurbsOrder >= 2) {
                const int deg = nurbsOrder - 1;
                // USD encodes periodic open knots by extrapolating both ends:
                // knots[0] != knots[1] and knots[-1] != knots[-2].
                const bool periodic =
                    knots[1] > knots[0] + 1e-9 &&
                    knots[knotsLen - 1] > knots[knotsLen - 2] + 1e-9;
                const int uniquePts = periodic ? std::max(1, n - deg) : n;
                double domA = knots[deg];
                double domB = knots[n];
                if (range) {
                    const double ra = std::max(domA, (*range)[0]);
                    const double rb = std::min(domB, (*range)[1]);
                    if (rb > ra + 1e-12) {
                        domA = ra;
                        domB = rb;
                    }
                }
                if (domB > domA + 1e-12) {
                    bool any = false;
                    auto radFor = [&](int j, double frac) -> double {
                        if (periodic) {
                            const int ia = (((j - deg) % uniquePts) +
                                            uniquePts) % uniquePts;
                            const int ib = (ia + 1) % uniquePts;
                            return radiusAt(ia) * (1.0 - frac) +
                                   radiusAt(ib) * frac;
                        }
                        const int ia = std::max(0, std::min(j - deg, n - 1));
                        const int ib = std::max(0, std::min(j - deg + 1, n - 1));
                        return lerpR(ia, ib, frac);
                    };
                    // Span containing u, preferring the span that starts at an
                    // interior knot, else the last nonzero span ending there.
                    auto spanFor = [&](double u) -> int {
                        int best = deg;
                        for (int j = deg; j < n; ++j) {
                            const double a = knots[j];
                            const double b = knots[j + 1];
                            if (b <= a + 1e-12) continue;
                            if (u >= a - 1e-12 && u <= b + 1e-12) {
                                if (u < b - 1e-12) return j;
                                best = j;
                            }
                        }
                        return best;
                    };
                    auto radiusAtU = [&](double u) -> double {
                        const int j = spanFor(u);
                        const double a = knots[j];
                        const double b = knots[j + 1];
                        const double frac = (b > a + 1e-12)
                            ? (u - a) / (b - a) : 0.0;
                        return radFor(j, frac);
                    };
                    push(evalNurbs(poly, wts, knots, nurbsOrder, domA),
                         radiusAtU(domA));
                    for (int j = deg; j < n; ++j) {
                        const double a = knots[j];
                        const double b = knots[j + 1];
                        if (b <= a + 1e-12) continue;
                        const double sa = std::max(a, domA);
                        const double sb = std::min(b, domB);
                        if (sb <= sa + 1e-12) continue;
                        any = true;
                        auto evalSpan = [&](double t) -> GfVec3d {
                            return evalNurbs(poly, wts, knots, nurbsOrder,
                                             sa + (sb - sa) * t);
                        };
                        auto radSpan = [&](double t) -> double {
                            const double u = sa + (sb - sa) * t;
                            const double frac = (u - a) / (b - a);
                            return radFor(j, frac);
                        };
                        appendSpanSamples(evalSpan, radSpan, steps,
                                          adaptiveTol, adaptiveDepth,
                                          outP, outR, adaptiveSplits);
                    }
                    if (any && outP.size() >= 2) return;
                    outP.clear();
                    outR.clear();
                }
            }
            for (int i = 0; i < n; ++i) push(poly[(std::size_t)i], radiusAt(i));
            return;
        }

        TfToken type, basis, wrap;
        UsdGeomBasisCurves bc(prim);
        if (bc) {
            bc.GetTypeAttr().Get(&type);
            bc.GetBasisAttr().Get(&basis);
            bc.GetWrapAttr().Get(&wrap);
        }
        const bool periodic = (wrap == UsdGeomTokens->periodic);
        const bool cubic = (type == UsdGeomTokens->cubic);

        if (cubic && basis == UsdGeomTokens->bezier && !periodic) {
            const int segs = (n - 1) / 3;
            if (segs >= 1) {
                push(evalBezier(poly[0], poly[1], poly[2], poly[3], 0.0),
                     radiusAt(0));
                for (int s = 0; s < segs; ++s) {
                    const int i = 3 * s;
                    auto evalSpan = [&, i](double t) -> GfVec3d {
                        return evalBezier(poly[(std::size_t)i],
                                          poly[(std::size_t)(i + 1)],
                                          poly[(std::size_t)(i + 2)],
                                          poly[(std::size_t)(i + 3)], t);
                    };
                    auto radSpan = [&, i](double t) -> double {
                        return lerpR(i, i + 3, t);
                    };
                    appendSpanSamples(evalSpan, radSpan, steps,
                                      adaptiveTol, adaptiveDepth,
                                      outP, outR, adaptiveSplits);
                }
                return;
            }
        }

        if (cubic && (basis == UsdGeomTokens->bspline ||
                      basis == UsdGeomTokens->catmullRom) && n >= 3) {
            const bool bspline = (basis == UsdGeomTokens->bspline);
            const int segs = periodic ? n : n - 1;
            auto idx = [&](int k) {
                if (periodic) return ((k % n) + n) % n;
                return std::max(0, std::min(n - 1, k));
            };
            auto segPoint = [&](int i, double t) -> GfVec3d {
                const GfVec3d& p0 = poly[(std::size_t)idx(i - 1)];
                const GfVec3d& p1 = poly[(std::size_t)idx(i)];
                const GfVec3d& p2 = poly[(std::size_t)idx(i + 1)];
                const GfVec3d& p3 = poly[(std::size_t)idx(i + 2)];
                return bspline ? evalBspline(p0, p1, p2, p3, t)
                               : evalCatmull(p0, p1, p2, p3, t);
            };
            push(segPoint(0, 0.0), radiusAt(0));
            for (int i = 0; i < segs; ++i) {
                auto evalSpan = [&, i](double t) -> GfVec3d {
                    return segPoint(i, t);
                };
                auto radSpan = [&, i](double t) -> double {
                    return lerpR(idx(i), idx(i + 1), t);
                };
                appendSpanSamples(evalSpan, radSpan, steps,
                                  adaptiveTol, adaptiveDepth,
                                  outP, outR, adaptiveSplits);
            }
            return;
        }

        // linear (or unsupported basis/wrap): authored polyline
        for (int i = 0; i < n; ++i) push(poly[(std::size_t)i], radiusAt(i));
    }

    bool buildCurveGeometryAt(const UsdPrim& prim, UsdTimeCode t,
                              double widthsScale, bool skinned,
                              const UsdSkelSkeleton& skel,
                              const UsdSkelSkinningQuery& skinQuery,
                              const UsdSkelSkeletonQuery& skelQuery,
                              const CurveBlendState& blend,
                              bool collectStats,
                              std::vector<double>& verts,
                              std::vector<int>& fi,
                              std::vector<int>& fc,
                              std::vector<float>& normals) {
        UsdGeomCurves curve(prim);
        VtArray<GfVec3f> pts;
        VtArray<int> counts;
        if (!curve.GetPointsAttr().Get(&pts, t) ||
            !curve.GetCurveVertexCountsAttr().Get(&counts, t)) {
            return false;
        }
        if (pts.empty() || counts.empty()) return false;
        // UsdSkel deform order: blend shapes on the base cage first, then
        // joint skinning of the deformed control points.
        std::vector<GfVec3d> P(pts.size());
        for (std::size_t i = 0; i < pts.size(); ++i) P[i] = GfVec3d(pts[i]);
        if (blend.hasBlend) blend.deformPoints(P, t);
        VtArray<GfMatrix4d> skinXforms;
        GfMatrix4d skinConv;
        if (skinned) {
            if (!skelQuery.ComputeSkinningTransforms(&skinXforms, t) ||
                skinXforms.empty()) {
                return false;
            }
            UsdGeomXformCache xc(t);
            const GfMatrix4d mw = xc.GetLocalToWorldTransform(prim);
            const GfMatrix4d sw = xc.GetLocalToWorldTransform(skel.GetPrim());
            skinConv = sw * mw.GetInverse();
            VtVec3fArray sp((std::size_t)P.size());
            for (std::size_t i = 0; i < P.size(); ++i)
                sp[i] = GfVec3f(P[i]);
            if (!skinQuery.ComputeSkinnedPoints(skinXforms, &sp, t))
                return false;
            for (std::size_t i = 0; i < sp.size(); ++i) {
                sp[i] = GfVec3f(skinConv.Transform(GfVec3d(sp[i])));
                P[i] = GfVec3d(sp[i]);
            }
        }
        VtArray<float> widths;
        bool haveW = false;
        {
            VtValue wv;
            if (curve.GetWidthsAttr().Get(&wv, t) &&
                wv.IsHolding<VtArray<float>>()) {
                widths = wv.UncheckedGet<VtArray<float>>();
                haveW = true;
            }
        }
        if (widthsScale <= 0) widthsScale = 1.0;
        std::vector<int> cnt(counts.begin(), counts.end());
        const bool perCurveWidth = haveW && (int)widths.size() == (int)cnt.size();
        auto cross = [](const GfVec3d& u, const GfVec3d& v) {
            return GfVec3d(u[1] * v[2] - u[2] * v[1],
                           u[2] * v[0] - u[0] * v[2],
                           u[0] * v[1] - u[1] * v[0]);
        };
        auto dot3 = [](const GfVec3d& u, const GfVec3d& v) {
            return u[0] * v[0] + u[1] * v[1] + u[2] * v[2];
        };
        auto radiusFor = [&](int ci, int gp) -> double {
            if (haveW && !widths.empty()) {
                const int wi = perCurveWidth
                    ? std::min(ci, (int)widths.size() - 1)
                    : std::min(gp, (int)widths.size() - 1);
                const double w = (double)widths[wi];
                if (w > 0) return w * 0.5 * widthsScale;
            }
            return 0.01 * widthsScale;
        };
        const double PI = 3.14159265358979323846;
        verts.clear();
        fi.clear();
        fc.clear();
        normals.clear();
        int cursor = 0;
        const int sides = std::max(3, std::min(16, envInt("NATRON_USD_CURVE_SIDES", 12)));
        const int segSamples =
            std::max(1, std::min(32, envInt("NATRON_USD_CURVE_SEGMENTS", 8)));
        double adaptiveTol = envDouble("NATRON_USD_CURVE_ADAPTIVE_TOL", 0.075);
        if (adaptiveTol < 0.0 || adaptiveTol != adaptiveTol) adaptiveTol = 0.0;
        const int adaptiveDepth =
            std::max(0, std::min(8, envInt("NATRON_USD_CURVE_ADAPTIVE_DEPTH", 4)));
        curveSides = sides;
        curveSegSamples = segSamples;
        curveAdaptiveTol = adaptiveTol;
        curveAdaptiveDepth = adaptiveDepth;
        const bool isNurbs = prim.IsA<UsdGeomNurbsCurves>();
        VtArray<double> nknots;
        VtArray<GfVec2d> nranges;
        std::vector<int> norders;
        if (isNurbs) {
            UsdGeomNurbsCurves nc(prim);
            nc.GetKnotsAttr().Get(&nknots);
            nc.GetRangesAttr().Get(&nranges, t);
            VtArray<int> ov;
            if (nc.GetOrderAttr().Get(&ov) && !ov.empty())
                norders.assign(ov.begin(), ov.end());
        }
        VtArray<GfVec3f> authoredNormals;
        bool haveNormals = false;
        {
            UsdGeomPointBased pb(prim);
            if (pb && pb.GetNormalsAttr().Get(&authoredNormals, t) &&
                authoredNormals.size() == P.size()) {
                haveNormals = true;
            }
        }
        if (haveNormals && blend.hasBlend && blend.hasBlendN) {
            std::vector<GfVec3d> N(P.size());
            for (std::size_t i = 0; i < P.size(); ++i)
                N[i] = GfVec3d(authoredNormals[i]);
            blend.deformNormals(N, t);
            for (std::size_t i = 0; i < N.size(); ++i) {
                const double len = N[i].GetLength();
                if (len > 1e-12) N[i] /= len;
                authoredNormals[i] = GfVec3f(N[i]);
            }
        }
        if (skinned && haveNormals) {
            VtVec3fArray sn = authoredNormals;
            if (!skinQuery.ComputeSkinnedNormals(skinXforms, &sn, t))
                return false;
            const GfMatrix4d nconv = skinConv.GetInverse().GetTranspose();
            for (std::size_t i = 0; i < sn.size(); ++i) {
                const GfVec3d nd = nconv.TransformDir(GfVec3d(sn[i]));
                GfVec3f n((float)nd[0], (float)nd[1], (float)nd[2]);
                const float len = n.GetLength();
                if (len > 1e-12f) n /= len;
                sn[i] = n;
            }
            authoredNormals = sn;
        }
        VtArray<double> nweights;
        if (isNurbs) {
            UsdGeomNurbsCurves nc(prim);
            nc.GetPointWeightsAttr().Get(&nweights);
        }
        const std::string profilePref = envStr("NATRON_USD_CURVE_PROFILE", "auto");
        const bool preferRibbon = (profilePref == "ribbon") ||
                                  (profilePref == "auto" && haveNormals);
        curveProfile = preferRibbon ? "ribbon" : "round";
        for (int ci = 0; ci < (int)cnt.size(); ++ci) {
            const int c = cnt[ci];
            if (c < 2 || cursor + c > (int)P.size()) {
                cursor += std::max(c, 0);
                continue;
            }
            const int pointBase = cursor;
            std::vector<double> curveW;
            if (nweights.size() == P.size())
                curveW.assign(nweights.begin() + pointBase,
                              nweights.begin() + pointBase + c);
            std::vector<GfVec3d> poly(P.begin() + cursor, P.begin() + cursor + c);
            cursor += c;
            const double rcap = curveRadiusCap(poly);
            auto radiusAt = [&](int gp) -> double {
                double r = radiusFor(ci, pointBase + std::min(gp, c - 1));
                if (rcap > 0) r = std::min(r, rcap);
                return r;
            };
            std::vector<GfVec3d> samp;
            std::vector<double> srad;
            const double* kPtr = nullptr;
            int kLen = 0;
            int norder = 4;
            if (isNurbs) {
                int off = 0;
                for (int j = 0; j < ci; ++j) {
                    const int oj = norders.empty()
                        ? 4 : norders[(std::size_t)std::min(j, (int)norders.size() - 1)];
                    off += cnt[(std::size_t)j] + oj;
                }
                norder = norders.empty()
                    ? 4 : norders[(std::size_t)std::min(ci, (int)norders.size() - 1)];
                kLen = c + norder;
                if (off + kLen <= (int)nknots.size())
                    kPtr = &nknots[(std::size_t)off];
            }
            const GfVec2d* rangePtr = nullptr;
            if (isNurbs && ci < (int)nranges.size())
                rangePtr = &nranges[(std::size_t)ci];
            long long adaptiveSplits = 0;
            sampleCurveGeometry(prim, poly, segSamples, radiusAt, samp, srad,
                                kPtr, kLen, norder, curveW, rangePtr,
                                adaptiveTol, adaptiveDepth, &adaptiveSplits);
            if (collectStats) {
                curvePrims++;
                curveControlPts += (long long)poly.size();
                curveOutPts += (long long)samp.size();
                curveAdaptiveSplits += adaptiveSplits;
            }
            if (samp.size() < 2) continue;
            const int base = (int)verts.size() / 3;
            auto pushNormal = [&](const GfVec3d& n) {
                normals.push_back((float)n[0]);
                normals.push_back((float)n[1]);
                normals.push_back((float)n[2]);
            };
            if (preferRibbon) {
                std::vector<GfVec3d> sideDir;
                std::vector<GfVec3d> ribbonNormals;
                sideDir.reserve(samp.size());
                ribbonNormals.reserve(samp.size());
                for (std::size_t pi = 0; pi < samp.size(); ++pi) {
                    const GfVec3d pt = samp[pi];
                    GfVec3d d = (pi + 1 < samp.size()) ? (samp[pi + 1] - pt)
                                                      : (pt - samp[pi - 1]);
                    double ln = d.GetLength();
                    if (ln <= 0) ln = 1;
                    d /= ln;
                    GfVec3d n(0, 1, 0);
                    if (haveNormals) {
                        int nearest = 0;
                        double best = 1e300;
                        for (int j = 0; j < c; ++j) {
                            const GfVec3d dv = poly[(std::size_t)j] - pt;
                            const double dd = dot3(dv, dv);
                            if (dd < best) { best = dd; nearest = j; }
                        }
                        n = GfVec3d(authoredNormals[(std::size_t)(pointBase + nearest)]);
                    }
                    GfVec3d side = n - d * dot3(n, d);
                    double sl = side.GetLength();
                    if (sl < 1e-9) {
                        const GfVec3d up = (std::abs(d[1]) < 0.9) ? GfVec3d(0, 1, 0)
                                                                  : GfVec3d(1, 0, 0);
                        side = cross(d, up);
                        sl = side.GetLength();
                    }
                    if (sl < 1e-12) side = GfVec3d(1, 0, 0);
                    else side /= sl;
                    sideDir.push_back(side);
                    // Ribbon face winding: width runs along `side`, length
                    // along the tangent `d`; the shading normal follows the
                    // geometric face normal.
                    GfVec3d gn = cross(side, d);
                    double gl = gn.GetLength();
                    if (gl < 1e-12) {
                        const GfVec3d up = (std::abs(d[1]) < 0.9) ? GfVec3d(0, 1, 0)
                                                                  : GfVec3d(1, 0, 0);
                        gn = cross(d, up);
                        gl = gn.GetLength();
                    }
                    if (gl < 1e-12) gn = GfVec3d(0, 1, 0);
                    else gn /= gl;
                    ribbonNormals.push_back(gn);
                }
                for (std::size_t pi = 0; pi < samp.size(); ++pi) {
                    const GfVec3d& side = sideDir[pi];
                    const double r = srad[pi];
                    const GfVec3d v0 = samp[pi] - side * r;
                    const GfVec3d v1 = samp[pi] + side * r;
                    verts.push_back(v0[0]); verts.push_back(v0[1]); verts.push_back(v0[2]);
                    verts.push_back(v1[0]); verts.push_back(v1[1]); verts.push_back(v1[2]);
                }
                for (int ri = 0; ri + 1 < (int)samp.size(); ++ri) {
                    const int a0 = base + ri * 2;
                    const int a1 = a0 + 1;
                    const int b0 = base + (ri + 1) * 2;
                    const int b1 = b0 + 1;
                    fi.push_back(a0); fi.push_back(a1);
                    fi.push_back(b1); fi.push_back(b0);
                    fc.push_back(4);
                    pushNormal(ribbonNormals[ri]);
                    pushNormal(ribbonNormals[ri]);
                    pushNormal(ribbonNormals[ri + 1]);
                    pushNormal(ribbonNormals[ri + 1]);
                }
                if (collectStats) curveRibbons++;
            } else {
                // Round tube with a rotation-minimizing (parallel transport)
                // frame so the cross-section does not twist where the tangent
                // passes near the reference up vector. Each vertex carries its
                // analytic radial normal, giving smooth shading independent of
                // the n-gon cross-section's face winding.
                std::vector<std::vector<GfVec3d>> rings;
                std::vector<std::vector<GfVec3d>> ringNormals;
                rings.reserve(samp.size());
                ringNormals.reserve(samp.size());
                GfVec3d prevD(0, 0, 0), prevA(0, 0, 0);
                for (std::size_t pi = 0; pi < samp.size(); ++pi) {
                    const GfVec3d pt = samp[pi];
                    GfVec3d d = (pi + 1 < samp.size()) ? (samp[pi + 1] - pt)
                                                      : (pt - samp[pi - 1]);
                    double ln = d.GetLength();
                    if (ln <= 0) ln = 1;
                    d /= ln;
                    GfVec3d a;
                    if (pi == 0) {
                        const GfVec3d up = (std::abs(d[1]) < 0.9) ? GfVec3d(0, 1, 0)
                                                                  : GfVec3d(1, 0, 0);
                        a = cross(d, up);
                    } else {
                        GfVec3d axis = cross(prevD, d);
                        const double s = axis.GetLength();
                        const double cang = dot3(prevD, d);
                        if (s < 1e-9) {
                            a = prevA;
                        } else {
                            axis /= s;
                            const double ang = std::atan2(s, cang);
                            const double ca = std::cos(ang), sa = std::sin(ang);
                            a = prevA * ca + cross(axis, prevA) * sa +
                                axis * (dot3(axis, prevA) * (1.0 - ca));
                        }
                        a = a - d * dot3(a, d);
                    }
                    double al = a.GetLength();
                    if (al < 1e-12) {
                        const GfVec3d up = (std::abs(d[1]) < 0.9) ? GfVec3d(0, 1, 0)
                                                                  : GfVec3d(1, 0, 0);
                        a = cross(d, up);
                        al = a.GetLength();
                        if (al < 1e-12) a = GfVec3d(1, 0, 0);
                        else a /= al;
                    } else {
                        a /= al;
                    }
                    const GfVec3d b = cross(d, a);
                    const double r = srad[pi];
                    std::vector<GfVec3d> ring;
                    std::vector<GfVec3d> rn;
                    ring.reserve(sides);
                    rn.reserve(sides);
                    for (int s = 0; s < sides; ++s) {
                        const double ang = 2.0 * PI * s / sides;
                        const GfVec3d radial = a * std::cos(ang) + b * std::sin(ang);
                        ring.push_back(pt + radial * r);
                        rn.push_back(radial);
                    }
                    rings.push_back(std::move(ring));
                    ringNormals.push_back(std::move(rn));
                    prevD = d;
                    prevA = a;
                }
                for (const auto& ring : rings) {
                    for (const auto& v : ring) {
                        verts.push_back(v[0]);
                        verts.push_back(v[1]);
                        verts.push_back(v[2]);
                    }
                }
                for (int ri = 0; ri + 1 < (int)rings.size(); ++ri) {
                    for (int s = 0; s < sides; ++s) {
                        const int s2 = (s + 1) % sides;
                        const int a0 = base + ri * sides + s;
                        const int a1 = base + ri * sides + s2;
                        const int b0 = base + (ri + 1) * sides + s;
                        const int b1 = base + (ri + 1) * sides + s2;
                        fi.push_back(a0); fi.push_back(a1);
                        fi.push_back(b1); fi.push_back(b0);
                        fc.push_back(4);
                        pushNormal(ringNormals[(std::size_t)ri][(std::size_t)s]);
                        pushNormal(ringNormals[(std::size_t)ri][(std::size_t)s2]);
                        pushNormal(ringNormals[(std::size_t)ri + 1][(std::size_t)s2]);
                        pushNormal(ringNormals[(std::size_t)ri + 1][(std::size_t)s]);
                    }
                }
            }
        }
        return !fc.empty();
    }

    int tessellateCurves(const UsdPrim& prim, double widthsScale) {
        UsdSkelSkeleton skel;
        UsdSkelCache* scache = nullptr;
        bool skinned = skinSetup(prim, skel, &scache);
        UsdSkelSkinningQuery skinQuery;
        UsdSkelSkeletonQuery skelQuery;
        if (skinned) {
            skinQuery = scache->GetSkinningQuery(prim);
            skelQuery = scache->GetSkelQuery(skel);
            if (!skinQuery.HasJointInfluences()) skinned = false;
        }
        CurveBlendState blend;
        setupCurveBlend(prim, skinned, skinQuery, skelQuery, blend);
        const bool blendActive = blend.hasBlend && (bool)blend.animQuery;
        std::vector<double> verts;
        std::vector<int> fi, fc;
        std::vector<float> normals;
        if (!buildCurveGeometryAt(prim, tc, widthsScale, skinned, skel,
                                  skinQuery, skelQuery, blend, true,
                                  verts, fi, fc, normals) ||
            fc.empty()) {
            return -1;
        }
        json md;
        md["material"] = materialFor(prim);
        md["skin"] = -1;
        md["numVertices"] = (int)(verts.size() / 3);
        md["numFaces"] = (int)fc.size();
        std::vector<float> vf(verts.size());
        for (std::size_t i = 0; i < verts.size(); ++i) vf[i] = (float)verts[i];
        md["vertices"] = buffers.addF32(vf.data(), vf.size());
        md["faceIndices"] = buffers.addI32(fi.data(), fi.size());
        md["faceCounts"] = buffers.addI32(fc.data(), fc.size());
        if (normals.size() == fi.size() * 3 && !normals.empty()) {
            md["normals"] = buffers.addF32(normals.data(), normals.size());
            md["hasNormals"] = true;
        } else {
            md["hasNormals"] = false;
        }
        md["hasUVs"] = false;
        md["texCoordComponents"] = 0;
        md["hasVertexColors"] = false;
        md["vertexColorsAreMaterial"] = false;

        if (skinned || blendActive) {
            std::vector<double> ts;
            if (stage->HasAuthoredTimeCodeRange() &&
                stage->GetEndTimeCode() > stage->GetStartTimeCode()) {
                for (double t = stage->GetStartTimeCode();
                     t <= stage->GetEndTimeCode() + 0.5; t += 1.0)
                    ts.push_back(t);
            } else {
                std::set<double> tset;
                std::vector<double> samples;
                UsdGeomCurves curve(prim);
                if (curve.GetPointsAttr().GetTimeSamples(&samples))
                    tset.insert(samples.begin(), samples.end());
                if (blendActive) {
                    UsdSkelBindingAPI api(prim);
                    UsdPrim ap = api ? api.GetInheritedAnimationSource()
                                     : UsdPrim();
                    if (ap) {
                        UsdSkelAnimation anim(ap);
                        if (anim &&
                            anim.GetBlendShapeWeightsAttr().GetTimeSamples(
                                &samples)) {
                            tset.insert(samples.begin(), samples.end());
                        }
                    }
                }
                if (tset.size() >= 2)
                    ts.assign(tset.begin(), tset.end());
            }
            if (ts.size() >= 2) {
                const double tps_ = (tps > 1e-9) ? tps : 24.0;
                std::vector<float> flat, flatNormals;
                std::vector<double> times;
                bool ok = true;
                for (double t : ts) {
                    std::vector<double> fv;
                    std::vector<int> ffi, ffc;
                    std::vector<float> ffn;
                    if (!buildCurveGeometryAt(prim, UsdTimeCode(t), widthsScale,
                                              skinned, skel, skinQuery,
                                              skelQuery, blend, false,
                                              fv, ffi, ffc, ffn) ||
                        ffi != fi || ffc != fc ||
                        ffn.size() != fi.size() * 3) {
                        ok = false;
                        break;
                    }
                    for (double x : fv) flat.push_back((float)x);
                    flatNormals.insert(flatNormals.end(), ffn.begin(),
                                       ffn.end());
                    times.push_back(t / tps_);
                    allAnimTimes.push_back(t / tps_);
                }
                if (ok && !times.empty()) {
                    json a;
                    a["times"] = json::array();
                    for (double t : times) a["times"].push_back(t);
                    a["points"] = buffers.addF32(flat.data(), flat.size());
                    if (flatNormals.size() ==
                        times.size() * fi.size() * 3) {
                        a["normals"] = buffers.addF32(flatNormals.data(),
                                                      flatNormals.size());
                    }
                    md["anim"] = a;
                }
            }
        }

        const int idx = (int)meshes.size();
        meshes.push_back(md);
        return idx;
    }

    bool curveDuplicate(const UsdPrim& prim) {
        UsdGeomCurves curve(prim);
        VtArray<GfVec3f> pts;
        VtArray<int> counts;
        if (!curve.GetPointsAttr().Get(&pts, tc) || pts.empty()) return false;
        UsdGeomXformCache xc(tc);
        GfMatrix4d wm = xc.GetLocalToWorldTransform(prim);
        std::string sig = prim.GetTypeName().GetString();
        sig += "|";
        for (int c : counts) { sig += std::to_string(c); sig += ","; }
        sig += "|";
        char buf[64];
        for (std::size_t i = 0; i < pts.size(); ++i) {
            const GfVec3d wp = wm.Transform(GfVec3d(pts[i]));
            for (int k = 0; k < 3; ++k) {
                std::snprintf(buf, sizeof(buf), "%.3f,", wp[k]);
                sig += buf;
            }
        }
        const std::size_t h = std::hash<std::string>{}(sig);
        if (curveSigs.count(h)) return true;
        curveSigs.insert(h);
        return false;
    }

    std::vector<std::tuple<int, std::string, std::string>>
    collectPrototypeMeshes(const UsdPrim& protoPrim) {
        std::vector<std::tuple<int, std::string, std::string>> out;
        float ident[16];
        matIdentity(ident);
        std::function<void(const UsdPrim&, const float*)> rec =
            [&](const UsdPrim& prim, const float* acc) {
                if (skipGuideSubtree(prim)) return;
                float m[16];
                matIdentity(m);
                UsdGeomXformable x(prim);
                if (x) {
                    GfMatrix4d lm;
                    bool r = false;
                    if (x.GetLocalTransformation(&lm, &r, tc)) matColMajor(lm, m);
                }
                float combined[16];
                for (int col = 0; col < 4; ++col) {
                    for (int row = 0; row < 4; ++row) {
                        float s = 0;
                        for (int k = 0; k < 4; ++k) s += acc[k * 4 + row] * m[col * 4 + k];
                        combined[col * 4 + row] = s;
                    }
                }
                if (prim.IsA<UsdGeomMesh>()) {
                    const int mi = emitMeshImpl(prim, combined);
                    if (mi >= 0) out.push_back(std::make_tuple(
                        mi, prim.GetPath().GetString(), prim.GetName().GetString()));
                } else if (isPrimitiveGprim(prim)) {
                    std::vector<double> V;
                    std::vector<int> FI, FC;
                    std::vector<float> UV;
                    if (buildPrimitiveGeometry(prim, V, FI, FC, UV)) {
                        for (std::size_t vi = 0; vi + 2 < V.size(); vi += 3) {
                            const double x = V[vi], y = V[vi + 1], z = V[vi + 2];
                            V[vi] = (double)combined[0] * x + (double)combined[4] * y +
                                    (double)combined[8] * z + (double)combined[12];
                            V[vi + 1] = (double)combined[1] * x + (double)combined[5] * y +
                                        (double)combined[9] * z + (double)combined[13];
                            V[vi + 2] = (double)combined[2] * x + (double)combined[6] * y +
                                        (double)combined[10] * z + (double)combined[14];
                        }
                        const int mi = emitRawMesh(prim, V, FI, FC, UV);
                        if (mi >= 0) out.push_back(std::make_tuple(
                            mi, prim.GetPath().GetString(), prim.GetName().GetString()));
                    }
                }
                for (const UsdPrim& c : prim.GetChildren()) rec(c, combined);
            };
        rec(protoPrim, ident);
        return out;
    }

    int emitRawMesh(const UsdPrim& prim, const std::vector<double>& verts,
                    const std::vector<int>& fi, const std::vector<int>& fc,
                    const std::vector<float>& uvs = std::vector<float>()) {
        if (fc.empty() || verts.empty()) return -1;
        json md;
        md["material"] = materialFor(prim);
        md["skin"] = -1;
        md["numVertices"] = (int)(verts.size() / 3);
        md["numFaces"] = (int)fc.size();
        std::vector<float> vf(verts.size());
        for (std::size_t i = 0; i < verts.size(); ++i) vf[i] = (float)verts[i];
        md["vertices"] = buffers.addF32(vf.data(), vf.size());
        md["faceIndices"] = buffers.addI32(fi.data(), fi.size());
        md["faceCounts"] = buffers.addI32(fc.data(), fc.size());
        if (!uvs.empty() && uvs.size() == fi.size() * 2) {
            md["uvs"] = buffers.addF32(uvs.data(), uvs.size());
            md["hasUVs"] = true;
            md["texCoordComponents"] = 2;
        } else {
            md["hasUVs"] = false;
            md["texCoordComponents"] = 0;
        }
        md["hasVertexColors"] = false;
        md["vertexColorsAreMaterial"] = false;
        const int idx = (int)meshes.size();
        meshes.push_back(md);
        return idx;
    }

    // Rotate canonical Y-up primitive coordinates onto the requested USD
    // `axis` (orientation-preserving, so windings stay outward).
    static void axisFromY(const TfToken& axis, double x, double y, double z,
                          double& ox, double& oy, double& oz) {
        if (axis == UsdGeomTokens->x) { ox = y; oy = -x; oz = z; }
        else if (axis == UsdGeomTokens->z) { ox = x; oy = -z; oz = y; }
        else { ox = x; oy = y; oz = z; }
    }

    bool buildPrimitiveGeometry(const UsdPrim& prim, std::vector<double>& V,
                                std::vector<int>& FI, std::vector<int>& FC,
                                std::vector<float>& UV) {
        const double PI = 3.14159265358979323846;
        auto addV = [&](double x, double y, double z) -> int {
            const int i = (int)(V.size() / 3);
            V.push_back(x); V.push_back(y); V.push_back(z);
            return i;
        };
        auto addQuad = [&](int a, int b, int c, int d,
                           float ua, float va, float ub, float vb,
                           float uc, float vc, float ud, float vd) {
            FI.push_back(a); FI.push_back(b); FI.push_back(c); FI.push_back(d);
            FC.push_back(4);
            UV.push_back(ua); UV.push_back(va);
            UV.push_back(ub); UV.push_back(vb);
            UV.push_back(uc); UV.push_back(vc);
            UV.push_back(ud); UV.push_back(vd);
        };
        auto addTri = [&](int a, int b, int c,
                          float ua, float va, float ub, float vb,
                          float uc, float vc) {
            FI.push_back(a); FI.push_back(b); FI.push_back(c);
            FC.push_back(3);
            UV.push_back(ua); UV.push_back(va);
            UV.push_back(ub); UV.push_back(vb);
            UV.push_back(uc); UV.push_back(vc);
        };

        if (prim.IsA<UsdGeomCube>()) {
            double sz = 2.0;
            UsdGeomCube(prim).GetSizeAttr().Get(&sz, tc);
            const double h = sz * 0.5;
            const double c[8][3] = {
                {-h, -h, -h}, {h, -h, -h}, {h, h, -h}, {-h, h, -h},
                {-h, -h, h}, {h, -h, h}, {h, h, h}, {-h, h, h}
            };
            for (const auto& p : c) addV(p[0], p[1], p[2]);
            static const int q[6][4] = {
                {1, 2, 6, 5}, {3, 0, 4, 7}, {2, 3, 7, 6},
                {0, 1, 5, 4}, {4, 5, 6, 7}, {3, 2, 1, 0}
            };
            for (const auto& f : q) {
                addQuad(f[0], f[1], f[2], f[3],
                        0.f, 0.f, 1.f, 0.f, 1.f, 1.f, 0.f, 1.f);
            }
        } else if (prim.IsA<UsdGeomPlane>()) {
            UsdGeomPlane pl(prim);
            double w = 2.0, l = 2.0;
            pl.GetWidthAttr().Get(&w, tc);
            pl.GetLengthAttr().Get(&l, tc);
            TfToken axis = UsdGeomTokens->z;
            pl.GetAxisAttr().Get(&axis, tc);
            const double hw = w * 0.5, hl = l * 0.5;
            auto put = [&](double u, double v) -> int {
                if (axis == UsdGeomTokens->x) return addV(0.0, u, v);
                if (axis == UsdGeomTokens->y) return addV(u, 0.0, -v);
                return addV(u, v, 0.0);
            };
            const int a = put(-hw, -hl), b = put(hw, -hl),
                      c = put(hw, hl), d = put(-hw, hl);
            addQuad(a, b, c, d, 0.f, 0.f, 1.f, 0.f, 1.f, 1.f, 0.f, 1.f);
        } else if (prim.IsA<UsdGeomSphere>()) {
            double r = 1.0;
            UsdGeomSphere(prim).GetRadiusAttr().Get(&r, tc);
            const int stacks = 16, slices = 24;
            std::vector<std::vector<int>> idx(
                (std::size_t)stacks + 1, std::vector<int>((std::size_t)slices + 1));
            for (int i = 0; i <= stacks; ++i) {
                const double phi = PI * (double)i / stacks;
                for (int j = 0; j <= slices; ++j) {
                    const double th = 2.0 * PI * (double)j / slices;
                    idx[(std::size_t)i][(std::size_t)j] = addV(
                        r * std::sin(phi) * std::cos(th),
                        r * std::cos(phi),
                        r * std::sin(phi) * std::sin(th));
                }
            }
            for (int i = 0; i < stacks; ++i) {
                const float v0 = 1.0f - (float)i / stacks;
                const float v1 = 1.0f - (float)(i + 1) / stacks;
                for (int j = 0; j < slices; ++j) {
                    const float u0 = (float)j / slices;
                    const float u1 = (float)(j + 1) / slices;
                    const int a = idx[(std::size_t)i][(std::size_t)j];
                    const int b = idx[(std::size_t)i][(std::size_t)j + 1];
                    const int c = idx[(std::size_t)i + 1][(std::size_t)j + 1];
                    const int d = idx[(std::size_t)i + 1][(std::size_t)j];
                    if (i == 0) {
                        addTri(a, c, d, u0, v0, u1, v1, u0, v1);
                    } else if (i == stacks - 1) {
                        addTri(a, b, c, u0, v0, u1, v0, u1, v1);
                    } else {
                        addQuad(a, b, c, d, u0, v0, u1, v0, u1, v1, u0, v1);
                    }
                }
            }
        } else if (prim.IsA<UsdGeomCylinder>()) {
            UsdGeomCylinder cy(prim);
            double r = 1.0, h = 2.0;
            cy.GetRadiusAttr().Get(&r, tc);
            cy.GetHeightAttr().Get(&h, tc);
            TfToken axis = UsdGeomTokens->y;
            cy.GetAxisAttr().Get(&axis, tc);
            const int slices = 24;
            std::vector<int> bot((std::size_t)slices), top((std::size_t)slices);
            for (int j = 0; j < slices; ++j) {
                const double th = 2.0 * PI * (double)j / slices;
                double x, y, z;
                axisFromY(axis, r * std::cos(th), -h * 0.5, r * std::sin(th), x, y, z);
                bot[(std::size_t)j] = addV(x, y, z);
                axisFromY(axis, r * std::cos(th), h * 0.5, r * std::sin(th), x, y, z);
                top[(std::size_t)j] = addV(x, y, z);
            }
            double x, y, z;
            axisFromY(axis, 0.0, h * 0.5, 0.0, x, y, z);
            const int ct = addV(x, y, z);
            axisFromY(axis, 0.0, -h * 0.5, 0.0, x, y, z);
            const int cb = addV(x, y, z);
            for (int j = 0; j < slices; ++j) {
                const int j2 = (j + 1) % slices;
                const float u0 = (float)j / slices;
                const float u1 = (float)(j + 1) / slices;
                addQuad(bot[(std::size_t)j], top[(std::size_t)j],
                        top[(std::size_t)j2], bot[(std::size_t)j2],
                        u0, 0.f, u0, 1.f, u1, 1.f, u1, 0.f);
                addTri(ct, top[(std::size_t)j2], top[(std::size_t)j],
                       0.5f, 0.5f, u1, 0.5f, u0, 0.5f);
                addTri(cb, bot[(std::size_t)j], bot[(std::size_t)j2],
                       0.5f, 0.5f, u0, 0.5f, u1, 0.5f);
            }
        } else if (prim.IsA<UsdGeomCone>()) {
            UsdGeomCone co(prim);
            double r = 1.0, h = 2.0;
            co.GetRadiusAttr().Get(&r, tc);
            co.GetHeightAttr().Get(&h, tc);
            TfToken axis = UsdGeomTokens->y;
            co.GetAxisAttr().Get(&axis, tc);
            const int slices = 24;
            std::vector<int> ring((std::size_t)slices);
            for (int j = 0; j < slices; ++j) {
                const double th = 2.0 * PI * (double)j / slices;
                double x, y, z;
                axisFromY(axis, r * std::cos(th), -h * 0.5, r * std::sin(th), x, y, z);
                ring[(std::size_t)j] = addV(x, y, z);
            }
            double x, y, z;
            axisFromY(axis, 0.0, h * 0.5, 0.0, x, y, z);
            const int apex = addV(x, y, z);
            axisFromY(axis, 0.0, -h * 0.5, 0.0, x, y, z);
            const int cb = addV(x, y, z);
            for (int j = 0; j < slices; ++j) {
                const int j2 = (j + 1) % slices;
                const float u0 = (float)j / slices;
                const float u1 = (float)(j + 1) / slices;
                addTri(ring[(std::size_t)j2], ring[(std::size_t)j], apex,
                       u1, 0.f, u0, 0.f, 0.5f * (u0 + u1), 1.f);
                addTri(cb, ring[(std::size_t)j], ring[(std::size_t)j2],
                       0.5f, 0.5f, u0, 0.5f, u1, 0.5f);
            }
        } else if (prim.IsA<UsdGeomCapsule>()) {
            UsdGeomCapsule cap(prim);
            double r = 1.0, h = 2.0;
            cap.GetRadiusAttr().Get(&r, tc);
            cap.GetHeightAttr().Get(&h, tc);
            TfToken axis = UsdGeomTokens->y;
            cap.GetAxisAttr().Get(&axis, tc);
            const int hemi = 8, slices = 24;
            struct Row { double y, rad; float v; };
            std::vector<Row> rows;
            for (int i = 0; i <= hemi; ++i) {
                const double phi = (PI * 0.5) * i / hemi;
                rows.push_back({ h * 0.5 + r * std::cos(phi), r * std::sin(phi),
                                 (float)(1.0 - 0.5 * (double)i / hemi) });
            }
            for (int i = 0; i <= hemi; ++i) {
                const double phi = PI * 0.5 + (PI * 0.5) * i / hemi;
                rows.push_back({ -h * 0.5 + r * std::cos(phi), r * std::sin(phi),
                                 (float)(0.5 - 0.5 * (double)i / hemi) });
            }
            const int nr = (int)rows.size();
            std::vector<std::vector<int>> idx(
                (std::size_t)nr, std::vector<int>((std::size_t)slices + 1));
            for (int i = 0; i < nr; ++i) {
                for (int j = 0; j <= slices; ++j) {
                    const double th = 2.0 * PI * (double)j / slices;
                    double x, yy, z;
                    axisFromY(axis, rows[(std::size_t)i].rad * std::cos(th),
                              rows[(std::size_t)i].y,
                              rows[(std::size_t)i].rad * std::sin(th), x, yy, z);
                    idx[(std::size_t)i][(std::size_t)j] = addV(x, yy, z);
                }
            }
            for (int i = 0; i + 1 < nr; ++i) {
                const bool topPole = rows[(std::size_t)i].rad <= 1e-12;
                const bool botPole = rows[(std::size_t)i + 1].rad <= 1e-12;
                const float v0 = rows[(std::size_t)i].v;
                const float v1 = rows[(std::size_t)i + 1].v;
                for (int j = 0; j < slices; ++j) {
                    const float u0 = (float)j / slices;
                    const float u1 = (float)(j + 1) / slices;
                    const int a = idx[(std::size_t)i][(std::size_t)j];
                    const int b = idx[(std::size_t)i][(std::size_t)j + 1];
                    const int c = idx[(std::size_t)i + 1][(std::size_t)j + 1];
                    const int d = idx[(std::size_t)i + 1][(std::size_t)j];
                    if (topPole) {
                        addTri(a, c, d, u0, v0, u1, v1, u0, v1);
                    } else if (botPole) {
                        addTri(a, b, c, u0, v0, u1, v0, u1, v1);
                    } else {
                        addQuad(a, b, c, d, u0, v0, u1, v0, u1, v1, u0, v1);
                    }
                }
            }
        } else {
            return false;
        }
        return !FC.empty();
    }

    bool emitPrimitiveGprim(const UsdPrim& prim, int parent) {
        std::vector<double> V;
        std::vector<int> FI, FC;
        std::vector<float> UV;
        if (!buildPrimitiveGeometry(prim, V, FI, FC, UV)) return false;
        const int mi = emitRawMesh(prim, V, FI, FC, UV);
        if (mi < 0) return false;
        const int ni = addNode(prim, parent, true, mi);
        walkChildrenOf(prim, ni, false);
        return true;
    }

    bool emitPoints(const UsdPrim& prim, int parent) {
        UsdGeomPoints pts(prim);
        VtArray<GfVec3f> P;
        if (!pts.GetPointsAttr().Get(&P, tc) || P.empty()) return false;
        VtFloatArray W;
        pts.GetWidthsAttr().Get(&W, tc);
        static const int tris[8][3] = {
            {0, 2, 4}, {0, 5, 2}, {0, 4, 3}, {0, 3, 5},
            {1, 4, 2}, {1, 2, 5}, {1, 3, 4}, {1, 5, 3}
        };
        std::vector<double> V;
        std::vector<int> FI, FC;
        V.reserve(P.size() * 18);
        FI.reserve(P.size() * 24);
        FC.reserve(P.size() * 8);
        for (std::size_t i = 0; i < P.size(); ++i) {
            const double w = (i < W.size() && W[i] > 0.0f)
                ? (double)W[i] : 0.01;
            const double r = w * 0.5;
            if (r <= 0.0) continue;
            const int base = (int)(V.size() / 3);
            const double off[6][3] = {
                { r, 0, 0}, {-r, 0, 0}, {0, r, 0},
                {0, -r, 0}, {0, 0, r}, {0, 0, -r}
            };
            for (int k = 0; k < 6; ++k) {
                V.push_back((double)P[i][0] + off[k][0]);
                V.push_back((double)P[i][1] + off[k][1]);
                V.push_back((double)P[i][2] + off[k][2]);
            }
            for (int t = 0; t < 8; ++t) {
                FI.push_back(base + tris[t][0]);
                FI.push_back(base + tris[t][1]);
                FI.push_back(base + tris[t][2]);
                FC.push_back(3);
            }
        }
        if (FC.empty()) return false;
        const int mi = emitRawMesh(prim, V, FI, FC, std::vector<float>());
        if (mi < 0) return false;
        const int ni = addNode(prim, parent, true, mi);
        walkChildrenOf(prim, ni, false);
        return true;
    }

    int emitPointInstancer(const UsdPrim& prim, int parent) {
        UsdGeomPointInstancer pi(prim);
        SdfPathVector targets;
        if (!pi.GetPrototypesRel().GetTargets(&targets) || targets.empty()) return -1;
        struct Proto {
            std::string path, name;
            std::vector<std::tuple<int, std::string, std::string>> meshes;
        };
        std::vector<Proto> protos;
        for (const SdfPath& t : targets) {
            UsdPrim pp = stage->GetPrimAtPath(t);
            if (!pp) continue;
            protos.push_back({pp.GetPath().GetString(), pp.GetName().GetString(),
                              collectPrototypeMeshes(pp)});
            protoRoots.insert(pp.GetPath().GetString());
        }
        if (protos.empty()) return -1;
        const int ni = addNode(prim, parent, false, -1, true, (int)instancers.size());
        VtArray<GfMatrix4d> xforms;
        const bool okx = pi.ComputeInstanceTransformsAtTime(
            &xforms, tc, tc, UsdGeomPointInstancer::ExcludeProtoXform);
        VtArray<int> protoIndices;
        pi.GetProtoIndicesAttr().Get(&protoIndices, tc);
        std::vector<std::vector<float>> groups(protos.size());
        if (okx) {
            for (std::size_t i = 0; i < xforms.size(); ++i) {
                if ((int)i >= (int)protoIndices.size()) break;
                const int pidx = protoIndices[i];
                if (pidx >= 0 && pidx < (int)groups.size()) {
                    float c[16];
                    matColMajor(xforms[i], c);
                    for (int k = 0; k < 16; ++k) groups[pidx].push_back(c[k]);
                }
            }
        }

        // Animated instance transforms + membership: collect every authored
        // time sample of the attributes driving ComputeInstanceTransformsAtTime,
        // sample the per-prototype groups at each time, and emit per-time counts
        // plus concatenated transform blocks per prototype. Animated membership
        // changes are carried: counts[t] can differ from the rest count and
        // across times; the engine resizes each prototype's active instances.
        std::set<double> xformTimes;
        {
            UsdAttribute attrs[4] = {
                pi.GetPositionsAttr(), pi.GetOrientationsAttr(),
                pi.GetScalesAttr(), pi.GetProtoIndicesAttr()
            };
            for (const UsdAttribute& a : attrs) {
                std::vector<double> samples;
                if (a && a.GetTimeSamples(&samples) && !samples.empty())
                    xformTimes.insert(samples.begin(), samples.end());
            }
        }
        std::vector<double> animTimes;
        std::vector<std::vector<float>> animGroups(protos.size());
        std::vector<std::vector<int>> animCounts(protos.size());
        bool animOk = xformTimes.size() >= 2 && okx;
        if (animOk) {
            const double tps_ = (tps > 1e-9) ? tps : 24.0;
            for (double tval : xformTimes) {
                VtArray<GfMatrix4d> xf;
                if (!pi.ComputeInstanceTransformsAtTime(
                        &xf, UsdTimeCode(tval), UsdTimeCode(tval),
                        UsdGeomPointInstancer::ExcludeProtoXform)) {
                    animOk = false;
                    break;
                }
                VtIntArray pidx;
                if (!pi.GetProtoIndicesAttr().Get(&pidx, UsdTimeCode(tval))) {
                    animOk = false;
                    break;
                }
                std::vector<std::vector<float>> tg(protos.size());
                for (std::size_t i = 0; i < xf.size(); ++i) {
                    if ((int)i >= (int)pidx.size()) break;
                    const int pv = pidx[i];
                    if (pv >= 0 && pv < (int)tg.size()) {
                        float c[16];
                        matColMajor(xf[i], c);
                        for (int k = 0; k < 16; ++k) tg[pv].push_back(c[k]);
                    }
                }
                for (std::size_t gi = 0; gi < protos.size(); ++gi) {
                    animCounts[gi].push_back((int)(tg[gi].size() / 16));
                    animGroups[gi].insert(animGroups[gi].end(),
                                          tg[gi].begin(), tg[gi].end());
                }
                animTimes.push_back(tval / tps_);
            }
        }
        if (animOk) {
            for (double tval : animTimes) allAnimTimes.push_back(tval);
        }

        json protoRecords = json::array();
        json animTimesJson = json::array();
        if (animOk) {
            for (double tval : animTimes) animTimesJson.push_back(tval);
        }
        for (std::size_t gi = 0; gi < protos.size(); ++gi) {
            json e;
            e["path"] = protos[gi].path;
            e["name"] = protos[gi].name;
            e["instanceCount"] = (int)(groups[gi].size() / 16);
            e["meshIndices"] = json::array();
            e["meshPaths"] = json::array();
            e["meshNames"] = json::array();
            for (const auto& mm : protos[gi].meshes) {
                e["meshIndices"].push_back(std::get<0>(mm));
                e["meshPaths"].push_back(std::get<1>(mm));
                e["meshNames"].push_back(std::get<2>(mm));
            }
            if (!groups[gi].empty())
                e["transforms"] = buffers.addF32(groups[gi].data(), groups[gi].size());
            bool anyInstances = false;
            for (int c : animCounts[gi]) if (c > 0) { anyInstances = true; break; }
            if (animOk && (!groups[gi].empty() || anyInstances)) {
                json a;
                a["times"] = animTimesJson;
                a["counts"] = json::array();
                for (int c : animCounts[gi]) a["counts"].push_back(c);
                if (!animGroups[gi].empty())
                    a["transforms"] = buffers.addF32(animGroups[gi].data(),
                                                     animGroups[gi].size());
                e["anim"] = a;
            }
            protoRecords.push_back(e);
        }
        json inst;
        inst["name"] = prim.GetName().GetString();
        inst["path"] = prim.GetPath().GetString();
        inst["prototypes"] = protoRecords;
        instancers.push_back(inst);
        return ni;
    }

    void initChildFrom(const Emitter& parent) {
        stage = parent.stage;
        tc = parent.tc;
        baseDir = parent.baseDir;
        upAxis = parent.upAxis;
        metersPerUnit = parent.metersPerUnit;
        tps = parent.tps;
        buffers.sink = nullptr;
        std::memcpy(localMatrix, parent.localMatrix, sizeof(localMatrix));
        localMatrixValid = parent.localMatrixValid;
        subdivEnabled = parent.subdivEnabled;
        keepGuides = parent.keepGuides;
        protoRoots = parent.protoRoots;
        curveSides = parent.curveSides;
        curveSegSamples = parent.curveSegSamples;
        curveAdaptiveDepth = parent.curveAdaptiveDepth;
        curveAdaptiveTol = parent.curveAdaptiveTol;
        curveRibbons = parent.curveRibbons;
        curveProfile = parent.curveProfile;
        pool = parent.pool;
        shared = parent.shared;
    }

    // Mirror of the walk's traversal order for curves: decide up front which
    // curves are duplicates of an earlier one so parallel chunks (which do not
    // know about each other's curves) skip exactly the same prims.
    void prescanCurves(const UsdPrim& prim) {
        if (!shared) return;
        if (protoRoots.count(prim.GetPath().GetString())) return;
        if (skipGuideSubtree(prim)) return;
        if (!subtreeHasGeo(prim)) return;
        if (prim.IsA<UsdGeomPointInstancer>() || prim.IsA<UsdGeomPoints>() ||
            isPrimitiveGprim(prim)) {
            return;
        }
        if (prim.IsA<UsdGeomMesh>()) {
            for (const UsdPrim& c : prim.GetChildren()) prescanCurves(c);
            return;
        }
        if (prim.IsA<UsdGeomBasisCurves>() || prim.IsA<UsdGeomNurbsCurves>()) {
            if (curveDuplicate(prim)) {
                shared->curveSkip.insert(prim.GetPath().GetString());
                return;
            }
            for (const UsdPrim& c : prim.GetChildren()) prescanCurves(c);
            return;
        }
        for (const UsdPrim& c : prim.GetChildren()) prescanCurves(c);
    }

    struct ChunkResult {
        std::atomic<bool> done{false};
        std::unique_ptr<Emitter> emitter;
        std::exception_ptr error;
    };

    static bool isBufferRef(const json& j) {
        return j.is_object() && j.size() == 3 && j.contains("offset") &&
               j.contains("count") && j.contains("type") &&
               j["offset"].is_number_integer() &&
               j["count"].is_number_integer() && j["type"].is_string();
    }

    static void offsetBufferRefs(json& j, std::uint64_t base) {
        if (base == 0) return;
        if (j.is_object()) {
            if (isBufferRef(j)) {
                if (j["count"].get<std::uint64_t>() > 0) {
                    j["offset"] = j["offset"].get<std::uint64_t>() + base;
                }
                return;
            }
            for (auto it = j.begin(); it != j.end(); ++it)
                offsetBufferRefs(it.value(), base);
        } else if (j.is_array()) {
            for (json& e : j) offsetBufferRefs(e, base);
        }
    }

    static void remapUvlStrings(json& j, const std::string& from,
                                const std::string& to) {
        if (from == to) return;
        if (j.is_object()) {
            for (auto it = j.begin(); it != j.end(); ++it)
                remapUvlStrings(it.value(), from, to);
        } else if (j.is_array()) {
            for (json& e : j) remapUvlStrings(e, from, to);
        } else if (j.is_string()) {
            std::string s = j.get<std::string>();
            if (s.size() >= from.size() &&
                s.compare(0, from.size(), from) == 0) {
                s.replace(0, from.size(), to);
                j = s;
            }
        }
    }

    // Splice a finished child chunk into this emitter at the position the
    // sequential walk would have emitted it: buffers/JSON are appended in DFS
    // order and every chunk-local index/offset is rebased.
    void mergeChunk(Emitter& c, int parentIdx) {
        const std::uint64_t bufBase = buffers.size;
        if (buffers.sink) {
            for (const PoolString& s : c.buffers.chunks)
                buffers.emit(s.data(), s.size());
        } else {
            // Archive mode: adopt the chunk buffers in order instead of
            // copying them into fresh parent strings.
            buffers.size += c.buffers.size;
            for (PoolString& s : c.buffers.chunks)
                buffers.chunks.push_back(std::move(s));
        }
        c.buffers.chunks.clear();

        for (std::size_t i = 0; i < c.materials.size(); ++i) {
            const std::string path =
                (i < c.matPaths.size()) ? c.matPaths[i] : std::string();
            auto it = matByPath.find(path);
            const int g = (it == matByPath.end()) ? (int)materials.size()
                                                  : it->second;
            json mj = c.materials[i];
            remapUvlStrings(mj, "UVL" + std::to_string(i) + "_",
                            "UVL" + std::to_string(g) + "_");
            if (it == matByPath.end()) {
                materials.push_back(std::move(mj));
                matByPath[path] = g;
                matPaths.push_back(path);
            } else if (mj.is_object()) {
                // `<map>UVLayer` fields are attached when a mesh needing that
                // layer is converted; carry over fields only present on this
                // chunk's copy so the merged material matches the sequential
                // result.
                json& dst = materials[(std::size_t)g];
                static const std::size_t kSuffix = 7;  // "UVLayer"
                for (auto f = mj.begin(); f != mj.end(); ++f) {
                    const std::string& k = f.key();
                    if (k.size() > kSuffix &&
                        k.compare(k.size() - kSuffix, kSuffix, "UVLayer") == 0 &&
                        !dst.contains(k)) {
                        dst[k] = f.value();
                    }
                }
            }
        }

        const std::uint64_t meshBase = (std::uint64_t)meshes.size();
        for (json& me : c.meshes) {
            if (me.is_object() && me.contains("material") &&
                me["material"].is_number_integer()) {
                const int lm = me["material"].get<int>();
                int gm = -1;
                if (lm >= 0 && lm < (int)c.matPaths.size()) {
                    auto it = matByPath.find(c.matPaths[(std::size_t)lm]);
                    if (it != matByPath.end()) gm = it->second;
                }
                me["material"] = gm;
                if (gm >= 0 && lm != gm) {
                    remapUvlStrings(me, "UVL" + std::to_string(lm) + "_",
                                    "UVL" + std::to_string(gm) + "_");
                }
            }
            offsetBufferRefs(me, bufBase);
            meshes.push_back(std::move(me));
        }

        const int instBase = (int)instancers.size();
        for (json& inst : c.instancers) {
            if (inst.contains("prototypes") && inst["prototypes"].is_array()) {
                for (json& pr : inst["prototypes"]) {
                    if (pr.contains("meshIndices") &&
                        pr["meshIndices"].is_array()) {
                        for (json& mi : pr["meshIndices"]) {
                            if (mi.is_number_integer()) {
                                mi = mi.get<std::int64_t>() +
                                     (std::int64_t)meshBase;
                            }
                        }
                    }
                    offsetBufferRefs(pr, bufBase);
                }
            }
            instancers.push_back(std::move(inst));
        }

        const int nodeBase = (int)nodes.size();
        for (json& nd : c.nodes) {
            if (nd.is_object()) {
                if (nd.contains("parent") && nd["parent"].is_number_integer()) {
                    const int p = nd["parent"].get<int>();
                    nd["parent"] = (p < 0) ? parentIdx : p + nodeBase;
                }
                if (nd.contains("meshIndex") &&
                    nd["meshIndex"].is_number_integer()) {
                    const int m = nd["meshIndex"].get<int>();
                    if (m >= 0) nd["meshIndex"] = m + (int)meshBase;
                }
                if (nd.contains("instancerIndex") &&
                    nd["instancerIndex"].is_number_integer()) {
                    const int ii = nd["instancerIndex"].get<int>();
                    if (ii >= 0) nd["instancerIndex"] = ii + instBase;
                }
                offsetBufferRefs(nd, bufBase);
            }
            nodes.push_back(std::move(nd));
        }

        curvePrims += c.curvePrims;
        curveControlPts += c.curveControlPts;
        curveOutPts += c.curveOutPts;
        curveAdaptiveSplits += c.curveAdaptiveSplits;
        curveRibbons += c.curveRibbons;
        if (c.curvePrims > 0) curveProfile = c.curveProfile;
        allAnimTimes.insert(allAnimTimes.end(), c.allAnimTimes.begin(),
                            c.allAnimTimes.end());
    }

    // Visit the children of `prim` that the walk would emit. With a pool the
    // children become independent chunks converted in parallel and merged back
    // in child order; the bounded in-flight window keeps memory flat and lets
    // `--stdout` stream chunks in order.
    void walkChildrenOf(const UsdPrim& prim, int parentIdx, bool skipSubsets) {
        std::vector<UsdPrim> kids;
        for (const UsdPrim& c : prim.GetChildren()) {
            if (skipSubsets && c.IsA<UsdGeomSubset>()) continue;
            if (protoRoots.count(c.GetPath().GetString())) continue;
            if (skipGuideSubtree(c)) continue;
            if (!subtreeHasGeo(c)) continue;
            kids.push_back(c);
        }
        const int n = (int)kids.size();
        if (!pool || pool->threads() <= 1 || n < 2) {
            for (const UsdPrim& c : kids) walk(c, parentIdx);
            return;
        }
        const int window = std::max(2, pool->threads() * 2);
        std::vector<std::shared_ptr<ChunkResult>> results((std::size_t)n);
        TaskPool* tp = pool;
        auto submitJob = [&](int i) {
            auto res = std::make_shared<ChunkResult>();
            res->emitter = std::make_unique<Emitter>();
            res->emitter->initChildFrom(*this);
            results[(std::size_t)i] = res;
            UsdPrim child = kids[(std::size_t)i];
            SharedCtx* sc = shared.get();
            tp->submit([child, res, tp, sc]() {
                const auto a = std::chrono::steady_clock::now();
                try {
                    res->emitter->walk(child, -1);
                } catch (...) {
                    res->error = std::current_exception();
                }
                if (sc) {
                    sc->taskWallNs.fetch_add(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - a).count(),
                        std::memory_order_relaxed);
                    sc->taskCount.fetch_add(1, std::memory_order_relaxed);
                }
                res->done.store(true, std::memory_order_release);
                tp->wake();
            });
        };
        int next = 0;
        const int initial = std::min(n, window);
        for (; next < initial; ++next) submitJob(next);
        for (int i = 0; i < n; ++i) {
            tp->waitUntil([&] {
                return results[(std::size_t)i]->done.load(
                    std::memory_order_acquire);
            });
            std::shared_ptr<ChunkResult> res = results[(std::size_t)i];
            results[(std::size_t)i].reset();
            if (res->error) std::rethrow_exception(res->error);
            {
                const auto a = std::chrono::steady_clock::now();
                mergeChunk(*res->emitter, parentIdx);
                if (shared) {
                    shared->mergeWallNs.fetch_add(
                        std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - a).count(),
                        std::memory_order_relaxed);
                }
            }
            if (next < n) submitJob(next++);
        }
    }

    void walk(const UsdPrim& prim, int parent) {
        if (protoRoots.count(prim.GetPath().GetString())) return;
        if (skipGuideSubtree(prim)) return;
        if (!subtreeHasGeo(prim)) return;
        if (prim.IsA<UsdGeomPointInstancer>()) {
            emitPointInstancer(prim, parent);
            return;
        }
        if (prim.IsA<UsdGeomPoints>()) {
            emitPoints(prim, parent);
            return;
        }
        if (isPrimitiveGprim(prim)) {
            emitPrimitiveGprim(prim, parent);
            return;
        }
        if (prim.IsA<UsdGeomMesh>()) {
            // GeomSubset children with familyName=materialBind split the mesh
            // into one entry per bound material (shared point buffer). Other
            // subset families stay part of the parent entry.
            std::vector<UsdPrim> matSubsets;
            for (const UsdPrim& c : prim.GetChildren()) {
                if (!c.IsA<UsdGeomSubset>()) continue;
                UsdGeomSubset sub(c);
                TfToken et;
                TfToken fam;
                sub.GetElementTypeAttr().Get(&et);
                sub.GetFamilyNameAttr().Get(&fam);
                if (et != UsdGeomTokens->face) continue;
                if (fam != TfToken("materialBind")) continue;
                VtIntArray idx;
                sub.GetIndicesAttr().Get(&idx);
                if (idx.empty()) continue;
                matSubsets.push_back(c);
            }
            std::vector<int> extraMeshes;
            const int mi = emitMeshImpl(prim, nullptr,
                                        matSubsets.empty() ? nullptr : &matSubsets,
                                        &extraMeshes);
            if (mi < 0) return;
            if (matSubsets.empty()) {
                const int ni = addNode(prim, parent, true, mi);
                walkChildrenOf(prim, ni, false);
                return;
            }
            // Split: the mesh prim becomes a plain group; each subset is a
            // mesh child (so no entry renders the same faces twice).
            const int gi = addNode(prim, parent, false, -1);
            std::vector<int> allIdx;
            allIdx.push_back(mi);
            allIdx.insert(allIdx.end(), extraMeshes.begin(), extraMeshes.end());
            std::size_t ai = 0;
            for (const UsdPrim& sp : matSubsets) {
                if (ai < allIdx.size())
                    addNode(sp, gi, true, allIdx[ai++]);
            }
            while (ai < allIdx.size()) {
                const int rni = addNode(prim, gi, true, allIdx[ai++]);
                nodes[rni]["path"] =
                    prim.GetPath().GetString() + "/__remaining";
                nodes[rni]["name"] = "remaining";
            }
            walkChildrenOf(prim, gi, true);
            return;
        }
        if (prim.IsA<UsdGeomBasisCurves>() || prim.IsA<UsdGeomNurbsCurves>()) {
            if (shared) {
                if (shared->curveSkip.count(prim.GetPath().GetString()))
                    return;
            } else if (curveDuplicate(prim)) {
                return;
            }
            const int mi = tessellateCurves(prim, 1.0);
            if (mi < 0) return;
            const int ni = addNode(prim, parent, true, mi);
            walkChildrenOf(prim, ni, false);
            return;
        }
        const int ni = addNode(prim, parent, false, -1);
        walkChildrenOf(prim, ni, false);
    }
};

double processCpuSeconds() {
#ifdef _WIN32
    FILETIME c, e, k, u;
    if (GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) {
        ULARGE_INTEGER kk, uu;
        kk.LowPart = k.dwLowDateTime;
        kk.HighPart = k.dwHighDateTime;
        uu.LowPart = u.dwLowDateTime;
        uu.HighPart = u.dwHighDateTime;
        return (double)(kk.QuadPart + uu.QuadPart) * 1e-7;
    }
#endif
    return -1.0;
}

bool hasMeshDescendant(const UsdPrim& prim) {
    if (prim.IsA<UsdGeomMesh>()) return true;
    for (const UsdPrim& c : prim.GetChildren()) {
        if (hasMeshDescendant(c)) return true;
    }
    return false;
}

bool unsupportedFeature(const UsdStageRefPtr& stage, std::string& why) {
    for (const UsdPrim& prim : stage->Traverse()) {
        if (prim.IsA<UsdGeomPointInstancer>()) { why = "PointInstancer"; return true; }
        if (prim.IsA<UsdGeomBasisCurves>() || prim.IsA<UsdGeomNurbsCurves>()) {
            why = "curves"; return true;
        }
        if (prim.HasRelationship(TfToken("skel:skeleton"))) { why = "skinning"; return true; }
        const bool geoBranch = prim.IsA<UsdGeomMesh>() || hasMeshDescendant(prim);
        if (geoBranch && prim.IsA<UsdGeomXformable>()) {
            bool resets = false;
            UsdGeomXformable x(prim);
            for (const UsdGeomXformOp& op : x.GetOrderedXformOps(&resets)) {
                std::vector<double> samples;
                op.GetAttr().GetTimeSamples(&samples);
                if (samples.size() > 1) {
                    why = "xform-animation:" + prim.GetPath().GetString();
                    return true;
                }
            }
        }
        if (prim.IsA<UsdGeomMesh>()) {
            UsdGeomMesh mesh(prim);
            UsdAttribute attrs[3] = {
                mesh.GetPointsAttr(),
                mesh.GetFaceVertexCountsAttr(),
                mesh.GetFaceVertexIndicesAttr()
            };
            for (const UsdAttribute& a : attrs) {
                std::vector<double> samples;
                a.GetTimeSamples(&samples);
                if (samples.size() > 1) {
                    why = "mesh-animation:" + prim.GetPath().GetString();
                    return true;
                }
            }
        }
    }
    return false;
}

void writeReport(const std::string& path, const json& stats) {
    if (path.empty()) return;
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (f) f << stats.dump(2) << "\n";
}

} // namespace

static bool nativeTraceOn() {
    static int v = -1;
    if (v < 0) {
        const char* e = std::getenv("NATRON_USD_NATIVE_TRACE");
        v = (e && *e && *e != '0') ? 1 : 0;
    }
    return v != 0;
}
static void nativeTrace(const char* what) {
    if (!nativeTraceOn()) return;
    std::fprintf(stderr, "[trace] %s\n", what);
    std::fflush(stderr);
}

int main(int argc, char** argv) {
    nativeTrace("main");
    std::string input;
    std::string output;
    std::string reportPath;
    double timeCode = 0.0;
    bool haveTime = false;
    bool showVersion = false;
    bool streamOut = false;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&](std::string& dst) {
            if (i + 1 < argc) { dst = argv[++i]; return true; }
            return false;
        };
        if (a == "--input") { if (!next(input)) return 2; }
        else if (a == "--out") { if (!next(output)) return 2; }
        else if (a == "--report") { if (!next(reportPath)) return 2; }
        else if (a == "--stdout") { streamOut = true; }
        else if (a == "--time") {
            std::string v;
            if (!next(v)) return 2;
            timeCode = std::stod(v);
            haveTime = true;
        } else if (a == "--version") {
            showVersion = true;
        } else if (a == "--help" || a == "-h") {
            std::cout << "usdhelper_native --input <usd> --out <usdarc> [--time <tc>] [--report <json>] [--stdout]\n";
            return 0;
        }
    }

    if (showVersion) {
        std::cout << "usdhelper_native 0.30.0  usd 26.11\n";
        return 0;
    }
    if (input.empty() || (output.empty() && !streamOut)) {
        std::cerr << "usdhelper_native: --input and --out are required\n";
        return 2;
    }

    const char kStreamMagic[8] = {'U','S','D','S','T','R','M','1'};
    if (streamOut) {
#ifdef _WIN32
        _setmode(_fileno(stdout), _O_BINARY);
#endif
        std::ostream& out = std::cout;
        out.write(kStreamMagic, 8);
        out.flush();
        if (!out) {
            std::cerr << "usdhelper_native: stdout write failed\n";
            return 4;
        }
    }

#ifdef _WIN32
    {
        char exePath[MAX_PATH];
        DWORD n = GetModuleFileNameA(NULL, exePath, MAX_PATH);
        if (n > 0 && n < MAX_PATH) {
            std::string exeDir(exePath, n);
            const std::size_t slash = exeDir.find_last_of("\\/");
            if (slash != std::string::npos) exeDir.resize(slash);
            const std::string pyDir = exeDir + "/python";
            const std::string pxrDir = pyDir + "/Lib/site-packages/pxr";
            const char* oldPath = std::getenv("PATH");
            const std::string path = pxrDir + ";" + pyDir + ";" + (oldPath ? oldPath : "");
            _putenv_s("PATH", path.c_str());
            _putenv_s("PXR_PLUGINPATH_NAME", (pxrDir + "/pluginfo").c_str());
        }
    }
#endif
    const auto t0 = std::chrono::steady_clock::now();
    nativeTrace("stage open");
    UsdStageRefPtr stage = UsdStage::Open(input);
    const auto tStage = std::chrono::steady_clock::now();
    nativeTrace("stage opened");
    if (!stage) {
        std::cerr << "usdhelper_native: could not open " << input << "\n";
        return 1;
    }

    // Deinstance `instanceable` references so their geometry is reachable.
    {
        std::vector<UsdPrim> inst;
        for (const UsdPrim& p : stage->Traverse()) {
            if (p.IsInstanceable()) inst.push_back(p);
        }
        for (const UsdPrim& p : inst) p.SetInstanceable(false);
    }
    configureTextureSearch(input);
    // Build the texture index up front so conversion threads only read it.
    buildTextureIndex();

    // Conversion threads: 1 = sequential reference path (inline curve dedupe,
    // no task pool); 0 / unset = hardware concurrency (capped).
    int threads = 1;
    {
        const int req = envInt("NATRON_USD_HELPER_THREADS", 0);
        if (req == 1) {
            threads = 1;
        } else if (req > 1) {
            threads = std::min(req, 64);
        } else {
            const unsigned hc = std::thread::hardware_concurrency();
            threads = hc ? (int)std::min<unsigned>(hc, 32) : 1;
        }
    }

    Emitter em;
    em.stage = stage;
    em.baseDir = std::filesystem::absolute(std::filesystem::path(input)).parent_path().string();
    em.upAxis = UsdGeomGetStageUpAxis(stage).GetString();
    em.metersPerUnit = UsdGeomGetStageMetersPerUnit(stage);
    em.tps = stage->GetTimeCodesPerSecond();
    if (em.tps <= 1e-9) em.tps = 24.0;
    em.buffers.sink = streamOut ? &std::cout : nullptr;
    {
        const char* kg = std::getenv("NATRON_USD_KEEP_GUIDES");
        em.keepGuides = (kg && *kg) && !envFalse("NATRON_USD_KEEP_GUIDES");
    }

    if (haveTime) {
        em.tc = UsdTimeCode(timeCode);
    } else if (stage->HasAuthoredTimeCodeRange()) {
        em.tc = UsdTimeCode(stage->GetStartTimeCode());
    } else {
        em.tc = UsdTimeCode::Default();
    }

    {
        const int maxCage = envInt("NATRON_USD_SUBDIV_MAX_CAGE", 2000000);
        if (maxCage > 0) {
            std::size_t cage = 0;
            for (const UsdPrim& p : stage->Traverse()) {
                if (!p.IsA<UsdGeomMesh>()) continue;
                UsdGeomMesh m(p);
                TfToken scheme;
                if (!m.GetSubdivisionSchemeAttr().Get(&scheme) ||
                    (scheme != UsdGeomTokens->catmullClark &&
                     scheme != UsdGeomTokens->loop)) {
                    continue;
                }
                VtArray<int> fc;
                if (m.GetFaceVertexCountsAttr().Get(&fc)) cage += fc.size();
            }
            if (cage > (std::size_t)maxCage) em.subdivEnabled = false;
        }
    }

    // Pre-collect PointInstancer prototype roots so the main walk skips them.
    {
        for (const UsdPrim& p : stage->Traverse()) {
            if (!p.IsA<UsdGeomPointInstancer>()) continue;
            SdfPathVector tg;
            if (UsdGeomPointInstancer(p).GetPrototypesRel().GetTargets(&tg)) {
                for (const SdfPath& t : tg) {
                    UsdPrim pp = stage->GetPrimAtPath(t);
                    if (pp) em.protoRoots.insert(pp.GetPath().GetString());
                }
            }
        }
    }

    std::unique_ptr<TaskPool> pool;
    if (threads > 1) {
        pool = std::make_unique<TaskPool>(threads);
        em.pool = pool.get();
        em.shared = std::make_shared<SharedCtx>();
    }

    const auto tConv0 = std::chrono::steady_clock::now();
    const double cpu0 = processCpuSeconds();
    std::chrono::steady_clock::time_point tCollectDone = tConv0;
    std::chrono::steady_clock::time_point tPrescanDone = tConv0;
    try {
        em.collectSceneObjects(stage->GetPseudoRoot());
        tCollectDone = std::chrono::steady_clock::now();
        if (em.shared) {
            for (const UsdPrim& root : stage->GetPseudoRoot().GetChildren())
                em.prescanCurves(root);
        }
        tPrescanDone = std::chrono::steady_clock::now();
        em.walkChildrenOf(stage->GetPseudoRoot(), -1, false);
    } catch (const std::exception& e) {
        std::cerr << "usdhelper_native: " << e.what() << "\n";
        return 4;
    }
    em.pool = nullptr;
    pool.reset();
    const auto tConv1 = std::chrono::steady_clock::now();
    const char* traceEnv = std::getenv("NATRON_USD_HELPER_TRACE");
    const bool tracePerf = traceEnv && *traceEnv &&
                           !envFalse("NATRON_USD_HELPER_TRACE");
    if (tracePerf) {
        const double cpu1 = processCpuSeconds();
        auto secs = [](std::chrono::steady_clock::time_point a,
                       std::chrono::steady_clock::time_point b) {
            return std::chrono::duration<double>(b - a).count();
        };
        std::fprintf(stderr,
                     "[perf] threads=%d collect=%.4f prescan=%.4f walk=%.4f "
                     "convert=%.4f cpu=%.4f (x%.2f) taskWall=%.4f tasks=%lld "
                     "merge=%.4f\n",
                     threads, secs(tConv0, tCollectDone),
                     secs(tCollectDone, tPrescanDone),
                     secs(tPrescanDone, tConv1), secs(tConv0, tConv1),
                     cpu1 - cpu0,
                     (secs(tConv0, tConv1) > 1e-9 && cpu0 >= 0.0)
                         ? (cpu1 - cpu0) / secs(tConv0, tConv1)
                         : 0.0,
                     em.shared ? (double)em.shared->taskWallNs.load() * 1e-9 : 0.0,
                     em.shared ? (long long)em.shared->taskCount.load() : 0LL,
                     em.shared ? (double)em.shared->mergeWallNs.load() * 1e-9 : 0.0);
    }

    if (em.nodes.empty()) {
        std::cerr << "usdhelper_native: no nodes\n";
        return 4;
    }

    double animBegin = 0.0;
    double animEnd = 0.0;
    if (!em.allAnimTimes.empty()) {
        double mn = em.allAnimTimes[0];
        double mx = mn;
        for (double t : em.allAnimTimes) {
            mn = std::min(mn, t);
            mx = std::max(mx, t);
        }
        if (stage->HasAuthoredTimeCodeRange()) {
            const double s = stage->GetStartTimeCode() / em.tps;
            const double e = stage->GetEndTimeCode() / em.tps;
            if (e > s) { mn = s; mx = e; }
        }
        if (mx > mn) { animBegin = mn; animEnd = mx; }
    }

    json manifest;
    manifest["format"] = "natron-geoarchive";
    manifest["version"] = 1;
    manifest["generator"] = json{{"name", "usdhelper"}, {"version", "0.30.0-native"}, {"usd", "26.11"}};
    manifest["source"] = absolutePath(input);
    manifest["upAxis"] = em.upAxis;
    manifest["metersPerUnit"] = em.metersPerUnit;
    manifest["timeCodeUsed"] = em.tc.IsNumeric() ? json(em.tc.GetValue()) : json(nullptr);
    manifest["timeCodesPerSecond"] = em.tps;
    float root[16];
    rootMatrix(em.upAxis, em.metersPerUnit, root);
    manifest["rootMatrix"] = json::array();
    for (int i = 0; i < 16; ++i) manifest["rootMatrix"].push_back(root[i]);
    manifest["animTimeBegin"] = animBegin;
    manifest["animTimeEnd"] = animEnd;
    manifest["reverseWinding"] = false;
    manifest["bufferBytes"] = em.buffers.size;
    manifest["nodes"] = em.nodes;
    manifest["meshes"] = em.meshes;
    manifest["materials"] = em.materials;
    manifest["instancers"] = em.instancers;
    manifest["sceneObjects"] = em.sceneObjects;
    manifest["cameras"] = em.cameras;
    manifest["lights"] = em.lights;

    const std::string blob = manifest.dump();
    const char magic[8] = {'U','S','D','A','R','C','1','\n'};
    const std::uint64_t jsonLen = (std::uint64_t)blob.size();
    if (streamOut) {
        if (em.buffers.failed) {
            std::cerr << "usdhelper_native: stdout write failed\n";
            return 4;
        }
        std::ostream& out = std::cout;
        // Body bytes were streamed live as Buffers.add* ran; append the
        // manifest and a footer (magic + JSON length) the reader uses to split
        // body/manifest without ever buffering the whole archive in the helper.
        out.write(blob.data(), (std::streamsize)blob.size());
        out.write(kStreamMagic, 8);
        out.write(reinterpret_cast<const char*>(&jsonLen), sizeof(jsonLen));
        out.flush();
        if (!out) {
            std::cerr << "usdhelper_native: stdout write failed\n";
            return 4;
        }
    } else {
        std::ofstream out(output, std::ios::binary | std::ios::trunc);
        if (!out) {
            std::cerr << "usdhelper_native: cannot write " << output << "\n";
            return 4;
        }
        out.write(magic, 8);
        out.write(reinterpret_cast<const char*>(&jsonLen), 8);
        out.write(blob.data(), (std::streamsize)blob.size());
        em.buffers.writeTo(out);
        out.close();
        if (!out) {
            std::remove(output.c_str());
            std::cerr << "usdhelper_native: write failed\n";
            return 4;
        }
    }

    const auto t1 = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(t1 - t0).count();
    const double stageOpenSeconds =
        std::chrono::duration<double>(tStage - t0).count();
    const double convertSeconds =
        std::chrono::duration<double>(tConv1 - tConv0).count();
    const double writeSeconds =
        std::chrono::duration<double>(t1 - tConv1).count();
    json stats;
    stats["nodes"] = em.nodes.size();
    stats["meshes"] = em.meshes.size();
    stats["materials"] = em.materials.size();
    stats["cameras"] = em.cameras.size();
    stats["lights"] = em.lights.size();
    stats["instancers"] = em.instancers.size();
    stats["animTimeBegin"] = animBegin;
    stats["animTimeEnd"] = animEnd;
    stats["buffers"] = em.buffers.size;
    stats["json"] = jsonLen;
    stats["seconds"] = seconds;
    stats["threads"] = threads;
    stats["stageOpenSeconds"] = stageOpenSeconds;
    stats["convertSeconds"] = convertSeconds;
    stats["writeSeconds"] = writeSeconds;
    stats["upAxis"] = em.upAxis;
    stats["metersPerUnit"] = em.metersPerUnit;
    stats["curvePrims"] = em.curvePrims;
    stats["curveControlPoints"] = em.curveControlPts;
    stats["curveOutputPoints"] = em.curveOutPts;
    stats["curveSides"] = em.curveSides;
    stats["curveSegmentsPerSpan"] = em.curveSegSamples;
    stats["curveAdaptiveTolerance"] = em.curveAdaptiveTol;
    stats["curveAdaptiveDepth"] = em.curveAdaptiveDepth;
    stats["curveAdaptiveSplits"] = em.curveAdaptiveSplits;
    stats["curveProfile"] = em.curveProfile;
    stats["curveRibbons"] = em.curveRibbons;
    stats["timeCode"] = em.tc.IsNumeric() ? json(em.tc.GetValue()) : json(nullptr);
    int animatedNodes = 0;
    for (const auto& nd : em.nodes) if (nd.contains("anim")) ++animatedNodes;
    int animatedMeshes = 0;
    for (const auto& me : em.meshes) if (me.contains("anim")) ++animatedMeshes;
    long long instances = 0;
    for (const auto& in : em.instancers) {
        if (!in.contains("prototypes")) continue;
        for (const auto& pr : in["prototypes"]) {
            if (pr.contains("transforms")) instances += pr["transforms"].value("count", 0) / 16;
        }
    }
    stats["animatedNodes"] = animatedNodes;
    stats["animatedMeshes"] = animatedMeshes;
    stats["animRange"] = json::array({animBegin, animEnd});
    stats["instances"] = instances;
    writeReport(reportPath, stats);
    std::cerr << "usdhelper_native: " << input << " -> " << output << "  " << stats.dump() << "\n";
    return 0;
}













