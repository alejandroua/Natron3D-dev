# Cycles render test for per-map UV sets (OpenUSD multi-uv-set materials).
#
# Run inside Natron's headless interpreter:
#   Natron-install\Renderer\NatronRenderer.exe \
#       Natron\tools\usd-samples\usd_uvlayer_render_test.py
#
# Builds a USD cube + camera whose material reads TWO uv sets:
#   st  -> u in [0.05, 0.35] (left half of a 2x1 red|green texture = RED)
#   st2 -> u in [0.65, 0.95] (right half = GREEN)
# emissiveColor reads st2 through its own UsdPrimvarReader_float2; the
# standard channel is the default "st" set (black diffuse, no lights), so
# the render shows ONLY the emission: GREEN means Cycles bound the extra UV
# layer (ImageTexture.vector <- UVMapNode("UVL<mat>_emissive")); RED means
# the emissive texture fell back to the standard UVMap channel.
#
# Prints "UVL PASS/FAIL" lines and "UVL RESULT DONE_OK" on success.

import os
import struct
import sys
import time
import zlib

TMP = os.environ.get("TEMP") or os.environ.get("TMP") or r"C:\Windows\Temp"
OUTD = os.path.join(TMP, "natron_usd_uvlayer_render")
FIXTURE = os.path.join(OUTD, "uvlayer_split.usda")
TEX = os.path.join(OUTD, "split_tex.png")
FAILS = []


def emit(m):
    sys.stderr.write("UVL %s\n" % m)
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


def png_bright_mean(path):
    """Mean RGB over the lit pixels (sum > 40) of a PNG (8-bit RGB/RGBA)."""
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
    sr = sg = sb = 0
    n = 0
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
                sr += r
                sg += g
                sb += b
                n += 1
    if n == 0:
        return (0, 0, 0, 0)
    return (sr // n, sg // n, sb // n, n)


def write_fixture():
    if not os.path.isdir(OUTD):
        os.makedirs(OUTD)
    write_png(TEX, 2, 1, [(255, 0, 0, 255), (0, 255, 0, 255)])
    st = []
    st2 = []
    xs = [-1, -1, -1, -1, 1, 1, 1, 1]
    for x in xs:
        st.append("(%.2f, 0.5)" % (0.05 if x < 0 else 0.35))
        st2.append("(%.2f, 0.5)" % (0.65 if x < 0 else 0.95))
    usda = """#usda 1.0
(
    defaultPrim = "root"
    metersPerUnit = 1
    upAxis = "Y"
)

def Xform "root"
{
    def Mesh "SplitCube"
    {
        int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]
        int[] faceVertexIndices = [0, 1, 3, 2, 2, 3, 7, 6, 6, 7, 5, 4, 4, 5, 1, 0, 2, 6, 4, 0, 7, 3, 1, 5]
        point3f[] points = [(-1, -1, -1), (-1, -1, 1), (-1, 1, -1), (-1, 1, 1), (1, -1, -1), (1, -1, 1), (1, 1, -1), (1, 1, 1)]
        texCoord2f[] primvars:st = [%s] (
            interpolation = "vertex"
        )
        texCoord2f[] primvars:st2 = [%s] (
            interpolation = "vertex"
        )
        uniform token subdivisionScheme = "none"
        rel material:binding = </root/Looks/MatSplit>
    }

    def Camera "Cam"
    {
        double3 xformOp:translate = (0, 0, 6)
        uniform token[] xformOpOrder = ["xformOp:translate"]
        float focalLength = 35
        float horizontalAperture = 36
        float verticalAperture = 24
        float2 clippingRange = (0.5, 500)
        uniform token projection = "perspective"
    }

    def Scope "Looks"
    {
        def Material "MatSplit"
        {
            token outputs:surface.connect = </root/Looks/MatSplit/Surface.outputs:surface>
            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0, 0, 0)
                color3f inputs:emissiveColor.connect = </root/Looks/MatSplit/EmisTex.outputs:rgb>
                float inputs:roughness = 0.5
                token outputs:surface
            }
            def Shader "ST2"
            {
                uniform token info:id = "UsdPrimvarReader_float2"
                string inputs:varname = "st2"
                float2 outputs:result
            }
            def Shader "EmisTex"
            {
                uniform token info:id = "UsdUVTexture"
                asset inputs:file = @%s@
                float2 inputs:st.connect = </root/Looks/MatSplit/ST2.outputs:result>
                float3 outputs:rgb
            }
        }
    }
}
""" % (", ".join(st), ", ".join(st2), TEX.replace("\\", "/"))
    with open(FIXTURE, "w", encoding="utf-8") as f:
        f.write(usda)


def main():
    emit("RESULT_BEGIN")
    try:
        write_fixture()
        geo = app.createNode("fr.inria.built-in.ReadGeo")
        geo.setScriptName("uvl_geo")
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

            png = os.path.join(OUTD, "uvlayer.png")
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
                r, g, b, n = png_bright_mean(png)
                emit("lit pixels=%d mean rgb=(%d,%d,%d)" % (n, r, g, b))
                if n < 100:
                    fail("render is dark (only %d lit pixels)" % n)
                elif g > 100 and r < 80:
                    emit("PASS per-map UV layer bound (emissive reads st2)")
                elif r > 100 and g < 80:
                    fail("emissive fell back to the standard UV channel "
                         "(red): mean rgb=(%d,%d,%d)" % (r, g, b))
                else:
                    fail("unexpected lit mean rgb=(%d,%d,%d) over %d pixels"
                         % (r, g, b, n))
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
