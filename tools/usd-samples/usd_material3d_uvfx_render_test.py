# Cycles render test for Material3D per-map UV layers and texture FX.
#
# Run inside Natron's headless interpreter:
#   Natron-install\Renderer\NatronRenderer.exe \
#       Natron\tools\usd-samples\usd_material3d_uvfx_render_test.py
#
# The USD cube carries two UV sets and a file material whose emission map reads
# st2, so ReadGeo exports the extra UV layer "UVL0_emissive". A standalone
# Material3D is connected to the mesh's Material input:
#   - emissionUVLayer empty         -> standard st (u=0.125, green texel)
#   - emissionUVLayer=UVL0_emissive -> st2 (u=1.375), repeat -> red texel
#   - same layer, Wrap S=Clamp      -> last green texel
#   - same layer, Repeat + scale/bias -> red*0.5 + (0,0.25,0) = orange
#
# Prints "M3DUV PASS/FAIL" lines and "M3DUV RESULT DONE_OK" on success.

import os
import struct
import sys
import time
import zlib

TMP = os.environ.get("TEMP") or os.environ.get("TMP") or r"C:\Windows\Temp"
OUTD = os.path.join(TMP, "natron_material3d_uvfx_render")
FIXTURE = os.path.join(OUTD, "material3d_uvfx.usda")
TEX = os.path.join(OUTD, "mat3d_uvfx_tex.png")
FAILS = []


def emit(m):
    sys.stderr.write("M3DUV %s\n" % m)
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
    """Mean RGB over lit pixels (sum > 40) of an 8-bit RGB/RGBA PNG."""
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
    # 4x1 texels at u = 0.125, 0.375, 0.625, 0.875: green, red, red, green
    write_png(TEX, 4, 1, [(0, 255, 0, 255), (255, 0, 0, 255),
                          (255, 0, 0, 255), (0, 255, 0, 255)])
    pts = [(-1, -1, -1), (1, -1, -1), (1, 1, -1), (-1, 1, -1),
           (-1, -1, 1), (1, -1, 1), (1, 1, 1), (-1, 1, 1)]
    pts_s = ", ".join("(%.3f, %.3f, %.3f)" % p for p in pts)
    faces = [[0, 1, 2, 3], [4, 7, 6, 5], [0, 4, 5, 1],
             [1, 5, 6, 2], [2, 6, 7, 3], [3, 7, 4, 0]]
    idx = ", ".join(str(i) for f in faces for i in f)
    st = ", ".join("(0.125, 0.500)" for _ in pts)
    st2 = ", ".join("(1.375, 0.500)" for _ in pts)
    usda = """#usda 1.0
(
    defaultPrim = "root"
    metersPerUnit = 1
    upAxis = "Y"
)

def Xform "root"
{
    def Mesh "MatCube"
    {
        int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]
        int[] faceVertexIndices = [%s]
        point3f[] points = [%s]
        texCoord2f[] primvars:st = [%s] (
            interpolation = "vertex"
        )
        texCoord2f[] primvars:st2 = [%s] (
            interpolation = "vertex"
        )
        uniform token subdivisionScheme = "none"
        rel material:binding = </root/Looks/MatUVFX>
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
        def Material "MatUVFX"
        {
            token outputs:surface.connect = </root/Looks/MatUVFX/Surface.outputs:surface>
            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0, 0, 0)
                color3f inputs:emissiveColor.connect = </root/Looks/MatUVFX/EmisTex.outputs:rgb>
                float inputs:emissionStrength = 1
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
                float2 inputs:st.connect = </root/Looks/MatUVFX/ST2.outputs:result>
                float3 outputs:rgb
            }
        }
    }
}
""" % (idx, pts_s, st, st2, TEX.replace("\\", "/"))
    with open(FIXTURE, "w", encoding="utf-8") as f:
        f.write(usda)


