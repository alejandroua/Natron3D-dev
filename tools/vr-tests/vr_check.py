"""Headless check of the VR tool nodes, run by run_vr_check.sh:

    VR_TEST_DIR=<this folder> NatronRenderer -t vr_check.py

Builds Read -> VR node -> Write(EXR) graphs over synthetic equirectangular fixtures
(make_pano_ref.py): blur wrap continuity (band on the seam vs the same band mid-frame),
sharpen overshoot, glow/expoglow threshold isolation, depth-driven blur (sharp at the
focus depth, blurred far) and light wrap (brighter than the plain composite at the fg
edge). run_vr_check.sh asserts the outputs with oiiotool.
"""
import os
import sys

HERE = os.environ.get("VR_TEST_DIR")
if not HERE:
    print("VR_TEST_DIR not set")
    sys.stdout.flush()
    os._exit(2)
OUT = HERE + "/out"

a = app

def log(*m):
    print("VR", *m)
    sys.stdout.flush()

def setp(node, name, value):
    p = node.getParam(name)
    if p is None:
        log("NOPARAM", node.getScriptName(), name)
        return
    p.setValue(value)

def reader(name):
    r = a.createReader(OUT + "/" + name)
    if r is None:
        log("FAILED to create reader for", name)
    return r

def writer(node, name):
    w = a.createWriter(OUT + "/" + name + ".exr")
    w.connectInput(0, node)
    w.getParam("bitDepth").set("16f")
    try:
        w.getParam("ocioOutputSpaceIndex").set("linear")
    except Exception:
        pass
    return w

renders = []

def raw_writer(node, name):
    """WriteOIIO node used directly for the stereo fixtures: their image size
    differs from the project format, and the built-in Write wrapper frames its
    output to the project format canvas."""
    w = a.createNode("fr.inria.openfx.WriteOIIO")
    w.getParam("filename").setValue(OUT + "/" + name + ".exr")
    # formatType: 0 Input Format, 1 Project Format (default), 2 Fixed Format.
    # The stereo fixtures have their own sizes; keep the input format so the
    # EXR data window matches the image (no project-format canvas offset).
    ft = w.getParam("formatType")
    if ft is not None:
        try:
            ft.setValue(0)
        except Exception:
            pass
    for nm, val in (("bitDepth", "16f"), ("ocioOutputSpaceIndex", "linear")):
        p = w.getParam(nm)
        if p is not None:
            try:
                p.setValue(val)
            except Exception:
                pass
    w.connectInput(0, node)
    return w

def render(w, name):
    renders.append((name, w))

# ---- 1. Blur VR: seam band vs mid band (wrap continuity)
rSeam = reader("band_seam.png")
blurSeam = a.createNode("fr.inria.built-in.VRBlur")
blurSeam.connectInput(0, rSeam)
setp(blurSeam, "size", 25.0)
setp(blurSeam, "sizeXFactor", 1.0)
setp(blurSeam, "quality", 1)
setp(blurSeam, "latitudeComp", True)
setp(blurSeam, "mix", 1.0)
render(writer(blurSeam, "blur_seam"), "blur_seam")

rMid = reader("band_mid.png")
blurMid = a.createNode("fr.inria.built-in.VRBlur")
blurMid.connectInput(0, rMid)
setp(blurMid, "size", 25.0)
setp(blurMid, "mix", 1.0)
render(writer(blurMid, "blur_mid"), "blur_mid")

# ---- 2. Blur VR flat (latitude compensation off) must still wrap
blurFlat = a.createNode("fr.inria.built-in.VRBlur")
blurFlat.connectInput(0, rSeam)
setp(blurFlat, "size", 25.0)
setp(blurFlat, "latitudeComp", False)
render(writer(blurFlat, "blur_seam_flat"), "blur_seam_flat")

# ---- 3. Sharpen VR: overshoot on the band edge
shp = a.createNode("fr.inria.built-in.VRSharpen")
shp.connectInput(0, rMid)
setp(shp, "amount", 2.0)
setp(shp, "size", 5.0)
render(writer(shp, "sharpen"), "sharpen")

