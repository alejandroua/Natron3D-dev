#!/usr/bin/env python3
"""Generate curve + subdivision fidelity fixtures.

Run with any Python that has usd-core (e.g. the staged helper interpreter):
  Natron-install/bin/usdhelper/python/python.exe \
      Natron/tools/usd-samples/make_usd_curve_sample.py

Writes (into the local asset directory):
* `usd_curves.usda` - one curve per basis: linear polyline, cubic Bezier,
  cubic B-spline, Catmull-Rom and a quadratic NURBS curve (per-point widths),
  a RATIONAL quadratic NURBS circle (unit radius, centered at z=3), a
  periodic quadratic NURBS diamond (domain [2,6], centered at z=5), a
  high-curvature cubic Bezier (adaptive-sampling probe, z=6), and a cubic
  Bezier ribbon (authored normals), so the helper's tessellation density,
  rational weights, periodic domains, adaptive refinement and round-vs-ribbon
  profile can be checked.
* `usd_subdiv_cube.usda` - one catmullClark cube (6 quads). With the default
  level 1 the helper must emit the 26-vert / 24-face refined cage.
* `usd_skel_curve_morph.usda` - a SkelRoot with an animated blend shape
  (`Bulge` with inbetween `Mid`, sparse pointIndices, point + normal offsets)
  driven over frames 1..11, applied to a non-skinned morph curve, a skinned
  morph curve, and a normals-backed ribbon (helper 0.17.0 curve blend shapes).
"""

import os
import sys

