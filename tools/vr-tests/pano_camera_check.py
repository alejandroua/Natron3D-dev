"""Headless check of the Camera3D panoramic (VR) projection -> CyclesRender.

Run (from an MSYS2 shell with the staged or build renderer):
    VR_TEST_DIR=<this folder> NatronRenderer -t pano_camera_check.py

Builds a small scene of emissive marker spheres around a Camera3D
(projectionType=panoramic) feeding a CyclesRender and writes one 512x256 16f
EXR per case into <VR_TEST_DIR>/out/pano_<case>.exr.  The camera is at the
Camera3D default position (0,0,5); markers sit 10 units away along known
directions, so every projection formula gives an exact expected image
position.  run_pano_camera_check.sh converts the EXRs to PFM with oiiotool and
pano_camera_analyze.py asserts the marker centroids.
"""
import math
import os
import sys

HERE = os.environ.get("VR_TEST_DIR")
if not HERE:
    print("PANO VR_TEST_DIR not set")
    sys.stdout.flush()
    os._exit(2)
OUT = HERE + "/out"
if not os.path.isdir(OUT):
    os.makedirs(OUT)

a = app
DIST = 10.0
CAM = (0.0, 0.0, 5.0)  # Camera3D default translateZ
W, H = 512, 256


def log(*m):
    print("PANO", *m)
    sys.stdout.flush()


def setp(node, name, value, dim=None):
    p = node.getParam(name)
    if p is None:
        log("NOPARAM", node.getScriptName(), name)
        return
    if dim is None:
        p.setValue(value)
    else:
        p.setValue(value, dim)


def sphere():
    s = a.createNode("fr.inria.built-in.Sphere3D")
    setp(s, "radius", 0.8)
    m = a.createNode("fr.inria.built-in.Material3D")
    for c in range(3):
        setp(m, "baseColor", 0.0, c)
        setp(m, "emissionColor", 1.0, c)
    setp(m, "roughness", 1.0)
    setp(m, "emissionStrength", 40.0)
    s.connectInput(1, m)
    return s


scene = a.createNode("fr.inria.built-in.Scene3D")
front = sphere()
right = sphere()
up = sphere()
extra = sphere()
for i, s in enumerate((front, right, up, extra)):
    scene.connectInput(i, s)

cam = a.createNode("fr.inria.built-in.Camera3D")
setp(cam, "projectionType", 2)  # panoramic

cyc = a.createNode("fr.inria.built-in.CyclesRender")
setp(cyc, "outputWidth", W)
setp(cyc, "outputHeight", H)
setp(cyc, "previewMode", False)
setp(cyc, "samples", 8)
cyc.connectInput(1, scene)
cyc.connectInput(2, cam)


def park(node):
    # 50000 units straight behind the camera: beyond the 10000 far clip and
    # sub-sub-pixel, so the marker never shows in an assertion window (not even
    # as a single-pixel seam / mirrorball-rim hit).
    setp(node, "translateX", CAM[0])
    setp(node, "translateY", CAM[1])
    setp(node, "translateZ", CAM[2] + 50000.0)


def place_dir(node, dx, dy, dz, dist=DIST):
    L = math.sqrt(dx * dx + dy * dy + dz * dz)
    setp(node, "translateX", CAM[0] + dist * dx / L)
    setp(node, "translateY", CAM[1] + dist * dy / L)
    setp(node, "translateZ", CAM[2] + dist * dz / L)


def place(node, az_deg, elev_deg):
    """Place at DIST along az (positive = camera right) / elev (positive = up)
    in the unrotated camera frame (Natron: forward -Z, right +X, up +Y)."""
    az = math.radians(az_deg)
    el = math.radians(elev_deg)
    place_dir(node, math.sin(az) * math.cos(el), math.sin(el), -math.cos(az) * math.cos(el))


