#!/usr/bin/env python3
"""Generate pxr (USD-spec) reference data for the USD skinning acceptance legs.

Run with any Python that has usd-core (NOT Natron's interpreter):
  Natron-install/bin/usdhelper/python/python.exe \
      Natron/tools/usd-samples/usd_skel_pxr_ref.py [--walk <walk.usd>]

Writes `usd_skel_ref.json` next to the usd-samples assets (gitignored, local).
It uses UsdSkel.BakeSkinning, i.e. OpenUSD's own skinning + blend-shape
evaluation, as the ground truth for `usd_skel_numeric_test.py`.

For every asset the reference carries, per sampled USD time:
  * the local-space bbox of the (baked) mesh points
  * the positions of a few fixed probe vertices
so the neutral archive can be compared without shipping big arrays.
"""

import argparse
import json
import os
import sys

from pxr import Gf, Usd, UsdGeom, UsdSkel, Vt

HERE = os.path.dirname(os.path.abspath(__file__))
ASSETS = os.path.abspath(os.path.join(HERE, "..", "geoio-tests", "assets"))

PROBES = [3, 7, 8, 11]


def bbox_and_probes(points, before, probes):
    mn = [1e30, 1e30, 1e30]
    mx = [-1e30, -1e30, -1e30]
    for p in points:
        for k in range(3):
            mn[k] = min(mn[k], p[k])
            mx[k] = max(mx[k], p[k])
    out = []
    for i in probes:
        p = points[i]
        out.append([float(p[0]), float(p[1]), float(p[2])])
    return mn, mx, out


def bake_interval(stage, root, interval_codes):
    """Bake skinning+blend shapes over a TIME CODE interval (in memory).

    UsdSkel.BakeSkinning takes time codes, not seconds (see the Python
    helper's bake_skel_deformation).
    """
    lo, hi = float(interval_codes[0]), float(interval_codes[1])
    ok = UsdSkel.BakeSkinning(UsdSkel.Root(root), Gf.Interval(lo, hi))
    if not ok:
        raise RuntimeError("UsdSkel.BakeSkinning failed")
    return lo, hi


def anim_time_codes(root):
    times = set()
    for prim in Usd.PrimRange(root):
        if prim.IsA(UsdSkel.Animation):
            a = UsdSkel.Animation(prim)
            for attr in (a.GetTranslationsAttr(), a.GetRotationsAttr(),
                         a.GetScalesAttr(), a.GetBlendShapeWeightsAttr()):
                try:
                    times.update(attr.GetTimeSamples())
                except Exception:
                    pass
    return sorted(times)


def stage_times(stage, frames):
    tps = float(stage.GetTimeCodesPerSecond() or 24.0)
    return [float(f) / tps for f in frames]


def fixture_ref(path, probes):
    stage = Usd.Stage.Open(path, Usd.Stage.LoadAll)
    if stage is None:
        raise RuntimeError("cannot open %s" % path)
    root = None
    for prim in stage.Traverse():
        if prim.IsA(UsdSkel.Root):
            root = prim
            break
    if root is None:
        raise RuntimeError("no SkelRoot in %s" % path)
    codes = anim_time_codes(root)
    if len(codes) < 2:
        raise RuntimeError("no animated skel times in %s" % path)
    bake_interval(stage, root, (codes[0], codes[-1]))

    meshes = [p for p in stage.Traverse() if p.IsA(UsdGeom.Mesh)]
    if not meshes:
        raise RuntimeError("no meshes in %s" % path)
    mesh = UsdGeom.Mesh(meshes[0])
    pts_attr = mesh.GetPointsAttr()
    tps = float(stage.GetTimeCodesPerSecond() or 24.0)
    samples = pts_attr.GetTimeSamples()
    if not samples:
        raise RuntimeError("bake produced no point samples in %s" % path)

    entry = {"timeCodes": samples, "times": [t / tps for t in samples],
             "bbox": [], "probes": []}
    probe_slots = [[] for _ in probes]
    for tc in samples:
        points = pts_attr.Get(Usd.TimeCode(tc))
        if points is None or len(points) == 0:
            raise RuntimeError("no baked points at t=%s in %s" % (tc, path))
        mn, mx, pr = bbox_and_probes(points, mesh, probes)
        entry["bbox"].append([mn, mx])
        for s, p in enumerate(pr):
            probe_slots[s].append(p)
    entry["probes"] = [{"index": i, "points": probe_slots[s]}
                       for s, i in enumerate(probes)]
    return entry


def bound_skeleton(mesh_prim):
    cur = mesh_prim.GetParent()
    while cur:
        if cur.HasRelationship("skel:skeleton"):
            targets = cur.GetRelationship("skel:skeleton").GetTargets()
            if targets:
                return targets[0]
        cur = cur.GetParent()
    return None