from pxr import Gf, Sdf, Usd, UsdGeom, UsdShade, UsdSkel, Vt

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

    # Quadratic NURBS with an authored `ranges` narrowing the valid domain to
    # [0.5, 1.5] (clipping both spans) and per-point widths, so the helper must
    # start at eval(0.5) with the width interpolated inside the first clipped
    # span rather than at control point 0's radius.
    rang = UsdGeom.NurbsCurves.Define(stage, "/CurveScene/NurbsRanged")
    rang.CreatePointsAttr().Set(Vt.Vec3fArray(
        [Gf.Vec3f(0, 0, 7), Gf.Vec3f(1, 1, 7),
         Gf.Vec3f(2, 1, 7), Gf.Vec3f(3, 0, 7)]))
    rang.CreateCurveVertexCountsAttr().Set(Vt.IntArray([4]))
    rang.CreateOrderAttr().Set(Vt.IntArray([3]))
    rang.CreateKnotsAttr().Set(Vt.DoubleArray([0, 0, 0, 1, 2, 2, 2]))
    rang.CreateRangesAttr().Set(Vt.Vec2dArray([Gf.Vec2d(0.5, 1.5)]))
    rang.CreateWidthsAttr().Set(Vt.FloatArray([0.1, 0.3, 0.5, 0.1]))
    UsdShade.MaterialBindingAPI.Apply(rang.GetPrim()).Bind(mat)

    # Rational quadratic NURBS circle: control points on the unit square with
    # the standard 1/sqrt(2) corner weights. With the weights honoured the
    # sampled spine must sit exactly on the unit circle (radius 1); ignoring
    # them bulges the arc mid-points out to ~1.06.
    w = 0.7071067811865476
    circ_pts = [(1, 0), (1, 1), (0, 1), (-1, 1), (-1, 0),
                (-1, -1), (0, -1), (1, -1), (1, 0)]
    circ = UsdGeom.NurbsCurves.Define(stage, "/CurveScene/NurbsRational")
    circ.CreatePointsAttr().Set(Vt.Vec3fArray(
        [Gf.Vec3f(x, y, 3.0) for (x, y) in circ_pts]))
    circ.CreateCurveVertexCountsAttr().Set(Vt.IntArray([9]))
    circ.CreateOrderAttr().Set(Vt.IntArray([3]))
    circ.CreateKnotsAttr().Set(Vt.DoubleArray(
        [0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 4]))
    circ.CreatePointWeightsAttr().Set(Vt.DoubleArray(
        [1, w, 1, w, 1, w, 1, w, 1]))
    circ.CreateWidthsAttr().Set(Vt.FloatArray([0.1] * 9))
    UsdShade.MaterialBindingAPI.Apply(circ.GetPrim()).Bind(mat)

    # Periodic quadratic NURBS diamond: USD periodic convention duplicates the
    # first order-1 control points at the end (n=6, order=3, uniform knots
    # 0..8), so the valid domain is [knots[2], knots[6]] = [2, 6] with four
    # spans. Start/end sit at (0.5, 0.5), closing the loop.
    per_pts = [(1, 0), (0, 1), (-1, 0), (0, -1), (1, 0), (0, 1)]
    per = UsdGeom.NurbsCurves.Define(stage, "/CurveScene/NurbsPeriodic")
    per.CreatePointsAttr().Set(Vt.Vec3fArray(
        [Gf.Vec3f(x, y, 5.0) for (x, y) in per_pts]))
    per.CreateCurveVertexCountsAttr().Set(Vt.IntArray([len(per_pts)]))
    per.CreateOrderAttr().Set(Vt.IntArray([3]))
    per.CreateKnotsAttr().Set(Vt.DoubleArray(
        [float(i) for i in range(len(per_pts) + 3)]))
    per.CreateWidthsAttr().Set(Vt.FloatArray([0.1] * len(per_pts)))
    UsdShade.MaterialBindingAPI.Apply(per.GetPrim()).Bind(mat)

    # High-curvature cubic Bezier teardrop: midpoint chord deviation exceeds
    # the default adaptive tolerance (0.075), so the helper adds samples on
    # top of the uniform 8 steps per span.
    adp = basis_curve(stage, "/CurveScene/AdaptiveBezier",
                      [(0, 0, 6), (4, 0, 6), (-4, 4, 6), (0, 4, 6)],
                      [0.1] * 4,
                      UsdGeom.Tokens.cubic, UsdGeom.Tokens.bezier,
                      UsdGeom.Tokens.nonperiodic)
    UsdShade.MaterialBindingAPI.Apply(adp.GetPrim()).Bind(mat)

    # Ribbon: authored normals select the flat ribbon profile; the helper must
    # emit 2 spine-offset vertices per sample instead of a 12-sided tube.
    rib = basis_curve(stage, "/CurveScene/Ribbon",
                      [(-3, 0, 4), (-2, 2, 4), (-1, 2, 4), (0, 0, 4)],
                      [0.2] * 4,
                      UsdGeom.Tokens.cubic, UsdGeom.Tokens.bezier,
                      UsdGeom.Tokens.nonperiodic)
    rib.CreateNormalsAttr().Set(Vt.Vec3fArray(
        [Gf.Vec3f(0, 0, 1)] * 4))
    UsdShade.MaterialBindingAPI.Apply(rib.GetPrim()).Bind(mat)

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


