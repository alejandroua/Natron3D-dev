"""Assert the panoramic camera marker renders produced by pano_camera_check.py.

Usage: python pano_camera_analyze.py <dir with pano_*.pfm>   (PFMs made by
run_pano_camera_check.sh via oiiotool from the 512x256 EXR data window; pure
stdlib: PFM parse + connected-component centroids).
"""
import math
import os
import struct
import sys

W, H = 512, 256
TOL_PX = 2.0
THRESH = 0.5
H_APERTURE = 24.576
LENS = 10.5
DIST = 10.0


def equirect_uv(az_deg, elev_deg, lon_min=-180.0, lon_max=180.0,
                lat_min=-90.0, lat_max=90.0):
    # Cycles kernel/camera/projection.h: phi = range.x*u + range.y, theta =
    # range.z*v + range.w with range = (lon_min-lon_max, -lon_min,
    # lat_min-lat_max, -lat_min+90). phi = atan2(local.y, local.x) = -az
    # (camera right is local -Y); theta = 90 - elev.
    phi = math.radians(-az_deg)
    theta = math.radians(90.0 - elev_deg)
    r = (math.radians(lon_min) - math.radians(lon_max),
         -math.radians(lon_min),
         math.radians(lat_min) - math.radians(lat_max),
         -math.radians(lat_min) + math.pi / 2.0)
    return ((phi - r[1]) / r[0], (theta - r[3]) / r[2])


def equidistant_uv(az_deg, elev_deg, fov_deg=180.0):
    theta = math.radians(max(abs(az_deg), abs(elev_deg)))
    off = theta / math.radians(fov_deg)
    if az_deg != 0.0:
        return (0.5 + off, 0.5)
    if elev_deg != 0.0:
        return (0.5, 0.5 + off)
    return (0.5, 0.5)


def equisolid_uv(az_deg, elev_deg, sensor_w, sensor_h, fov_deg=180.0):
    theta = math.radians(max(abs(az_deg), abs(elev_deg)))
    r = 2.0 * LENS * math.sin(theta * 0.5)  # mm
    if az_deg != 0.0:
        return (0.5 + r / sensor_w, 0.5)
    if elev_deg != 0.0:
        return (0.5, 0.5 + r / sensor_h)
    return (0.5, 0.5)


def poly_uv(az_deg, elev_deg, coeffs, sensor_w, sensor_h):
    # solve theta = -(k0 + k1 r + ... + k4 r^4), theta = |angle|; r is the
    # image-plane radius in mm: (u-0.5)*sensor_w / (v-0.5)*sensor_h
    theta = math.radians(max(abs(az_deg), abs(elev_deg)))
    if theta == 0.0:
        return (0.5, 0.5)
    if az_deg != 0.0:
        dim, horizontal = sensor_w, True
    else:
        dim, horizontal = sensor_h, False

    def f(r):
        return -(coeffs[0] + coeffs[1] * r + coeffs[2] * r ** 2 +
                 coeffs[3] * r ** 3 + coeffs[4] * r ** 4) - theta

    lo, hi = 0.0, 200.0
    for _ in range(200):
        mid = 0.5 * (lo + hi)
        if f(mid) > 0.0:
            hi = mid
        else:
            lo = mid
    r = 0.5 * (lo + hi)
    if horizontal:
        return (0.5 + r / dim, 0.5)
    return (0.5, 0.5 + r / dim)


def stereo_u(interocular, convergence, left, dist=DIST):
    # Spherical stereo for an equirect marker straight ahead at distance dist:
    # left eye ray angle alpha = (inter/2)*(1/convergence - 1/dist) in the local
    # panorama frame; equirect u = 0.5 - alpha/(2*pi) (right eye: mirrored).
    alpha = 0.5 * interocular * (1.0 / convergence - 1.0 / dist)
    return 0.5 - alpha / (2.0 * math.pi) if left else 0.5 + alpha / (2.0 * math.pi)


def stereo_parallel_u(interocular, left, dist=DIST):
    # Parallel convergence (Cycles convergence_distance = FLT_MAX): ray
    # direction untouched, original eye offset only: alpha = atan((inter/2)/dist).
    alpha = math.atan2(0.5 * interocular, dist)
    return 0.5 + alpha / (2.0 * math.pi) if left else 0.5 - alpha / (2.0 * math.pi)


