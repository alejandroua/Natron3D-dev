#!/usr/bin/env python3
"""Generate the fidelity-batch USD fixture (purpose/visibility, primitive
gprims, UsdGeomPoints, emissive texture, camera DoF).

Run with any Python that has usd-core (e.g. the staged helper interpreter):
  Natron-install/bin/usdhelper/python/python.exe \
      Natron/tools/usd-samples/make_usd_fidelity_sample.py

Writes `usd_fidelity_batch.usda` and `textures/emissive_tex.png` into the local
asset directory.  Exercises:
* purpose filtering: a proxy Sphere and a guide Cone are skipped.
* visibility filtering: a Cube under an invisible Xform is skipped.
* primitive gprims: Cube, Sphere, Cylinder, Cone, Capsule, Plane tessellated
  helper-side (6 mesh entries).
* UsdGeomPoints: 3 points with widths -> one octahedron-splat mesh entry.
* emissive texture: UsdPreviewSurface emissiveColor <- UsdUVTexture.
* camera DoF: fStop=2.8, focusDistance=5.0 on a UsdGeomCamera.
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


def cube_mesh(stage, path, cx=0.0):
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
    pv = api.CreatePrimvar("st", Sdf.ValueTypeNames.TexCoord2fArray,
                           UsdGeom.Tokens.vertex)
    pv.Set(Vt.Vec2fArray([Gf.Vec2f(0.0, 0.0), Gf.Vec2f(1.0, 0.0),
                          Gf.Vec2f(1.0, 1.0), Gf.Vec2f(0.0, 1.0)] * 2))
    return mesh


def build(path, tex_rel):
    if os.path.isfile(path):
        os.remove(path)
    stage = Usd.Stage.CreateNew(path)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.SetStageMetersPerUnit(stage, 1.0)
    root = UsdGeom.Xform.Define(stage, "/World")
    stage.SetDefaultPrim(root.GetPrim())

    # --- primitive gprims (6 mesh entries) ----------------------------------
    c = UsdGeom.Cube.Define(stage, "/World/Prims/Cube")
    c.CreateSizeAttr().Set(2.0)
    s = UsdGeom.Sphere.Define(stage, "/World/Prims/Sphere")
    s.CreateRadiusAttr().Set(1.0)
    cy = UsdGeom.Cylinder.Define(stage, "/World/Prims/Cylinder")
    cy.CreateRadiusAttr().Set(0.5)
    cy.CreateHeightAttr().Set(2.0)
    co = UsdGeom.Cone.Define(stage, "/World/Prims/Cone")
    co.CreateRadiusAttr().Set(0.5)
    co.CreateHeightAttr().Set(1.5)
    cap = UsdGeom.Capsule.Define(stage, "/World/Prims/Capsule")
    cap.CreateRadiusAttr().Set(0.4)
    cap.CreateHeightAttr().Set(1.5)
    pl = UsdGeom.Plane.Define(stage, "/World/Prims/Plane")
    pl.CreateWidthAttr().Set(2.0)
    pl.CreateLengthAttr().Set(2.0)

    # --- purpose / visibility filtering (must be skipped) -------------------
    proxy = UsdGeom.Sphere.Define(stage, "/World/ProxySphere")
    proxy.GetPrim().GetAttribute("purpose").Set("proxy")
    guide = UsdGeom.Cone.Define(stage, "/World/GuideCone")
    guide.GetPrim().GetAttribute("purpose").Set("guide")
    inv = UsdGeom.Xform.Define(stage, "/World/InvisibleGroup")
    UsdGeom.Imageable(inv.GetPrim()).CreateVisibilityAttr().Set(
        UsdGeom.Tokens.invisible)
    cube_mesh(stage, "/World/InvisibleGroup/HiddenCube")

    # --- UsdGeomPoints (1 mesh entry: 3 * octahedron) -----------------------
    pts = UsdGeom.Points.Define(stage, "/World/PointCloud")
    pts.CreatePointsAttr().Set(Vt.Vec3fArray([
        Gf.Vec3f(-2.0, 0.0, 0.0), Gf.Vec3f(0.0, 0.5, 0.0),
        Gf.Vec3f(2.0, 0.0, 0.0)]))
    pts.CreateWidthsAttr().Set(Vt.FloatArray([0.2, 0.2, 0.2]))

    # --- emissive texture ---------------------------------------------------
    cube_mesh(stage, "/World/EmissiveCube", 4.0)
    mat = UsdShade.Material.Define(stage, "/World/Materials/EmissiveMat")
    sh = UsdShade.Shader.Define(stage, "/World/Materials/EmissiveMat/Surface")
    sh.CreateIdAttr("UsdPreviewSurface")
    sh.CreateInput("diffuseColor", Sdf.ValueTypeNames.Color3f).Set(
        Gf.Vec3f(0.2, 0.2, 0.2))
    sh.CreateInput("roughness", Sdf.ValueTypeNames.Float).Set(0.5)
    uvtex = UsdShade.Shader.Define(stage, "/World/Materials/EmissiveMat/Tex")
    uvtex.CreateIdAttr("UsdUVTexture")
    uvtex.CreateInput("file", Sdf.ValueTypeNames.Asset).Set(
        Sdf.AssetPath(tex_rel))
    uvtex.CreateOutput("rgb", Sdf.ValueTypeNames.Float3)
    reader = UsdShade.Shader.Define(stage, "/World/Materials/EmissiveMat/ST")
    reader.CreateIdAttr("UsdPrimvarReader_float2")
    reader.CreateInput("varname", Sdf.ValueTypeNames.String).Set("st")
    reader.CreateOutput("result", Sdf.ValueTypeNames.Float2)
    uvtex.CreateInput("st", Sdf.ValueTypeNames.Float2).ConnectToSource(
        reader.ConnectableAPI(), "result")
    sh.CreateInput("emissiveColor",
                   Sdf.ValueTypeNames.Color3f).ConnectToSource(
        uvtex.ConnectableAPI(), "rgb")
    mat.CreateSurfaceOutput().ConnectToSource(sh.ConnectableAPI(), "surface")
    UsdShade.MaterialBindingAPI.Apply(
        stage.GetPrimAtPath("/World/EmissiveCube")).Bind(mat)

    # --- camera with DoF ----------------------------------------------------
    cam = UsdGeom.Camera.Define(stage, "/World/Camera")
    cam.CreateFocalLengthAttr().Set(35.0)
    cam.CreateHorizontalApertureAttr().Set(20.955)
    cam.CreateVerticalApertureAttr().Set(15.2908)
    cam.CreateFStopAttr().Set(2.8)
    cam.CreateFocusDistanceAttr().Set(5.0)
    cam.AddTranslateOp().Set(Gf.Vec3d(0.0, 0.0, 5.0))

    stage.GetRootLayer().Save()
    print("wrote", path)


def main():
    tex_dir = os.path.join(ASSETS, "textures")
    os.makedirs(tex_dir, exist_ok=True)
    write_png(os.path.join(tex_dir, "emissive_tex.png"), 2, 2, [
        (255, 64, 0, 255), (255, 64, 0, 255),
        (255, 64, 0, 255), (255, 64, 0, 255)])
    build(os.path.join(ASSETS, "usd_fidelity_batch.usda"),
          "textures/emissive_tex.png")
    return 0


if __name__ == "__main__":
    sys.exit(main())
