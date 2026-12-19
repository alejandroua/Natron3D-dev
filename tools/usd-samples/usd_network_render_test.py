# Cycles render test for general UsdPreviewSurface shader networks
# (helper 0.25.0).
#
# Run inside Natron's headless interpreter:
#   Natron-install\Renderer\NatronRenderer.exe \
#       Natron\tools\usd-samples\usd_network_render_test.py
#
# Builds an emission-only 3-cube scene (2x1 yellow|cyan texture):
#   left   MatPrimFunc  - primvars ao=1.0 / tint=(0,1,0) through
#                         subtract -> abs -> clamp -> remap -> power ->
#                         smoothstep -> Combine(mask x3) * tint -> GREEN
#   middle MatNG        - TexA (st, yellow) * ND_constant_color3(0,1,1)
#                         inside a UsdShadeNodeGraph output -> GREEN
#   right  MatColorOp   - ND_invert_color3(TexB.rgb on st2, cyan) -> RED
# Exercises UsdPrimvarReader_float/_float3 graph leaves, the general
# function nodes, per-channel color functions and NodeGraph indirection.
# Prints "NETR PASS/FAIL" lines and "NETR RESULT DONE_OK" on success.

import os
import struct
import sys
import time
import zlib

TMP = os.environ.get("TEMP") or os.environ.get("TMP") or r"C:\Windows\Temp"
OUTD = os.path.join(TMP, "natron_usd_network_render")
FIXTURE = os.path.join(OUTD, "network_render.usda")
TEX = os.path.join(OUTD, "network_render_tex.png")
FAILS = []


