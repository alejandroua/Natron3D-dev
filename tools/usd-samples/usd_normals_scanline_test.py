# ScanlineRender render test for authored per-vertex normals (OpenUSD import).
#
# Run inside Natron's headless interpreter:
#   Natron-install\Renderer\NatronRenderer.exe \
#       Natron\tools\usd-samples\usd_normals_scanline_test.py
#
# Inline fixture: two lit quads on the XY plane, same diffuse material, a
# point light on the view axis in front of the camera:
#   left  - authored faceVarying normals (1, 0, 0): almost perpendicular to
#           the light direction -> dim (N.L ~ 0.18)
#   right - authored faceVarying normals (0, 0, 1): matches the geometric
#           normal -> bright (N.L ~ 0.98)
# If ScanlineRender ignored authored normals both quads would be equally lit.
#
# Prints "NRM SL PASS/FAIL" lines and "NRM SL RESULT DONE_OK" on success.

import os
import struct
import sys
import time
import zlib

TMP = os.environ.get("TEMP") or os.environ.get("TMP") or r"C:\Windows\Temp"
OUTD = os.path.join(TMP, "natron_usd_normals_scanline")
FIXTURE = os.path.join(OUTD, "normals_scanline.usda")
PNG = os.path.join(OUTD, "scanline_normals.png")
FAILS = []


def emit(m):
    sys.stderr.write("NRM SL %s\n" % m)
    sys.stderr.flush()


def fail(m):
    FAILS.append(m)
    emit("FAIL %s" % m)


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
            if r + g + b > 12:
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


def quad_usda(name, cx, normal):
    x0, x1 = cx - 0.4, cx + 0.4
    pts = [(x0, -0.4, 0), (x1, -0.4, 0), (x1, 0.4, 0), (x0, 0.4, 0)]
    pts_s = ", ".join("(%.3f, %.3f, %.3f)" % p for p in pts)
    ns = ", ".join("(%.1f, %.1f, %.1f)" % normal for _ in range(4))
    return """
    def Mesh "%s"
    {
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2, 3]
        point3f[] points = [%s]
        normal3f[] normals = [%s] (
            interpolation = "faceVarying"
        )
        uniform token subdivisionScheme = "none"
        rel material:binding = </root/Looks/Mat>
    }""" % (name, pts_s, ns)


def write_fixture():
    if not os.path.isdir(OUTD):
        os.makedirs(OUTD)
    usda = """#usda 1.0
(
    defaultPrim = "root"
    metersPerUnit = 1
    upAxis = "Y"
)

def Xform "root"
{
%s
%s
    def Scope "Looks"
    {
        def Material "Mat"
        {
            token outputs:surface.connect = </root/Looks/Mat/Surface.outputs:surface>
            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0.8, 0.8, 0.8)
                float inputs:roughness = 0.9
                float inputs:metallic = 0
                token outputs:surface
            }
        }
    }
}
""" % (quad_usda("LeftAuthored", -1.4, (1.0, 0.0, 0.0)),
       quad_usda("RightAuthoredZ", 1.4, (0.0, 0.0, 1.0)))
    with open(FIXTURE, "w", encoding="utf-8") as f:
        f.write(usda)


def setp(node, name, value):
    p = node.getParam(name)
    if p is not None:
        p.set(value)
        return True
    return False


def main():
    emit("RESULT_BEGIN")
    try:
        import NatronEngine
        gl = NatronEngine.natron.getSettings().getParam("enableOpenGLRendering")
        if gl is not None:
            gl.set("enabled")

        write_fixture()
        geo = app.createNode("fr.inria.built-in.ReadGeo")
        geo.setScriptName("nrm_sl_geo")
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
        else:
            cam = app.createNode("fr.inria.built-in.Camera3D")
            setp(cam, "translateX", 0.0)
            setp(cam, "translateY", 0.0)
            setp(cam, "translateZ", 8.0)
            setp(cam, "focalLength", 50.0)
            setp(cam, "hAperture", 36.0)
            setp(cam, "vAperture", 24.0)
            light = app.createNode("fr.inria.built-in.Light3D")
            setp(light, "translateX", 0.0)
            setp(light, "translateY", 0.0)
            setp(light, "translateZ", 7.5)
            # ScanlineRender multiplies the light directly (no inverse-square
            # falloff), so 400 saturates both quads to white.
            setp(light, "intensity", 1.0)
            setp(light, "lightType", 0)
            scene = app.createNode("fr.inria.built-in.Scene3D")
            scene.connectInput(0, geo)
            scene.connectInput(1, light)
            slr = app.createNode("fr.inria.built-in.ScanlineRender")
            slr.connectInput(1, scene)
            slr.connectInput(2, cam)
            setp(slr, "shadingMode", 0)
            # Match the project format (HD) so the GL viewport covers the
            # whole writer frame.
            app.getProjectParam("outputFormat").set("HD")
            setp(slr, "outputWidth", 1920)
            setp(slr, "outputHeight", 1080)
            app.getProjectParam("frameRange").setValue(1, 0)
            app.getProjectParam("frameRange").setValue(1, 1)
            time.sleep(0.5)

            if os.path.isfile(PNG):
                os.remove(PNG)
            w = app.createWriter(PNG)
            w.connectInput(0, slr)
            app.render(w, 1, 1)
            for _ in range(600):
                if os.path.isfile(PNG) and os.path.getsize(PNG) > 2048:
                    time.sleep(0.5)
                    break
                time.sleep(0.2)
            if not os.path.isfile(PNG):
                fail("render produced no output")
            else:
                left, mid, right = png_region_means(PNG)
                emit("left(normal (1,0,0))=%r mid=%r right(normal (0,0,1))=%r"
                     % (left, mid, right))
                if left[3] < 1000:
                    fail("left quad not lit: %r" % (left,))
                if right[3] < 1000:
                    fail("right quad not lit: %r" % (right,))
                if left[3] >= 1000 and right[3] >= 1000:
                    lv = left[0] + left[1] + left[2]
                    rv = right[0] + right[1] + right[2]
                    if rv > lv * 3 // 2 and lv > 0:
                        emit("PASS authored (1,0,0) normal dimmed the left quad")
                    else:
                        fail("authored normals ignored? left=%r right=%r"
                             % (left, right))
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
