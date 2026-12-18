# Cycles render test for OpenUSD texture arithmetic / Combine graphs.
#
# Run inside Natron's headless interpreter:
#   Natron-install\Renderer\NatronRenderer.exe \
#       Natron\tools\usd-samples\usd_tex_graph_render_test.py
#
# Builds three emission-only cubes sampling a 2x1 yellow|cyan texture:
#   left   MatMul     - multiply(TexA(st).rgb, TexB(st2).rgb) -> GREEN
#   middle MatCombine - Combine(TexA(st).r, TexB(st2).r, 0.0) -> RED
#   right  MatMix     - Mix(TexA(st).rgb, TexB(st2).rgb, 0.5) -> pale GREEN
# TexA samples st (u=0.25 -> yellow) and TexB samples st2 (u=0.75 -> cyan).
# The diffuse color is black and the scene has no lights, so only emission
# shows. If the graph compiler or per-leaf UV layers are wrong, the cubes
# turn yellow (both leaves on st) instead of green/red/pale-green.
# Prints "GRAPHR PASS/FAIL" lines and "GRAPHR RESULT DONE_OK" on success.

import os
import struct
import sys
import time
import zlib

TMP = os.environ.get("TEMP") or os.environ.get("TMP") or r"C:\Windows\Temp"
OUTD = os.path.join(TMP, "natron_usd_graph_render")
FIXTURE = os.path.join(OUTD, "tex_graph_render.usda")
TEX = os.path.join(OUTD, "graph_render_tex.png")
FAILS = []


def emit(m):
    sys.stderr.write("GRAPHR %s\n" % m)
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


def cube_usda(name, cx, mat, st_uv, st2_uv):
    pts = [(-1, -1, -1), (1, -1, -1), (1, 1, -1), (-1, 1, -1),
           (-1, -1, 1), (1, -1, 1), (1, 1, 1), (-1, 1, 1)]
    pts_s = ", ".join("(%.3f, %.3f, %.3f)" % (p[0] * 0.8 + cx, p[1] * 0.8,
                                              p[2] * 0.8) for p in pts)
    faces = [[0, 1, 2, 3], [4, 7, 6, 5], [0, 4, 5, 1],
             [1, 5, 6, 2], [2, 6, 7, 3], [3, 7, 4, 0]]
    idx = ", ".join(str(i) for f in faces for i in f)
    sts = ", ".join("(%.3f, %.3f)" % st_uv for _ in pts)
    st2s = ", ".join("(%.3f, %.3f)" % st2_uv for _ in pts)
    return """
    def Mesh "%s"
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
        rel material:binding = </root/Looks/%s>
    }""" % (name, idx, pts_s, sts, st2s, mat)


def reader(name, varname):
    return """
            def Shader "%s"
            {
                uniform token info:id = "UsdPrimvarReader_float2"
                string inputs:varname = "%s"
                float2 outputs:result
            }""" % (name, varname)


def tex_shader(mat, name, st_node, with_r=False):
    outs = ['                float3 outputs:rgb']
    if with_r:
        outs.append('                float outputs:r')
    return """
            def Shader "%s"
            {
                uniform token info:id = "UsdUVTexture"
                asset inputs:file = @%s@
                float2 inputs:st.connect = </root/Looks/%s/%s.outputs:result>
                token inputs:wrapS = "repeat"
                token inputs:wrapT = "repeat"
%s
            }""" % (name, TEX.replace("\\", "/"), mat, st_node,
                    "\n".join(outs))


def material_mul():
    return """
        def Material "MatMul"
        {
            token outputs:surface.connect = </root/Looks/MatMul/Surface.outputs:surface>
            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0, 0, 0)
                color3f inputs:emissiveColor.connect = </root/Looks/MatMul/Mul.outputs:out>
                float inputs:roughness = 0.5
                token outputs:surface
            }%s%s%s%s
            def Shader "Mul"
            {
                uniform token info:id = "ND_multiply_color3"
                color3f inputs:in1.connect = </root/Looks/MatMul/TexA.outputs:rgb>
                color3f inputs:in2.connect = </root/Looks/MatMul/TexB.outputs:rgb>
                color3f outputs:out
            }
        }""" % (reader("ST", "st"), reader("ST2", "st2"),
                 tex_shader("MatMul", "TexA", "ST"),
                 tex_shader("MatMul", "TexB", "ST2"))