# ---- 4. Glow VR / ExpoGlow VR: threshold isolation
rGlow = reader("glow_src.png")
glow = a.createNode("fr.inria.built-in.VRGlow")
glow.connectInput(0, rGlow)
setp(glow, "size", 20.0)
setp(glow, "threshold", 0.5)
setp(glow, "softness", 0.0)
setp(glow, "gain", 1.0)
setp(glow, "glowOnly", False)
render(writer(glow, "glow"), "glow")

exglow = a.createNode("fr.inria.built-in.VRExpoGlow")
exglow.connectInput(0, rGlow)
setp(exglow, "size", 20.0)
setp(exglow, "threshold", 0.5)
setp(exglow, "softness", 0.0)
render(writer(exglow, "expoglow"), "expoglow")

# ---- 5. Depth Blur VR: sharp at the focus depth, blurred far
rDepth = reader("depth_src.png")
rRamp = reader("depth_ramp.png")
dblur = a.createNode("fr.inria.built-in.VRDepthBlur")
dblur.connectInput(0, rDepth)
dblur.connectInput(1, rRamp)
setp(dblur, "depthSource", 1)  # Depth input
setp(dblur, "size", 30.0)
setp(dblur, "focus", 0.1)
setp(dblur, "range", 0.8)
setp(dblur, "mix", 1.0)
render(writer(dblur, "depthblur"), "depthblur")

# ---- 6. Light Wrap VR: wrap vs no-wrap composite
rFg = reader("lw_fg.png")
rBg = reader("lw_bg.png")
lw = a.createNode("fr.inria.built-in.VRLightWrap")
lw.connectInput(0, rFg)
lw.connectInput(1, rBg)
setp(lw, "wrapAmount", 0.5)
setp(lw, "wrapSize", 40.0)
setp(lw, "edgeSoftness", 10.0)
render(writer(lw, "lightwrap"), "lightwrap")

lwOff = a.createNode("fr.inria.built-in.VRLightWrap")
lwOff.connectInput(0, rFg)
lwOff.connectInput(1, rBg)
setp(lwOff, "wrapAmount", 0.0)
render(writer(lwOff, "lightwrap_off"), "lightwrap_off")

# ---- 7. ChromaticAberration VR: sphere-correct seam + rotation
rSine = reader("sine_seam.png")


def ca_node(**knobs):
    n = a.createNode("fr.inria.built-in.VRChromaticAberration")
    n.connectInput(0, rSine)
    defaults = {"centerX": 0.5, "centerY": 0.5, "aberration": 12.0,
                "falloffStart": 0.0, "falloffEnd": 1.0,
                "redMult": 1.0, "greenMult": 0.0, "blueMult": -1.0,
                "shiftX": 0.0, "shiftY": 0.0, "rotation": 0.0,
                "latitudeComp": True, "mix": 1.0}
    defaults.update(knobs)
    for k, v in defaults.items():
        setp(n, k, v)
    return n


ca = ca_node()
render(writer(ca, "ca_seam"), "ca_seam")

caRot = ca_node(rotation=8.0)
render(writer(caRot, "ca_seam_rot"), "ca_seam_rot")

caId = ca_node(aberration=0.0)
render(writer(caId, "ca_identity"), "ca_identity")

# Reference: the same reader through a writer (identical colour pipeline).
render(writer(rSine, "sine_ref"), "sine_ref")

# ---- 8. Stereo-aware VR tools: Top-Bottom / Side-by-Side -------------------
# Each eye is filtered as its own equirect: the other eye's pixels must stay
# untouched (no blur/glow/displacement bleed across the eye boundary) and the
# seam wrap happens inside each eye.

# 8a. Blur VR Top-Bottom: only the top eye has content (mid vertical band);
#     the bottom eye must stay black; the top eye blurs like a normal eye.
rTbMid = reader("stereo_tb_mid.png")
tbBlur = a.createNode("fr.inria.built-in.VRBlur")
tbBlur.connectInput(0, rTbMid)
setp(tbBlur, "size", 25.0)
setp(tbBlur, "latitudeComp", True)
setp(tbBlur, "mix", 1.0)
setp(tbBlur, "stereoMode", 1)   # top-bottom
render(raw_writer(tbBlur, "stereo_tb_blur"), "stereo_tb_blur")