def mirrorball_val():
    return 0.5 * (1.0 + 1.0 / math.sqrt(2.0))


def central_cyl_uv(az_deg, elev_deg, u_min=-180.0, u_max=180.0,
                   v_min=-1.0, v_max=1.0, radius=1.0):
    # kernel: theta = mix(-u_min, -u_max, u), z = mix(v_min, v_max, v);
    # theta = atan2(local.y, local.x) = -az; z = tan(elev) (dir = (cos,sin,z)).
    # Blender's central_cylindrical_radius divides the V range (v_min/radius).
    theta = math.radians(-az_deg)
    u = (theta - (-math.radians(u_min))) / (-math.radians(u_max) + math.radians(u_min))
    z = math.tan(math.radians(elev_deg))
    vmin = v_min / radius
    vmax = v_max / radius
    v = (z - vmin) / (vmax - vmin)
    return (u, v)


TH = math.pi / 4.0
R45 = 2.0 * LENS * math.sin(TH * 0.5)
R20 = 2.0 * LENS * math.sin(math.radians(20.0) * 0.5)
SH_H = H_APERTURE * H / W  # auto/horizontal sensor fit: 12.288 mm
K1_EQ = -math.pi / H_APERTURE

CASES = {
    "pano_equirect": [
        equirect_uv(0, 0),
        equirect_uv(45, 0),
        equirect_uv(0, 45),
    ],
    "pano_equirect_yaw90": [
        (0.5, 0.5),
        (0.75, 0.5),
        (0.5, 0.75),
    ],
    "pano_equirect_sub": [
        equirect_uv(0, 0, -90, 90, -45, 90),
        equirect_uv(45, 0, -90, 90, -45, 90),
        equirect_uv(0, 45, -90, 90, -45, 90),
    ],
    "pano_fisheye_equidistant": [
        (0.5, 0.5),
        equidistant_uv(45, 0),
        equidistant_uv(0, 45),
    ],
    "pano_fisheye_equisolid": [
        (0.5, 0.5),
        equisolid_uv(45, 0, H_APERTURE, SH_H),
        equisolid_uv(0, 20, H_APERTURE, SH_H),
    ],
    "pano_fisheye_equisolid_vfit": [
        (0.5, 0.5),
        equisolid_uv(45, 0, 16.0 * W / H, 16.0),  # vertical fit, vAperture 16 mm
        equisolid_uv(0, 20, 16.0 * W / H, 16.0),
    ],
    "pano_fisheye_poly_k1": [
        (0.5, 0.5),
        poly_uv(45, 0, [0, K1_EQ, 0, 0, 0], H_APERTURE, SH_H),
        poly_uv(0, 22.5, [0, K1_EQ, 0, 0, 0], H_APERTURE, SH_H),
    ],
    "pano_fisheye_poly_k2": [
        (0.5, 0.5),
        poly_uv(45, 0, [0, 0, -TH / 6.144 ** 2, 0, 0], H_APERTURE, SH_H),
    ],
    "pano_fisheye_poly_k3": [
        (0.5, 0.5),
        poly_uv(45, 0, [0, 0, 0, -TH / 6.144 ** 3, 0], H_APERTURE, SH_H),
    ],
    "pano_fisheye_poly_k4": [
        (0.5, 0.5),
        poly_uv(45, 0, [0, 0, 0, 0, -TH / 6.144 ** 4], H_APERTURE, SH_H),
    ],
    "pano_mirrorball": [
        (0.5, 0.5),
        (mirrorball_val(), 0.5),
        (0.5, mirrorball_val()),
    ],
    "pano_central_cylindrical": [
        central_cyl_uv(0, 0, -45, 45, -0.5, 1.5),
        central_cyl_uv(22.5, 0, -45, 45, -0.5, 1.5),
        central_cyl_uv(0, 30, -45, 45, -0.5, 1.5),
    ],
    "pano_central_cylindrical_radius": [
        central_cyl_uv(0, 0, -45, 45, -0.5, 1.5, 2.0),
        central_cyl_uv(22.5, 0, -45, 45, -0.5, 1.5, 2.0),
        central_cyl_uv(0, 30, -45, 45, -0.5, 1.5, 2.0),
    ],
}