def build_skinned_curves():
    stage, path = scene("usd_skel_curves.usda", UsdGeom.Tokens.y)
    stage.SetStartTimeCode(1)
    stage.SetEndTimeCode(11)
    stage.SetTimeCodesPerSecond(24)
    root = UsdGeom.Xform.Define(stage, "/SkelCurveScene")
    stage.SetDefaultPrim(root.GetPrim())
    rootPrim = root.GetPrim()
    rootPrim.SetTypeName("SkelRoot")
    rootApi = UsdSkel.BindingAPI.Apply(rootPrim)

    skel = UsdSkel.Skeleton.Define(stage, "/SkelCurveScene/Skel")
    joints = Vt.TokenArray(["Root", "Tip"])
    skel.CreateJointsAttr().Set(joints)
    bind = Vt.Matrix4dArray([Gf.Matrix4d(1),
                             Gf.Matrix4d(1).SetTranslate(Gf.Vec3d(0, 1, 0))])
    skel.CreateBindTransformsAttr().Set(bind)
    skel.CreateRestTransformsAttr().Set(bind)
    rootApi.CreateSkeletonRel().SetTargets([Sdf.Path("/SkelCurveScene/Skel")])

    anim = UsdSkel.Animation.Define(stage, "/SkelCurveScene/Anim")
    anim.CreateJointsAttr().Set(joints)
    tr = anim.CreateTranslationsAttr()
    rot = anim.CreateRotationsAttr()
    sc = anim.CreateScalesAttr()
    q0 = Gf.Quatf(1.0, Gf.Vec3f(0, 0, 0))
    q1 = Gf.Quatf(0.70710678, Gf.Vec3f(0.70710678, 0, 0))
    for t in (1, 11):
        tr.Set(Vt.Vec3fArray([Gf.Vec3f(0, 0, 0), Gf.Vec3f(0, 1, 0)]), t)
        sc.Set(Vt.Vec3fArray([Gf.Vec3f(1, 1, 1), Gf.Vec3f(1, 1, 1)]), t)
    rot.Set(Vt.QuatfArray([q0, q0]), 1)
    rot.Set(Vt.QuatfArray([q0, q1]), 11)
    skelApi = UsdSkel.BindingAPI.Apply(skel.GetPrim())
    skelApi.CreateAnimationSourceRel().SetTargets(
        [Sdf.Path("/SkelCurveScene/Anim")])
    rootApi.CreateAnimationSourceRel().SetTargets(
        [Sdf.Path("/SkelCurveScene/Anim")])

    curve = UsdGeom.BasisCurves.Define(stage, "/SkelCurveScene/Curve")
    curve.CreateTypeAttr().Set(UsdGeom.Tokens.linear)
    curve.CreateBasisAttr().Set(UsdGeom.Tokens.bezier)
    curve.CreateWrapAttr().Set(UsdGeom.Tokens.nonperiodic)
    curve.CreatePointsAttr().Set(Vt.Vec3fArray([
        Gf.Vec3f(0, 0, 0), Gf.Vec3f(0, 1, 0), Gf.Vec3f(0, 2, 0)]))
    curve.CreateCurveVertexCountsAttr().Set(Vt.IntArray([3]))
    curve.CreateWidthsAttr().Set(Vt.FloatArray([0.2, 0.2, 0.2]))

    api = UsdGeom.PrimvarsAPI(curve.GetPrim())
    ji = api.CreatePrimvar("skel:jointIndices", Sdf.ValueTypeNames.IntArray,
                           UsdGeom.Tokens.vertex)
    ji.Set(Vt.IntArray([0, 0, 1]))
    ji.SetElementSize(1)
    jw = api.CreatePrimvar("skel:jointWeights", Sdf.ValueTypeNames.FloatArray,
                           UsdGeom.Tokens.vertex)
    jw.Set(Vt.FloatArray([1.0, 1.0, 1.0]))
    jw.SetElementSize(1)
    curveApi = UsdSkel.BindingAPI.Apply(curve.GetPrim())
    curveApi.CreateSkeletonRel().SetTargets([Sdf.Path("/SkelCurveScene/Skel")])

    rib = UsdGeom.BasisCurves.Define(stage, "/SkelCurveScene/Ribbon")
    rib.CreateTypeAttr().Set(UsdGeom.Tokens.linear)
    rib.CreateBasisAttr().Set(UsdGeom.Tokens.bezier)
    rib.CreateWrapAttr().Set(UsdGeom.Tokens.nonperiodic)
    rib.CreatePointsAttr().Set(Vt.Vec3fArray([
        Gf.Vec3f(1, 0, 0), Gf.Vec3f(1, 1, 0), Gf.Vec3f(1, 2, 0)]))
    rib.CreateCurveVertexCountsAttr().Set(Vt.IntArray([3]))
    rib.CreateWidthsAttr().Set(Vt.FloatArray([0.2, 0.2, 0.2]))
    rib.CreateNormalsAttr().Set(Vt.Vec3fArray([
        Gf.Vec3f(0, 0, 1), Gf.Vec3f(0, 0, 1), Gf.Vec3f(0, 0, 1)]))
    rib.SetNormalsInterpolation(UsdGeom.Tokens.vertex)
    rapi = UsdGeom.PrimvarsAPI(rib.GetPrim())
    rji = rapi.CreatePrimvar("skel:jointIndices", Sdf.ValueTypeNames.IntArray,
                             UsdGeom.Tokens.vertex)
    rji.Set(Vt.IntArray([0, 0, 1]))
    rji.SetElementSize(1)
    rjw = rapi.CreatePrimvar("skel:jointWeights",
                             Sdf.ValueTypeNames.FloatArray,
                             UsdGeom.Tokens.vertex)
    rjw.Set(Vt.FloatArray([1.0, 1.0, 1.0]))
    rjw.SetElementSize(1)
    ribApi = UsdSkel.BindingAPI.Apply(rib.GetPrim())
    ribApi.CreateSkeletonRel().SetTargets([Sdf.Path("/SkelCurveScene/Skel")])

    stage.GetRootLayer().Save()
    print("wrote", path)


