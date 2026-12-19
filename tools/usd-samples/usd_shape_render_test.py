# Cycles render test for MaterialX shape-pattern nodes (helper 0.27.0).
#
# Run inside Natron's headless interpreter:
#   Natron-install\Renderer\NatronRenderer.exe \
#       Natron\tools\usd-samples\usd_shape_render_test.py
#
# Builds a 3x3 grid of emission-only quads under %TEMP% (UV 0..1, shape
# brightness over a dark 0.03 base):
#   top:    circle | cloverleaf | hexagon
#   middle: line   | grid       | crosshatch (staggered)
#   bottom: tiledcircles | tiledcloverleafs (staggered) | tiledhexagons (staggered)
# Checks each cell is lit with a plausible white-coverage fraction.
# Prints "SHP PASS/FAIL" lines and "SHP RESULT DONE_OK" on success.

import os
import struct
import sys
import time
import zlib

TMP = os.environ.get("TEMP") or os.environ.get("TMP") or r"C:\Windows\Temp"
OUTD = os.path.join(TMP, "natron_usd_shape_render")
FIXTURE = os.path.join(OUTD, "shape_render.usda")
FAILS = []


def emit(m):
    sys.stderr.write("SHP %s\n" % m)
    sys.stderr.flush()


def fail(m):
    FAILS.append(m)
    emit("FAIL %s" % m)


def quad_usda(name, cx, cy, mat):
    pts = [(-1, -1), (1, -1), (1, 1), (-1, 1)]
    half = 0.6
    pts_s = ", ".join("(%.3f, %.3f, 0)" % (cx + p[0] * half,
                                           cy + p[1] * half) for p in pts)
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


def shader(name, node_id, inputs, out_type, out_name="out"):
    lines = ['            def Shader "%s"' % name, "            {",
             '                uniform token info:id = "%s"' % node_id]
    for iname, (vtype, val) in inputs.items():
        if isinstance(val, tuple) and len(val) == 2 and \
                val[0] == "connect":
            lines.append('                %s inputs:%s.connect = <%s>'
                         % (vtype, iname, val[1]))
        else:
            lines.append('                %s inputs:%s = %s'
                         % (vtype, iname, val))
    lines.append("                %s outputs:%s" % (out_type, out_name))
    lines.append("            }")
    return "\n".join(lines)


def shape_material(name, node_id, params, color_shape):
    """Shape -> (combine3 if float) -> *0.92 + 0.03 -> emission."""
    m = "/root/Looks/%s" % name
    inputs = {"texcoord": ("float2", ("connect", m + "/ST.outputs:out"))}
    inputs.update(params)
    body = [
        shader("ST", "ND_texcoord_vector2",
               {"index": ("int", "0")}, "float2"),
        shader("Shape", node_id, inputs,
               "color3f" if color_shape else "float"),
    ]
    if color_shape:
        col = (m + "/Shape.outputs:out")
    else:
        body.append(shader("ToRGB", "ND_combine3_color3", {
            "in1": ("float", ("connect", m + "/Shape.outputs:out")),
            "in2": ("float", ("connect", m + "/Shape.outputs:out")),
            "in3": ("float", ("connect", m + "/Shape.outputs:out")),
        }, "color3f"))
        col = m + "/ToRGB.outputs:out"
    body.append(shader("Scale", "ND_multiply_color3", {
        "in1": ("color3f", ("connect", col)),
        "in2": ("color3f", "(0.92, 0.92, 0.92)"),
    }, "color3f"))
    body.append(shader("Base", "ND_add_color3", {
        "in1": ("color3f", ("connect", m + "/Scale.outputs:out")),
        "in2": ("color3f", "(0.03, 0.03, 0.03)"),
    }, "color3f"))
    return """
        def Material "%s"
        {
            token outputs:surface.connect = <%s/Surface.outputs:surface>
            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0, 0, 0)
                color3f inputs:emissiveColor.connect = <%s/Base.outputs:out>
                float inputs:roughness = 0.5
                token outputs:surface
            }
%s
        }""" % (name, m, m, "\n".join(body))