# Spherical stereo: Natron exposes it as Camera3D stereo knobs; Blender drives it
# from the scene multiview views (blender_pano_ref.py writes the same case names
# for the left / right views). --no-stereo skips these cases.
STEREO_CASES = {
    "pano_stereo_left_far": [(stereo_u(0.5, 1000.0, True), 0.5)],
    "pano_stereo_right_far": [(stereo_u(0.5, 1000.0, False), 0.5)],
    "pano_stereo_left_converged": [(stereo_u(0.5, 10.0, True), 0.5)],
    "pano_stereo_left_parallel": [(stereo_parallel_u(0.5, True), 0.5)],
}


def read_pfm(path):
    with open(path, "rb") as f:
        data = f.read()
    nl1 = data.index(b"\n")
    nl2 = data.index(b"\n", nl1 + 1)
    w, h = map(int, data[nl1 + 1:nl2].split())
    nl3 = data.index(b"\n", nl2 + 1)
    scale = float(data[nl2 + 1:nl3])
    off = nl3 + 1
    n = w * h * 3
    fmt = "<%df" if scale < 0 else ">%df"
    vals = struct.unpack_from(fmt % n, data, off)
    return w, h, vals


def blobs_in_data_window(path):
    """Bright-pixel connected components in the bottom-left W x H data window."""
    fw, fh, vals = read_pfm(path)
    if fw < W or fh < H:
        raise RuntimeError("pfm %dx%d smaller than %dx%d" % (fw, fh, W, H))
    hot = set()
    for y in range(H):
        base = y * fw * 3
        for x in range(W):
            if vals[base + x * 3] > THRESH:
                hot.add((x, y))
    blobs = []
    while hot:
        seed = hot.pop()
        st = [seed]
        comp = []
        while st:
            cx, cy = st.pop()
            comp.append((cx, cy))
            for dx in range(-2, 3):
                for dy in range(-2, 3):
                    nb = (cx + dx, cy + dy)
                    if nb in hot:
                        hot.remove(nb)
                        st.append(nb)
        n = len(comp)
        blobs.append((sum(p[0] for p in comp) / n, sum(p[1] for p in comp) / n, n))
    return sorted(blobs, key=lambda b: -b[2])


def main():
    no_stereo = "--no-stereo" in sys.argv
    pos = [a for a in sys.argv[1:] if not a.startswith("--")]
    out_dir = pos[0] if pos else "."
    cases = dict(CASES)
    if not no_stereo:
        cases.update(STEREO_CASES)
    fail = 0
    for name, expected in cases.items():
        path = os.path.join(out_dir, name + ".pfm")
        if not os.path.isfile(path):
            print("  FAIL %s: missing %s" % (name, path))
            fail = 1
            continue
        try:
            blobs = blobs_in_data_window(path)
        except Exception as e:
            print("  FAIL %s: %s" % (name, e))
            fail = 1
            continue
        exp_px = [(u * W - 0.5, v * H - 0.5) for (u, v) in expected]
        used = [False] * len(blobs)
        ok = True
        detail = []
        for (ex, ey) in exp_px:
            best = -1
            best_d = 1e9
            for i, (bx, by, _n) in enumerate(blobs):
                if used[i]:
                    continue
                d = math.hypot(bx - ex, by - ey)
                if d < best_d:
                    best_d = d
                    best = i
            if best < 0 or best_d > TOL_PX:
                ok = False
                detail.append("no blob near px(%.1f,%.1f) (nearest %.1f)" %
                              (ex, ey, best_d))
            else:
                used[best] = True
                detail.append("px(%.1f,%.1f) d=%.2f" %
                              (blobs[best][0], blobs[best][1], best_d))
        extra = [b for i, b in enumerate(blobs) if not used[i]]
        if extra:
            ok = False
            detail.append("extra bright blob(s): " +
                          ", ".join("px(%.0f,%.0f,n=%d)" % b for b in extra))
        if ok:
            print("  OK   %s: %s" % (name, "; ".join(detail)))
        else:
            print("  FAIL %s: %s" % (name, "; ".join(detail)))
            fail = 1
    return 1 if fail else 0


if __name__ == "__main__":
    sys.exit(main())
