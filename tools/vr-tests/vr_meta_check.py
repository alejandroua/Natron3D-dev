"""Headless check of the VR / 360 spherical metadata writers (VR_PLAN 4a / 4b).

Run (via run_vr_meta_check.sh):
    VR_META_SRC=<input image> VR_META_OUT=<dir> NatronRenderer -t vr_meta_check.py

Renders VR_META_SRC through the built-in Write node:
  - WriteOIIO for .exr / .jpg / .tif; .png with the Encoder knob set to WriteOIIO
    (the built-in default for .png is the dedicated WritePNG plugin, no GPano)
  - WriteFFmpeg for .mp4 / .mov
with the VR / 360 knobs: writeVR360 on, vrStereoMode Top-Bottom (index 1),
vrStitchingSoftware "NatronTest".  Writes vr_on.{exr,jpg,png,tif,mp4,mov} and
the negative controls vr_off.exr / vr_off.mp4 (writeVR360 off).
vr_meta_analyze.py asserts the metadata.
"""
import os
import sys

SRC = os.environ.get("VR_META_SRC")
OUT = os.environ.get("VR_META_OUT")
if not SRC or not OUT:
    print("VRMETA VR_META_SRC / VR_META_OUT not set")
    sys.stdout.flush()
    os._exit(2)
if not os.path.isdir(OUT):
    os.makedirs(OUT)

a = app


def log(*m):
    print("VRMETA", *m)
    sys.stdout.flush()


def setp(node, name, value):
    p = node.getParam(name)
    if p is None:
        log("NOPARAM", node.getScriptName(), name)
        return False
    p.setValue(value)
    return True


r = a.createReader(SRC)
if r is None:
    log("FAILED reader", SRC)
    sys.stdout.flush()
    os._exit(1)

# Stills / sequences: GPano metadata on EXR / JPEG / PNG / TIFF
for fmt in ("exr", "jpg", "png", "tif"):
    path = OUT + "/vr_on." + fmt
    w = a.createWriter(path)
    w.connectInput(0, r)
    if fmt == "png":
        # 0 Default (WritePNG), 1 WritePNG, 2 WriteOIIO
        setp(w, "encodingPluginChoice", 2)
    setp(w, "writeVR360", True)
    setp(w, "vrStereoMode", 1)   # top-bottom
    setp(w, "vrStitchingSoftware", "NatronTest")
    a.render(w, 1, 1)
    log("rendered", path)

# Negative still
w = a.createWriter(OUT + "/vr_off.exr")
w.connectInput(0, r)
setp(w, "writeVR360", False)
a.render(w, 1, 1)
log("rendered", OUT + "/vr_off.exr")

# Video: native spherical mapping (sv3d / vexu) + GSpherical XMP
for ext in ("mp4", "mov"):
    path = OUT + "/vr_on." + ext
    w = a.createWriter(path)
    w.connectInput(0, r)
    setp(w, "writeVR360", True)
    setp(w, "vrStereoMode", 1)   # top-bottom
    setp(w, "vrStitchingSoftware", "NatronTest")
    a.render(w, 1, 1)
    log("rendered", path)

w = a.createWriter(OUT + "/vr_off.mp4")
w.connectInput(0, r)
setp(w, "writeVR360", False)
a.render(w, 1, 1)
log("rendered", OUT + "/vr_off.mp4")

log("DONE_OK")
sys.stdout.flush()
os._exit(0)