def emit(m):
    sys.stderr.write("NETR %s\n" % m)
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
    """Mean RGB + lit count over 6 cells: 2 rows (top/bottom) x 3 cols."""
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
    sums = [[0, 0, 0, 0] for _ in range(6)]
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
                col = 0 if x < w // 3 else (1 if x < (2 * w) // 3 else 2)
                reg = col + (0 if y < h // 2 else 3)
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


def tex_shader(mat, name, st_node):
    return """
            def Shader "%s"
            {
                uniform token info:id = "UsdUVTexture"
                asset inputs:file = @%s@
                float2 inputs:st.connect = </root/Looks/%s/%s.outputs:result>
                token inputs:wrapS = "repeat"
                token inputs:wrapT = "repeat"
                float3 outputs:rgb
                float outputs:r
            }""" % (name, TEX.replace("\\", "/"), mat, st_node)


def reader(name, varname, ty="float2", out_type="result", id_name="UsdPrimvarReader_float2"):
    return """
            def Shader "%s"
            {
                uniform token info:id = "%s"
                string inputs:varname = "%s"
                %s outputs:%s
            }""" % (name, id_name, varname, ty, out_type)


def cube_usda(name, cx, mat, primvars="", cy=0.0):
    pts = [(-1, -1, -1), (1, -1, -1), (1, 1, -1), (-1, 1, -1),
           (-1, -1, 1), (1, -1, 1), (1, 1, 1), (-1, 1, 1)]
    pts_s = ", ".join("(%.3f, %.3f, %.3f)" % (p[0] * 0.8 + cx,
                                              p[1] * 0.8 + cy,
                                              p[2] * 0.8) for p in pts)
    faces = [[0, 1, 2, 3], [4, 7, 6, 5], [0, 4, 5, 1],
             [1, 5, 6, 2], [2, 6, 7, 3], [3, 7, 4, 0]]
    idx = ", ".join(str(i) for f in faces for i in f)
    return """
    def Mesh "%s"
    {
        int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]
        int[] faceVertexIndices = [%s]
        point3f[] points = [%s]
        texCoord2f[] primvars:st = [(0.25, 0.5), (0.25, 0.5), (0.25, 0.5), (0.25, 0.5), (0.25, 0.5), (0.25, 0.5), (0.25, 0.5), (0.25, 0.5)] (
            interpolation = "vertex"
        )
        texCoord2f[] primvars:st2 = [(0.75, 0.5), (0.75, 0.5), (0.75, 0.5), (0.75, 0.5), (0.75, 0.5), (0.75, 0.5), (0.75, 0.5), (0.75, 0.5)] (
            interpolation = "vertex"
        )
%s
        uniform token subdivisionScheme = "none"
        rel material:binding = </root/Looks/%s>
    }""" % (name, idx, pts_s, primvars, mat)


def material_primfunc():
    return """
        def Material "MatPrimFunc"
        {
            token outputs:surface.connect = </root/Looks/MatPrimFunc/Surface.outputs:surface>
            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0, 0, 0)
                color3f inputs:emissiveColor.connect = </root/Looks/MatPrimFunc/Emis.outputs:out>
                float inputs:roughness = 0.5
                token outputs:surface
            }%s%s
            def Shader "Sub"
            {
                uniform token info:id = "ND_subtract_float"
                float inputs:in1.connect = </root/Looks/MatPrimFunc/AORd.outputs:result>
                float inputs:in2 = 0.25
                float outputs:out
            }
            def Shader "Abs"
            {
                uniform token info:id = "ND_absval_float"
                float inputs:in.connect = </root/Looks/MatPrimFunc/Sub.outputs:out>
                float outputs:out
            }
            def Shader "Clamp"
            {
                uniform token info:id = "ND_clamp_float"
                float inputs:in.connect = </root/Looks/MatPrimFunc/Abs.outputs:out>
                float inputs:low = 0.0
                float inputs:high = 1.0
                float outputs:out
            }
            def Shader "Remap"
            {
                uniform token info:id = "ND_remap_float"
                float inputs:in.connect = </root/Looks/MatPrimFunc/Clamp.outputs:out>
                float inputs:inlow = 0.0
                float inputs:inhigh = 1.0
                float inputs:outlow = 0.0
                float inputs:outhigh = 1.0
                float outputs:out
            }
            def Shader "Pow"
            {
                uniform token info:id = "ND_power_float"
                float inputs:in1.connect = </root/Looks/MatPrimFunc/Remap.outputs:out>
                float inputs:in2 = 1.0
                float outputs:out
            }
            def Shader "Smooth"
            {
                uniform token info:id = "ND_smoothstep_float"
                float inputs:in.connect = </root/Looks/MatPrimFunc/Pow.outputs:out>
                float inputs:low = 0.5
                float inputs:high = 0.75
                float outputs:out
            }
            def Shader "Mask"
            {
                uniform token info:id = "ND_combine3_color3"
                float inputs:in1.connect = </root/Looks/MatPrimFunc/Smooth.outputs:out>
                float inputs:in2.connect = </root/Looks/MatPrimFunc/Smooth.outputs:out>
                float inputs:in3.connect = </root/Looks/MatPrimFunc/Smooth.outputs:out>
                color3f outputs:out
            }
            def Shader "Emis"
            {
                uniform token info:id = "ND_multiply_color3"
                color3f inputs:in1.connect = </root/Looks/MatPrimFunc/Mask.outputs:out>
                color3f inputs:in2.connect = </root/Looks/MatPrimFunc/TintRd.outputs:result>
                color3f outputs:out
            }
        }""" % (reader("AORd", "ao", "float", "result", "UsdPrimvarReader_float"),
                 reader("TintRd", "tint", "float3", "result",
                        "UsdPrimvarReader_float3"))


def material_ng():
    return """
        def Material "MatNG"
        {
            token outputs:surface.connect = </root/Looks/MatNG/Surface.outputs:surface>
            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0, 0, 0)
                color3f inputs:emissiveColor.connect = </root/Looks/MatNG/NG.outputs:out>
                float inputs:roughness = 0.5
                token outputs:surface
            }%s
            def NodeGraph "NG"
            {
                color3f outputs:out.connect = </root/Looks/MatNG/NG/Mul.outputs:out>
                def Shader "ST"
                {
                    uniform token info:id = "UsdPrimvarReader_float2"
                    string inputs:varname = "st"
                    float2 outputs:result
                }
                def Shader "TexA"
                {
                    uniform token info:id = "UsdUVTexture"
                    asset inputs:file = @%s@
                    float2 inputs:st.connect = </root/Looks/MatNG/NG/ST.outputs:result>
                    float3 outputs:rgb
                }
                def Shader "Tint"
                {
                    uniform token info:id = "ND_constant_color3"
                    color3f inputs:value = (0, 1, 1)
                    color3f outputs:out
                }
                def Shader "Mul"
                {
                    uniform token info:id = "ND_multiply_color3"
                    color3f inputs:in1.connect = </root/Looks/MatNG/NG/TexA.outputs:rgb>
                    color3f inputs:in2.connect = </root/Looks/MatNG/NG/Tint.outputs:out>
                    color3f outputs:out
                }
            }
        }""" % ("", TEX.replace("\\", "/"))


def material_colorop():
    return """
        def Material "MatColorOp"
        {
            token outputs:surface.connect = </root/Looks/MatColorOp/Surface.outputs:surface>
            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0, 0, 0)
                color3f inputs:emissiveColor.connect = </root/Looks/MatColorOp/Inv.outputs:out>
                float inputs:roughness = 0.5
                token outputs:surface
            }%s
            def Shader "Inv"
            {
                uniform token info:id = "ND_invert_color3"
                color3f inputs:in.connect = </root/Looks/MatColorOp/TexB.outputs:rgb>
                color3f outputs:out
            }
        }""" % (reader("ST2", "st2") + tex_shader("MatColorOp", "TexB", "ST2"),)


def material_func2():
    return """
        def Material "MatFunc2"
        {
            token outputs:surface.connect = </root/Looks/MatFunc2/Surface.outputs:surface>
            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0, 0, 0)
                color3f inputs:emissiveColor.connect = </root/Looks/MatFunc2/Mask.outputs:out>
                float inputs:roughness = 0.5
                token outputs:surface
            }%s
            def Shader "Step"
            {
                uniform token info:id = "ND_step_float"
                float inputs:in.connect = </root/Looks/MatFunc2/Vrd.outputs:result>
                float inputs:edge = 0.25
                float outputs:out
            }
            def Shader "NotStep"
            {
                uniform token info:id = "ND_invert_float"
                float inputs:in.connect = </root/Looks/MatFunc2/Step.outputs:out>
                float outputs:out
            }
            def Shader "Round"
            {
                uniform token info:id = "ND_round_float"
                float inputs:in.connect = </root/Looks/MatFunc2/Vrd.outputs:result>
                float outputs:out
            }
            def Shader "MAdd"
            {
                uniform token info:id = "ND_multiply_add_float"
                float inputs:in1.connect = </root/Looks/MatFunc2/Round.outputs:out>
                float inputs:in2 = 0.5
                float inputs:in3 = 0.5
                float outputs:out
            }
            def Shader "BClamp"
            {
                uniform token info:id = "ND_clamp_float"
                float inputs:in.connect = </root/Looks/MatFunc2/MAdd.outputs:out>
                float inputs:low = 0.0
                float inputs:high = 1.0
                float outputs:out
            }
            def Shader "GMin"
            {
                uniform token info:id = "ND_min_float"
                float inputs:in1.connect = </root/Looks/MatFunc2/NotStep.outputs:out>
                float inputs:in2 = 1.0
                float outputs:out
            }
            def Shader "Mask"
            {
                uniform token info:id = "ND_combine3_color3"
                float inputs:in1.connect = </root/Looks/MatFunc2/Step.outputs:out>
                float inputs:in2.connect = </root/Looks/MatFunc2/GMin.outputs:out>
                float inputs:in3.connect = </root/Looks/MatFunc2/BClamp.outputs:out>
                color3f outputs:out
            }
        }""" % reader("Vrd", "v", "float", "result", "UsdPrimvarReader_float")


def material_func3():
    return """
        def Material "MatFunc3"
        {
            token outputs:surface.connect = </root/Looks/MatFunc3/Surface.outputs:surface>
            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0, 0, 0)
                color3f inputs:emissiveColor.connect = </root/Looks/MatFunc3/Mask.outputs:out>
                float inputs:roughness = 0.5
                token outputs:surface
            }%s
            def Shader "Lum"
            {
                uniform token info:id = "ND_luminance_color3"
                color3f inputs:in.connect = </root/Looks/MatFunc3/TexA.outputs:rgb>
                float outputs:out
            }
            def Shader "Norm"
            {
                uniform token info:id = "ND_normalize_color3"
                color3f inputs:in.connect = </root/Looks/MatFunc3/TexB.outputs:rgb>
                color3f outputs:out
            }
            def Shader "Len"
            {
                uniform token info:id = "ND_length_color3"
                color3f inputs:in.connect = </root/Looks/MatFunc3/TexB.outputs:rgb>
                float outputs:out
            }
            def Shader "Cross"
            {
                uniform token info:id = "ND_crossproduct_color3"
                color3f inputs:in1.connect = </root/Looks/MatFunc3/TexA.outputs:rgb>
                color3f inputs:in2.connect = </root/Looks/MatFunc3/TexB.outputs:rgb>
                color3f outputs:out
            }
            def Shader "Axis"
            {
                uniform token info:id = "ND_constant_color3"
                color3f inputs:value = (0, 0, 1)
                color3f outputs:out
            }
            def Shader "Dot"
            {
                uniform token info:id = "ND_dotproduct_color3"
                color3f inputs:in1.connect = </root/Looks/MatFunc3/Cross.outputs:out>
                color3f inputs:in2.connect = </root/Looks/MatFunc3/Axis.outputs:out>
                float outputs:out
            }
            def Shader "Mask"
            {
                uniform token info:id = "ND_combine3_color3"
                float inputs:in1.connect = </root/Looks/MatFunc3/Lum.outputs:out>
                float inputs:in2.connect = </root/Looks/MatFunc3/Len.outputs:out>
                float inputs:in3.connect = </root/Looks/MatFunc3/Dot.outputs:out>
                color3f outputs:out
            }
        }""" % (reader("ST", "st") + reader("ST2", "st2") +
                 tex_shader("MatFunc3", "TexA", "ST") +
                 tex_shader("MatFunc3", "TexB", "ST2"),)


def material_func4():
    return """
        def Material "MatFunc4"
        {
            token outputs:surface.connect = </root/Looks/MatFunc4/Surface.outputs:surface>
            def Shader "Surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                color3f inputs:diffuseColor = (0, 0, 0)
                color3f inputs:emissiveColor.connect = </root/Looks/MatFunc4/Mask.outputs:out>
                float inputs:roughness = 0.5
                token outputs:surface
            }%s
            def Shader "Dist"
            {
                uniform token info:id = "ND_distance_color3"
                color3f inputs:in1.connect = </root/Looks/MatFunc4/TexA.outputs:rgb>
                color3f inputs:in2.connect = </root/Looks/MatFunc4/TexB.outputs:rgb>
                float outputs:out
            }
            def Shader "DClamp"
            {
                uniform token info:id = "ND_clamp_float"
                float inputs:in.connect = </root/Looks/MatFunc4/Dist.outputs:out>
                float inputs:low = 0.0
                float inputs:high = 1.0
                float outputs:out
            }
            def Shader "DInv"
            {
                uniform token info:id = "ND_invert_float"
                float inputs:in.connect = </root/Looks/MatFunc4/DClamp.outputs:out>
                float outputs:out
            }
            def Shader "Cos"
            {
                uniform token info:id = "ND_cos_float"
                float inputs:in.connect = </root/Looks/MatFunc4/Zrd.outputs:result>
                float outputs:out
            }
            def Shader "Ln"
            {
                uniform token info:id = "ND_ln_float"
                float inputs:in = 1.0
                float outputs:out
            }
            def Shader "Exp"
            {
                uniform token info:id = "ND_exp_float"
                float inputs:in.connect = </root/Looks/MatFunc4/Ln.outputs:out>
                float outputs:out
            }
            def Shader "Mask"
            {
                uniform token info:id = "ND_combine3_color3"
                float inputs:in1.connect = </root/Looks/MatFunc4/DInv.outputs:out>
                float inputs:in2.connect = </root/Looks/MatFunc4/Cos.outputs:out>
                float inputs:in3.connect = </root/Looks/MatFunc4/Exp.outputs:out>
                color3f outputs:out
            }
        }""" % (reader("Zrd", "z", "float", "result", "UsdPrimvarReader_float") +
                 reader("ST", "st") + reader("ST2", "st2") +
                 tex_shader("MatFunc4", "TexA", "ST") +
                 tex_shader("MatFunc4", "TexB", "ST2"),)


def write_fixture():
    if not os.path.isdir(OUTD):
        os.makedirs(OUTD)
    write_png(TEX, 2, 1, [(255, 255, 0, 255), (0, 255, 255, 255)])
    prim = """        float[] primvars:ao = [1, 1, 1, 1, 1, 1, 1, 1] (
            interpolation = "vertex"
        )
        color3f[] primvars:tint = [(0, 1, 0), (0, 1, 0), (0, 1, 0), (0, 1, 0), (0, 1, 0), (0, 1, 0), (0, 1, 0), (0, 1, 0)] (
            interpolation = "vertex"
        )
"""
    prim_v = """        float[] primvars:v = [0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5] (
            interpolation = "vertex"
        )
"""
    prim_z = """        float[] primvars:z = [0, 0, 0, 0, 0, 0, 0, 0] (
            interpolation = "vertex"
        )
"""
    looks = "\n".join([material_primfunc(), material_ng(),
                       material_colorop(), material_func2(),
                       material_func3(), material_func4()])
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
""" % (cube_usda("CubePrimFunc", -4.0, "MatPrimFunc", prim, cy=2.2) +
       cube_usda("CubeNG", 0.0, "MatNG", cy=2.2) +
       cube_usda("CubeColorOp", 4.0, "MatColorOp", cy=2.2) +
       cube_usda("CubeFunc2", -4.0, "MatFunc2", prim_v, cy=-2.2) +
       cube_usda("CubeFunc3", 0.0, "MatFunc3", cy=-2.2) +
       cube_usda("CubeFunc4", 4.0, "MatFunc4", prim_z, cy=-2.2), looks)
    with open(FIXTURE, "w", encoding="utf-8") as f:
        f.write(usda)


def main():
    emit("RESULT_BEGIN")
    try:
        write_fixture()
        geo = app.createNode("fr.inria.built-in.ReadGeo")
        geo.setScriptName("netr_geo")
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

            png = os.path.join(OUTD, "network.png")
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
                vals = png_region_means(png)
                tl, tm, tr, bl, bm, br = vals
                emit("top: primfunc=%r ng=%r colorop=%r" % (tl, tm, tr))
                emit("bot: func2=%r func3=%r func4=%r" % (bl, bm, br))

                def check(label, got, lit, pred, desc):
                    if got[3] < 50:
                        fail("%s not lit: %r" % (label, got))
                        return
                    if pred(got):
                        emit("PASS %s produced %s" % (label, desc))
                    else:
                        fail("%s expected %s, got %r" % (label, desc, got))

                check("primvar function network", tl, True,
                      lambda v: v[1] > 150 and v[0] < 80 and v[2] < 80,
                      "GREEN")
                check("NodeGraph multiply", tm, True,
                      lambda v: v[1] > 150 and v[0] < 80 and v[2] < 80,
                      "GREEN")
                check("invert color function", tr, True,
                      lambda v: v[0] > 150 and v[1] < 80 and v[2] < 80,
                      "RED")
                check("step/round/multiply_add/min/clamp", bl, True,
                      lambda v: v[0] > 150 and v[1] < 80 and v[2] > 150,
                      "MAGENTA")
                check("luminance/length/cross/dot/normalize", bm, True,
                      lambda v: v[0] > 150 and v[1] > 150 and v[2] > 150,
                      "WHITE")
                check("distance/invert/cos/log/exp", br, True,
                      lambda v: v[0] < 80 and v[1] > 150 and v[2] > 150,
                      "CYAN")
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
