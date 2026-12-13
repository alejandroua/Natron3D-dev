#!/usr/bin/env python3
"""Generate curve + subdivision fidelity fixtures.

Run with any Python that has usd-core (e.g. the staged helper interpreter):
  Natron-install/bin/usdhelper/python/python.exe \
      Natron/tools/usd-samples/make_usd_curve_sample.py

Writes (into the local asset directory):
* `usd_curves.usda` - one curve per basis: linear polyline, cubic Bezier,
  cubic B-spline, Catmull-Rom and a quadratic NURBS curve (per-point widths),
  so the helper's tessellation density/accuracy can be checked.
* `usd_subdiv_cube.usda` - one catmullClark cube (6 quads). With the default
  level 1 the helper must emit the 26-vert / 24-face refined cage.
"""

import os
import sys

from pxr import Gf, Sdf, Usd, UsdGeom, UsdShade, Vt

HERE = os.path.dirname(os.path.abspath(__file__))
ASSETS = os.path.abspath(os.path.join(HERE, "..", "geoio-tests", "assets"))


def scene(name, up=UsdGeom.Tokens.y):
    path = os.path.join(ASSETS, name)
    if os.path.isfile(path):
        os.remove(path)
    stage = Usd.Stage.CreateNew(path)
    UsdGeom.SetStageUpAxis(stage, up)
    UsdGeom.SetStageMetersPerUnit(stage, 1.0)
    return stage, path


def material(stage, path, color=(0.8, 0.8, 0.8)):
    mat = UsdShade.Material.Define(stage, path)
    sh = UsdShade.Shader.Define(stage, Sdf.Path(path).AppendChild("Surface"))
    sh.CreateIdAttr("UsdPreviewSurface")
    sh.CreateInput("diffuseColor", Sdf.ValueTypeNames.Color3f).Set(
        Gf.Vec3f(*color))
    sh.CreateInput("roughness", Sdf.ValueTypeNames.Float).Set(0.5)
    mat.CreateSurfaceOutput().ConnectToSource(sh.ConnectableAPI(), "surface")
    return mat


def basis_curve(stage, path, pts, widths, ctype, basis, wrap):
    c = UsdGeom.BasisCurves.Define(stage, path)
    c.CreateTypeAttr().Set(ctype)
    c.CreateBasisAttr().Set(basis)
    c.CreateWrapAttr().Set(wrap)
    c.CreatePointsAttr().Set(Vt.Vec3fArray([Gf.Vec3f(*p) for p in pts]))
    c.CreateCurveVertexCountsAttr().Set(Vt.IntArray([len(pts)]))
    c.CreateWidthsAttr().Set(Vt.FloatArray(widths))
    return c


def build_curves():
    stage, path = scene("usd_curves.usda")
    root = UsdGeom.Xform.Define(stage, "/CurveScene")
    stage.SetDefaultPrim(root.GetPrim())
    mat = material(stage, "/CurveScene/Mat", (0.7, 0.2, 0.1))
    lin = basis_curve(stage, "/CurveScene/Linear",
                      [(0, 0, 0), (0, 1, 0), (0, 2, 0)],
                      [0.2, 0.2, 0.2],
                      UsdGeom.Tokens.linear, UsdGeom.Tokens.bezier,
                      UsdGeom.Tokens.nonperiodic)
    bez = basis_curve(stage, "/CurveScene/Bezier",
                      [(0, 0, 0), (0.5, 1.5, 0), (1.5, 1.5, 0), (2, 0, 0)],
                      [0.1, 0.1, 0.1, 0.1],
                      UsdGeom.Tokens.cubic, UsdGeom.Tokens.bezier,
                      UsdGeom.Tokens.nonperiodic)
    bsp = basis_curve(stage, "/CurveScene/BSpline",
                      [(-2, i, 0) for i in range(5)],
                      [0.08] * 5,
                      UsdGeom.Tokens.cubic, UsdGeom.Tokens.bspline,
                      UsdGeom.Tokens.nonperiodic)
    cat = basis_curve(stage, "/CurveScene/Catmull",
                      [(2, i, 0) for i in range(5)],
                      [0.08] * 5,
                      UsdGeom.Tokens.cubic, UsdGeom.Tokens.catmullRom,
                      UsdGeom.Tokens.nonperiodic)
    for c in (lin, bez, bsp, cat):
        UsdShade.MaterialBindingAPI.Apply(c.GetPrim()).Bind(mat)

    nur = UsdGeom.NurbsCurves.Define(stage, "/CurveScene/Nurbs")
    nur.CreatePointsAttr().Set(Vt.Vec3fArray(
        [Gf.Vec3f(0, 0, 2), Gf.Vec3f(1, 1, 2),
         Gf.Vec3f(2, 1, 2), Gf.Vec3f(3, 0, 2)]))
    nur.CreateCurveVertexCountsAttr().Set(Vt.IntArray([4]))
    nur.CreateOrderAttr().Set(Vt.IntArray([3]))
    nur.CreateKnotsAttr().Set(Vt.DoubleArray([0, 0, 0, 1, 2, 2, 2]))
    nur.CreateWidthsAttr().Set(Vt.FloatArray([0.1] * 4))
    UsdShade.MaterialBindingAPI.Apply(nur.GetPrim()).Bind(mat)

    stage.GetRootLayer().Save()
    print("wrote", path)


def build_subdiv():
    stage, path = scene("usd_subdiv_cube.usda", UsdGeom.Tokens.z)
    root = UsdGeom.Xform.Define(stage, "/SubdivScene")
    stage.SetDefaultPrim(root.GetPrim())
    mat = material(stage, "/SubdivScene/Mat", (0.5, 0.6, 0.7))
    mesh = UsdGeom.Mesh.Define(stage, "/SubdivScene/Cube")
    mesh.CreateSubdivisionSchemeAttr().Set(UsdGeom.Tokens.catmullClark)
    pts = [(-1, -1, -1), (1, -1, -1), (1, 1, -1), (-1, 1, -1),
           (-1, -1, 1), (1, -1, 1), (1, 1, 1), (-1, 1, 1)]
    mesh.CreatePointsAttr().Set(Vt.Vec3fArray([Gf.Vec3f(*p) for p in pts]))
    faces = [[0, 1, 2, 3], [4, 7, 6, 5], [0, 4, 5, 1],
             [1, 5, 6, 2], [2, 6, 7, 3], [3, 7, 4, 0]]
    mesh.CreateFaceVertexCountsAttr().Set(Vt.IntArray([4] * 6))
    mesh.CreateFaceVertexIndicesAttr().Set(
        Vt.IntArray([i for f in faces for i in f]))
    UsdShade.MaterialBindingAPI.Apply(mesh.GetPrim()).Bind(mat)
    stage.GetRootLayer().Save()
    print("wrote", path)


def main():
    build_curves()
    build_subdiv()
    return 0


if __name__ == "__main__":
    sys.exit(main())