def material_combine():
    return """
        def Material "MatCombine"
        {
            token outputs:surface.connect = </root/Looks/MatCombine/Surface.outputs:surface>
            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0, 0, 0)
                color3f inputs:emissiveColor.connect = </root/Looks/MatCombine/Comb.outputs:out>
                float inputs:roughness = 0.5
                token outputs:surface
            }%s%s%s%s
            def Shader "Comb"
            {
                uniform token info:id = "ND_combine3_color3"
                float inputs:in1.connect = </root/Looks/MatCombine/TexA.outputs:r>
                float inputs:in2.connect = </root/Looks/MatCombine/TexB.outputs:r>
                float inputs:in3 = 0.0
                color3f outputs:out
            }
        }""" % (reader("ST", "st"), reader("ST2", "st2"),
                 tex_shader("MatCombine", "TexA", "ST", with_r=True),
                 tex_shader("MatCombine", "TexB", "ST2", with_r=True))


def material_mix():
    return """
        def Material "MatMix"
        {
            token outputs:surface.connect = </root/Looks/MatMix/Surface.outputs:surface>
            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0, 0, 0)
                color3f inputs:emissiveColor.connect = </root/Looks/MatMix/Mix.outputs:out>
                float inputs:roughness.connect = </root/Looks/MatMix/RoughMul.outputs:out>
                float inputs:metallic.connect = </root/Looks/MatMix/MetalAdd.outputs:out>
                token outputs:surface
            }%s%s%s%s
            def Shader "Mix"
            {
                uniform token info:id = "ND_mix_color3"
                color3f inputs:in1.connect = </root/Looks/MatMix/TexA.outputs:rgb>
                color3f inputs:in2.connect = </root/Looks/MatMix/TexB.outputs:rgb>
                float inputs:fac = 0.5
                color3f outputs:out
            }
            def Shader "RoughMul"
            {
                uniform token info:id = "ND_multiply_float"
                float inputs:in1.connect = </root/Looks/MatMix/TexA.outputs:r>
                float inputs:in2 = 0.5
                float outputs:out
            }
            def Shader "MetalAdd"
            {
                uniform token info:id = "ND_add_float"
                float inputs:in1.connect = </root/Looks/MatMix/TexB.outputs:r>
                float inputs:in2 = 0.2
                float outputs:out
            }
        }""" % (reader("ST", "st"), reader("ST2", "st2"),
                 tex_shader("MatMix", "TexA", "ST", with_r=True),
                 tex_shader("MatMix", "TexB", "ST2", with_r=True))


def write_fixture():
    if not os.path.isdir(OUTD):
        os.makedirs(OUTD)
    write_png(TEX, 2, 1, [(255, 255, 0, 255), (0, 255, 255, 255)])
    looks = "\n".join([material_mul(), material_combine(), material_mix()])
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
""" % (cube_usda("CubeMul", -4.0, "MatMul", (0.25, 0.5), (0.75, 0.5)) +
       cube_usda("CubeCombine", 0.0, "MatCombine", (0.25, 0.5),
                 (0.75, 0.5)) +
       cube_usda("CubeMix", 4.0, "MatMix", (0.25, 0.5), (0.75, 0.5)),
       looks)
    with open(FIXTURE, "w", encoding="utf-8") as f:
        f.write(usda)


def main():
    emit("RESULT_BEGIN")
    try:
        write_fixture()
        geo = app.createNode("fr.inria.built-in.ReadGeo")
        geo.setScriptName("graphr_geo")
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

            png = os.path.join(OUTD, "graph.png")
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
                emit("left(mul)=%r mid(combine)=%r right(mix)=%r"
                     % (left, mid, right))
                if left[3] < 100:
                    fail("left cube not lit: %r" % (left,))
                elif left[1] > 150 and left[0] < 80 and left[2] < 80:
                    emit("PASS multiply graph produced GREEN")
                else:
                    fail("left cube expected GREEN (mul), got %r" % (left,))
                if mid[3] < 100:
                    fail("middle cube not lit: %r" % (mid,))
                elif mid[0] > 150 and mid[1] < 80 and mid[2] < 80:
                    emit("PASS Combine graph produced RED")
                else:
                    fail("middle cube expected RED (combine), got %r" % (mid,))
                if right[3] < 100:
                    fail("right cube not lit: %r" % (right,))
                elif (right[1] > 150 and right[0] > 80 and right[2] > 80 and
                      right[1] > right[0] + 20):
                    emit("PASS Mix graph produced pale GREEN")
                else:
                    fail("right cube expected pale GREEN (mix), got %r"
                         % (right,))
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
