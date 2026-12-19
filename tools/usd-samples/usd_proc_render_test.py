# Cycles render test for procedural shader-network nodes (helper 0.29.0).
#
# Run inside Natron's headless interpreter:
#   Natron-install\Renderer\NatronRenderer.exe \
#       Natron\tools\usd-samples\usd_proc_render_test.py
#
# Builds four emission-only quads under %TEMP% (2x2 grid, UV 0..1):
#   top-left    MatProcChecker  checkers red/green (uvtiling 4x4)
#   top-right   MatProcRamp     ramplr red -> blue along U
#   bottom-left MatProcNoise    Combine(noise2d, fractal2d, cellnoise2d) -> RGB noise
#   bottom-right MatProcNoise3D Combine(worley2d distance, noise3d, fractal3d) -> RGB
# Also compares the two noise quads against the MaterialX reference port
# (matx_noise_ref.py): PARITY median/p90/within12 per quad.
# Prints "PROC PASS/FAIL" lines and "PROC RESULT DONE_OK" on success.

import os
import struct
import sys
import time
import zlib

for _a in sys.argv[1:]:
    if os.path.isfile(_a):
        sys.path.insert(0, os.path.dirname(os.path.abspath(_a)))
        break
import matx_noise_ref as mx

TMP = os.environ.get("TEMP") or os.environ.get("TMP") or r"C:\Windows\Temp"
OUTD = os.path.join(TMP, "natron_usd_proc_render")
FIXTURE = os.path.join(OUTD, "proc_render.usda")
FAILS = []


def emit(m):
    sys.stderr.write("PROC %s\n" % m)
    sys.stderr.flush()


def fail(m):
    FAILS.append(m)
    emit("FAIL %s" % m)


