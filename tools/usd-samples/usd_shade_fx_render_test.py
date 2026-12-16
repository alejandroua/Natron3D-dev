# Cycles render test for UsdUVTexture scale/bias + wrap modes.
#
# Run inside Natron's headless interpreter:
#   Natron-install\Renderer\NatronRenderer.exe \
#       Natron\tools\usd-samples\usd_shade_fx_render_test.py
#
# Builds three emission-only cubes, each sampling a 4x1 red|red|green|green
# texture at st=(1.25, 0.5) (outside the [0,1] range):
#   left   wrapS=repeat, identity transform -> RED
#   middle wrapS=clamp,  identity transform -> GREEN
#   right  wrapS=repeat, scale=(0.5,0.5,0.5,1) bias=(0,0.25,0,0)
#          -> red*scale+bias = (0.5,0.25,0) linear (orange)
# The diffuse color is black and the scene has no lights, so only the emissive
# texture shows. Each third of the image must match its expected color.
#
# Prints "FX R PASS/FAIL" lines and "FX R RESULT DONE_OK" on success.

import os
import struct
import sys
import time
import zlib

TMP = os.environ.get("TEMP") or os.environ.get("TMP") or r"C:\Windows\Temp"
OUTD = os.path.join(TMP, "natron_usd_fx_render")
FIXTURE = os.path.join(OUTD, "shade_fx.usda")
TEX = os.path.join(OUTD, "fx_tex.png")
FAILS = []


def emit(m):
    sys.stderr.write("FX R %s\n" % m)
    sys.stderr.flush()


def fail(m):
    FAILS.append(m)
    emit("FAIL %s" % m)


def write_png(path, w, h, pixels):
    raw = b""
    for y in range(h):
        raw += b"\x00"
        for x in range(w):
            raw += bytes(pixels[y * w + x])

    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data +
                struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", ihdr))
        f.write(chunk(b"IDAT", zlib.compress(raw)))
        f.write(chunk(b"IEND", b""))