def reset_cam():
    setp(cam, "rotateY", 0.0)
    setp(cam, "panoramaType", 0)
    setp(cam, "panoramaFov", 180.0)
    setp(cam, "panoramaLens", 10.5)
    setp(cam, "panoramaLatitudeMin", -90.0)
    setp(cam, "panoramaLatitudeMax", 90.0)
    setp(cam, "panoramaLongitudeMin", -180.0)
    setp(cam, "panoramaLongitudeMax", 180.0)
    for i in range(5):
        setp(cam, "panoramaK%d" % i, 0.0)
    setp(cam, "panoramaCylUMin", -180.0)
    setp(cam, "panoramaCylUMax", 180.0)
    setp(cam, "panoramaCylVMin", -1.0)
    setp(cam, "panoramaCylVMax", 1.0)
    setp(cam, "panoramaCylRadius", 1.0)
    setp(cam, "panoramaStereoEye", 0)
    setp(cam, "panoramaInterocular", 0.065)
    setp(cam, "panoramaConvergence", 1.95)
    setp(cam, "panoramaConvergenceMode", 0)
    setp(cam, "panoramaPoleMerge", False)
    setp(cam, "panoramaPoleMergeFrom", 60.0)
    setp(cam, "panoramaPoleMergeTo", 75.0)
    setp(cam, "hAperture", 24.576)
    setp(cam, "vAperture", 18.672)
    setp(cam, "sensorFit", 0)


def render(name):
    w = a.createWriter(OUT + "/pano_" + name + ".exr")
    w.connectInput(0, cyc)
    w.getParam("bitDepth").set("16f")
    try:
        w.getParam("ocioOutputSpaceIndex").set("linear")
    except Exception:
        pass
    a.render(w, 1, 1)
    log("rendered pano_" + name)


# --- Equirectangular, defaults, unrotated -> frame orientation
reset_cam()
place(front, 0, 0)       # straight ahead          -> (0.5, 0.5)
place(right, 45, 0)      # 45 deg right            -> (0.625, 0.5)
place(up, 0, 45)         # 45 deg up               -> (0.5, 0.75)
park(extra)
render("equirect")

# --- Equirectangular, camera yawed rotateY=90: forward -X, right -Z, up +Y
reset_cam()
setp(cam, "rotateY", 90.0)
place_dir(front, -1, 0, 0)               # ahead            -> centre
place_dir(right, 0, 0, -1)               # 90 deg right     -> (0.75, 0.5)
place_dir(up, -1, 1, 0)                  # 45 deg up, ahead -> (0.5, 0.75)
park(extra)
render("equirect_yaw90")

# --- Equirectangular sub-range: longitude [-90,90], latitude [-45,90]
reset_cam()
setp(cam, "panoramaLongitudeMin", -90.0)
setp(cam, "panoramaLongitudeMax", 90.0)
setp(cam, "panoramaLatitudeMin", -45.0)
setp(cam, "panoramaLatitudeMax", 90.0)
place(front, 0, 0)       # -> (0.5, 1/3)
place(right, 45, 0)      # -> (0.75, 1/3)
place(up, 0, 45)         # -> (0.5, 2/3)
place(extra, 180, 0)     # straight behind: outside the longitude range -> invisible
render("equirect_sub")

# --- Fisheye equidistant, fov 180
reset_cam()
setp(cam, "panoramaType", 3)
place(front, 0, 0)       # -> (0.5, 0.5)
place(right, 45, 0)      # -> (0.75, 0.5)
place(up, 0, 45)         # -> (0.5, 0.75)
park(extra)
render("fisheye_equidistant")

# --- Fisheye equisolid, fov 180, lens 10.5, auto (horizontal) sensor fit
reset_cam()
setp(cam, "panoramaType", 4)
place(front, 0, 0)       # -> centre
place(right, 45, 0)      # r = 2*10.5*sin(22.5) mm -> u = 0.5 + r/24.576
place(up, 0, 20)         # r = 2*10.5*sin(10) mm  -> v = 0.5 + r/12.288
park(extra)
render("fisheye_equisolid")

# --- Fisheye equisolid, vertical sensor fit, vAperture 16 mm
reset_cam()
setp(cam, "panoramaType", 4)
setp(cam, "sensorFit", 2)
setp(cam, "vAperture", 16.0)
place(front, 0, 0)       # -> centre
place(right, 45, 0)      # sensor 32 x 16 mm -> u = 0.5 + r/32
place(up, 0, 20)         #                   -> v = 0.5 + r/16
park(extra)
render("fisheye_equisolid_vfit")