# 8b. Blur VR Top-Bottom, white strip on the top eye's own bottom edge: the
#     vertical clamp at the eye's pole keeps the blur out of the bottom eye.
rTbEdge = reader("stereo_tb_edge.png")
tbEdge = a.createNode("fr.inria.built-in.VRBlur")
tbEdge.connectInput(0, rTbEdge)
setp(tbEdge, "size", 20.0)
setp(tbEdge, "latitudeComp", True)
setp(tbEdge, "mix", 1.0)
setp(tbEdge, "stereoMode", 1)
render(raw_writer(tbEdge, "stereo_tb_edge_blur"), "stereo_tb_edge_blur")

# 8c. Blur VR Side-by-Side: white band on the LEFT eye's own seam (cols 0..7 +
#     504..511); the right eye (cols 512..1023) must stay black and the blur
#     must wrap across the left eye's seam.
rSbs = reader("stereo_sbs_seam.png")
sbsBlur = a.createNode("fr.inria.built-in.VRBlur")
sbsBlur.connectInput(0, rSbs)
setp(sbsBlur, "size", 25.0)
setp(sbsBlur, "latitudeComp", True)
setp(sbsBlur, "mix", 1.0)
setp(sbsBlur, "stereoMode", 2)   # side-by-side
render(raw_writer(sbsBlur, "stereo_sbs_blur"), "stereo_sbs_blur")

# 8d. Glow VR Top-Bottom: top eye only; the halo must not leak into the bottom eye.
tbGlow = a.createNode("fr.inria.built-in.VRGlow")
tbGlow.connectInput(0, rTbMid)
setp(tbGlow, "size", 25.0)
setp(tbGlow, "threshold", 0.5)
setp(tbGlow, "gain", 1.0)
setp(tbGlow, "mix", 1.0)
setp(tbGlow, "stereoMode", 1)
render(raw_writer(tbGlow, "stereo_tb_glow"), "stereo_tb_glow")

# 8e. ChromaticAberration VR Top-Bottom: top eye only; displacement must not
#     pull the band across the eye boundary into the bottom eye.
tbCa = a.createNode("fr.inria.built-in.VRChromaticAberration")
tbCa.connectInput(0, rTbMid)
setp(tbCa, "aberration", 12.0)
setp(tbCa, "latitudeComp", True)
setp(tbCa, "mix", 1.0)
setp(tbCa, "stereoMode", 1)
render(raw_writer(tbCa, "stereo_tb_ca"), "stereo_tb_ca")

# 8f. DepthBlur VR Top-Bottom: depth input far in the top eye, near in the
#     bottom eye; the bottom eye (black source) must stay black.
rTbDepth = reader("stereo_tb_depth.png")
tbDblur = a.createNode("fr.inria.built-in.VRDepthBlur")
tbDblur.connectInput(0, rTbMid)
tbDblur.connectInput(1, rTbDepth)
setp(tbDblur, "depthSource", 1)  # Depth input
setp(tbDblur, "size", 25.0)
setp(tbDblur, "focus", 0.0)
setp(tbDblur, "range", 1.0)
setp(tbDblur, "mix", 1.0)
setp(tbDblur, "stereoMode", 1)
render(raw_writer(tbDblur, "stereo_tb_depthblur"), "stereo_tb_depthblur")

# 8g. LightWrap VR Top-Bottom: transparent fg, white bg in the top eye only;
#     the wrap light must not leak into the bottom eye.
rTbFg = reader("stereo_tb_fg.png")
rTbBg = reader("stereo_tb_bg.png")
tbLw = a.createNode("fr.inria.built-in.VRLightWrap")
tbLw.connectInput(0, rTbFg)
tbLw.connectInput(1, rTbBg)
setp(tbLw, "wrapAmount", 1.0)
setp(tbLw, "wrapSize", 25.0)
setp(tbLw, "edgeSoftness", 0.0)
setp(tbLw, "mix", 1.0)
setp(tbLw, "stereoMode", 1)
render(raw_writer(tbLw, "stereo_tb_lightwrap"), "stereo_tb_lightwrap")

for name, w in renders:
    log("render", name)
    a.render(w, 1, 1)

log("DONE_OK")
sys.stdout.flush()
os._exit(0)