def write_fixture():
    if not os.path.isdir(OUTD):
        os.makedirs(OUTD)
    looks = "\n".join([
        shape_material("MatCircle", "ND_circle_float", {
            "center": ("float2", "(0.5, 0.5)"),
            "radius": ("float", "0.35"),
        }, False),
        shape_material("MatClover", "ND_cloverleaf_float", {
            "center": ("float2", "(0.5, 0.5)"),
            "radius": ("float", "0.4"),
        }, False),
        shape_material("MatHex", "ND_hexagon_float", {
            "center": ("float2", "(0.5, 0.5)"),
            "radius": ("float", "0.35"),
        }, False),
        shape_material("MatLine", "ND_line_float", {
            "point1": ("float2", "(0.2, 0.2)"),
            "point2": ("float2", "(0.8, 0.8)"),
            "radius": ("float", "0.05"),
        }, False),
        shape_material("MatGrid", "ND_grid_color3", {
            "uvtiling": ("float2", "(4, 4)"),
            "thickness": ("float", "0.1"),
            "staggered": ("bool", "false"),
        }, True),
        shape_material("MatCross", "ND_crosshatch_color3", {
            "uvtiling": ("float2", "(3, 3)"),
            "thickness": ("float", "0.1"),
            "staggered": ("bool", "true"),
        }, True),
        shape_material("MatTCircles", "ND_tiledcircles_color3", {
            "uvtiling": ("float2", "(2, 2)"),
            "size": ("float", "0.8"),
            "staggered": ("bool", "false"),
        }, True),
        shape_material("MatTClover", "ND_tiledcloverleafs_color3", {
            "uvtiling": ("float2", "(2, 2)"),
            "size": ("float", "0.8"),
            "staggered": ("bool", "true"),
        }, True),
        shape_material("MatTHex", "ND_tiledhexagons_color3", {
            "uvtiling": ("float2", "(2, 2)"),
            "size": ("float", "0.8"),
            "staggered": ("bool", "true"),
        }, True),
    ])
    quads = (
        quad_usda("QCircle", -4.8, 2.5, "MatCircle") +
        quad_usda("QClover", 0.0, 2.5, "MatClover") +
        quad_usda("QHex", 4.8, 2.5, "MatHex") +
        quad_usda("QLine", -4.8, 0.0, "MatLine") +
        quad_usda("QGrid", 0.0, 0.0, "MatGrid") +
        quad_usda("QCross", 4.8, 0.0, "MatCross") +
        quad_usda("QTCircles", -4.8, -2.5, "MatTCircles") +
        quad_usda("QTClover", 0.0, -2.5, "MatTClover") +
        quad_usda("QTHex", 4.8, -2.5, "MatTHex"))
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
""" % (quads, looks)
    with open(FIXTURE, "w", encoding="utf-8") as f:
        f.write(usda)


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


def cell_coverage(path):
    w, h, bpp, rows = read_png(path)
    stats = [[0, 0] for _ in range(9)]
    for y in range(h):
        row = rows[y]
        ry = 0 if y < h // 3 else (1 if y < (2 * h) // 3 else 2)
        for x in range(w):
            i = x * bpp
            r, g, b = row[i], row[i + 1], row[i + 2]
            luma = 0.2126 * r + 0.7152 * g + 0.0722 * b
            rx = 0 if x < w // 3 else (1 if x < (2 * w) // 3 else 2)
            s = stats[ry * 3 + rx]
            if luma > 20.0:
                s[0] += 1
                if luma > 130.0:
                    s[1] += 1
    return [(s[1] / s[0] if s[0] else 0.0, s[0], s[1]) for s in stats]


def main():
    emit("RESULT_BEGIN")
    try:
        write_fixture()
        geo = app.createNode("fr.inria.built-in.ReadGeo")
        geo.setScriptName("shape_geo")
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
            png = os.path.join(OUTD, "shape.png")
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
                cov = cell_coverage(png)
                names = ["circle", "cloverleaf", "hexagon",
                         "line", "grid", "crosshatch",
                         "tiledcircles", "tiledcloverleafs", "tiledhexagons"]
                for nm, (frac, lit, bright) in zip(names, cov):
                    emit("%s coverage=%.3f lit=%d bright=%d"
                         % (nm, frac, lit, bright))
                bounds = [
                    (0.25, 0.55),   # circle r=.35 -> pi*r^2 ~= 0.385
                    (0.05, 0.85),   # cloverleaf
                    (0.18, 0.50),   # hexagon r=.35 -> ~0.318 (inscribed formula)
                    (0.03, 0.25),   # line radius .05 along diagonal
                    (0.05, 0.45),   # grid 4x4 thickness .1
                    (0.03, 0.70),   # crosshatch staggered
                    (0.30, 0.70),   # tiledcircles size .8 -> ~0.50
                    (0.03, 0.90),   # tiledcloverleafs staggered
                    (0.03, 0.90),   # tiledhexagons staggered
                ]
                for nm, entry, (lo, hi) in zip(names, cov, bounds):
                    frac, lit, bright = entry
                    if lit < 200:
                        fail("%s cell not rendered (lit=%d)" % (nm, lit))
                    elif not (lo <= frac <= hi):
                        fail("%s coverage %.3f outside [%.2f, %.2f]"
                             % (nm, frac, lo, hi))
                    else:
                        emit("PASS %s coverage %.3f" % (nm, frac))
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
