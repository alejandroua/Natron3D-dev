#!/usr/bin/env python3
"""Generate tiny UsdSkel fixtures for the USD import tests.

Run with any Python that has usd-core, e.g. the staged helper interpreter:
  Natron-install/bin/usdhelper/python/python.exe \
      Natron/tools/usd-samples/make_usd_skel_sample.py

Writes two fixtures next to the other usd-samples assets
(Natron/tools/geoio-tests/assets):

* `usd_skel_cube.usda`  - 2-joint column, tip rotates 90 deg about X over
  frames 1..11 (12 verts / 10 faces / 1 part, skinned, animated).
* `usd_skel_morph.usda` - same column, static pose, one BlendShape (`Bulge`
  with an inbetween `Mid` at weight 0.5, sparse pointIndices and normalOffsets)
  whose weight animates 0 -> 1 over frames 1..11 (skinned + blend shape).

Both use `subdivisionScheme = none`. The local-only manifest
(`usd_manifest.json`) is updated in place.
"""

import json
import os
import sys

from pxr import Gf, Sdf, Usd, UsdGeom, UsdShade, UsdSkel, Vt

HERE = os.path.dirname(os.path.abspath(__file__))
ASSETS = os.path.abspath(os.path.join(HERE, "..", "geoio-tests", "assets"))

Y = UsdGeom.Tokens.y
Q0 = Gf.Quatf(1.0, Gf.Vec3f(0, 0, 0))
Q1 = Gf.Quatf(0.70710678, Gf.Vec3f(0.70710678, 0, 0))


def _column_points():
    pts = []
    for y in (0.0, 1.0, 2.0):
        pts += [Gf.Vec3f(-0.25, y, -0.25), Gf.Vec3f(0.25, y, -0.25),
                Gf.Vec3f(0.25, y, 0.25), Gf.Vec3f(-0.25, y, 0.25)]
    return pts


def _column_faces():
    faces = []
    for ring in (0, 1):
        b = ring * 4
        for k in range(4):
            n = (k + 1) % 4
            faces += [b + k, b + n, b + 4 + n, b + 4 + k]
    faces += [3, 2, 1, 0, 8, 9, 10, 11]
    return faces


