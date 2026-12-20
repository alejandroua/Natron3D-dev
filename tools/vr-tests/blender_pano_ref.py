"""Render the pano_camera_check.py marker cases in Blender (Cycles) as an
end-to-end parity reference for the Natron panoramic camera.

Usage:
    blender --background --factory-startup --python blender_pano_ref.py -- <outdir>

Writes pano_<case>.exr (512x256, 16f) for the same cases the Natron test
renders (projection cases + multiview spherical stereo left/right views);
run_blender_pano_crosscheck.sh converts them to PFM with oiiotool and asserts
them with the SAME expected-value table (pano_camera_analyze.py) the Natron
outputs are checked against. Blender treats the stereo convergence mode "Toe"
like "Off-Axis" (Cycles only special-cases Parallel as convergence_distance
infinity).
"""
import math
import os
import sys

import bpy

argv = sys.argv
OUT = argv[argv.index("--") + 1] if "--" in argv else os.path.join(os.getcwd(), "pano_blender_out")
if not os.path.isdir(OUT):
    os.makedirs(OUT)

DIST = 10.0
bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene
scene.render.engine = 'CYCLES'
scene.cycles.device = 'CPU'
scene.cycles.samples = 8
try:
    scene.cycles.use_denoising = False
except Exception:
    pass
scene.render.resolution_x = 512
scene.render.resolution_y = 256
scene.render.resolution_percentage = 100
scene.render.film_transparent = False
scene.render.image_settings.file_format = 'OPEN_EXR'
scene.render.image_settings.color_mode = 'RGB'
scene.render.image_settings.color_depth = '16'
scene.world = None

mat = bpy.data.materials.new("MarkerEmit")
mat.use_nodes = True
bsdf = [n for n in mat.node_tree.nodes if n.type == 'BSDF_PRINCIPLED'][0]
bsdf.inputs['Base Color'].default_value = (0.0, 0.0, 0.0, 1.0)
bsdf.inputs['Roughness'].default_value = 1.0
bsdf.inputs['Emission Color'].default_value = (1.0, 1.0, 1.0, 1.0)
bsdf.inputs['Emission Strength'].default_value = 40.0


def make_sphere(name):
    bpy.ops.mesh.primitive_uv_sphere_add(radius=0.8, location=(0.0, 0.0, 0.0))
    ob = bpy.context.active_object
    ob.name = name
    ob.data.materials.append(mat)
    return ob


front = make_sphere("front")
right = make_sphere("right")
up = make_sphere("up")
extra = make_sphere("extra")

cam_data = bpy.data.cameras.new("PanoCam")
cam_obj = bpy.data.objects.new("PanoCam", cam_data)
scene.collection.objects.link(cam_obj)
scene.camera = cam_obj
cam_obj.location = (0.0, 0.0, 0.0)
cam_data.clip_start = 0.1
cam_data.clip_end = 10000.0  # same far clip as Camera3D's default


def park(ob):
    # 50000 units straight behind: beyond the far clip, never visible.
    ob.location = (0.0, 0.0, 50000.0)


def place_dir(ob, dx, dy, dz, dist=DIST):
    L = math.sqrt(dx * dx + dy * dy + dz * dz)
    ob.location = (dist * dx / L, dist * dy / L, dist * dz / L)


def place(ob, az_deg, elev_deg):
    az = math.radians(az_deg)
    el = math.radians(elev_deg)
    place_dir(ob, math.sin(az) * math.cos(el), math.sin(el), -math.cos(az) * math.cos(el))


def reset_cam():
    cam_obj.rotation_euler = (0.0, 0.0, 0.0)
    cd = cam_data
    cd.type = 'PANO'
    cd.sensor_fit = 'AUTO'
    cd.sensor_width = 24.576
    cd.sensor_height = 18.672
    cd.panorama_type = 'EQUIRECTANGULAR'
    cd.fisheye_fov = math.pi
    cd.fisheye_lens = 10.5
    cd.latitude_min = -math.pi / 2.0
    cd.latitude_max = math.pi / 2.0
    cd.longitude_min = -math.pi
    cd.longitude_max = math.pi
    for i in range(5):
        setattr(cd, "fisheye_polynomial_k%d" % i, 0.0)
    cd.central_cylindrical_range_u_min = -math.pi
    cd.central_cylindrical_range_u_max = math.pi
    cd.central_cylindrical_range_v_min = -1.0
    cd.central_cylindrical_range_v_max = 1.0
    cd.central_cylindrical_radius = 1.0


def render(name):
    scene.render.filepath = os.path.join(OUT, "pano_" + name + ".exr")
    bpy.ops.render.render(write_still=True)
    print("BPANO rendered pano_" + name)
    sys.stdout.flush()


# 1) Equirectangular defaults
reset_cam()
place(front, 0, 0)
place(right, 45, 0)
place(up, 0, 45)
park(extra)
render("equirect")

# 2) Equirectangular yaw rotateY = 90 (same axes as Natron rotateY 90)
reset_cam()
cam_obj.rotation_euler = (0.0, math.radians(90.0), 0.0)
place_dir(front, -1, 0, 0)
place_dir(right, 0, 0, -1)
place_dir(up, -1, 1, 0)
park(extra)
render("equirect_yaw90")

# 3) Equirectangular sub-range: lon [-90,90], lat [-45,90]
reset_cam()
cam_data.longitude_min = math.radians(-90.0)
cam_data.longitude_max = math.radians(90.0)
cam_data.latitude_min = math.radians(-45.0)
cam_data.latitude_max = math.radians(90.0)
place(front, 0, 0)
place(right, 45, 0)
place(up, 0, 45)
place(extra, 180, 0)
render("equirect_sub")