def set_vec4(mat, name, values):
    p = mat.getParam(name)
    for i in range(3):
        p.setValue(float(values[i]), i)
    pa = mat.getParam(name + "A")
    if pa is not None:
        pa.setValue(float(values[3]))


def render_case(w, png):
    if os.path.isfile(png):
        os.remove(png)
    app.render(w, 1, 1)
    t0 = time.time()
    while time.time() - t0 < 90.0:
        if os.path.isfile(png) and os.path.getsize(png) > 2048:
            time.sleep(0.5)
            break
        time.sleep(0.2)
    if not os.path.isfile(png):
        return None
    return png_bright_mean(png)


def main():
    emit("RESULT_BEGIN")
    try:
        write_fixture()
        geo = app.createNode("fr.inria.built-in.ReadGeo")
        geo.setScriptName("m3duv_geo")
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
            mat = app.createNode("fr.inria.built-in.Material3D")
            if not mat:
                fail("Material3D node creation failed")
            else:
                mat.setScriptName("m3duv_mat")
                geo.connectInput(0, mat)
                mat.getParam("emissionMapFile").setValue(TEX)
                mat.getParam("emissionStrength").setValue(1.0)
                mat.getParam("emissionUVLayer").setValue("")
                mat.getParam("emissionWrapS").setValue(0)
                mat.getParam("emissionWrapT").setValue(0)
                set_vec4(mat, "emissionScale", (1.0, 1.0, 1.0, 1.0))
                set_vec4(mat, "emissionBias", (0.0, 0.0, 0.0, 0.0))

                scene.connectInput(1, geo)
                app.getProjectParam("frameRange").setValue(1, 0)
                app.getProjectParam("frameRange").setValue(1, 1)
                cyc = app.createNode("fr.inria.built-in.CyclesRender")
                cyc.getParam("samples").setValue(8)
                cyc.connectInput(1, scene)
                cyc.connectInput(2, cam)
                time.sleep(1.0)

                png = os.path.join(OUTD, "material3d_uvfx.png")
                w = app.createWriter(png)
                w.connectInput(0, cyc)

                got = render_case(w, png)
                if got is None:
                    fail("render produced no output")
                else:
                    emit("standard UV mean=%r" % (got,))
                    if got[3] < 100 or not (got[1] > 150 and got[0] < 80 and got[2] < 80):
                        fail("standard UV expected GREEN texel, got %r" % (got,))
                    else:
                        emit("PASS empty UV layer uses standard st (green)")

                mat.getParam("emissionUVLayer").setValue("UVL0_emissive")
                got = render_case(w, png)
                if got is not None:
                    emit("named UV repeat mean=%r" % (got,))
                    if got[3] >= 100 and got[0] > 150 and got[1] < 80 and got[2] < 80:
                        emit("PASS emissionUVLayer selected st2 (red)")
                    else:
                        fail("named UV expected RED texel, got %r" % (got,))

                mat.getParam("emissionWrapS").setValue(1)  # clamp
                got = render_case(w, png)
                if got is not None:
                    emit("named UV clamp mean=%r" % (got,))
                    if got[3] >= 100 and got[1] > 150 and got[0] < 80 and got[2] < 80:
                        emit("PASS emissionWrapS clamp selected green edge")
                    else:
                        fail("clamp expected GREEN texel, got %r" % (got,))

                mat.getParam("emissionWrapS").setValue(0)  # repeat
                set_vec4(mat, "emissionScale", (0.5, 0.5, 0.5, 1.0))
                set_vec4(mat, "emissionBias", (0.0, 0.25, 0.0, 0.0))
                got = render_case(w, png)
                if got is not None:
                    emit("named UV scale+bias mean=%r" % (got,))
                    if (got[3] >= 100 and got[0] > 120 and got[1] > 70 and
                            got[2] < 60 and got[0] > got[1] + 20):
                        emit("PASS emission scale/bias produced (0.5,0.25,0) emission")
                    else:
                        fail("scale+bias expected ORANGE, got %r" % (got,))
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