def build_blended_curves():
    stage, path = scene("usd_skel_curve_morph.usda", UsdGeom.Tokens.y)
    stage.SetStartTimeCode(1)
    stage.SetEndTimeCode(11)
    stage.SetTimeCodesPerSecond(24)
    root = UsdGeom.Xform.Define(stage, "/CurveMorphScene")
    stage.SetDefaultPrim(root.GetPrim())
    rootPrim = root.GetPrim()
    rootPrim.SetTypeName("SkelRoot")
    rootApi = UsdSkel.BindingAPI.Apply(rootPrim)

    skel = UsdSkel.Skeleton.Define(stage, "/CurveMorphScene/Skel")
    joints = Vt.TokenArray(["Root", "Tip"])
    skel.CreateJointsAttr().Set(joints)
    bind = Vt.Matrix4dArray([Gf.Matrix4d(1),
                             Gf.Matrix4d(1).SetTranslate(Gf.Vec3d(0, 1, 0))])
    skel.CreateBindTransformsAttr().Set(bind)
    skel.CreateRestTransformsAttr().Set(bind)
    rootApi.CreateSkeletonRel().SetTargets([Sdf.Path("/CurveMorphScene/Skel")])

    anim = UsdSkel.Animation.Define(stage, "/CurveMorphScene/Anim")
    anim.CreateJointsAttr().Set(joints)
    tr = anim.CreateTranslationsAttr()
    rot = anim.CreateRotationsAttr()
    sc = anim.CreateScalesAttr()
    q0 = Gf.Quatf(1.0, Gf.Vec3f(0, 0, 0))
    for t in (1, 11):
        tr.Set(Vt.Vec3fArray([Gf.Vec3f(0, 0, 0), Gf.Vec3f(0, 1, 0)]), t)
        sc.Set(Vt.Vec3fArray([Gf.Vec3f(1, 1, 1), Gf.Vec3f(1, 1, 1)]), t)
        rot.Set(Vt.QuatfArray([q0, q0]), t)
    anim.CreateBlendShapesAttr().Set(Vt.TokenArray(["Bulge"]))
    bw = anim.CreateBlendShapeWeightsAttr()
    bw.Set(Vt.FloatArray([0.0]), 1)
    bw.Set(Vt.FloatArray([1.0]), 11)
    skelApi = UsdSkel.BindingAPI.Apply(skel.GetPrim())
    skelApi.CreateAnimationSourceRel().SetTargets(
        [Sdf.Path("/CurveMorphScene/Anim")])
    rootApi.CreateAnimationSourceRel().SetTargets(
        [Sdf.Path("/CurveMorphScene/Anim")])

    # Bulge moves control point 1 by +X. The Mid inbetween at weight 0.5 uses a
    # non-linear 0.2 offset, so a weight of 0.5 selects 0.2 (not 0.5) at the
    # frame midpoint - proving the inbetween offsets are consumed. The normal
    # offsets tilt the authored ribbon normality on the same point.
    bs = UsdSkel.BlendShape.Define(stage, "/CurveMorphScene/Bulge")
    bs.CreatePointIndicesAttr().Set(Vt.IntArray([1]))
    bs.CreateOffsetsAttr().Set(Vt.Vec3fArray([Gf.Vec3f(1.0, 0.0, 0.0)]))
    bs.CreateNormalOffsetsAttr().Set(Vt.Vec3fArray([Gf.Vec3f(1.0, 0.0, 0.0)]))
    mid = bs.CreateInbetween("Mid")
    mid.SetWeight(0.5)
    mid.SetOffsets(Vt.Vec3fArray([Gf.Vec3f(0.2, 0.0, 0.0)]))
    mid.SetNormalOffsets(Vt.Vec3fArray([Gf.Vec3f(0.2, 0.0, 0.0)]))

    def bind_blend(c):
        api = UsdSkel.BindingAPI.Apply(c.GetPrim())
        api.CreateBlendShapesAttr().Set(Vt.TokenArray(["Bulge"]))
        api.CreateBlendShapeTargetsRel().SetTargets(
            [Sdf.Path("/CurveMorphScene/Bulge")])
        return api

    # Non-skinned morph curve (blend shapes without joint influences).
    mc = basis_curve(stage, "/CurveMorphScene/MorphCurve",
                     [(0, 0, 0), (0, 1, 0), (0, 2, 0)],
                     [0.2] * 3,
                     UsdGeom.Tokens.linear, UsdGeom.Tokens.bezier,
                     UsdGeom.Tokens.nonperiodic)
    bind_blend(mc)

    # Skinned morph curve: joint influences all on Root (identity pose) so the
    # observed deformation is purely the blend shape applied before skinning.
    scv = basis_curve(stage, "/CurveMorphScene/SkinnedMorphCurve",
                      [(5, 0, 0), (5, 1, 0), (5, 2, 0)],
                      [0.2] * 3,
                      UsdGeom.Tokens.linear, UsdGeom.Tokens.bezier,
                      UsdGeom.Tokens.nonperiodic)
    api = UsdGeom.PrimvarsAPI(scv.GetPrim())
    ji = api.CreatePrimvar("skel:jointIndices", Sdf.ValueTypeNames.IntArray,
                           UsdGeom.Tokens.vertex)
    ji.Set(Vt.IntArray([0, 0, 0]))
    ji.SetElementSize(1)
    jw = api.CreatePrimvar("skel:jointWeights", Sdf.ValueTypeNames.FloatArray,
                           UsdGeom.Tokens.vertex)
    jw.Set(Vt.FloatArray([1.0, 1.0, 1.0]))
    jw.SetElementSize(1)
    scApi = bind_blend(scv)
    scApi.CreateSkeletonRel().SetTargets([Sdf.Path("/CurveMorphScene/Skel")])

    # Non-skinned normals-backed ribbon: blends the authored normal on point 1.
    mr = basis_curve(stage, "/CurveMorphScene/MorphRibbon",
                     [(10, 0, 0), (10, 1, 0), (10, 2, 0)],
                     [0.2] * 3,
                     UsdGeom.Tokens.linear, UsdGeom.Tokens.bezier,
                     UsdGeom.Tokens.nonperiodic)
    mr.CreateNormalsAttr().Set(Vt.Vec3fArray([Gf.Vec3f(0, 0, 1)] * 3))
    mr.SetNormalsInterpolation(UsdGeom.Tokens.vertex)
    bind_blend(mr)

    stage.GetRootLayer().Save()
    print("wrote", path)


def main():
    build_curves()
    build_subdiv()
    build_skinned_curves()
    build_blended_curves()
    return 0


if __name__ == "__main__":
    sys.exit(main())