def read_png(path):
    data = open(path, "rb").read()
    pos = 8
    w = h = 0
    ctype = 6
    idat = b""
    while pos < len(data):
        ln = struct.unpack(">I", data[pos:pos + 4])[0]
        typ = data[pos + 4:pos + 8]
        chunk = data[pos + 8:pos + 8 + ln]
        if typ == b"IHDR":
            w, h, depth, ctype = struct.unpack(">IIBB", chunk[:10])
        elif typ == b"IDAT":
            idat += chunk
        pos += 12 + ln
    bpp = {0: 1, 2: 3, 6: 4}.get(ctype, 4)
    raw = zlib.decompress(idat)
    stride = w * bpp + 1
    rows = []
    prev = bytearray(w * bpp)
    for y in range(h):
        base = y * stride
        ft = raw[base]
        cur = bytearray(raw[base + 1:base + 1 + w * bpp])
        if ft == 1:
            for i in range(bpp, len(cur)):
                cur[i] = (cur[i] + cur[i - bpp]) & 255
        elif ft == 2:
            for i in range(len(cur)):
                cur[i] = (cur[i] + prev[i]) & 255
        elif ft == 3:
            for i in range(len(cur)):
                a = cur[i - bpp] if i >= bpp else 0
                cur[i] = (cur[i] + ((a + prev[i]) >> 1)) & 255
        elif ft == 4:
            for i in range(len(cur)):
                a = cur[i - bpp] if i >= bpp else 0
                b = prev[i]
                c = prev[i - bpp] if i >= bpp else 0
                pa = abs(b - c)
                pb = abs(a - c)
                pc = abs(a + b - 2 * c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                cur[i] = (cur[i] + pr) & 255
        prev = cur
        rows.append(cur)
    return w, h, bpp, rows


def quad_stats(path):
    w, h, bpp, rows = read_png(path)
    stats = []
    for reg in range(4):
        stats.append({
            "lit": 0, "red": 0, "green": 0, "blue": 0,
            "sum": [0, 0, 0], "luma_min": 1e9, "luma_max": -1e9,
            "luma_sum": 0.0, "luma_sq": 0.0, "colors": set(),
        })
    for y in range(h):
        row = rows[y]
        rowi = 0 if y < h // 2 else 2
        for x in range(w):
            i = x * bpp
            r, g, b = row[i], row[i + 1], row[i + 2]
            if r + g + b <= 40:
                continue
            regi = rowi + (0 if x < w // 2 else 1)
            s = stats[regi]
            s["lit"] += 1
            s["sum"][0] += r
            s["sum"][1] += g
            s["sum"][2] += b
            if r > 150 and g < 80 and b < 80:
                s["red"] += 1
            if g > 150 and r < 80 and b < 80:
                s["green"] += 1
            if b > 150 and r < 80 and g < 80:
                s["blue"] += 1
            luma = 0.2126 * r + 0.7152 * g + 0.0722 * b
            if luma < s["luma_min"]:
                s["luma_min"] = luma
            if luma > s["luma_max"]:
                s["luma_max"] = luma
            s["luma_sum"] += luma
            s["luma_sq"] += luma * luma
            s["colors"].add((r >> 4, g >> 4, b >> 4))
    out = []
    for s in stats:
        n = max(1, s["lit"])
        mean = (s["sum"][0] / n, s["sum"][1] / n, s["sum"][2] / n)
        var = max(0.0, s["luma_sq"] / n - (s["luma_sum"] / n) ** 2)
        out.append({
            "lit": s["lit"], "red": s["red"], "green": s["green"],
            "blue": s["blue"], "mean": mean, "std": var ** 0.5,
            "luma_min": s["luma_min"], "luma_max": s["luma_max"],
            "ncolors": len(s["colors"]),
        })
    return out


def quad_usda(name, cx, cy, mat):
    pts = [(-1, -1), (1, -1), (1, 1), (-1, 1)]
    pts_s = ", ".join("(%.3f, %.3f, 0)" % (cx + p[0], cy + p[1]) for p in pts)
    sts = ", ".join("(%.3f, %.3f)" % (0.0 if p[0] < 0 else 1.0,
                                      0.0 if p[1] < 0 else 1.0) for p in pts)
    return """
    def Mesh "%s"
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [%s]
        texCoord2f[] primvars:st = [%s] (
            interpolation = "vertex"
        )
        uniform token subdivisionScheme = "none"
        rel material:binding = </root/Looks/%s>
    }""" % (name, pts_s, sts, mat)


def surface_head(mat):
    return """
        def Material "%s"
        {
            token outputs:surface.connect = </root/Looks/%s/Surface.outputs:surface>
            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0, 0, 0)
                color3f inputs:emissiveColor.connect = </root/Looks/%s/EM.outputs:out>
                float inputs:roughness = 0.5
                token outputs:surface
            }""" % (mat, mat, mat)


def shader(name, node_id, inputs, out_type, out_name="out"):
    lines = ['            def Shader "%s"' % name, "            {",
             '                uniform token info:id = "%s"' % node_id]
    for iname, (vtype, val) in inputs.items():
        if isinstance(val, tuple) and len(val) == 2 and \
                val[0] in ("connect",):
            lines.append('                %s inputs:%s.connect = <%s>'
                         % (vtype, iname, val[1]))
        else:
            lines.append('                %s inputs:%s = %s'
                         % (vtype, iname, val))
    lines.append("                %s outputs:%s" % (out_type, out_name))
    lines.append("            }")
    return "\n".join(lines)


def mat_checker():
    mat = "MatProcChecker"
    nodes = [
        shader("ST", "ND_texcoord_vector2",
               {"index": ("int", "0")}, "float2"),
        shader("EM", "ND_checkerboard_color3", {
            "texcoord": ("float2", ("connect", "/root/Looks/%s/ST.outputs:out" % mat)),
            "color1": ("color3f", "(1, 0, 0)"),
            "color2": ("color3f", "(0, 1, 0)"),
            "uvtiling": ("float2", "(4, 4)"),
        }, "color3f"),
    ]
    return surface_head(mat) + "\n" + "\n".join(nodes) + "\n        }"


def mat_ramp():
    mat = "MatProcRamp"
    nodes = [
        shader("ST", "ND_texcoord_vector2",
               {"index": ("int", "0")}, "float2"),
        shader("EM", "ND_ramplr_color3", {
            "texcoord": ("float2", ("connect", "/root/Looks/%s/ST.outputs:out" % mat)),
            "valuel": ("color3f", "(1, 0, 0)"),
            "valuer": ("color3f", "(0, 0, 1)"),
        }, "color3f"),
    ]
    return surface_head(mat) + "\n" + "\n".join(nodes) + "\n        }"


def mat_noise():
    mat = "MatProcNoise"
    nodes = [
        shader("ST", "ND_texcoord_vector2",
               {"index": ("int", "0")}, "float2"),
        shader("P2", "ND_place2d_vector2", {
            "texcoord": ("float2", ("connect", "/root/Looks/%s/ST.outputs:out" % mat)),
            "scale": ("float2", "(6, 6)"),
            "offset": ("float2", "(0.13, 0.27)"),
        }, "float2"),
        shader("P2C", "ND_place2d_vector2", {
            "texcoord": ("float2", ("connect", "/root/Looks/%s/ST.outputs:out" % mat)),
            "scale": ("float2", "(7, 7)"),
        }, "float2"),
        shader("NOISE", "ND_noise2d_float", {
            "texcoord": ("float2", ("connect", "/root/Looks/%s/P2.outputs:out" % mat)),
            "amplitude": ("float", "0.5"),
            "pivot": ("float", "0.5"),
        }, "float"),
        shader("FRACT", "ND_fractal2d_float", {
            "texcoord": ("float2", ("connect", "/root/Looks/%s/P2C.outputs:out" % mat)),
            "amplitude": ("float", "0.5"),
            "pivot": ("float", "0.5"),
        }, "float"),
        shader("CELL", "ND_cellnoise2d_float", {
            "texcoord": ("float2", ("connect", "/root/Looks/%s/P2C.outputs:out" % mat)),
        }, "float"),
        shader("EM", "ND_combine3_color3", {
            "in1": ("float", ("connect", "/root/Looks/%s/NOISE.outputs:out" % mat)),
            "in2": ("float", ("connect", "/root/Looks/%s/FRACT.outputs:out" % mat)),
            "in3": ("float", ("connect", "/root/Looks/%s/CELL.outputs:out" % mat)),
        }, "color3f"),
    ]
    return surface_head(mat) + "\n" + "\n".join(nodes) + "\n        }"


def mat_noise3d():
    mat = "MatProcNoise3D"
    nodes = [
        shader("ST", "ND_texcoord_vector2",
               {"index": ("int", "0")}, "float2"),
        shader("P2", "ND_place2d_vector2", {
            "texcoord": ("float2", ("connect", "/root/Looks/%s/ST.outputs:out" % mat)),
            "scale": ("float2", "(6, 6)"),
        }, "float2"),
        shader("POS", "ND_position_vector3", {}, "vector3f"),
        shader("POS2", "ND_multiply_vector3", {
            "in1": ("vector3f", ("connect", "/root/Looks/%s/POS.outputs:out" % mat)),
            "in2": ("vector3f", "(2.5, 2.5, 2.5)"),
        }, "vector3f"),
        shader("WORLEY", "ND_worleynoise2d_float", {
            "texcoord": ("float2", ("connect", "/root/Looks/%s/P2.outputs:out" % mat)),
            "jitter": ("float", "0.8"),
        }, "float"),
        shader("N3", "ND_noise3d_float", {
            "position": ("vector3f", ("connect", "/root/Looks/%s/POS2.outputs:out" % mat)),
            "amplitude": ("float", "0.5"),
            "pivot": ("float", "0.5"),
        }, "float"),
        shader("F3", "ND_fractal3d_float", {
            "position": ("vector3f", ("connect", "/root/Looks/%s/POS2.outputs:out" % mat)),
            "amplitude": ("float", "0.5"),
            "pivot": ("float", "0.5"),
        }, "float"),
        shader("EM", "ND_combine3_color3", {
            "in1": ("float", ("connect", "/root/Looks/%s/WORLEY.outputs:out" % mat)),
            "in2": ("float", ("connect", "/root/Looks/%s/N3.outputs:out" % mat)),
            "in3": ("float", ("connect", "/root/Looks/%s/F3.outputs:out" % mat)),
        }, "color3f"),
    ]
    return surface_head(mat) + "\n" + "\n".join(nodes) + "\n        }"


def write_fixture():
    if not os.path.isdir(OUTD):
        os.makedirs(OUTD)
    looks = "\n".join([mat_checker(), mat_ramp(), mat_noise(),
                       mat_noise3d()])
    usda = """#usda 1.0
(
    defaultPrim = "root"
    metersPerUnit = 1
    upAxis = "Y"
)

def Xform "root"
{ %s
    def Camera "Cam"
    {
        double3 xformOp:translate = (0, 0, 14)
        uniform token[] xformOpOrder = ["xformOp:translate"]
        float focalLength = 35
        float horizontalAperture = 36
        float verticalAperture = 24
        float2 clippingRange = (0.5, 500)
        uniform token projection = "perspective"
    }

    def Scope "Looks"
    {%s
    }
}
""" % (quad_usda("QChecker", -2.4, 1.4, "MatProcChecker") +
       quad_usda("QRamp", 2.4, 1.4, "MatProcRamp") +
       quad_usda("QNoise", -2.4, -1.4, "MatProcNoise") +
       quad_usda("QNoise3D", 2.4, -1.4, "MatProcNoise3D"), looks)
    with open(FIXTURE, "w", encoding="utf-8") as f:
        f.write(usda)


def proc_parity_check(path):
    w, h, bpp, rows = read_png(path)
    half_w = 7.2
    half_h = 4.8
    quads = [("QNoise", -2.4, -1.4), ("QNoise3D", 2.4, -1.4)]
    for nm, cx, cy in quads:
        px0 = int(round(((cx - 1.0) / half_w + 1.0) / 2.0 * w))
        px1 = int(round(((cx + 1.0) / half_w + 1.0) / 2.0 * w))
        py0 = int(round((1.0 - (cy + 1.0) / half_h) / 2.0 * h))
        py1 = int(round((1.0 - (cy - 1.0) / half_h) / 2.0 * h))
        errs = []
        for py in range(py0 + 24, py1 - 24, 20):
            for px in range(px0 + 24, px1 - 24, 20):
                wx = ((px + 0.5) / w - 0.5) * 2.0 * half_w
                wy = (0.5 - (py + 0.5) / h) * 2.0 * half_h
                uu = (wx - (cx - 1.0)) / 2.0
                vv = (wy - (cy - 1.0)) / 2.0
                if nm == "QNoise":
                    r = mx.perlin2(uu * 6.0 + 0.13,
                                   vv * 6.0 + 0.27) * 0.5 + 0.5
                    g = mx.fractal2(uu * 7.0, vv * 7.0, 3, 2.0, 0.5) * 0.5
                    b = mx.cell_float2(uu * 7.0, vv * 7.0)
                else:
                    r = mx.worley2((uu * 6.0, vv * 6.0), 0.8, 0, 0)
                    g = mx.perlin3(wx * 2.5, wy * 2.5, 0.0) * 0.5 + 0.5
                    b = mx.fractal3(wx * 2.5, wy * 2.5, 0.0,
                                    3, 2.0, 0.5) * 0.5
                exp = (r, g, b)
                got = rows[py][px * bpp:px * bpp + 3]
                e = max(abs(got[k] - mx.srgb8(exp[k]))
                        for k in range(3))
                errs.append(e)
        errs.sort()
        med = errs[len(errs) // 2]
        p90 = errs[int(len(errs) * 0.9)]
        within = sum(1 for e in errs if e <= 12.0)
        emit("PARITY %s median=%.1f p90=%.1f within12=%d/%d"
             % (nm, med, p90, within, len(errs)))
        if med > 4.0 or within < int(len(errs) * 0.75):
            fail("%s parity mismatch: median=%.1f p90=%.1f "
                 "within12=%d/%d" % (nm, med, p90, within, len(errs)))


def main():
    emit("RESULT_BEGIN")
    try:
        write_fixture()
        geo = app.createNode("fr.inria.built-in.ReadGeo")
        geo.setScriptName("proc_geo")
        geo.getParam("filename").setValue(FIXTURE)
        t0 = time.time()
        info = ""
        while time.time() - t0 < 120.0:
            info = str(geo.getParam("info").get() or "")
            if "| USD" in info or "error" in info.lower():
                break
            time.sleep(0.25)
        if "| USD" not in info:
            fail("parse failed: %r" % info)
        geo.getParam("importCameras").trigger()
        time.sleep(1.0)
        cam = None
        scene = None
        for n in list(app.getChildren()):
            try:
                lbl = str(n.getLabel())
                if lbl == "Cam":
                    cam = n
                elif lbl.startswith("USD_Scene_"):
                    scene = n
            except Exception:
                pass
        if not cam or not scene:
            fail("nodes cam=%r scene=%r" % (cam is not None, scene is not None))
        else:
            scene.connectInput(1, geo)
            app.getProjectParam("frameRange").setValue(1, 0)
            app.getProjectParam("frameRange").setValue(1, 1)
            cyc = app.createNode("fr.inria.built-in.CyclesRender")
            cyc.getParam("samples").setValue(8)
            cyc.connectInput(1, scene)
            cyc.connectInput(2, cam)
            time.sleep(1.0)
            png = os.path.join(OUTD, "proc.png")
            if os.path.isfile(png):
                os.remove(png)
            w = app.createWriter(png)
            w.connectInput(0, cyc)
            app.render(w, 1, 1)
            for _ in range(600):
                if os.path.isfile(png) and os.path.getsize(png) > 2048:
                    time.sleep(1.0)
                    break
                time.sleep(0.2)
            if not os.path.isfile(png):
                fail("render produced no output")
            else:
                tl, tr, bl, br = quad_stats(png)
                emit("TL checker=%r" % (tl,))
                emit("TR ramp=%r" % (tr,))
                emit("BL noise=%r" % (bl,))
                emit("BR noise3d=%r" % (br,))

                def is_noise(s):
                    return (s["lit"] > 500 and s["ncolors"] > 25 and
                            s["std"] > 4.0 and
                            s["luma_max"] - s["luma_min"] > 40.0)

                if tl["lit"] < 500 or tl["red"] < 150 or tl["green"] < 150:
                    fail("checker quad missing red/green cells: %r" % tl)
                elif tl["blue"] > max(10, tl["red"] // 10):
                    fail("checker quad has unexpected blue pixels: %r" % tl)
                else:
                    emit("PASS checkerboard rendered red/green cells")
                if tr["lit"] < 500 or tr["red"] < 150 or tr["blue"] < 150:
                    fail("ramp quad missing red->blue gradient: %r" % tr)
                elif tr["green"] > max(10, tr["red"] // 10):
                    fail("ramp quad has unexpected green pixels: %r" % tr)
                else:
                    emit("PASS ramplr rendered red->blue gradient")
                if not is_noise(bl):
                    fail("2D noise quad is flat/empty: %r" % bl)
                else:
                    emit("PASS noise2d/fractal2d/cellnoise2d rendered varied RGB")
                if not is_noise(br):
                    fail("3D noise quad is flat/empty: %r" % br)
                else:
                    emit("PASS worley2d/noise3d/fractal3d rendered varied RGB")
                proc_parity_check(png)

    except Exception:
        import traceback
        fail("exception: %s" % traceback.format_exc().replace("\n", " "))

    emit("RESULT_END")
    if FAILS:
        emit("RESULT FAILED %d" % len(FAILS))
        try:
            sys.exit(1)
        except SystemExit:
            pass
    else:
        emit("RESULT DONE_OK")
        try:
            sys.exit(0)
        except SystemExit:
            pass


if __name__ == "__main__":
    main()