def png_region_means(path):
    """Mean RGB + lit count over the left/middle/right thirds of a PNG."""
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
    sums = [[0, 0, 0, 0] for _ in range(3)]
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
        for x in range(w):
            i = x * bpp
            r, g, b = cur[i], cur[i + 1], cur[i + 2]
            if r + g + b > 40:
                reg = 0 if x < w // 3 else (1 if x < (2 * w) // 3 else 2)
                s = sums[reg]
                s[0] += r
                s[1] += g
                s[2] += b
                s[3] += 1
    out = []
    for s in sums:
        if s[3] == 0:
            out.append((0, 0, 0, 0))
        else:
            out.append((s[0] // s[3], s[1] // s[3], s[2] // s[3], s[3]))
    return out


def cube_usda(name, cx, mat, st):
    pts = [(-1, -1, -1), (1, -1, -1), (1, 1, -1), (-1, 1, -1),
           (-1, -1, 1), (1, -1, 1), (1, 1, 1), (-1, 1, 1)]
    pts_s = ", ".join("(%.3f, %.3f, %.3f)" % (p[0] * 0.8 + cx, p[1] * 0.8,
                                              p[2] * 0.8) for p in pts)
    faces = [[0, 1, 2, 3], [4, 7, 6, 5], [0, 4, 5, 1],
             [1, 5, 6, 2], [2, 6, 7, 3], [3, 7, 4, 0]]
    idx = ", ".join(str(i) for f in faces for i in f)
    sts = ", ".join("(%.3f, %.3f)" % st for _ in pts)
    return """
    def Mesh "%s"
    {
        int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]
        int[] faceVertexIndices = [%s]
        point3f[] points = [%s]
        texCoord2f[] primvars:st = [%s] (
            interpolation = "vertex"
        )
        uniform token subdivisionScheme = "none"
        rel material:binding = </root/Looks/%s>
    }""" % (name, idx, pts_s, sts, mat)


def tex_shader(name, wrap_s=None, scale=None, bias=None):
    lines = [
        '            def Shader "%s"' % name,
        '            {',
        '                uniform token info:id = "UsdUVTexture"',
        '                asset inputs:file = @%s@' % TEX.replace("\\", "/"),
        '                float2 inputs:st.connect = </root/Looks/ST.outputs:result>',
    ]
    if wrap_s:
        lines.append('                token inputs:wrapS = "%s"' % wrap_s)
    if scale:
        lines.append('                float4 inputs:scale = (%.4f, %.4f, %.4f, %.4f)'
                     % tuple(scale))
    if bias:
        lines.append('                float4 inputs:bias = (%.4f, %.4f, %.4f, %.4f)'
                     % tuple(bias))
    lines.append('                float3 outputs:rgb')
    lines.append('            }')
    return "\n".join(lines)


def material_usda(mat, shader, wrap_s=None, scale=None, bias=None):
    return """
        def Material "%s"
        {
            token outputs:surface.connect = </root/Looks/%s/Surface.outputs:surface>
            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0, 0, 0)
                color3f inputs:emissiveColor.connect = </root/Looks/%s/%s.outputs:rgb>
                float inputs:roughness = 0.5
                token outputs:surface
            }
            def Shader "ST"
            {
                uniform token info:id = "UsdPrimvarReader_float2"
                string inputs:varname = "st"
                float2 outputs:result
            }
%s
        }""" % (mat, mat, mat, shader,
                 tex_shader(shader, wrap_s, scale, bias))


def write_fixture():
    if not os.path.isdir(OUTD):
        os.makedirs(OUTD)
    write_png(TEX, 4, 1, [(255, 0, 0, 255), (255, 0, 0, 255),
                          (0, 255, 0, 255), (0, 255, 0, 255)])

    looks = []
    looks.append(material_usda("MatRep", "TexRep"))
    looks.append(material_usda("MatClamp", "TexClamp", wrap_s="clamp"))
    looks.append(material_usda("MatScale", "TexScale",
                               scale=(0.5, 0.5, 0.5, 1.0),
                               bias=(0.0, 0.25, 0.0, 0.0)))
    usda = """#usda 1.0
(
    defaultPrim = "root"
    metersPerUnit = 1
    upAxis = "Y"
)

def Xform "root"
{ %s
%s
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
""" % (cube_usda("CubeRep", -4.0, "MatRep", (1.25, 0.5)),
       cube_usda("CubeClamp", 0.0, "MatClamp", (1.25, 0.5)) +
       cube_usda("CubeScale", 4.0, "MatScale", (1.25, 0.5)),
       "\n".join(looks))
    with open(FIXTURE, "w", encoding="utf-8") as f:
        f.write(usda)


def main():
    emit("RESULT_BEGIN")
    try:
        write_fixture()
        geo = app.createNode("fr.inria.built-in.ReadGeo")
        geo.setScriptName("fxr_geo")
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

            png = os.path.join(OUTD, "fx.png")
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
                left, mid, right = png_region_means(png)
                emit("left(repeat)=%r mid(clamp)=%r right(scale+bias)=%r"
                     % (left, mid, right))
                if left[3] < 100:
                    fail("left cube not lit: %r" % (left,))
                elif left[0] > 150 and left[1] < 80 and left[2] < 80:
                    emit("PASS repeat wrap selected the red texel")
                else:
                    fail("left cube expected RED (repeat), got %r" % (left,))
                if mid[3] < 100:
                    fail("middle cube not lit: %r" % (mid,))
                elif mid[1] > 150 and mid[0] < 80 and mid[2] < 80:
                    emit("PASS clamp wrap selected the green edge texel")
                else:
                    fail("middle cube expected GREEN (clamp), got %r" % (mid,))
                if right[3] < 100:
                    fail("right cube not lit: %r" % (right,))
                elif (right[0] > 120 and right[1] > 70 and
                      right[2] < 60 and right[0] > right[1] + 20):
                    emit("PASS scale/bias produced (0.5,0.25,0) emission")
                else:
                    fail("right cube expected ORANGE (scaled red + green "
                         "bias), got %r" % (right,))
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