# --- Fisheye lens polynomial: K1 emulating equidistant along the horizontal
#     (k1 = -pi/24.576 mm^-1 -> theta = pi*(u-0.5)); vertically r is in mm of the
#     fitted sensor height (12.288 mm), so 22.5 deg lands at v = 0.5 + 3.072/12.288 = 0.75
reset_cam()
setp(cam, "panoramaType", 5)
setp(cam, "panoramaK1", -math.pi / 24.576)
place(front, 0, 0)
place(right, 45, 0)      # theta = -k1*r = pi*(u-0.5) -> u = 0.75
place(up, 0, 22.5)       # vertical r uses sensorheight 12.288 -> v = 0.75
park(extra)
render("fisheye_poly_k1")

# --- Fisheye lens polynomial: K2 / K3 / K4 alone (each tuned so a 45 deg ray lands
#     at r0 = 0.25*24.576 = 6.144 mm -> u = 0.75)
for order in (2, 3, 4):
    reset_cam()
    setp(cam, "panoramaType", 5)
    r0 = 0.25 * 24.576
    setp(cam, "panoramaK%d" % order, -(math.pi / 4.0) / (r0 ** order))
    place(front, 0, 0)
    place(right, 45, 0)
    park(up)
    park(extra)
    render("fisheye_poly_k%d" % order)

# --- Mirror ball: forward centre, +X (90 deg right) -> u=0.8536,
#     +Y (straight up) -> v=0.8536  (Blender's mirrorball camera frame)
reset_cam()
setp(cam, "panoramaType", 2)
place(front, 0, 0)
place(right, 90, 0)
place(up, 0, 90)
park(extra)
render("mirrorball")

# --- Central cylindrical: U [-45,45] deg, V [-0.5,1.5]
reset_cam()
setp(cam, "panoramaType", 6)
setp(cam, "panoramaCylUMin", -45.0)
setp(cam, "panoramaCylUMax", 45.0)
setp(cam, "panoramaCylVMin", -0.5)
setp(cam, "panoramaCylVMax", 1.5)
place(front, 0, 0)       # -> u=0.5, v=(0+0.5)/2 = 0.25
place(right, 22.5, 0)    # -> u=0.75, v=0.25
place(up, 0, 30)         # -> u=0.5, v=(tan30+0.5)/2 = 0.5387
park(extra)
render("central_cylindrical")

# --- Central cylindrical with Radius 2: the Cycles V range is V Min/Max / radius
#     ([-0.25, 0.75]) -> elev 30 (z = tan30) lands at v = z + 0.25 = 0.8274
reset_cam()
setp(cam, "panoramaType", 6)
setp(cam, "panoramaCylUMin", -45.0)
setp(cam, "panoramaCylUMax", 45.0)
setp(cam, "panoramaCylVMin", -0.5)
setp(cam, "panoramaCylVMax", 1.5)
setp(cam, "panoramaCylRadius", 2.0)
place(front, 0, 0)
place(right, 22.5, 0)
place(up, 0, 30)
park(extra)
render("central_cylindrical_radius")

# --- Spherical stereo: marker 10 units ahead (d = DIST), interocular 0.5 ---
# u(eye) = 0.5 -/+ (inter/2)*(1/convergence - 1/dist)/(2*pi)  (+ for left eye)
reset_cam()
place(front, 0, 0)
park(right)
park(up)
park(extra)
setp(cam, "panoramaInterocular", 0.5)
setp(cam, "panoramaConvergence", 1000.0)
setp(cam, "panoramaStereoEye", 1)        # left eye, ~parallel -> u = 0.5039
render("stereo_left_far")
setp(cam, "panoramaStereoEye", 2)        # right eye, ~parallel -> u = 0.4961
render("stereo_right_far")
setp(cam, "panoramaConvergence", 10.0)
setp(cam, "panoramaStereoEye", 1)        # converged at the marker distance -> centre
render("stereo_left_converged")
setp(cam, "panoramaConvergenceMode", 1)  # Parallel: no convergence -> same as ~parallel
render("stereo_left_parallel")

log("DONE_OK")
sys.stdout.flush()
os._exit(0)
