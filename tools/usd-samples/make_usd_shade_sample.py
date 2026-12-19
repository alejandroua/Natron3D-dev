#!/usr/bin/env python3
"""Generate the deeper-UsdShade fixture (primvar base color + UV transform).

Run with any Python that has usd-core (e.g. the staged helper interpreter):
  Natron-install/bin/usdhelper/python/python.exe \
      Natron/tools/usd-samples/make_usd_shade_sample.py

Writes `usd_shade_cube.usda` and `textures/shade_tex.png` into the local asset
directory:

* ColorCube - diffuseColor <- UsdPrimvarReader_float3(varname="Col"), with a
  per-vertex `Col` primvar. Exercises primvar-driven base color beyond
  `displayColor`.
* UVCube    - diffuseColor <- UsdUVTexture whose `st` comes from
  UsdTransform2d(scale=(2,3), translate=(0.1,0.2)) <- PrimvarReader_float2(
  varname="st2"). Exercises UV-set selection + affine texture transform.
* MultiUV   - diffuse reads the default `st` set while emissiveColor reads
  `st3` through its own UsdTransform2d(scale=(0.5,0.5), translate=(.05,.15)).
  Exercises per-map UV channels (one extra layer per differing map).
* FxCube    - UsdUVTexture scale/bias + wrapS/wrapT (clamp/black/mirror), with
  roughness through a Separate(outg) node and metallic through
  Separate(outg) <- Combine(in2) <- texture.r. Exercises the deeper-UsdShade
  per-texture transform/wrap fields and Separate/Combine routing.

Also writes `usd_pbr_polish.usda` (PBR polish fixture, helper 0.18.0):
`SpecCube` material `MatPolish` has `specularColor` from a texture on
`st_spec` through an affine transform + FX and `displacement` from a texture
on `st_disp` through an affine transform (scale/bias folded to Scale/Midlevel);
`ConstantTintCube` has constant `specularColor=(0.25,0.5,0.75)`.

Also writes `usd_tex_graph.usda` (texture-expression graphs, helper 0.22.0;
general networks + primvar leaves 0.25.0):
`MatGraphMul` (texture multiply on two UV sets), `MatGraphCombine`
(`Combine(TexA.r, TexB.r, 0.0)`), `MatGraphMix` (`Mix(..., 0.5)` plus
roughness/metallic scalar graphs), `MatGraphFunc` (function + primvar graph
leaves), `MatGraphNodeGraph` (NodeGraph output) and `MatGraphMath` (constant
function folding), using `textures/graph_tex.png`.

Also writes `usd_proc_graph.usda` (procedural networks, helper 0.26.0;
shape-pattern nodes 0.27.0; unifiednoise/flake 0.28.0/0.29.0): `MatProcNoise`
(noise2d with place2d, fractal2d, cellnoise2d), `MatProcVoronoi` (worley2d
color + 3D object-space noise/fractal/cell/worley), `MatProcChecker`
(checkerboard tiling/offset), `MatProcRamps` (ramplr/ramptb/splitlr/splittb/
ramp4), `MatProcShapes` (circle/line/hexagon/cloverleaf), `MatShapeGrid`,
`MatShapeCross`, `MatShapeTiledCircles`, `MatShapeTiledClover`,
`MatShapeTiledHex`, `MatProcUnified` (unifiednoise2d types 0–3, unifiednoise3d
types 0–2) and `MatProcFlake` (flake2d presence/rand/id/flakenormal +
flake3d presence).
"""

import os
import struct
import sys
import zlib

from pxr import Gf, Sdf, Usd, UsdGeom, UsdShade, Vt

HERE = os.path.dirname(os.path.abspath(__file__))
ASSETS = os.path.abspath(os.path.join(HERE, "..", "geoio-tests", "assets"))


def write_png(path, w, h, pixels):
    raw = b""
    for y in range(h):
        raw += b"\x00"
        for x in range(w):
            raw += bytes(pixels[y * w + x])

    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data +
                struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", ihdr))
        f.write(chunk(b"IDAT", zlib.compress(raw)))
        f.write(chunk(b"IEND", b""))


def cube(stage, path, cx, color_primvar=None, uv_sets=None):
    mesh = UsdGeom.Mesh.Define(stage, path)
    mesh.CreateSubdivisionSchemeAttr().Set(UsdGeom.Tokens.none)
    pts = [(-1, -1, -1), (1, -1, -1), (1, 1, -1), (-1, 1, -1),
           (-1, -1, 1), (1, -1, 1), (1, 1, 1), (-1, 1, 1)]
    mesh.CreatePointsAttr().Set(
        Vt.Vec3fArray([Gf.Vec3f(p[0] + cx, p[1], p[2]) for p in pts]))
    faces = [[0, 1, 2, 3], [4, 7, 6, 5], [0, 4, 5, 1],
             [1, 5, 6, 2], [2, 6, 7, 3], [3, 7, 4, 0]]
    mesh.CreateFaceVertexCountsAttr().Set(Vt.IntArray([4] * 6))
    mesh.CreateFaceVertexIndicesAttr().Set(
        Vt.IntArray([i for f in faces for i in f]))

    api = UsdGeom.PrimvarsAPI(mesh.GetPrim())
    if uv_sets:
        for name, comps in uv_sets.items():
            pv = api.CreatePrimvar(name, Sdf.ValueTypeNames.TexCoord2fArray,
                                   UsdGeom.Tokens.vertex)
            pv.Set(Vt.Vec2fArray([Gf.Vec2f(*c) for c in comps]))
    if color_primvar:
        pv = api.CreatePrimvar("Col", Sdf.ValueTypeNames.Color3fArray,
                               UsdGeom.Tokens.vertex)
        pv.Set(Vt.Vec3fArray([Gf.Vec3f(*c) for c in color_primvar]))
    return mesh


def surface_material(stage, path, roughness=0.5):
    mat = UsdShade.Material.Define(stage, path)
    sh = UsdShade.Shader.Define(stage, Sdf.Path(path).AppendChild("Surface"))
    sh.CreateIdAttr("UsdPreviewSurface")
    sh.CreateInput("roughness", Sdf.ValueTypeNames.Float).Set(roughness)
    mat.CreateSurfaceOutput().ConnectToSource(sh.ConnectableAPI(), "surface")
    return mat, sh


