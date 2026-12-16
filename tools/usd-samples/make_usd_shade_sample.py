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
    return 0


if __name__ == "__main__":
    sys.exit(main())
