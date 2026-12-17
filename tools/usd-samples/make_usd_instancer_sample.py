#!/usr/bin/env python3
"""Generate the animated PointInstancer fixture.

Run with any Python that has usd-core (e.g. the staged helper interpreter):
  Natron-install/bin/usdhelper/python/python.exe \
      Natron/tools/usd-samples/make_usd_instancer_sample.py

Writes `usd_instancer_anim.usda` into the local asset directory. Two prototype
primitives (ProtoA, ProtoB) are instanced by a PointInstancer with `protoIndices`
[0, 1, 0, 1, 0] at frame 1 (3 + 2 instances) and [1, 1, 0, 1, 1] at frame 11
(1 + 4 instances), changing per-prototype membership. `positions` is authored
at time codes 1 and 11 (moving +1 along Y), so the helper must emit
per-prototype `anim.times` / `anim.counts` / `anim.transforms` blocks in
addition to the rest transforms.
"""

import os
import sys

from pxr import Gf, Sdf, Usd, UsdGeom, Vt

HERE = os.path.dirname(os.path.abspath(__file__))
ASSETS = os.path.abspath(os.path.join(HERE, "..", "geoio-tests", "assets"))


def build_instancer():
    path = os.path.join(ASSETS, "usd_instancer_anim.usda")
    if os.path.isfile(path):
        os.remove(path)
    stage = Usd.Stage.CreateNew(path)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.SetStageMetersPerUnit(stage, 1.0)
    stage.SetStartTimeCode(1)
    stage.SetEndTimeCode(11)
    stage.SetTimeCodesPerSecond(24)

    root = UsdGeom.Xform.Define(stage, "/InstScene")
    stage.SetDefaultPrim(root.GetPrim())
    UsdGeom.Scope.Define(stage, "/InstScene/Prototypes")
    proto_a = UsdGeom.Cube.Define(stage, "/InstScene/Prototypes/ProtoA")
    proto_a.GetSizeAttr().Set(1.0)
    proto_b = UsdGeom.Cube.Define(stage, "/InstScene/Prototypes/ProtoB")
    proto_b.GetSizeAttr().Set(1.0)

    inst = UsdGeom.PointInstancer.Define(stage, "/InstScene/Instancer")
    inst.GetPrototypesRel().SetTargets([
        Sdf.Path("/InstScene/Prototypes/ProtoA"),
        Sdf.Path("/InstScene/Prototypes/ProtoB"),
    ])
    proto_indices = inst.CreateProtoIndicesAttr()
    proto_indices.Set(Vt.IntArray([0, 1, 0, 1, 0]), 1)
    proto_indices.Set(Vt.IntArray([1, 1, 0, 1, 1]), 11)
    positions = inst.CreatePositionsAttr()
    base = [(0.0, 0.0, 0.0), (2.0, 0.0, 0.0), (4.0, 0.0, 0.0),
            (6.0, 0.0, 0.0), (8.0, 0.0, 0.0)]
    positions.Set(Vt.Vec3fArray([Gf.Vec3f(*p) for p in base]), 1)
    positions.Set(Vt.Vec3fArray(
        [Gf.Vec3f(p[0], p[1] + 1.0, p[2]) for p in base]), 11)

    stage.GetRootLayer().Save()
    print("wrote", path)


def main():
    build_instancer()
    return 0


if __name__ == "__main__":
    sys.exit(main())