def build(path, tex_rel):
    if os.path.isfile(path):
        os.remove(path)
    stage = Usd.Stage.CreateNew(path)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.SetStageMetersPerUnit(stage, 1.0)
    root = UsdGeom.Xform.Define(stage, "/ShadeScene")
    stage.SetDefaultPrim(root.GetPrim())

    # --- ColorCube: base color from the "Col" primvar -----------------------
    cols = [(i / 8.0, 0.25, 1.0 - i / 8.0) for i in range(8)]
    uv_a = [(0.0, 0.0), (1.0, 0.0), (1.0, 1.0), (0.0, 1.0)] * 2
    cube(stage, "/ShadeScene/ColorCube", -2.5, color_primvar=cols,
         uv_sets={"st": uv_a})
    mat_c, sh_c = surface_material(stage, "/ShadeScene/Materials/MatCol")
    reader = UsdShade.Shader.Define(
        stage, "/ShadeScene/Materials/MatCol/ColReader")
    reader.CreateIdAttr("UsdPrimvarReader_float3")
    reader.CreateInput("varname", Sdf.ValueTypeNames.String).Set("Col")
    reader.CreateOutput("result", Sdf.ValueTypeNames.Float3)
    sh_c.CreateInput("diffuseColor",
                     Sdf.ValueTypeNames.Color3f).ConnectToSource(
        reader.ConnectableAPI(), "result")
    UsdShade.MaterialBindingAPI.Apply(
        stage.GetPrimAtPath("/ShadeScene/ColorCube")).Bind(mat_c)

    # --- UVCube: UV set "st2" + UsdTransform2d(scale 2,3 / translate .1,.2) --
    st2 = [(0.0, 0.0), (0.5, 0.0), (0.5, 0.25), (0.0, 0.25)] * 2
    cube(stage, "/ShadeScene/UVCube", 2.5, uv_sets={"st": uv_a, "st2": st2})
    mat_u, sh_u = surface_material(stage, "/ShadeScene/Materials/MatUV", 0.6)
    uvtex = UsdShade.Shader.Define(
        stage, "/ShadeScene/Materials/MatUV/Tex")
    uvtex.CreateIdAttr("UsdUVTexture")
    uvtex.CreateInput("file", Sdf.ValueTypeNames.Asset).Set(
        Sdf.AssetPath(tex_rel))
    uvtex.CreateInput("wrapS", Sdf.ValueTypeNames.Token).Set("repeat")
    uvtex.CreateInput("wrapT", Sdf.ValueTypeNames.Token).Set("repeat")
    uvtex.CreateOutput("rgb", Sdf.ValueTypeNames.Float3)
    xf = UsdShade.Shader.Define(stage, "/ShadeScene/Materials/MatUV/Xform")
    xf.CreateIdAttr("UsdTransform2d")
    xf.CreateInput("scale", Sdf.ValueTypeNames.Float2).Set(Gf.Vec2f(2.0, 3.0))
    xf.CreateInput("translation", Sdf.ValueTypeNames.Float2).Set(
        Gf.Vec2f(0.1, 0.2))
    xf.CreateInput("in", Sdf.ValueTypeNames.Float2).ConnectToSource(
        _reader2(stage, "/ShadeScene/Materials/MatUV/ST2").ConnectableAPI(),
        "result")
    uvtex.CreateInput("st", Sdf.ValueTypeNames.Float2).ConnectToSource(
        xf.ConnectableAPI(), "result")
    sh_u.CreateInput("diffuseColor",
                     Sdf.ValueTypeNames.Color3f).ConnectToSource(
        uvtex.ConnectableAPI(), "rgb")
    UsdShade.MaterialBindingAPI.Apply(
        stage.GetPrimAtPath("/ShadeScene/UVCube")).Bind(mat_u)

    # --- MultiUV: diffuse on "st", emissive on "st3" + own transform ---------
    st3 = [(0.25, 0.25), (0.75, 0.25), (0.75, 0.75), (0.25, 0.75)] * 2
    cube(stage, "/ShadeScene/MultiUV", 0.0,
         uv_sets={"st": uv_a, "st2": st2, "st3": st3})
    mat_m, sh_m = surface_material(stage, "/ShadeScene/Materials/MatMulti", 0.4)
    dtex = UsdShade.Shader.Define(
        stage, "/ShadeScene/Materials/MatMulti/DiffTex")
    dtex.CreateIdAttr("UsdUVTexture")
    dtex.CreateInput("file", Sdf.ValueTypeNames.Asset).Set(
        Sdf.AssetPath(tex_rel))
    dtex.CreateOutput("rgb", Sdf.ValueTypeNames.Float3)
    dtex.CreateInput("st", Sdf.ValueTypeNames.Float2).ConnectToSource(
        _reader(stage, "/ShadeScene/Materials/MatMulti/ST", "st").ConnectableAPI(),
        "result")
    sh_m.CreateInput("diffuseColor",
                     Sdf.ValueTypeNames.Color3f).ConnectToSource(
        dtex.ConnectableAPI(), "rgb")
    etex = UsdShade.Shader.Define(
        stage, "/ShadeScene/Materials/MatMulti/EmisTex")
    etex.CreateIdAttr("UsdUVTexture")
    etex.CreateInput("file", Sdf.ValueTypeNames.Asset).Set(
        Sdf.AssetPath(tex_rel))
    etex.CreateOutput("rgb", Sdf.ValueTypeNames.Float3)
    exf = UsdShade.Shader.Define(
        stage, "/ShadeScene/Materials/MatMulti/EmisXform")
    exf.CreateIdAttr("UsdTransform2d")
    exf.CreateInput("scale", Sdf.ValueTypeNames.Float2).Set(Gf.Vec2f(0.5, 0.5))
    exf.CreateInput("translation", Sdf.ValueTypeNames.Float2).Set(
        Gf.Vec2f(0.05, 0.15))
    exf.CreateInput("in", Sdf.ValueTypeNames.Float2).ConnectToSource(
        _reader(stage, "/ShadeScene/Materials/MatMulti/ST3",
                "st3").ConnectableAPI(), "result")
    etex.CreateInput("st", Sdf.ValueTypeNames.Float2).ConnectToSource(
        exf.ConnectableAPI(), "result")
    sh_m.CreateInput("emissiveColor",
                     Sdf.ValueTypeNames.Color3f).ConnectToSource(
        etex.ConnectableAPI(), "rgb")
    UsdShade.MaterialBindingAPI.Apply(
        stage.GetPrimAtPath("/ShadeScene/MultiUV")).Bind(mat_m)

    # --- FxCube: scale/bias + wrap + Separate/Combine routing ---------------
    cube(stage, "/ShadeScene/FxCube", 5.0, uv_sets={"st": uv_a})
    mat_f, sh_f = surface_material(stage, "/ShadeScene/Materials/MatFx", 0.5)

    dtex = UsdShade.Shader.Define(
        stage, "/ShadeScene/Materials/MatFx/DiffTex")
    dtex.CreateIdAttr("UsdUVTexture")
    dtex.CreateInput("file", Sdf.ValueTypeNames.Asset).Set(
        Sdf.AssetPath(tex_rel))
    dtex.CreateInput("scale", Sdf.ValueTypeNames.Float4).Set(
        Gf.Vec4f(0.5, 0.5, 0.5, 1.0))
    dtex.CreateInput("bias", Sdf.ValueTypeNames.Float4).Set(
        Gf.Vec4f(0.1, 0.05, 0.2, 0.0))
    dtex.CreateInput("wrapS", Sdf.ValueTypeNames.Token).Set("clamp")
    dtex.CreateInput("wrapT", Sdf.ValueTypeNames.Token).Set("black")
    dtex.CreateOutput("rgb", Sdf.ValueTypeNames.Float3)
    sh_f.CreateInput("diffuseColor", Sdf.ValueTypeNames.Color3f) \
        .ConnectToSource(dtex.ConnectableAPI(), "rgb")

    # roughness: Separate(outg) <- UsdUVTexture(rgb)
    rtex = UsdShade.Shader.Define(
        stage, "/ShadeScene/Materials/MatFx/RoughTex")
    rtex.CreateIdAttr("UsdUVTexture")
    rtex.CreateInput("file", Sdf.ValueTypeNames.Asset).Set(
        Sdf.AssetPath(tex_rel))
    rtex.CreateInput("scale", Sdf.ValueTypeNames.Float4).Set(
        Gf.Vec4f(0.5, 0.75, 1.0, 1.0))
    rtex.CreateInput("bias", Sdf.ValueTypeNames.Float4).Set(
        Gf.Vec4f(0.1, 0.2, 0.0, 0.0))
    rtex.CreateInput("wrapS", Sdf.ValueTypeNames.Token).Set("clamp")
    rtex.CreateOutput("rgb", Sdf.ValueTypeNames.Float3)
    rsep = UsdShade.Shader.Define(
        stage, "/ShadeScene/Materials/MatFx/RoughSep")
    rsep.CreateIdAttr("ND_separate3_color3")
    rsep.CreateInput("in", Sdf.ValueTypeNames.Color3f).ConnectToSource(
        rtex.ConnectableAPI(), "rgb")
    rsep.CreateOutput("outg", Sdf.ValueTypeNames.Float)
    sh_f.CreateInput("roughness", Sdf.ValueTypeNames.Float).ConnectToSource(
        rsep.ConnectableAPI(), "outg")

    # metallic: Separate(outg) <- Combine(in2) <- UsdUVTexture(r)
    mtex = UsdShade.Shader.Define(
        stage, "/ShadeScene/Materials/MatFx/MetalTex")
    mtex.CreateIdAttr("UsdUVTexture")
    mtex.CreateInput("file", Sdf.ValueTypeNames.Asset).Set(
        Sdf.AssetPath(tex_rel))
    mtex.CreateInput("scale", Sdf.ValueTypeNames.Float4).Set(
        Gf.Vec4f(1.0, 0.5, 1.0, 0.25))
    mtex.CreateInput("bias", Sdf.ValueTypeNames.Float4).Set(
        Gf.Vec4f(0.0, 0.05, 0.0, 0.1))
    mtex.CreateInput("wrapS", Sdf.ValueTypeNames.Token).Set("mirror")
    mtex.CreateInput("wrapT", Sdf.ValueTypeNames.Token).Set("clamp")
    mtex.CreateOutput("r", Sdf.ValueTypeNames.Float)
    comb = UsdShade.Shader.Define(
        stage, "/ShadeScene/Materials/MatFx/MetalComb")
    comb.CreateIdAttr("ND_combine3_color3")
    comb.CreateInput("in2", Sdf.ValueTypeNames.Float).ConnectToSource(
        mtex.ConnectableAPI(), "r")
    comb.CreateOutput("out", Sdf.ValueTypeNames.Color3f)
    msep = UsdShade.Shader.Define(
        stage, "/ShadeScene/Materials/MatFx/MetalSep")
    msep.CreateIdAttr("ND_separate3_color3")
    msep.CreateInput("in", Sdf.ValueTypeNames.Color3f).ConnectToSource(
        comb.ConnectableAPI(), "out")
    msep.CreateOutput("outg", Sdf.ValueTypeNames.Float)
    sh_f.CreateInput("metallic", Sdf.ValueTypeNames.Float).ConnectToSource(
        msep.ConnectableAPI(), "outg")
    UsdShade.MaterialBindingAPI.Apply(
        stage.GetPrimAtPath("/ShadeScene/FxCube")).Bind(mat_f)

    stage.GetRootLayer().Save()
    print("wrote", path)