# 4) Fisheye equidistant fov 180
reset_cam()
cam_data.panorama_type = 'FISHEYE_EQUIDISTANT'
cam_data.fisheye_fov = math.pi
place(front, 0, 0)
place(right, 45, 0)
place(up, 0, 45)
park(extra)
render("fisheye_equidistant")

# 5) Fisheye equisolid, auto (horizontal) sensor fit, sensor_width 24.576
reset_cam()
cam_data.panorama_type = 'FISHEYE_EQUISOLID'
cam_data.fisheye_fov = math.pi
cam_data.fisheye_lens = 10.5
cam_data.sensor_fit = 'AUTO'
cam_data.sensor_width = 24.576
place(front, 0, 0)
place(right, 45, 0)
place(up, 0, 20)
park(extra)
render("fisheye_equisolid")

# 6) Fisheye equisolid, vertical sensor fit, sensor_height 16
reset_cam()
cam_data.panorama_type = 'FISHEYE_EQUISOLID'
cam_data.fisheye_fov = math.pi
cam_data.fisheye_lens = 10.5
cam_data.sensor_fit = 'VERTICAL'
cam_data.sensor_height = 16.0
place(front, 0, 0)
place(right, 45, 0)
place(up, 0, 20)
park(extra)
render("fisheye_equisolid_vfit")

# 7) Fisheye lens polynomial K1 = -pi/24.576
reset_cam()
cam_data.panorama_type = 'FISHEYE_LENS_POLYNOMIAL'
cam_data.fisheye_fov = math.pi
cam_data.fisheye_polynomial_k1 = -math.pi / 24.576
place(front, 0, 0)
place(right, 45, 0)
place(up, 0, 22.5)
park(extra)
render("fisheye_poly_k1")

# 8) Polynomial K2 / K3 / K4 alone
for order in (2, 3, 4):
    reset_cam()
    cam_data.panorama_type = 'FISHEYE_LENS_POLYNOMIAL'
    cam_data.fisheye_fov = math.pi
    r0 = 0.25 * 24.576
    setattr(cam_data, "fisheye_polynomial_k%d" % order, -(math.pi / 4.0) / (r0 ** order))
    place(front, 0, 0)
    place(right, 45, 0)
    park(up)
    park(extra)
    render("fisheye_poly_k%d" % order)

# 9) Mirror ball
reset_cam()
cam_data.panorama_type = 'MIRRORBALL'
place(front, 0, 0)
place(right, 90, 0)
place(up, 0, 90)
park(extra)
render("mirrorball")

# 10) Central cylindrical U [-45,45] deg, V [-0.5, 1.5]
reset_cam()
cam_data.panorama_type = 'CENTRAL_CYLINDRICAL'
cam_data.central_cylindrical_range_u_min = math.radians(-45.0)
cam_data.central_cylindrical_range_u_max = math.radians(45.0)
cam_data.central_cylindrical_range_v_min = -0.5
cam_data.central_cylindrical_range_v_max = 1.5
place(front, 0, 0)
place(right, 22.5, 0)
place(up, 0, 30)
park(extra)
render("central_cylindrical")

# 11) Central cylindrical with Radius 2 (Cycles V range = V Min/Max / radius)
reset_cam()
cam_data.panorama_type = 'CENTRAL_CYLINDRICAL'
cam_data.central_cylindrical_range_u_min = math.radians(-45.0)
cam_data.central_cylindrical_range_u_max = math.radians(45.0)
cam_data.central_cylindrical_range_v_min = -0.5
cam_data.central_cylindrical_range_v_max = 1.5
cam_data.central_cylindrical_radius = 2.0
place(front, 0, 0)
place(right, 22.5, 0)
place(up, 0, 30)
park(extra)
render("central_cylindrical_radius")

# ---- Spherical stereo (multiview left / right eyes) -------------------------
# Blender drives spherical stereo from the scene's multiview views: enabling
# Stereoscopy (use_multiview) writes one _L / _R file per view; the camera's
# stereo data supplies interocular / convergence (OFFAXIS converges at the
# distance; PARALLEL means no convergence, like the Natron convergence mode).
# Same expected positions as the Natron stereo knobs (left/right far,
# left converged, left parallel).
reset_cam()
scene.render.use_multiview = True
scene.render.image_settings.views_format = 'INDIVIDUAL'
cam_data.stereo.use_spherical_stereo = True
cam_data.stereo.convergence_mode = 'OFFAXIS'
cam_data.stereo.interocular_distance = 0.5
place(front, 0, 0)
park(right)
park(up)
park(extra)

# far convergence (near-parallel): left eye +2 px, right eye -2 px
cam_data.stereo.convergence_distance = 1000.0
render("stereo_far")
os.replace(os.path.join(OUT, "pano_stereo_far_L.exr"), os.path.join(OUT, "pano_stereo_left_far.exr"))
os.replace(os.path.join(OUT, "pano_stereo_far_R.exr"), os.path.join(OUT, "pano_stereo_right_far.exr"))
# converged at the marker distance: both eyes centred
cam_data.stereo.convergence_distance = 10.0
render("stereo_conv")
os.replace(os.path.join(OUT, "pano_stereo_conv_L.exr"), os.path.join(OUT, "pano_stereo_left_converged.exr"))
os.remove(os.path.join(OUT, "pano_stereo_conv_R.exr"))
# parallel convergence: no convergence (same as far)
cam_data.stereo.convergence_mode = 'PARALLEL'
render("stereo_par")
os.replace(os.path.join(OUT, "pano_stereo_par_L.exr"), os.path.join(OUT, "pano_stereo_left_parallel.exr"))
os.remove(os.path.join(OUT, "pano_stereo_par_R.exr"))

print("BPANO DONE_OK")
sys.stdout.flush()
