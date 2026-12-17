#!/usr/bin/env python3
"""Generate the authored-normals fixture (helper 0.12.0).

Run with any Python that has usd-core (e.g. the staged helper interpreter):
  Natron-install/bin/usdhelper/python/python.exe \
      Natron/tools/usd-samples/make_usd_normals_sample.py

Writes `usd_normals_cube.usda` into the local asset directory:

* HardCube    - a cube with faceVarying flat face normals (24 authored
                normals for 8 points). Exercises vertex splitting for hard
                edges: the archive exposes 24 vertices, one normal per corner.
* SmoothQuad  - a quad with vertex-interpolated normals (4 authored normals
                all (0.6, 0, 0.8), different from the geometric +Z normal).
                Exercises the per-vertex path with no splitting.
* HardCubeLH  - the same hard-edge cube authored with orientation=leftHanded
                (reversed winding). Verifies the faceVarying corner normal
                permutation follows the winding reversal.
"""

import math
import os

from pxr import Gf, Sdf, Usd, UsdGeom, UsdShade, Vt

HERE = os.path.dirname(os.path.abspath(__file__))
ASSETS = os.path.abspath(os.path.join(HERE, "..", "geoio-tests", "assets"))

CUBE_POINTS = [(-1, -1, -1), (1, -1, -1), (1, 1, -1), (-1, 1, -1),
               (-1, -1, 1), (1, -1, 1), (1, 1, 1), (-1, 1, 1)]
# (CCW outward corners, outward face normal)
CUBE_FACES = [
    ([0, 3, 2, 1], (0.0, 0.0, -1.0)),
    ([4, 5, 6, 7], (0.0, 0.0, 1.0)),
    ([0, 1, 5, 4], (0.0, -1.0, 0.0)),
    ([1, 2, 6, 5], (1.0, 0.0, 0.0)),
    ([2, 3, 7, 6], (0.0, 1.0, 0.0)),
    ([3, 0, 4, 7], (-1.0, 0.0, 0.0)),
]


def surface_material(stage, path, color):
    mat = UsdShade.Material.Define(stage, path)
    sh = UsdShade.Shader.Define(stage, Sdf.Path(path).AppendChild("Surface"))
    sh.CreateIdAttr("UsdPreviewSurface")
    sh.CreateInput("diffuseColor", Sdf.ValueTypeNames.Color3f).Set(
        Gf.Vec3f(color[0], color[1], color[2]))
    sh.CreateInput("roughness", Sdf.ValueTypeNames.Float).Set(0.6)
    sh.CreateOutput("surface", Sdf.ValueTypeNames.Token)
    mat.CreateSurfaceOutput().ConnectToSource(sh.ConnectableAPI(), "surface")
    return mat


def define_mesh(stage, path, points, faces, material,
                normals=None, normals_interp=None, orientation=None,
                translate=None):
    mesh = UsdGeom.Mesh.Define(stage, path)
    mesh.CreateSubdivisionSchemeAttr().Set(UsdGeom.Tokens.none)
    mesh.CreatePointsAttr().Set(Vt.Vec3fArray([Gf.Vec3f(*p) for p in points]))
    mesh.CreateFaceVertexCountsAttr().Set(Vt.IntArray([len(f) for f in faces]))
    mesh.CreateFaceVertexIndicesAttr().Set(
        Vt.IntArray([i for f in faces for i in f]))
    if orientation is not None:
        mesh.CreateOrientationAttr().Set(orientation)
    if normals is not None:
        mesh.CreateNormalsAttr().Set(
            Vt.Vec3fArray([Gf.Vec3f(*n) for n in normals]))
        mesh.SetNormalsInterpolation(normals_interp)
    UsdShade.MaterialBindingAPI.Apply(mesh.GetPrim()).Bind(material)
    if translate is not None:
        UsdGeom.Xformable(mesh).AddTranslateOp().Set(Gf.Vec3d(*translate))
    return mesh