def walk_ref(path, frames):
    """Per-prim skinning evaluation (UsdSkel.SkinningQuery).

    UsdSkel.BakeSkinning does not bake meshes whose skin binding is inherited
    from the SkelRoot (HumanFemale eyes/nails/hair stay in bind pose), so the
    walk reference evaluates each mesh through the skinning query, which is
    the same authoritative path the native helper uses. Walk has no blend
    shapes; the fixtures use BakeSkinning (which does apply them).
    """
    stage = Usd.Stage.Open(path, Usd.Stage.LoadAll)
    if stage is None:
        raise RuntimeError("cannot open %s" % path)
    root = None
    for prim in stage.Traverse():
        if prim.IsA(UsdSkel.Root):
            root = prim
            break
    if root is None:
        raise RuntimeError("no SkelRoot in %s" % path)
    tps = float(stage.GetTimeCodesPerSecond() or 24.0)

    cache = UsdSkel.Cache()
    cache.Populate(UsdSkel.Root(root), Usd.PrimDefaultPredicate)

    meshes = []
    for prim in stage.Traverse():
        if not prim.IsA(UsdGeom.Mesh):
            continue
        mesh = UsdGeom.Mesh(prim)
        raw = mesh.GetPointsAttr().Get()
        query = cache.GetSkinningQuery(prim)
        skel_path = bound_skeleton(prim)
        sq = None
        if query is not None and skel_path is not None:
            skel_prim = stage.GetPrimAtPath(skel_path)
            if skel_prim:
                sq = cache.GetSkelQuery(UsdSkel.Skeleton(skel_prim))
        meshes.append((mesh, raw, query, sq))

    entry = {"frames": list(frames), "times": [f / tps for f in frames],
             "bbox": [], "meshCount": len(meshes), "points": [],
             "sums": []}
    for code in frames:
        tc = Usd.TimeCode(float(code))
        xf_cache = UsdGeom.XformCache(tc)
        mn = [1e30, 1e30, 1e30]
        mx = [-1e30, -1e30, -1e30]
        acc = [0.0, 0.0, 0.0]
        n = 0
        for mesh, raw, query, sq in meshes:
            if query is not None and sq is not None:
                xforms = sq.ComputeSkinningTransforms(tc)
                points = Vt.Vec3fArray(raw)
                query.ComputeSkinnedPoints(xforms, points, tc)
                # UsdSkel returns skeleton-space points; the neutral archive
                # stores them in the mesh's local frame, i.e.
                #   p_local = p_skel * skelWorld * inv(meshWorld)
                # (row-vector convention, as in the native helper).
                skel_world = xf_cache.GetLocalToWorldTransform(sq.GetSkeleton().GetPrim())
                mesh_world = xf_cache.GetLocalToWorldTransform(mesh.GetPrim())
                conv = skel_world * mesh_world.GetInverse()
                points = Vt.Vec3fArray([Gf.Vec3f(conv.Transform(p)) for p in points])
            else:
                points = raw
            n += len(points)
            for p in points:
                for k in range(3):
                    v = float(p[k])
                    acc[k] += v
                    mn[k] = min(mn[k], v)
                    mx[k] = max(mx[k], v)
        entry["bbox"].append([mn, mx])
        entry["sums"].append(acc)
        entry["points"].append(int(n))
    return entry


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--assets", default=ASSETS)
    ap.add_argument("--walk", default="")
    ap.add_argument("--out", default="")
    args = ap.parse_args()

    out = {"generator": "usd_skel_pxr_ref",
           "usd": ".".join(str(v) for v in Usd.GetVersion()[:3])
           if hasattr(Usd, "GetVersion") else "unknown",
           "fixtures": {}, "walk": None}

    for name in ("usd_skel_cube.usda", "usd_skel_morph.usda"):
        path = os.path.join(args.assets, name)
        if not os.path.isfile(path):
            sys.stderr.write("SKIP missing %s\n" % path)
            continue
        out["fixtures"][name] = fixture_ref(path, PROBES)
        sys.stderr.write("REF %s samples=%d\n" % (name, len(out["fixtures"][name]["times"])))

    if args.walk:
        if not os.path.isfile(args.walk):
            raise SystemExit("walk asset not found: %s" % args.walk)
        out["walk"] = walk_ref(args.walk, [101, 110, 118, 129])
        out["walk"]["source"] = args.walk
        sys.stderr.write("REF walk frames=%d meshes=%d\n" % (
            len(out["walk"]["frames"]), out["walk"]["meshCount"]))

    dst = args.out or os.path.join(args.assets, "usd_skel_ref.json")
    with open(dst, "w", encoding="utf-8") as f:
        json.dump(out, f)
    sys.stderr.write("REF WROTE %s\n" % dst)
    return 0


if __name__ == "__main__":
    sys.exit(main())