def build(path, morph):
    if os.path.isfile(path):
        os.remove(path)
    stage = Usd.Stage.CreateNew(path)
    UsdGeom.SetStageUpAxis(stage, Y)
    UsdGeom.SetStageMetersPerUnit(stage, 1.0)
    stage.SetStartTimeCode(1)
    stage.SetEndTimeCode(11)
    stage.SetTimeCodesPerSecond(24)

    # SkelRoot group.
    root = UsdGeom.Xform.Define(stage, "/SkelScene")
    stage.SetDefaultPrim(root.GetPrim())
    rootPrim = root.GetPrim()
    rootPrim.SetTypeName("SkelRoot")
    rootApi = UsdSkel.BindingAPI.Apply(rootPrim)

    # Skeleton: root at origin, tip at (0,1,0).
    skel = UsdSkel.Skeleton.Define(stage, "/SkelScene/Skel")
    joints = Vt.TokenArray(["Root", "Tip"])
    skel.CreateJointsAttr().Set(joints)
    bind = Vt.Matrix4dArray([Gf.Matrix4d(1),
                             Gf.Matrix4d(1).SetTranslate(Gf.Vec3d(0, 1, 0))])
    skel.CreateBindTransformsAttr().Set(bind)
    skel.CreateRestTransformsAttr().Set(bind)
    rootApi.CreateSkeletonRel().SetTargets([Sdf.Path("/SkelScene/Skel")])

    # Skeleton animation. The rigid fixture rotates the tip; the morph fixture
    # keeps the pose static and animates a blend-shape weight instead.
    anim = UsdSkel.Animation.Define(stage, "/SkelScene/Anim")
    anim.CreateJointsAttr().Set(joints)
    tr = anim.CreateTranslationsAttr()
    rot = anim.CreateRotationsAttr()
    sc = anim.CreateScalesAttr()
    for t in (1, 11):
        tr.Set(Vt.Vec3fArray([Gf.Vec3f(0, 0, 0), Gf.Vec3f(0, 1, 0)]), t)
        sc.Set(Vt.Vec3fArray([Gf.Vec3f(1, 1, 1), Gf.Vec3f(1, 1, 1)]), t)
    rot.Set(Vt.QuatfArray([Q0, Q0]), 1)
    rot.Set(Vt.QuatfArray([Q0, Q1 if not morph else Q0]), 11)
    if morph:
        anim.CreateBlendShapesAttr().Set(Vt.TokenArray(["Bulge"]))
        bw = anim.CreateBlendShapeWeightsAttr()
        bw.Set(Vt.FloatArray([0.0]), 1)
        bw.Set(Vt.FloatArray([1.0]), 11)

    skelPrim = skel.GetPrim()
    skelApi = UsdSkel.BindingAPI.Apply(skelPrim)
    skelApi.CreateAnimationSourceRel().SetTargets([Sdf.Path("/SkelScene/Anim")])
    rootApi.CreateAnimationSourceRel().SetTargets([Sdf.Path("/SkelScene/Anim")])

    # Skinned column: 3 rings of 4 verts (y = 0, 1, 2), square cross-section.
    mesh = UsdGeom.Mesh.Define(stage, "/SkelScene/Column")
    mesh.CreateSubdivisionSchemeAttr().Set(UsdGeom.Tokens.none)
    mesh.CreatePointsAttr().Set(Vt.Vec3fArray(_column_points()))
    mesh.CreateFaceVertexCountsAttr().Set(Vt.IntArray([4] * 8 + [4, 4]))
    mesh.CreateFaceVertexIndicesAttr().Set(Vt.IntArray(_column_faces()))
    # Authored radial vertex normals (outward per ring corner, horizontal).
    # The top ring (verts 8..11) is skinned to the rotating Tip joint, so the
    # helper must rotate those corner normals per frame (90 deg about X at
    # frame 11).
    radial = [(-0.70710678, 0.0, -0.70710678),
              (0.70710678, 0.0, -0.70710678),
              (0.70710678, 0.0, 0.70710678),
              (-0.70710678, 0.0, 0.70710678)]
    mesh.CreateNormalsAttr().Set(
        Vt.Vec3fArray([Gf.Vec3f(*radial[i % 4]) for i in range(12)]))
    mesh.SetNormalsInterpolation(UsdGeom.Tokens.vertex)
    st = []
    for i in range(12):
        st += [float(i % 2), float((i // 4) / 2.0)]
    api = UsdGeom.PrimvarsAPI(mesh.GetPrim())
    stAttr = api.CreatePrimvar("st", Sdf.ValueTypeNames.TexCoord2fArray,
                               UsdGeom.Tokens.vertex)
    stAttr.Set(Vt.Vec2fArray([Gf.Vec2f(a, b)
                             for a, b in zip(st[0::2], st[1::2])]))

    meshApi = UsdSkel.BindingAPI.Apply(mesh.GetPrim())
    ji = api.CreatePrimvar("skel:jointIndices", Sdf.ValueTypeNames.IntArray,
                           UsdGeom.Tokens.vertex)
    ji.Set(Vt.IntArray([0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1]))
    ji.SetElementSize(1)
    jw = api.CreatePrimvar("skel:jointWeights", Sdf.ValueTypeNames.FloatArray,
                           UsdGeom.Tokens.vertex)
    jw.Set(Vt.FloatArray([1.0] * 12))
    jw.SetElementSize(1)
    meshApi.CreateSkeletonRel().SetTargets([Sdf.Path("/SkelScene/Skel")])

    if morph:
        # Bulge pushes the middle ring outward in X (rest-space offsets) using
        # a sparse pointIndices list. An inbetween at weight 0.5 gives that
        # blend shape a second sub-shape, and normalOffsets bend the authored
        # radial normals upward when the sub-shape is active.
        point_indices = Vt.IntArray([4, 5, 6, 7])
        offsets = [Gf.Vec3f(-0.8, 0.0, 0.0), Gf.Vec3f(0.8, 0.0, 0.0),
                   Gf.Vec3f(-0.8, 0.0, 0.0), Gf.Vec3f(0.8, 0.0, 0.0)]
        normal_offsets = [Gf.Vec3f(0.0, 1.0, 0.0) for _ in range(4)]
        bs = UsdSkel.BlendShape.Define(stage, "/SkelScene/Bulge")
        bs.CreatePointIndicesAttr().Set(point_indices)
        bs.CreateOffsetsAttr().Set(Vt.Vec3fArray(offsets))
        bs.CreateNormalOffsetsAttr().Set(Vt.Vec3fArray(normal_offsets))
        mid = bs.CreateInbetween("Mid")
        mid.SetWeight(0.5)
        mid.SetOffsets(Vt.Vec3fArray(
            [Gf.Vec3f(o[0] * 0.5, 0.0, 0.0) for o in offsets]))
        mid.SetNormalOffsets(Vt.Vec3fArray(
            [Gf.Vec3f(0.0, 0.5, 0.0) for _ in range(4)]))
        meshApi.CreateBlendShapesAttr().Set(Vt.TokenArray(["Bulge"]))
        meshApi.CreateBlendShapeTargetsRel().SetTargets(
            [Sdf.Path("/SkelScene/Bulge")])

    # Minimal UsdPreviewSurface material so the import checks can see one.
    mat = UsdShade.Material.Define(stage, "/SkelScene/Mat")
    sh = UsdShade.Shader.Define(stage, "/SkelScene/Mat/Surface")
    sh.CreateIdAttr("UsdPreviewSurface")
    sh.CreateInput("diffuseColor", Sdf.ValueTypeNames.Color3f).Set(
        Gf.Vec3f(0.8, 0.4, 0.2))
    sh.CreateInput("roughness", Sdf.ValueTypeNames.Float).Set(0.5)
    mat.CreateSurfaceOutput().ConnectToSource(sh.ConnectableAPI(), "surface")
    UsdShade.MaterialBindingAPI.Apply(mesh.GetPrim()).Bind(mat)

    stage.GetRootLayer().Save()
    print("wrote", path)


def update_manifest(entries):
    manifest = os.path.join(ASSETS, "usd_manifest.json")
    if not os.path.isfile(manifest):
        return
    with open(manifest, "r", encoding="utf-8-sig") as f:
        data = json.load(f)
    assets = [a for a in data.get("assets", [])
              if a.get("file") not in {e["file"] for e in entries}]
    assets += entries
    data["assets"] = assets
    with open(manifest, "w", encoding="utf-8") as f:
        json.dump(data, f, indent=4)
    print("manifest updated:", manifest)


def main():
    out_anim = os.path.join(ASSETS, "usd_skel_cube.usda")
    out_morph = os.path.join(ASSETS, "usd_skel_morph.usda")
    build(out_anim, morph=False)
    build(out_morph, morph=True)
    update_manifest([
        {"file": "usd_skel_cube.usda", "verts": 12, "faces": 10,
         "parts": 1, "anim": True},
        {"file": "usd_skel_morph.usda", "verts": 12, "faces": 10,
         "parts": 1, "anim": True},
    ])


if __name__ == "__main__":
    sys.exit(main())