def build(path):
    stage = Usd.Stage.CreateNew(path)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.SetStageMetersPerUnit(stage, 1.0)
    root = UsdGeom.Xform.Define(stage, "/NormalsScene")
    stage.SetDefaultPrim(root.GetPrim())
    looks = UsdGeom.Scope.Define(stage, "/NormalsScene/Looks")

    mat_hard = surface_material(stage, "/NormalsScene/Looks/MatHard",
                                (0.7, 0.7, 0.7))
    mat_smooth = surface_material(stage, "/NormalsScene/Looks/MatSmooth",
                                  (0.7, 0.4, 0.4))
    mat_lh = surface_material(stage, "/NormalsScene/Looks/MatHardLH",
                              (0.4, 0.7, 0.4))

    hard_faces = [f for f, _ in CUBE_FACES]
    hard_normals = [n for _, n in CUBE_FACES for _ in range(4)]
    define_mesh(stage, "/NormalsScene/HardCube", CUBE_POINTS, hard_faces,
                mat_hard, hard_normals, UsdGeom.Tokens.faceVarying)

    smooth_quad = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]
    smooth_n = [(0.6, 0.0, 0.8)] * 4
    define_mesh(stage, "/NormalsScene/SmoothQuad", smooth_quad,
                [[0, 1, 2, 3]], mat_smooth, smooth_n,
                UsdGeom.Tokens.vertex, translate=(3.0, 0.0, 0.0))

    lh_faces = [list(reversed(f)) for f in hard_faces]
    define_mesh(stage, "/NormalsScene/HardCubeLH", CUBE_POINTS, lh_faces,
                mat_lh, hard_normals, UsdGeom.Tokens.faceVarying,
                orientation=UsdGeom.Tokens.leftHanded, translate=(0.0, 3.0, 0.0))

    stage.GetRootLayer().Save()


def build_anim(path):
    if os.path.isfile(path):
        os.remove(path)
    stage = Usd.Stage.CreateNew(path)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.SetStageMetersPerUnit(stage, 1.0)
    stage.SetStartTimeCode(1)
    stage.SetEndTimeCode(11)
    stage.SetTimeCodesPerSecond(24)
    root = UsdGeom.Xform.Define(stage, "/AnimNormalsScene")
    stage.SetDefaultPrim(root.GetPrim())
    looks = UsdGeom.Scope.Define(stage, "/AnimNormalsScene/Looks")
    mat = surface_material(stage, "/AnimNormalsScene/Looks/MatAnim",
                           (0.5, 0.5, 0.8))

    mesh = UsdGeom.Mesh.Define(stage, "/AnimNormalsScene/SpinQuad")
    mesh.CreateSubdivisionSchemeAttr().Set(UsdGeom.Tokens.none)
    mesh.CreateFaceVertexCountsAttr().Set(Vt.IntArray([4]))
    mesh.CreateFaceVertexIndicesAttr().Set(Vt.IntArray([0, 1, 2, 3]))
    quad = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]
    pts = mesh.CreatePointsAttr()
    nrm = mesh.CreateNormalsAttr()
    for tc, ang in ((1, 0.0), (11, 90.0)):
        c = math.cos(math.radians(ang))
        s = math.sin(math.radians(ang))
        p = [(x, y * c - z * s, y * s + z * c) for x, y, z in quad]
        n = (0.0, -s, c)
        pts.Set(Vt.Vec3fArray([Gf.Vec3f(*q) for q in p]), tc)
        nrm.Set(Vt.Vec3fArray([Gf.Vec3f(*n)] * 4), tc)
    mesh.SetNormalsInterpolation(UsdGeom.Tokens.vertex)
    UsdShade.MaterialBindingAPI.Apply(mesh.GetPrim()).Bind(mat)
    stage.GetRootLayer().Save()


def main():
    if not os.path.isdir(ASSETS):
        os.makedirs(ASSETS)
    out = os.path.join(ASSETS, "usd_normals_cube.usda")
    build(out)
    print("Wrote", out)
    out_anim = os.path.join(ASSETS, "usd_normals_anim.usda")
    build_anim(out_anim)
    print("Wrote", out_anim)


if __name__ == "__main__":
    main()