def build_tex_graph(path, tex_rel):
    """Texture arithmetic + multi-texture Combine graphs (helper 0.22.0)."""
    if os.path.isfile(path):
        os.remove(path)
    stage = Usd.Stage.CreateNew(path)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.SetStageMetersPerUnit(stage, 1.0)
    root = UsdGeom.Xform.Define(stage, "/GraphScene")
    stage.SetDefaultPrim(root.GetPrim())

    st = [(0.25, 0.5)] * 8
    st2 = [(0.25, 0.5)] * 8

    def uv_reader(mat, name, varname):
        r = UsdShade.Shader.Define(stage, mat + "/" + name)
        r.CreateIdAttr("UsdPrimvarReader_float2")
        r.CreateInput("varname", Sdf.ValueTypeNames.String).Set(varname)
        r.CreateOutput("result", Sdf.ValueTypeNames.Float2)
        return r

    def st2_reader(mat):
        r = uv_reader(mat, "ST2", "st2")
        xf = UsdShade.Shader.Define(stage, mat + "/ST2X")
        xf.CreateIdAttr("UsdTransform2d")
        xf.CreateInput("scale", Sdf.ValueTypeNames.Float2).Set(Gf.Vec2f(1.0, 1.0))
        # st2 is authored at u=0.25; the 0.5 offset bakes to u=0.75.
        xf.CreateInput("translation", Sdf.ValueTypeNames.Float2).Set(
            Gf.Vec2f(0.5, 0.0))
        xf.CreateInput("in", Sdf.ValueTypeNames.Float2).ConnectToSource(
            r.ConnectableAPI(), "result")
        xf.CreateOutput("result", Sdf.ValueTypeNames.Float2)
        return xf

    def tex(mat, name, st_src, tex_rel_path):
        sh = UsdShade.Shader.Define(stage, mat + "/" + name)
        sh.CreateIdAttr("UsdUVTexture")
        sh.CreateInput("file", Sdf.ValueTypeNames.Asset).Set(
            Sdf.AssetPath(tex_rel_path))
        for out in ("rgb", "r", "g", "b"):
            vtype = (Sdf.ValueTypeNames.Float3 if out == "rgb"
                     else Sdf.ValueTypeNames.Float)
            sh.CreateOutput(out, vtype)
        sh.CreateInput("st", Sdf.ValueTypeNames.Float2).ConnectToSource(
            st_src.ConnectableAPI(), "result")
        return sh

    # --- MatGraphMul: diffuseColor and emissiveColor = TexA * TexB ---------
    mat_mul_path = "/GraphScene/Materials/MatGraphMul"
    cube(stage, "/GraphScene/MulCube", -4.0, uv_sets={"st": st, "st2": st2})
    mat_mul, sh_mul = surface_material(stage, mat_mul_path, 0.5)
    st_a = uv_reader(mat_mul_path, "ST", "st")
    st_b = st2_reader(mat_mul_path)
    tex_a = tex(mat_mul_path, "TexA", st_a, tex_rel)
    tex_b = tex(mat_mul_path, "TexB", st_b, tex_rel)
    mul = UsdShade.Shader.Define(stage, mat_mul_path + "/Mul")
    mul.CreateIdAttr("ND_multiply_color3")
    mul.CreateInput("in1", Sdf.ValueTypeNames.Color3f).ConnectToSource(
        tex_a.ConnectableAPI(), "rgb")
    mul.CreateInput("in2", Sdf.ValueTypeNames.Color3f).ConnectToSource(
        tex_b.ConnectableAPI(), "rgb")
    mul.CreateOutput("out", Sdf.ValueTypeNames.Color3f)
    sh_mul.CreateInput("diffuseColor",
                       Sdf.ValueTypeNames.Color3f).ConnectToSource(
        mul.ConnectableAPI(), "out")
    sh_mul.CreateInput("emissiveColor",
                       Sdf.ValueTypeNames.Color3f).ConnectToSource(
        mul.ConnectableAPI(), "out")
    UsdShade.MaterialBindingAPI.Apply(
        stage.GetPrimAtPath("/GraphScene/MulCube")).Bind(mat_mul)

    # --- MatGraphCombine: Combine(TexA.r, TexB.r, 0.0) ---------------------
    mat_comb_path = "/GraphScene/Materials/MatGraphCombine"
    cube(stage, "/GraphScene/CombineCube", 0.0,
         uv_sets={"st": st, "st2": st2})
    mat_comb, sh_comb = surface_material(stage, mat_comb_path, 0.6)
    cst_a = uv_reader(mat_comb_path, "ST", "st")
    cst_b = st2_reader(mat_comb_path)
    ctex_a = tex(mat_comb_path, "TexA", cst_a, tex_rel)
    ctex_b = tex(mat_comb_path, "TexB", cst_b, tex_rel)
    comb = UsdShade.Shader.Define(stage, mat_comb_path + "/Comb")
    comb.CreateIdAttr("ND_combine3_color3")
    comb.CreateInput("in1", Sdf.ValueTypeNames.Float).ConnectToSource(
        ctex_a.ConnectableAPI(), "r")
    comb.CreateInput("in2", Sdf.ValueTypeNames.Float).ConnectToSource(
        ctex_b.ConnectableAPI(), "r")
    comb.CreateInput("in3", Sdf.ValueTypeNames.Float).Set(0.0)
    comb.CreateOutput("out", Sdf.ValueTypeNames.Color3f)
    sh_comb.CreateInput("emissiveColor",
                        Sdf.ValueTypeNames.Color3f).ConnectToSource(
        comb.ConnectableAPI(), "out")
    UsdShade.MaterialBindingAPI.Apply(
        stage.GetPrimAtPath("/GraphScene/CombineCube")).Bind(mat_comb)

    # --- MatGraphMix: emissive mix + scalar roughness/metallic graphs ------
    mat_mix_path = "/GraphScene/Materials/MatGraphMix"
    cube(stage, "/GraphScene/MixCube", 4.0, uv_sets={"st": st, "st2": st2})
    mat_mix, sh_mix = surface_material(stage, mat_mix_path, 0.9)
    mst_a = uv_reader(mat_mix_path, "ST", "st")
    mst_b = st2_reader(mat_mix_path)
    mtex_a = tex(mat_mix_path, "TexA", mst_a, tex_rel)
    mtex_b = tex(mat_mix_path, "TexB", mst_b, tex_rel)
    mix = UsdShade.Shader.Define(stage, mat_mix_path + "/Mix")
    mix.CreateIdAttr("ND_mix_color3")
    mix.CreateInput("in1", Sdf.ValueTypeNames.Color3f).ConnectToSource(
        mtex_a.ConnectableAPI(), "rgb")
    mix.CreateInput("in2", Sdf.ValueTypeNames.Color3f).ConnectToSource(
        mtex_b.ConnectableAPI(), "rgb")
    mix.CreateInput("fac", Sdf.ValueTypeNames.Float).Set(0.5)
    mix.CreateOutput("out", Sdf.ValueTypeNames.Color3f)
    sh_mix.CreateInput("emissiveColor",
                       Sdf.ValueTypeNames.Color3f).ConnectToSource(
        mix.ConnectableAPI(), "out")
    rmul = UsdShade.Shader.Define(stage, mat_mix_path + "/RoughMul")
    rmul.CreateIdAttr("ND_multiply_float")
    rmul.CreateInput("in1", Sdf.ValueTypeNames.Float).ConnectToSource(
        mtex_a.ConnectableAPI(), "r")
    rmul.CreateInput("in2", Sdf.ValueTypeNames.Float).Set(0.5)
    rmul.CreateOutput("out", Sdf.ValueTypeNames.Float)
    sh_mix.CreateInput("roughness", Sdf.ValueTypeNames.Float).ConnectToSource(
        rmul.ConnectableAPI(), "out")
    madd = UsdShade.Shader.Define(stage, mat_mix_path + "/MetalAdd")
    madd.CreateIdAttr("ND_add_float")
    madd.CreateInput("in1", Sdf.ValueTypeNames.Float).ConnectToSource(
        mtex_b.ConnectableAPI(), "r")
    madd.CreateInput("in2", Sdf.ValueTypeNames.Float).Set(0.2)
    madd.CreateOutput("out", Sdf.ValueTypeNames.Float)
    sh_mix.CreateInput("metallic", Sdf.ValueTypeNames.Float).ConnectToSource(
        madd.ConnectableAPI(), "out")
    UsdShade.MaterialBindingAPI.Apply(
        stage.GetPrimAtPath("/GraphScene/MixCube")).Bind(mat_mix)

    # --- General UsdPreviewSurface networks (helper 0.25.0) ----------------
    # Function nodes beyond arithmetic (clamp/power/abs/smoothstep/remap),
    # UsdPrimvarReader_float / _float3 leaves feeding graph expressions,
    # ND_constant_* nodes, and a UsdShadeNodeGraph-wrapped sub-network.
    def node(mat_path, name, node_id, inputs, outputs):
        s = UsdShade.Shader.Define(stage, mat_path + "/" + name)
        s.CreateIdAttr(node_id)
        for iname, (vtype, val) in inputs.items():
            inp = s.CreateInput(iname, vtype)
            if isinstance(val, tuple) and len(val) == 2 and \
                    hasattr(val[0], "ConnectableAPI"):
                inp.ConnectToSource(val[0].ConnectableAPI(), val[1])
            else:
                inp.Set(val)
        for oname, vtype in outputs.items():
            s.CreateOutput(oname, vtype)
        return s

    # MatGraphFunc: texture x primvar color, nested scalar functions and
    # primvar-driven scalar graphs.
    func_path = "/GraphScene/Materials/MatGraphFunc"
    func_mesh = cube(stage, "/GraphScene/FuncCube", 8.0,
                     uv_sets={"st": st, "st2": st2})
    fapi = UsdGeom.PrimvarsAPI(func_mesh.GetPrim())
    ao = fapi.CreatePrimvar("ao", Sdf.ValueTypeNames.FloatArray,
                            UsdGeom.Tokens.vertex)
    ao.Set(Vt.FloatArray([0.0, 0.25, 0.5, 0.75, 1.0, 0.5, 0.25, 0.125]))
    tint = fapi.CreatePrimvar("tint", Sdf.ValueTypeNames.Color3fArray,
                              UsdGeom.Tokens.vertex)
    tint.Set(Vt.Vec3fArray([
        Gf.Vec3f(1, 0, 0), Gf.Vec3f(0, 1, 0), Gf.Vec3f(0, 0, 1),
        Gf.Vec3f(1, 1, 0), Gf.Vec3f(0, 1, 1), Gf.Vec3f(1, 0, 1),
        Gf.Vec3f(0.5, 0.5, 0.5), Gf.Vec3f(0.2, 0.4, 0.6)]))
    mat_func, sh_func = surface_material(stage, func_path, 0.9)
    fst = uv_reader(func_path, "ST", "st")
    fst2 = uv_reader(func_path, "ST2", "st2")
    ftex_a = tex(func_path, "TexA", fst, tex_rel)
    ftex_b = tex(func_path, "TexB", fst2, tex_rel)
    tint_rd = node(func_path, "TintP", "UsdPrimvarReader_float3", {
        "varname": (Sdf.ValueTypeNames.String, "tint"),
    }, {"result": Sdf.ValueTypeNames.Float3})
    ao_rd = node(func_path, "AOP", "UsdPrimvarReader_float", {
        "varname": (Sdf.ValueTypeNames.String, "ao"),
    }, {"result": Sdf.ValueTypeNames.Float})
    dmul = node(func_path, "DiffMul", "ND_multiply_color3", {
        "in1": (Sdf.ValueTypeNames.Color3f, (ftex_a, "rgb")),
        "in2": (Sdf.ValueTypeNames.Color3f, (tint_rd, "result")),
    }, {"out": Sdf.ValueTypeNames.Color3f})
    sh_func.CreateInput("diffuseColor", Sdf.ValueTypeNames.Color3f) \
        .ConnectToSource(dmul.ConnectableAPI(), "out")
    rmul = node(func_path, "RoughMul", "ND_multiply_float", {
        "in1": (Sdf.ValueTypeNames.Float, (ftex_a, "r")),
        "in2": (Sdf.ValueTypeNames.Float, 2.0),
    }, {"out": Sdf.ValueTypeNames.Float})
    rclamp = node(func_path, "RoughClamp", "ND_clamp_float", {
        "in": (Sdf.ValueTypeNames.Float, (rmul, "out")),
        "low": (Sdf.ValueTypeNames.Float, 0.25),
        "high": (Sdf.ValueTypeNames.Float, 0.75),
    }, {"out": Sdf.ValueTypeNames.Float})
    sh_func.CreateInput("roughness", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(rclamp.ConnectableAPI(), "out")
    msub = node(func_path, "MetalSub", "ND_subtract_float", {
        "in1": (Sdf.ValueTypeNames.Float, 0.3),
        "in2": (Sdf.ValueTypeNames.Float, (ftex_b, "g")),
    }, {"out": Sdf.ValueTypeNames.Float})
    mabs = node(func_path, "MetalAbs", "ND_absval_float", {
        "in": (Sdf.ValueTypeNames.Float, (msub, "out")),
    }, {"out": Sdf.ValueTypeNames.Float})
    mpow = node(func_path, "MetalPow", "ND_power_float", {
        "in1": (Sdf.ValueTypeNames.Float, (mabs, "out")),
        "in2": (Sdf.ValueTypeNames.Float, 2.0),
    }, {"out": Sdf.ValueTypeNames.Float})
    sh_func.CreateInput("metallic", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(mpow.ConnectableAPI(), "out")
    oclamp = node(func_path, "OpClamp", "ND_clamp_float", {
        "in": (Sdf.ValueTypeNames.Float, (ao_rd, "result")),
        "low": (Sdf.ValueTypeNames.Float, 0.2),
        "high": (Sdf.ValueTypeNames.Float, 0.8),
    }, {"out": Sdf.ValueTypeNames.Float})
    sh_func.CreateInput("opacity", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(oclamp.ConnectableAPI(), "out")
    esm = node(func_path, "EmSmooth", "ND_smoothstep_float", {
        "in": (Sdf.ValueTypeNames.Float, (ftex_a, "r")),
        "low": (Sdf.ValueTypeNames.Float, 0.25),
        "high": (Sdf.ValueTypeNames.Float, 0.75),
    }, {"out": Sdf.ValueTypeNames.Float})
    ecomb = node(func_path, "EmComb", "ND_combine3_color3", {
        "in1": (Sdf.ValueTypeNames.Float, (esm, "out")),
        "in2": (Sdf.ValueTypeNames.Float, 0.0),
        "in3": (Sdf.ValueTypeNames.Float, 0.1),
    }, {"out": Sdf.ValueTypeNames.Color3f})
    sh_func.CreateInput("emissiveColor", Sdf.ValueTypeNames.Color3f) \
        .ConnectToSource(ecomb.ConnectableAPI(), "out")
    dremap = node(func_path, "DispRemap", "ND_remap_float", {
        "in": (Sdf.ValueTypeNames.Float, (ftex_a, "r")),
        "inlow": (Sdf.ValueTypeNames.Float, 0.0),
        "inhigh": (Sdf.ValueTypeNames.Float, 1.0),
        "outlow": (Sdf.ValueTypeNames.Float, 0.0),
        "outhigh": (Sdf.ValueTypeNames.Float, 0.25),
    }, {"out": Sdf.ValueTypeNames.Float})
    sh_func.CreateInput("displacement", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(dremap.ConnectableAPI(), "out")
    UsdShade.MaterialBindingAPI.Apply(func_mesh.GetPrim()).Bind(mat_func)

    # MatGraphNodeGraph: the network lives inside a UsdShadeNodeGraph whose
    # interface output feeds emissiveColor.
    ng_path = "/GraphScene/Materials/MatGraphNodeGraph"
    cube(stage, "/GraphScene/NodeGraphCube", 12.0,
         uv_sets={"st": st, "st2": st2})
    mat_ng, sh_ng = surface_material(stage, ng_path, 0.7)
    ng = UsdShade.NodeGraph.Define(stage, ng_path + "/NG")
    nst = node(ng_path + "/NG", "ST", "UsdPrimvarReader_float2", {
        "varname": (Sdf.ValueTypeNames.String, "st"),
    }, {"result": Sdf.ValueTypeNames.Float2})
    ntex = node(ng_path + "/NG", "Tex", "UsdUVTexture", {
        "file": (Sdf.ValueTypeNames.Asset, Sdf.AssetPath(tex_rel)),
        "st": (Sdf.ValueTypeNames.Float2, (nst, "result")),
    }, {"rgb": Sdf.ValueTypeNames.Float3, "r": Sdf.ValueTypeNames.Float,
        "g": Sdf.ValueTypeNames.Float, "b": Sdf.ValueTypeNames.Float})
    nconst = node(ng_path + "/NG", "Tint", "ND_constant_color3", {
        "value": (Sdf.ValueTypeNames.Color3f, Gf.Vec3f(0.5, 1.0, 0.5)),
    }, {"out": Sdf.ValueTypeNames.Color3f})
    nmul = node(ng_path + "/NG", "Mul", "ND_multiply_color3", {
        "in1": (Sdf.ValueTypeNames.Color3f, (ntex, "rgb")),
        "in2": (Sdf.ValueTypeNames.Color3f, (nconst, "out")),
    }, {"out": Sdf.ValueTypeNames.Color3f})
    ng.CreateOutput("out", Sdf.ValueTypeNames.Color3f) \
        .ConnectToSource(nmul.ConnectableAPI(), "out")
    sh_ng.CreateInput("emissiveColor", Sdf.ValueTypeNames.Color3f) \
        .ConnectToSource(ng.ConnectableAPI(), "out")
    UsdShade.MaterialBindingAPI.Apply(
        stage.GetPrimAtPath("/GraphScene/NodeGraphCube")).Bind(mat_ng)

    # MatGraphMath: constant-only networks with the new function nodes fold
    # into plain material fields (no graph emitted).
    math2_path = "/GraphScene/Materials/MatGraphMath"
    cube(stage, "/GraphScene/MathOpCube", 16.0,
         uv_sets={"st": st, "st2": st2})
    mat_m2, sh_m2 = surface_material(stage, math2_path, 0.9)
    csrc = node(math2_path, "ColorSrc", "ND_constant_color3", {
        "value": (Sdf.ValueTypeNames.Color3f, Gf.Vec3f(0.1, 0.2, 0.3)),
    }, {"out": Sdf.ValueTypeNames.Color3f})
    invc = node(math2_path, "DiffInv", "ND_invert_color3", {
        "in": (Sdf.ValueTypeNames.Color3f, (csrc, "out")),
    }, {"out": Sdf.ValueTypeNames.Color3f})
    sh_m2.CreateInput("diffuseColor", Sdf.ValueTypeNames.Color3f) \
        .ConnectToSource(invc.ConnectableAPI(), "out")
    rpow = node(math2_path, "RoughPow", "ND_power_float", {
        "in1": (Sdf.ValueTypeNames.Float, 0.5),
        "in2": (Sdf.ValueTypeNames.Float, 2.0),
    }, {"out": Sdf.ValueTypeNames.Float})
    sh_m2.CreateInput("roughness", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(rpow.ConnectableAPI(), "out")
    mclamp = node(math2_path, "MetalClamp", "ND_clamp_float", {
        "in": (Sdf.ValueTypeNames.Float, 0.7),
        "low": (Sdf.ValueTypeNames.Float, 0.0),
        "high": (Sdf.ValueTypeNames.Float, 0.5),
    }, {"out": Sdf.ValueTypeNames.Float})
    sh_m2.CreateInput("metallic", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(mclamp.ConnectableAPI(), "out")
    ssm = node(math2_path, "SpecSmooth", "ND_smoothstep_float", {
        "in": (Sdf.ValueTypeNames.Float, 0.5),
        "low": (Sdf.ValueTypeNames.Float, 0.3),
        "high": (Sdf.ValueTypeNames.Float, 0.7),
    }, {"out": Sdf.ValueTypeNames.Float})
    sh_m2.CreateInput("specular", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(ssm.ConnectableAPI(), "out")
    oremap = node(math2_path, "OpRemap", "ND_remap_float", {
        "in": (Sdf.ValueTypeNames.Float, 0.5),
        "inlow": (Sdf.ValueTypeNames.Float, 0.0),
        "inhigh": (Sdf.ValueTypeNames.Float, 1.0),
        "outlow": (Sdf.ValueTypeNames.Float, 0.0),
        "outhigh": (Sdf.ValueTypeNames.Float, 0.8),
    }, {"out": Sdf.ValueTypeNames.Float})
    sh_m2.CreateInput("opacity", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(oremap.ConnectableAPI(), "out")
    cmax_a = node(math2_path, "EmA", "ND_constant_color3", {
        "value": (Sdf.ValueTypeNames.Color3f, Gf.Vec3f(0.2, 0.5, 0.3)),
    }, {"out": Sdf.ValueTypeNames.Color3f})
    cmax_b = node(math2_path, "EmB", "ND_constant_color3", {
        "value": (Sdf.ValueTypeNames.Color3f, Gf.Vec3f(0.4, 0.1, 0.3)),
    }, {"out": Sdf.ValueTypeNames.Color3f})
    emax = node(math2_path, "EmMax", "ND_max_color3", {
        "in1": (Sdf.ValueTypeNames.Color3f, (cmax_a, "out")),
        "in2": (Sdf.ValueTypeNames.Color3f, (cmax_b, "out")),
    }, {"out": Sdf.ValueTypeNames.Color3f})
    sh_m2.CreateInput("emissiveColor", Sdf.ValueTypeNames.Color3f) \
        .ConnectToSource(emax.ConnectableAPI(), "out")
    UsdShade.MaterialBindingAPI.Apply(
        stage.GetPrimAtPath("/GraphScene/MathOpCube")).Bind(mat_m2)

    stage.GetRootLayer().Save()
    print("wrote", path)


def build_proc_graph(path):
    """Procedural shader network fixture (helper 0.26.0): MaterialX noise,
    fractal, cell, worley, checkerboard, ramps/splits and place2d / vec math."""
    if os.path.isfile(path):
        os.remove(path)
    stage = Usd.Stage.CreateNew(path)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.SetStageMetersPerUnit(stage, 1.0)
    root = UsdGeom.Xform.Define(stage, "/ProcScene")
    stage.SetDefaultPrim(root.GetPrim())

    def card(name, cx):
        m = UsdGeom.Mesh.Define(stage, "/ProcScene/" + name)
        m.CreateSubdivisionSchemeAttr().Set(UsdGeom.Tokens.none)
        m.CreatePointsAttr().Set(Vt.Vec3fArray([
            Gf.Vec3f(cx - 1, -1, 0), Gf.Vec3f(cx + 1, -1, 0),
            Gf.Vec3f(cx + 1, 1, 0), Gf.Vec3f(cx - 1, 1, 0)]))
        m.CreateFaceVertexCountsAttr().Set(Vt.IntArray([4]))
        m.CreateFaceVertexIndicesAttr().Set(Vt.IntArray([0, 1, 2, 3]))
        api = UsdGeom.PrimvarsAPI(m.GetPrim())
        pv = api.CreatePrimvar("st", Sdf.ValueTypeNames.TexCoord2fArray,
                               UsdGeom.Tokens.vertex)
        pv.Set(Vt.Vec2fArray([Gf.Vec2f(0, 0), Gf.Vec2f(1, 0),
                              Gf.Vec2f(1, 1), Gf.Vec2f(0, 1)]))
        return m

    def surface(mat_path, roughness=0.5):
        mat = UsdShade.Material.Define(stage, mat_path)
        sh = UsdShade.Shader.Define(stage, mat_path + "/Surface")
        sh.CreateIdAttr("UsdPreviewSurface")
        sh.CreateInput("roughness", Sdf.ValueTypeNames.Float).Set(roughness)
        mat.CreateSurfaceOutput().ConnectToSource(sh.ConnectableAPI(),
                                                   "surface")
        return mat, sh

    def node(mat_path, name, node_id, inputs, outputs):
        s = UsdShade.Shader.Define(stage, mat_path + "/" + name)
        s.CreateIdAttr(node_id)
        for iname, (vtype, val, *rest) in inputs.items():
            inp = s.CreateInput(iname, vtype)
            if isinstance(val, tuple) and len(val) == 2 and \
                    hasattr(val[0], "ConnectableAPI"):
                inp.ConnectToSource(val[0].ConnectableAPI(), val[1])
            else:
                inp.Set(val)
        for oname, vtype in outputs.items():
            s.CreateOutput(oname, vtype)
        return s

    def texcoord(mat_path, name="ST"):
        return node(mat_path, name, "ND_texcoord_vector2", {
            "index": (Sdf.ValueTypeNames.Int, 0),
        }, {"out": Sdf.ValueTypeNames.Float2})

    # --- MatProcNoise: noise2d/fractal2d/cellnoise2d + place2d -----------
    mp = "/ProcScene/Materials/MatProcNoise"
    card("ProcNoiseCard", 0.0)
    mat_n, sh_n = surface(mp, 0.9)
    st_n = texcoord(mp)
    place = node(mp, "Place", "ND_place2d_vector2", {
        "texcoord": (Sdf.ValueTypeNames.Float2, (st_n, "out")),
        "scale": (Sdf.ValueTypeNames.Float2, Gf.Vec2f(4.0, 2.0)),
        "rotate": (Sdf.ValueTypeNames.Float, 0.0),
        "offset": (Sdf.ValueTypeNames.Float2, Gf.Vec2f(0.1, 0.2)),
        "pivot": (Sdf.ValueTypeNames.Float2, Gf.Vec2f(0.0, 0.0)),
        "operationorder": (Sdf.ValueTypeNames.Int, 0),
    }, {"out": Sdf.ValueTypeNames.Float2})
    st_raw = texcoord(mp, "STRaw")
    noise = node(mp, "Noise2", "ND_noise2d_float", {
        "texcoord": (Sdf.ValueTypeNames.Float2, (place, "out")),
        "amplitude": (Sdf.ValueTypeNames.Float, 0.5),
        "pivot": (Sdf.ValueTypeNames.Float, 0.25),
    }, {"out": Sdf.ValueTypeNames.Float})
    fractal = node(mp, "Fractal2", "ND_fractal2d_float", {
        "texcoord": (Sdf.ValueTypeNames.Float2, (st_raw, "out")),
        "amplitude": (Sdf.ValueTypeNames.Float, 0.4),
        "octaves": (Sdf.ValueTypeNames.Int, 4),
        "lacunarity": (Sdf.ValueTypeNames.Float, 2.5),
        "diminish": (Sdf.ValueTypeNames.Float, 0.6),
    }, {"out": Sdf.ValueTypeNames.Float})
    cell = node(mp, "Cell2", "ND_cellnoise2d_float", {
        "texcoord": (Sdf.ValueTypeNames.Float2, (st_raw, "out")),
    }, {"out": Sdf.ValueTypeNames.Float})
    comb = node(mp, "Comb", "ND_combine3_color3", {
        "in1": (Sdf.ValueTypeNames.Float, (noise, "out")),
        "in2": (Sdf.ValueTypeNames.Float, (fractal, "out")),
        "in3": (Sdf.ValueTypeNames.Float, (cell, "out")),
    }, {"out": Sdf.ValueTypeNames.Color3f})
    sh_n.CreateInput("emissiveColor", Sdf.ValueTypeNames.Color3f) \
        .ConnectToSource(comb.ConnectableAPI(), "out")
    UsdShade.MaterialBindingAPI.Apply(
        stage.GetPrimAtPath("/ProcScene/ProcNoiseCard")).Bind(mat_n)

    # --- MatProcVoronoi: worley2d color + 3D object-space nodes ----------
    mv = "/ProcScene/Materials/MatProcVoronoi"
    card("ProcVoronoiCard", 4.0)
    mat_v, sh_v = surface(mv, 0.8)
    st_v = texcoord(mv)
    worley2 = node(mv, "Worley2", "ND_worleynoise2d_color3", {
        "texcoord": (Sdf.ValueTypeNames.Float2, (st_v, "out")),
        "jitter": (Sdf.ValueTypeNames.Float, 0.6),
        "style": (Sdf.ValueTypeNames.Int, 1),
    }, {"out": Sdf.ValueTypeNames.Color3f})
    sh_v.CreateInput("emissiveColor", Sdf.ValueTypeNames.Color3f) \
        .ConnectToSource(worley2.ConnectableAPI(), "out")
    pos = node(mv, "Pos", "ND_position_vector3", {},
               {"out": Sdf.ValueTypeNames.Vector3f})
    pos_s = node(mv, "PosScale", "ND_multiply_vector3", {
        "in1": (Sdf.ValueTypeNames.Vector3f, (pos, "out")),
        "in2": (Sdf.ValueTypeNames.Vector3f, Gf.Vec3f(2.0, 3.0, 4.0)),
    }, {"out": Sdf.ValueTypeNames.Vector3f})
    noise3 = node(mv, "Noise3", "ND_noise3d_float", {
        "position": (Sdf.ValueTypeNames.Vector3f, (pos_s, "out")),
        "amplitude": (Sdf.ValueTypeNames.Float, 1.0),
        "pivot": (Sdf.ValueTypeNames.Float, 0.0),
    }, {"out": Sdf.ValueTypeNames.Float})
    worley3 = node(mv, "Worley3", "ND_worleynoise3d_float", {
        "position": (Sdf.ValueTypeNames.Vector3f, (pos, "out")),
        "jitter": (Sdf.ValueTypeNames.Float, 0.75),
        "style": (Sdf.ValueTypeNames.Int, 0),
    }, {"out": Sdf.ValueTypeNames.Float})
    fractal3 = node(mv, "Fractal3", "ND_fractal3d_float", {
        "position": (Sdf.ValueTypeNames.Vector3f, (pos, "out")),
        "amplitude": (Sdf.ValueTypeNames.Float, 0.3),
        "octaves": (Sdf.ValueTypeNames.Int, 5),
        "lacunarity": (Sdf.ValueTypeNames.Float, 2.1),
        "diminish": (Sdf.ValueTypeNames.Float, 0.4),
    }, {"out": Sdf.ValueTypeNames.Float})
    cell3 = node(mv, "Cell3", "ND_cellnoise3d_float", {
        "position": (Sdf.ValueTypeNames.Vector3f, (pos, "out")),
    }, {"out": Sdf.ValueTypeNames.Float})
    sh_v.CreateInput("roughness", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(noise3.ConnectableAPI(), "out")
    sh_v.CreateInput("metallic", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(worley3.ConnectableAPI(), "out")
    sh_v.CreateInput("opacity", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(fractal3.ConnectableAPI(), "out")
    sh_v.CreateInput("displacement", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(cell3.ConnectableAPI(), "out")
    UsdShade.MaterialBindingAPI.Apply(
        stage.GetPrimAtPath("/ProcScene/ProcVoronoiCard")).Bind(mat_v)

    # --- MatProcChecker: checkerboard with tiling/offset -----------------
    mc = "/ProcScene/Materials/MatProcChecker"
    card("ProcCheckerCard", 8.0)
    mat_c, sh_c = surface(mc, 0.7)
    st_c = texcoord(mc)
    chk = node(mc, "Checker", "ND_checkerboard_color3", {
        "texcoord": (Sdf.ValueTypeNames.Float2, (st_c, "out")),
        "color1": (Sdf.ValueTypeNames.Color3f, Gf.Vec3f(1.0, 0.0, 0.0)),
        "color2": (Sdf.ValueTypeNames.Color3f, Gf.Vec3f(0.0, 1.0, 0.0)),
        "uvtiling": (Sdf.ValueTypeNames.Float2, Gf.Vec2f(2.0, 4.0)),
        "uvoffset": (Sdf.ValueTypeNames.Float2, Gf.Vec2f(0.25, 0.5)),
    }, {"out": Sdf.ValueTypeNames.Color3f})
    sh_c.CreateInput("emissiveColor", Sdf.ValueTypeNames.Color3f) \
        .ConnectToSource(chk.ConnectableAPI(), "out")
    UsdShade.MaterialBindingAPI.Apply(
        stage.GetPrimAtPath("/ProcScene/ProcCheckerCard")).Bind(mat_c)

    # --- MatProcRamps: ramplr/ramptb/splitlr/splittb/ramp4 ---------------
    mr = "/ProcScene/Materials/MatProcRamps"
    card("ProcRampCard", 12.0)
    mat_r, sh_r = surface(mr, 0.6)
    st_r = texcoord(mr)
    ramplr = node(mr, "RampLR", "ND_ramplr_color3", {
        "texcoord": (Sdf.ValueTypeNames.Float2, (st_r, "out")),
        "valuel": (Sdf.ValueTypeNames.Color3f, Gf.Vec3f(1.0, 0.0, 0.0)),
        "valuer": (Sdf.ValueTypeNames.Color3f, Gf.Vec3f(0.0, 0.0, 1.0)),
    }, {"out": Sdf.ValueTypeNames.Color3f})
    sh_r.CreateInput("emissiveColor", Sdf.ValueTypeNames.Color3f) \
        .ConnectToSource(ramplr.ConnectableAPI(), "out")
    ramptb = node(mr, "RampTB", "ND_ramptb_float", {
        "texcoord": (Sdf.ValueTypeNames.Float2, (st_r, "out")),
        "valuet": (Sdf.ValueTypeNames.Float, 1.0),
        "valueb": (Sdf.ValueTypeNames.Float, 0.0),
    }, {"out": Sdf.ValueTypeNames.Float})
    sh_r.CreateInput("roughness", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(ramptb.ConnectableAPI(), "out")
    splitlr = node(mr, "SplitLR", "ND_splitlr_float", {
        "texcoord": (Sdf.ValueTypeNames.Float2, (st_r, "out")),
        "valuel": (Sdf.ValueTypeNames.Float, 0.2),
        "valuer": (Sdf.ValueTypeNames.Float, 0.8),
        "center": (Sdf.ValueTypeNames.Float, 0.4),
    }, {"out": Sdf.ValueTypeNames.Float})
    sh_r.CreateInput("metallic", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(splitlr.ConnectableAPI(), "out")
    splittb = node(mr, "SplitTB", "ND_splittb_float", {
        "texcoord": (Sdf.ValueTypeNames.Float2, (st_r, "out")),
        "valuet": (Sdf.ValueTypeNames.Float, 0.9),
        "valueb": (Sdf.ValueTypeNames.Float, 0.1),
        "center": (Sdf.ValueTypeNames.Float, 0.6),
    }, {"out": Sdf.ValueTypeNames.Float})
    sh_r.CreateInput("opacity", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(splittb.ConnectableAPI(), "out")
    ramp4 = node(mr, "Ramp4", "ND_ramp4_float", {
        "texcoord": (Sdf.ValueTypeNames.Float2, (st_r, "out")),
        "valuetl": (Sdf.ValueTypeNames.Float, 1.0),
        "valuetr": (Sdf.ValueTypeNames.Float, 0.5),
        "valuebl": (Sdf.ValueTypeNames.Float, 0.25),
        "valuebr": (Sdf.ValueTypeNames.Float, 0.0),
    }, {"out": Sdf.ValueTypeNames.Float})
    sh_r.CreateInput("displacement", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(ramp4.ConnectableAPI(), "out")
    UsdShade.MaterialBindingAPI.Apply(
        stage.GetPrimAtPath("/ProcScene/ProcRampCard")).Bind(mat_r)

    # --- Shape-pattern nodes (helper 0.27.0) -----------------------------
    ms = "/ProcScene/Materials/MatProcShapes"
    card("ProcShapesCard", 16.0)
    mat_s, sh_s = surface(ms, 0.75)
    st_s = texcoord(ms)
    circ = node(ms, "Circle", "ND_circle_float", {
        "texcoord": (Sdf.ValueTypeNames.Float2, (st_s, "out")),
        "center": (Sdf.ValueTypeNames.Float2, Gf.Vec2f(0.5, 0.5)),
        "radius": (Sdf.ValueTypeNames.Float, 0.35),
    }, {"out": Sdf.ValueTypeNames.Float})
    line = node(ms, "Line", "ND_line_float", {
        "texcoord": (Sdf.ValueTypeNames.Float2, (st_s, "out")),
        "center": (Sdf.ValueTypeNames.Float2, Gf.Vec2f(0.0, 0.0)),
        "point1": (Sdf.ValueTypeNames.Float2, Gf.Vec2f(0.1, 0.2)),
        "point2": (Sdf.ValueTypeNames.Float2, Gf.Vec2f(0.9, 0.8)),
        "radius": (Sdf.ValueTypeNames.Float, 0.05),
    }, {"out": Sdf.ValueTypeNames.Float})
    hexa = node(ms, "Hexagon", "ND_hexagon_float", {
        "texcoord": (Sdf.ValueTypeNames.Float2, (st_s, "out")),
        "center": (Sdf.ValueTypeNames.Float2, Gf.Vec2f(0.5, 0.5)),
        "radius": (Sdf.ValueTypeNames.Float, 0.3),
    }, {"out": Sdf.ValueTypeNames.Float})
    comb_s = node(ms, "Comb", "ND_combine3_color3", {
        "in1": (Sdf.ValueTypeNames.Float, (circ, "out")),
        "in2": (Sdf.ValueTypeNames.Float, (line, "out")),
        "in3": (Sdf.ValueTypeNames.Float, (hexa, "out")),
    }, {"out": Sdf.ValueTypeNames.Color3f})
    sh_s.CreateInput("emissiveColor", Sdf.ValueTypeNames.Color3f) \
        .ConnectToSource(comb_s.ConnectableAPI(), "out")
    clov = node(ms, "Clover", "ND_cloverleaf_float", {
        "texcoord": (Sdf.ValueTypeNames.Float2, (st_s, "out")),
        "center": (Sdf.ValueTypeNames.Float2, Gf.Vec2f(0.5, 0.5)),
        "radius": (Sdf.ValueTypeNames.Float, 0.4),
    }, {"out": Sdf.ValueTypeNames.Float})
    sh_s.CreateInput("roughness", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(clov.ConnectableAPI(), "out")
    UsdShade.MaterialBindingAPI.Apply(
        stage.GetPrimAtPath("/ProcScene/ProcShapesCard")).Bind(mat_s)

    def shape_color_mat(mat_name, card_name, cx, sh_name, node_id, inputs):
        mp = "/ProcScene/Materials/" + mat_name
        card(card_name, cx)
        mat, sh = surface(mp, 0.5)
        st = texcoord(mp)
        node_inputs = {
            "texcoord": (Sdf.ValueTypeNames.Float2, (st, "out")),
        }
        node_inputs.update(inputs)
        shp = node(mp, sh_name, node_id, node_inputs,
                   {"out": Sdf.ValueTypeNames.Color3f})
        sh.CreateInput("emissiveColor", Sdf.ValueTypeNames.Color3f) \
            .ConnectToSource(shp.ConnectableAPI(), "out")
        UsdShade.MaterialBindingAPI.Apply(
            stage.GetPrimAtPath("/ProcScene/" + card_name)).Bind(mat)

    shape_color_mat("MatShapeGrid", "ShapeGridCard", 18.0, "Grid",
                    "ND_grid_color3", {
                        "uvtiling": (Sdf.ValueTypeNames.Float2,
                                     Gf.Vec2f(4.0, 4.0)),
                        "uvoffset": (Sdf.ValueTypeNames.Float2,
                                     Gf.Vec2f(0.1, 0.2)),
                        "thickness": (Sdf.ValueTypeNames.Float, 0.06),
                        "staggered": (Sdf.ValueTypeNames.Bool, False),
                    })
    shape_color_mat("MatShapeCross", "ShapeCrossCard", 20.0, "Cross",
                    "ND_crosshatch_color3", {
                        "uvtiling": (Sdf.ValueTypeNames.Float2,
                                     Gf.Vec2f(3.0, 3.0)),
                        "thickness": (Sdf.ValueTypeNames.Float, 0.08),
                        "staggered": (Sdf.ValueTypeNames.Bool, True),
                    })
    shape_color_mat("MatShapeTiledCircles", "ShapeTiledCirclesCard",
                    22.0, "Circles", "ND_tiledcircles_color3", {
                        "uvtiling": (Sdf.ValueTypeNames.Float2,
                                     Gf.Vec2f(2.0, 2.0)),
                        "size": (Sdf.ValueTypeNames.Float, 0.8),
                        "staggered": (Sdf.ValueTypeNames.Bool, False),
                    })
    shape_color_mat("MatShapeTiledClover", "ShapeTiledCloverCard",
                    24.0, "Clovers", "ND_tiledcloverleafs_color3", {
                        "uvtiling": (Sdf.ValueTypeNames.Float2,
                                     Gf.Vec2f(3.0, 2.0)),
                        "size": (Sdf.ValueTypeNames.Float, 0.7),
                        "staggered": (Sdf.ValueTypeNames.Bool, True),
                    })
    shape_color_mat("MatShapeTiledHex", "ShapeTiledHexCard",
                    26.0, "Hexes", "ND_tiledhexagons_color3", {
                        "uvtiling": (Sdf.ValueTypeNames.Float2,
                                     Gf.Vec2f(2.0, 2.0)),
                        "size": (Sdf.ValueTypeNames.Float, 0.7),
                        "staggered": (Sdf.ValueTypeNames.Bool, True),
                    })

    # --- unifiednoise2d/3d + flake2d/3d (helper 0.28.0) ------------------
    mu = "/ProcScene/Materials/MatProcUnified"
    card("ProcUnifiedCard", 30.0)
    mat_u, sh_u = surface(mu, 0.55)
    st_u = texcoord(mu)
    place_u = node(mu, "PlaceU", "ND_place2d_vector2", {
        "texcoord": (Sdf.ValueTypeNames.Float2, (st_u, "out")),
        "scale": (Sdf.ValueTypeNames.Float2, Gf.Vec2f(2.0, 2.0)),
        "offset": (Sdf.ValueTypeNames.Float2, Gf.Vec2f(0.05, 0.1)),
    }, {"out": Sdf.ValueTypeNames.Float2})

    def unified2(name, texcoord_src, extra):
        inputs = {
            "texcoord": (Sdf.ValueTypeNames.Float2, (texcoord_src, "out")),
        }
        inputs.update(extra)
        return node(mu, name, "ND_unifiednoise2d_float", inputs,
                    {"out": Sdf.ValueTypeNames.Float})

    u2_perlin = unified2("U2Perlin", place_u, {
        "freq": (Sdf.ValueTypeNames.Float2, Gf.Vec2f(2.0, 2.0)),
        "offset": (Sdf.ValueTypeNames.Float2, Gf.Vec2f(0.1, 0.2)),
        "jitter": (Sdf.ValueTypeNames.Float, 1.0),
        "type": (Sdf.ValueTypeNames.Int, 0),
        "outmin": (Sdf.ValueTypeNames.Float, 0.0),
        "outmax": (Sdf.ValueTypeNames.Float, 1.0),
        "clampoutput": (Sdf.ValueTypeNames.Bool, True),
    })
    sh_u.CreateInput("roughness", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(u2_perlin.ConnectableAPI(), "out")
    u2_cell = unified2("U2Cell", st_u, {
        "freq": (Sdf.ValueTypeNames.Float2, Gf.Vec2f(3.0, 3.0)),
        "type": (Sdf.ValueTypeNames.Int, 1),
        "jitter": (Sdf.ValueTypeNames.Float, 1.0),
    })
    sh_u.CreateInput("metallic", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(u2_cell.ConnectableAPI(), "out")
    u2_worley = unified2("U2Worley", st_u, {
        "freq": (Sdf.ValueTypeNames.Float2, Gf.Vec2f(4.0, 4.0)),
        "offset": (Sdf.ValueTypeNames.Float2, Gf.Vec2f(-0.1, -0.2)),
        "jitter": (Sdf.ValueTypeNames.Float, 0.8),
        "type": (Sdf.ValueTypeNames.Int, 2),
        "style": (Sdf.ValueTypeNames.Int, 1),
    })
    sh_u.CreateInput("opacity", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(u2_worley.ConnectableAPI(), "out")
    u2_fractal = unified2("U2Fractal", st_u, {
        "freq": (Sdf.ValueTypeNames.Float2, Gf.Vec2f(2.0, 3.0)),
        "offset": (Sdf.ValueTypeNames.Float2, Gf.Vec2f(0.3, 0.1)),
        "type": (Sdf.ValueTypeNames.Int, 3),
        "octaves": (Sdf.ValueTypeNames.Int, 4),
        "lacunarity": (Sdf.ValueTypeNames.Float, 2.5),
        "diminish": (Sdf.ValueTypeNames.Float, 0.6),
        "outmin": (Sdf.ValueTypeNames.Float, 0.1),
        "outmax": (Sdf.ValueTypeNames.Float, 0.9),
        "clampoutput": (Sdf.ValueTypeNames.Bool, False),
    })
    sh_u.CreateInput("displacement", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(u2_fractal.ConnectableAPI(), "out")
    pos_u = node(mu, "PosU", "ND_position_vector3", {},
                 {"out": Sdf.ValueTypeNames.Vector3f})
    pos_us = node(mu, "PosUScale", "ND_multiply_vector3", {
        "in1": (Sdf.ValueTypeNames.Vector3f, (pos_u, "out")),
        "in2": (Sdf.ValueTypeNames.Vector3f, Gf.Vec3f(2.0, 2.0, 2.0)),
    }, {"out": Sdf.ValueTypeNames.Vector3f})

    def unified3(name, extra):
        inputs = {
            "position": (Sdf.ValueTypeNames.Vector3f, (pos_us, "out")),
        }
        inputs.update(extra)
        return node(mu, name, "ND_unifiednoise3d_float", inputs,
                    {"out": Sdf.ValueTypeNames.Float})

    u3_a = unified3("U3A", {
        "freq": (Sdf.ValueTypeNames.Vector3f, Gf.Vec3f(1.5, 1.5, 1.5)),
        "offset": (Sdf.ValueTypeNames.Vector3f, Gf.Vec3f(0.2, 0.3, 0.4)),
        "type": (Sdf.ValueTypeNames.Int, 0),
        "outmin": (Sdf.ValueTypeNames.Float, 0.2),
        "outmax": (Sdf.ValueTypeNames.Float, 0.8),
    })
    u3_b = unified3("U3B", {
        "freq": (Sdf.ValueTypeNames.Vector3f, Gf.Vec3f(2.0, 2.0, 2.0)),
        "type": (Sdf.ValueTypeNames.Int, 1),
        "jitter": (Sdf.ValueTypeNames.Float, 1.0),
    })
    u3_c = unified3("U3C", {
        "freq": (Sdf.ValueTypeNames.Vector3f, Gf.Vec3f(1.5, 2.0, 1.0)),
        "jitter": (Sdf.ValueTypeNames.Float, 0.7),
        "type": (Sdf.ValueTypeNames.Int, 2),
        "style": (Sdf.ValueTypeNames.Int, 0),
    })
    u3_comb = node(mu, "U3Comb", "ND_combine3_color3", {
        "in1": (Sdf.ValueTypeNames.Float, (u3_a, "out")),
        "in2": (Sdf.ValueTypeNames.Float, (u3_b, "out")),
        "in3": (Sdf.ValueTypeNames.Float, (u3_c, "out")),
    }, {"out": Sdf.ValueTypeNames.Color3f})
    sh_u.CreateInput("emissiveColor", Sdf.ValueTypeNames.Color3f) \
        .ConnectToSource(u3_comb.ConnectableAPI(), "out")
    UsdShade.MaterialBindingAPI.Apply(
        stage.GetPrimAtPath("/ProcScene/ProcUnifiedCard")).Bind(mat_u)

    mf = "/ProcScene/Materials/MatProcFlake"
    card("ProcFlakeCard", 34.0)
    mat_f, sh_f = surface(mf, 0.65)
    st_f = texcoord(mf)
    flake2 = node(mf, "Flake2", "ND_flake2d", {
        "texcoord": (Sdf.ValueTypeNames.Float2, (st_f, "out")),
        "size": (Sdf.ValueTypeNames.Float, 0.02),
        "roughness": (Sdf.ValueTypeNames.Float, 0.25),
        "coverage": (Sdf.ValueTypeNames.Float, 0.6),
    }, {
        "id": Sdf.ValueTypeNames.Int,
        "rand": Sdf.ValueTypeNames.Float,
        "presence": Sdf.ValueTypeNames.Float,
        "flakenormal": Sdf.ValueTypeNames.Vector3f,
    })
    flake3 = node(mf, "Flake3", "ND_flake3d", {
        "size": (Sdf.ValueTypeNames.Float, 0.04),
        "roughness": (Sdf.ValueTypeNames.Float, 0.2),
        "coverage": (Sdf.ValueTypeNames.Float, 0.7),
    }, {
        "id": Sdf.ValueTypeNames.Int,
        "rand": Sdf.ValueTypeNames.Float,
        "presence": Sdf.ValueTypeNames.Float,
        "flakenormal": Sdf.ValueTypeNames.Vector3f,
    })
    fscale = node(mf, "FlakeScale", "ND_multiply_color3", {
        "in1": (Sdf.ValueTypeNames.Color3f, (flake2, "flakenormal")),
        "in2": (Sdf.ValueTypeNames.Color3f, Gf.Vec3f(0.5, 0.5, 0.5)),
    }, {"out": Sdf.ValueTypeNames.Color3f})
    sh_f.CreateInput("emissiveColor", Sdf.ValueTypeNames.Color3f) \
        .ConnectToSource(fscale.ConnectableAPI(), "out")
    sh_f.CreateInput("roughness", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(flake2.ConnectableAPI(), "presence")
    sh_f.CreateInput("metallic", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(flake2.ConnectableAPI(), "rand")
    sh_f.CreateInput("opacity", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(flake2.ConnectableAPI(), "id")
    sh_f.CreateInput("displacement", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(flake3.ConnectableAPI(), "presence")
    UsdShade.MaterialBindingAPI.Apply(
        stage.GetPrimAtPath("/ProcScene/ProcFlakeCard")).Bind(mat_f)

    stage.GetRootLayer().Save()
    print("wrote", path)


def build_pbr_polish(path, tex_rel):
    """Specular Tint (specularColor) + displacement map fixture (helper 0.18)."""
    if os.path.isfile(path):
        os.remove(path)
    stage = Usd.Stage.CreateNew(path)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.SetStageMetersPerUnit(stage, 1.0)
    root = UsdGeom.Xform.Define(stage, "/PolishScene")
    stage.SetDefaultPrim(root.GetPrim())

    st_spec = [(0.1, 0.15), (0.9, 0.15), (0.9, 0.85), (0.1, 0.85)] * 2
    st_disp = [(0.25, 0.25), (0.75, 0.25), (0.75, 0.75), (0.25, 0.75)] * 2
    st_plain = [(0.0, 0.0), (1.0, 0.0), (1.0, 1.0), (0.0, 1.0)] * 2
    cube(stage, "/PolishScene/SpecCube", 0.0,
         uv_sets={"st": st_plain, "st_spec": st_spec, "st_disp": st_disp})
    mat, sh = surface_material(stage, "/PolishScene/Materials/MatPolish", 0.3)
    sh.CreateInput("specularColor", Sdf.ValueTypeNames.Color3f).Set(
        Gf.Vec3f(1.0, 1.0, 1.0))

    # specularColor <- texture on st_spec through an affine transform + FX.
    spec_tex = UsdShade.Shader.Define(
        stage, "/PolishScene/Materials/MatPolish/SpecTex")
    spec_tex.CreateIdAttr("UsdUVTexture")
    spec_tex.CreateInput("file", Sdf.ValueTypeNames.Asset).Set(
        Sdf.AssetPath(tex_rel))
    spec_tex.CreateInput("scale", Sdf.ValueTypeNames.Float4).Set(
        Gf.Vec4f(0.5, 0.5, 0.5, 1.0))
    spec_tex.CreateInput("bias", Sdf.ValueTypeNames.Float4).Set(
        Gf.Vec4f(0.1, 0.2, 0.3, 0.0))
    spec_tex.CreateInput("wrapS", Sdf.ValueTypeNames.Token).Set("clamp")
    spec_tex.CreateOutput("rgb", Sdf.ValueTypeNames.Float3)
    spec_xf = UsdShade.Shader.Define(
        stage, "/PolishScene/Materials/MatPolish/SpecXform")
    spec_xf.CreateIdAttr("UsdTransform2d")
    spec_xf.CreateInput("scale", Sdf.ValueTypeNames.Float2).Set(
        Gf.Vec2f(0.5, 0.25))
    spec_xf.CreateInput("translation", Sdf.ValueTypeNames.Float2).Set(
        Gf.Vec2f(0.125, 0.375))
    spec_xf.CreateInput("in", Sdf.ValueTypeNames.Float2).ConnectToSource(
        _reader(stage, "/PolishScene/Materials/MatPolish/SpecST",
                "st_spec").ConnectableAPI(), "result")
    spec_tex.CreateInput("st", Sdf.ValueTypeNames.Float2).ConnectToSource(
        spec_xf.ConnectableAPI(), "result")
    sh.CreateInput("specularColor", Sdf.ValueTypeNames.Color3f) \
        .ConnectToSource(spec_tex.ConnectableAPI(), "rgb")

    # displacement <- texture on st_disp + affine transform; scale/bias map
    # to Displacement Scale/Midlevel (2.0 / -0.1).
    disp_tex = UsdShade.Shader.Define(
        stage, "/PolishScene/Materials/MatPolish/DispTex")
    disp_tex.CreateIdAttr("UsdUVTexture")
    disp_tex.CreateInput("file", Sdf.ValueTypeNames.Asset).Set(
        Sdf.AssetPath(tex_rel))
    disp_tex.CreateInput("scale", Sdf.ValueTypeNames.Float4).Set(
        Gf.Vec4f(2.0, 2.0, 2.0, 1.0))
    disp_tex.CreateInput("bias", Sdf.ValueTypeNames.Float4).Set(
        Gf.Vec4f(0.2, 0.2, 0.2, 0.0))
    disp_tex.CreateInput("wrapT", Sdf.ValueTypeNames.Token).Set("mirror")
    disp_tex.CreateOutput("rgb", Sdf.ValueTypeNames.Float3)
    disp_xf = UsdShade.Shader.Define(
        stage, "/PolishScene/Materials/MatPolish/DispXform")
    disp_xf.CreateIdAttr("UsdTransform2d")
    disp_xf.CreateInput("scale", Sdf.ValueTypeNames.Float2).Set(
        Gf.Vec2f(2.0, 2.0))
    disp_xf.CreateInput("translation", Sdf.ValueTypeNames.Float2).Set(
        Gf.Vec2f(0.0, 0.25))
    disp_xf.CreateInput("in", Sdf.ValueTypeNames.Float2).ConnectToSource(
        _reader(stage, "/PolishScene/Materials/MatPolish/DispST",
                "st_disp").ConnectableAPI(), "result")
    disp_tex.CreateInput("st", Sdf.ValueTypeNames.Float2).ConnectToSource(
        disp_xf.ConnectableAPI(), "result")
    sh.CreateInput("displacement", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(disp_tex.ConnectableAPI(), "rgb")
    UsdShade.MaterialBindingAPI.Apply(
        stage.GetPrimAtPath("/PolishScene/SpecCube")).Bind(mat)

    # Constant specularColor -> Specular Tint.
    cube(stage, "/PolishScene/ConstantTintCube", 3.0,
         uv_sets={"st": st_plain})
    mat_t, sh_t = surface_material(
        stage, "/PolishScene/Materials/MatTint", 0.4)
    sh_t.CreateInput("specularColor", Sdf.ValueTypeNames.Color3f).Set(
        Gf.Vec3f(0.25, 0.5, 0.75))
    UsdShade.MaterialBindingAPI.Apply(
        stage.GetPrimAtPath("/PolishScene/ConstantTintCube")).Bind(mat_t)

    # Constant arithmetic networks folded into material constants (helper 0.20.0).
    cube(stage, "/PolishScene/MathCube", 6.0, uv_sets={"st": st_plain})
    mat_m, sh_m = surface_material(
        stage, "/PolishScene/Materials/MatMath", 0.5)

    def math_node(name, node_id, inputs, out_type):
        sh = UsdShade.Shader.Define(
            stage, "/PolishScene/Materials/MatMath/" + name)
        sh.CreateIdAttr(node_id)
        for iname, (vtype, val) in inputs.items():
            sh.CreateInput(iname, vtype).Set(val)
        sh.CreateOutput("out", out_type)
        return sh

    # diffuseColor = add(color3(0.1,0.2,0.3), color3(0.2,0.1,0.1))
    dadd = math_node("DiffAdd", "ND_add_color3", {
        "in1": (Sdf.ValueTypeNames.Color3f, Gf.Vec3f(0.1, 0.2, 0.3)),
        "in2": (Sdf.ValueTypeNames.Color3f, Gf.Vec3f(0.2, 0.1, 0.1)),
    }, Sdf.ValueTypeNames.Color3f)
    sh_m.CreateInput("diffuseColor", Sdf.ValueTypeNames.Color3f) \
        .ConnectToSource(dadd.ConnectableAPI(), "out")
    # roughness = multiply(0.25, 1.2) = 0.3
    rmul = math_node("RoughMul", "ND_multiply_float", {
        "in1": (Sdf.ValueTypeNames.Float, 0.25),
        "in2": (Sdf.ValueTypeNames.Float, 1.2),
    }, Sdf.ValueTypeNames.Float)
    sh_m.CreateInput("roughness", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(rmul.ConnectableAPI(), "out")
    # metallic = add(0.1, 0.2) = 0.3
    madd = math_node("MetalAdd", "ND_add_float", {
        "in1": (Sdf.ValueTypeNames.Float, 0.1),
        "in2": (Sdf.ValueTypeNames.Float, 0.2),
    }, Sdf.ValueTypeNames.Float)
    sh_m.CreateInput("metallic", Sdf.ValueTypeNames.Float) \
        .ConnectToSource(madd.ConnectableAPI(), "out")
    # specularColor = multiply((0.2,0.4,0.6), (2,1,0.5)) = (0.4,0.4,0.3)
    smul = math_node("SpecMul", "ND_multiply_color3", {
        "in1": (Sdf.ValueTypeNames.Color3f, Gf.Vec3f(0.2, 0.4, 0.6)),
        "in2": (Sdf.ValueTypeNames.Color3f, Gf.Vec3f(2.0, 1.0, 0.5)),
    }, Sdf.ValueTypeNames.Color3f)
    sh_m.CreateInput("specularColor", Sdf.ValueTypeNames.Color3f) \
        .ConnectToSource(smul.ConnectableAPI(), "out")
    # emissiveColor = multiply((1,0.5,0.25), 0.2) = (0.2,0.1,0.05)
    emul = math_node("EmisMul", "ND_multiply_color3", {
        "in1": (Sdf.ValueTypeNames.Color3f, Gf.Vec3f(1.0, 0.5, 0.25)),
        "in2": (Sdf.ValueTypeNames.Float, 0.2),
    }, Sdf.ValueTypeNames.Color3f)
    sh_m.CreateInput("emissiveColor", Sdf.ValueTypeNames.Color3f) \
        .ConnectToSource(emul.ConnectableAPI(), "out")
    UsdShade.MaterialBindingAPI.Apply(
        stage.GetPrimAtPath("/PolishScene/MathCube")).Bind(mat_m)

    stage.GetRootLayer().Save()
    print("wrote", path)


def _reader(stage, path, varname):
    r = UsdShade.Shader.Define(stage, path)
    r.CreateIdAttr("UsdPrimvarReader_float2")
    r.CreateInput("varname", Sdf.ValueTypeNames.String).Set(varname)
    r.CreateOutput("result", Sdf.ValueTypeNames.Float2)
    return r


def _reader2(stage, path):
    return _reader(stage, path, "st2")


def main():
    tex_dir = os.path.join(ASSETS, "textures")
    os.makedirs(tex_dir, exist_ok=True)
    tex = os.path.join(tex_dir, "shade_tex.png")
    write_png(tex, 2, 2, [
        (255, 0, 0, 255), (0, 255, 0, 255),
        (0, 0, 255, 255), (255, 255, 0, 255)])
    build(os.path.join(ASSETS, "usd_shade_cube.usda"),
          "textures/shade_tex.png")
    build_pbr_polish(os.path.join(ASSETS, "usd_pbr_polish.usda"),
                     "textures/shade_tex.png")
    tex_graph = os.path.join(tex_dir, "graph_tex.png")
    write_png(tex_graph, 2, 1, [
        (255, 255, 0, 255), (0, 255, 255, 255)])
    build_tex_graph(os.path.join(ASSETS, "usd_tex_graph.usda"),
                    "textures/graph_tex.png")
    build_proc_graph(os.path.join(ASSETS, "usd_proc_graph.usda"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
