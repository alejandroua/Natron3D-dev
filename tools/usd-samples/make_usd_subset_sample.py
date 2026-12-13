#!/usr/bin/env python3
"""Generate the GeomSubset multi-material fixture.

Run with any Python that has usd-core (e.g. the staged helper interpreter):
  Natron-install/bin/usdhelper/python/python.exe \
      Natron/tools/usd-samples/make_usd_subset_sample.py

Writes `usd_subset_cube.usda` next to the other usd-samples assets: one cube
whose faces are split into two `GeomSubset`s (`familyName=materialBind`),
each bound to its own UsdPreviewSurface material (red top/bottom faces, blue
side faces). The native helper must emit one mesh entry per subset sharing the
point buffer, grouped under the mesh prim.
"""

import json
import os
import sys

from pxr import Gf, Sdf, Usd, UsdGeom, UsdShade, Vt

HERE = os.path.dirname(os.path.abspath(__file__))
ASSETS = os.path.abspath(os.path.join(HERE, "..", "geoio-tests", "assets"))


def make_material(stage, path, color):
    mat = UsdShade.Material.Define(stage, path)
    sh = UsdShade.Shader.Define(stage, Sdf.Path(path).AppendChild("Surface"))
    sh.CreateIdAttr("UsdPreviewSurface")
    sh.CreateInput("diffuseColor", Sdf.ValueTypeNames.Color3f).Set(color)
    sh.CreateInput("roughness", Sdf.ValueTypeNames.Float).Set(0.4)
    sh.CreateInput("metallic", Sdf.ValueTypeNames.Float).Set(0.0)
    mat.CreateSurfaceOutput().ConnectToSource(sh.ConnectableAPI(), "surface")
    return mat


def build(path):
    if os.path.isfile(path):
        os.remove(path)
    stage = Usd.Stage.CreateNew(path)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.SetStageMetersPerUnit(stage, 1.0)

    root = UsdGeom.Xform.Define(stage, "/SubsetScene")
    stage.SetDefaultPrim(root.GetPrim())

    mesh = UsdGeom.Mesh.Define(stage, "/SubsetScene/Cube")
    mesh.CreateSubdivisionSchemeAttr().Set(UsdGeom.Tokens.none)
    pts = [(-1, -1, -1), (1, -1, -1), (1, 1, -1), (-1, 1, -1),
           (-1, -1, 1), (1, -1, 1), (1, 1, 1), (-1, 1, 1)]
    mesh.CreatePointsAttr().Set(Vt.Vec3fArray([Gf.Vec3f(*p) for p in pts]))
    faces = [
        [0, 1, 2, 3],  # bottom (red)
        [4, 7, 6, 5],  # top (red)
        [0, 4, 5, 1],  # front (blue)
        [1, 5, 6, 2],  # right (blue)
        [2, 6, 7, 3],  # back (blue)
        [3, 7, 4, 0],  # left (blue)
    ]
    mesh.CreateFaceVertexCountsAttr().Set(Vt.IntArray([4] * 6))
    indices = []
    for f in faces:
        indices.extend(f)
    mesh.CreateFaceVertexIndicesAttr().Set(Vt.IntArray(indices))

    api = UsdGeom.PrimvarsAPI(mesh.GetPrim())
    st = api.CreatePrimvar("st", Sdf.ValueTypeNames.TexCoord2fArray,
                           UsdGeom.Tokens.vertex)
    st.Set(Vt.Vec2fArray([Gf.Vec2f(0, 0), Gf.Vec2f(1, 0),
                          Gf.Vec2f(1, 1), Gf.Vec2f(0, 1)] * 2))

    red = make_material(stage, "/SubsetScene/Materials/Red", Gf.Vec3f(0.9, 0.05, 0.05))
    blue = make_material(stage, "/SubsetScene/Materials/Blue", Gf.Vec3f(0.05, 0.1, 0.9))
    UsdShade.MaterialBindingAPI.Apply(mesh.GetPrim()).Bind(red)

    red_sub = UsdGeom.Subset.Define(stage, "/SubsetScene/Cube/RedFaces")
    red_sub.CreateElementTypeAttr().Set(UsdGeom.Tokens.face)
    red_sub.CreateFamilyNameAttr().Set("materialBind")
    red_sub.CreateIndicesAttr().Set(Vt.IntArray([0, 1]))
    UsdShade.MaterialBindingAPI.Apply(red_sub.GetPrim()).Bind(red)

    blue_sub = UsdGeom.Subset.Define(stage, "/SubsetScene/Cube/BlueFaces")
    blue_sub.CreateElementTypeAttr().Set(UsdGeom.Tokens.face)
    blue_sub.CreateFamilyNameAttr().Set("materialBind")
    blue_sub.CreateIndicesAttr().Set(Vt.IntArray([2, 3, 4, 5]))
    UsdShade.MaterialBindingAPI.Apply(blue_sub.GetPrim()).Bind(blue)

    stage.GetRootLayer().Save()
    print("wrote", path)


def main():
    out = os.path.join(ASSETS, "usd_subset_cube.usda")
    build(out)
    # No usd_manifest.json entry: the merged-mode vert/part counts are a
    # property of the split (two entries sharing 8 verts), so the dedicated
    # usd_subset_test.py checks the archive instead.
    return 0


if __name__ == "__main__":
    sys.exit(main())
