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
    return 0


if __name__ == "__main__":
    sys.exit(main())
