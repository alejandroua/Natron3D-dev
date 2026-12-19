# Cycles render test for unifiednoise2d/3d + flake2d (helper 0.29.0).
#
# Run inside Natron's headless interpreter:
#   Natron-install\Renderer\NatronRenderer.exe \
#       Natron\tools\usd-samples\usd_uni_render_test.py
#
# Builds a 3x3 grid of emission-only quads under %TEMP%:
#   top:    unifiednoise2d type 0 (Perlin) | type 1 (Cell) | type 2 (Worley)
#   middle: unifiednoise2d type 3 (Fractal) | unifiednoise3d type 0 | unifiednoise3d type 2
#   bottom: flake2d presence | flake2d rand | flake2d flakenormal
# Unified noise quads use a dark 0.03 base so the quad is distinguishable from
# the black background; checks non-flat grayscale variation per cell, then
# compares 120 interior samples of every cell against the MaterialX reference
# port (matx_noise_ref.py): PARITY median/p90/within12 per cell.
# Prints "UNI PASS/FAIL" lines and "UNI RESULT DONE_OK" on success.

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
OUTD = os.path.join(TMP, "natron_usd_uni_render")
FIXTURE = os.path.join(OUTD, "uni_render.usda")
FAILS = []


def emit(m):
    sys.stderr.write("UNI %s\n" % m)
    sys.stderr.flush()


def fail(m):
    FAILS.append(m)
    emit("FAIL %s" % m)


def shader(name, node_id, inputs, outputs):
    lines = ['            def Shader "%s"' % name, "            {",
             '                uniform token info:id = "%s"' % node_id]
    for iname, (vtype, val) in inputs.items():
        if isinstance(val, str) and val.startswith("<"):
            lines.append('                %s inputs:%s.connect = %s'
                         % (vtype, iname, val))
        else:
            lines.append('                %s inputs:%s = %s'
                         % (vtype, iname, val))
    for oname, vtype in outputs.items():
        lines.append("                %s outputs:%s" % (vtype, oname))
    lines.append("            }")
    return "\n".join(lines)


def make_material(name, nodes, conn, is_color):
    m = "/root/Looks/%s" % name
    body = list(nodes)
    if is_color:
        col = conn
    else:
        body.append(shader("ToRGB", "ND_combine3_color3", {
            "in1": ("float", conn), "in2": ("float", conn),
            "in3": ("float", conn),
        }, {"out": "color3f"}))
        col = "<%s/ToRGB.outputs:out>" % m
    body.append(shader("Scale", "ND_multiply_color3", {
        "in1": ("color3f", col), "in2": ("color3f", "(0.92, 0.92, 0.92)"),
    }, {"out": "color3f"}))
    body.append(shader("Base", "ND_add_color3", {
        "in1": ("color3f", "<%s/Scale.outputs:out>" % m),
        "in2": ("color3f", "(0.03, 0.03, 0.03)"),
    }, {"out": "color3f"}))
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


def mat_unified(name, dims, typ, extra):
    m = "/root/Looks/%s" % name
    nodes = [shader("ST", "ND_texcoord_vector2", {"index": ("int", "0")},
                    {"out": "float2"})]
    inputs = {}
    if dims == 2:
        inputs["texcoord"] = ("float2", "<%s/ST.outputs:out>" % m)
    else:
        nodes.append(shader("POS", "ND_position_vector3", {}, {"out": "vector3f"}))
        nodes.append(shader("POSS", "ND_multiply_vector3", {
            "in1": ("vector3f", "<%s/POS.outputs:out>" % m),
            "in2": ("vector3f", "(2, 2, 2)"),
        }, {"out": "vector3f"}))
        inputs["position"] = ("vector3f", "<%s/POSS.outputs:out>" % m)
    inputs.update(extra)
    inputs["type"] = ("int", str(typ))
    nid = "ND_unifiednoise2d_float" if dims == 2 else "ND_unifiednoise3d_float"
    nodes.append(shader("U", nid, inputs, {"out": "float"}))
    return make_material(name, nodes, "<%s/U.outputs:out>" % m, False)


def mat_flake(name, dims, out_name, is_color=False):
    m = "/root/Looks/%s" % name
    nodes = [shader("ST", "ND_texcoord_vector2", {"index": ("int", "0")},
                    {"out": "float2"})]
    inputs = {
        "size": ("float", "0.12"),
        "roughness": ("float", "0.6"),
        "coverage": ("float", "0.9"),
    }
    if dims == 2:
        inputs["texcoord"] = ("float2", "<%s/ST.outputs:out>" % m)
    nid = "ND_flake2d" if dims == 2 else "ND_flake3d"
    outs = {"id": "int", "rand": "float", "presence": "float",
            "flakenormal": "vector3f"}
    nodes.append(shader("F", nid, inputs, outs))
    conn = "<%s/F.outputs:%s>" % (m, out_name)
    if is_color:
        # flakenormal -> *0.5 + 0.5 to view as positive RGB
        nodes.append(shader("Half", "ND_multiply_color3", {
            "in1": ("color3f", conn), "in2": ("color3f", "(0.5, 0.5, 0.5)"),
        }, {"out": "color3f"}))
        nodes.append(shader("Bias", "ND_add_color3", {
            "in1": ("color3f", "<%s/Half.outputs:out>" % m),
            "in2": ("color3f", "(0.5, 0.5, 0.5)"),
        }, {"out": "color3f"}))
        return make_material(name, nodes, "<%s/Bias.outputs:out>" % m, True)
    return make_material(name, nodes, conn, False)


def quad_usda(name, cx, cy, mat):
    half = 0.6
    pts = [(-1, -1), (1, -1), (1, 1), (-1, 1)]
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


def write_fixture():
    if not os.path.isdir(OUTD):
        os.makedirs(OUTD)
    looks = "\n".join([
        mat_unified("MatU2Perlin", 2, 0, {
            "freq": ("float2", "(4, 4)"),
            "offset": ("float2", "(0.13, 0.27)"),
            "jitter": ("float", "1.0"),
        }),
        mat_unified("MatU2Cell", 2, 1, {
            "freq": ("float2", "(6, 6)"),
            "jitter": ("float", "1.0"),
        }),
        mat_unified("MatU2Worley", 2, 2, {
            "freq": ("float2", "(5, 5)"),
            "jitter": ("float", "0.7"),
            "style": ("int", "0"),
        }),
        mat_unified("MatU2Fractal", 2, 3, {
            "freq": ("float2", "(3, 3)"),
            "offset": ("float2", "(0.2, 0.1)"),
            "octaves": ("int", "4"),
            "lacunarity": ("float", "2.2"),
            "diminish": ("float", "0.55"),
            "jitter": ("float", "1.0"),
            "outmin": ("float", "0.0"),
            "outmax": ("float", "1.0"),
        }),
        mat_unified("MatU3Perlin", 3, 0, {
            "freq": ("vector3f", "(2.5, 2.5, 2.5)"),
            "offset": ("vector3f", "(0.3, 0.2, 0.1)"),
            "jitter": ("float", "1.0"),
        }),
        mat_unified("MatU3Worley", 3, 2, {
            "freq": ("vector3f", "(3.5, 3.5, 3.5)"),
            "jitter": ("float", "0.6"),
            "style": ("int", "1"),
        }),
        mat_flake("MatFlakePres", 2, "presence", False),
        mat_flake("MatFlakeRand", 2, "rand", False),
        mat_flake("MatFlakeNorm", 2, "flakenormal", True),
    ])
    quads = (
        quad_usda("Q1", -4.8, 2.5, "MatU2Perlin") +
        quad_usda("Q2", 0.0, 2.5, "MatU2Cell") +
        quad_usda("Q3", 4.8, 2.5, "MatU2Worley") +
        quad_usda("Q4", -4.8, 0.0, "MatU2Fractal") +
        quad_usda("Q5", 0.0, 0.0, "MatU3Perlin") +
        quad_usda("Q6", 4.8, 0.0, "MatU3Worley") +
        quad_usda("Q7", -4.8, -2.5, "MatFlakePres") +
        quad_usda("Q8", 0.0, -2.5, "MatFlakeRand") +
        quad_usda("Q9", 4.8, -2.5, "MatFlakeNorm"))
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


def cell_stats(path):
    w, h, bpp, rows = read_png(path)
    stats = [{"lit": 0, "sum": 0.0, "sq": 0.0, "colors": set(),
              "lmin": 1e9, "lmax": -1e9} for _ in range(9)]
    for y in range(h):
        row = rows[y]
        ry = 0 if y < h // 3 else (1 if y < (2 * h) // 3 else 2)
        for x in range(w):
            i = x * bpp
            r, g, b = row[i], row[i + 1], row[i + 2]
            luma = 0.2126 * r + 0.7152 * g + 0.0722 * b
            if luma <= 20.0:
                continue
            rx = 0 if x < w // 3 else (1 if x < (2 * w) // 3 else 2)
            s = stats[ry * 3 + rx]
            s["lit"] += 1
            s["sum"] += luma
            s["sq"] += luma * luma
            s["lmin"] = min(s["lmin"], luma)
            s["lmax"] = max(s["lmax"], luma)
            s["colors"].add((r >> 4, g >> 4, b >> 4))
    out = []
    for s in stats:
        n = max(1, s["lit"])
        mean = s["sum"] / n
        std = max(0.0, s["sq"] / n - mean * mean) ** 0.5
        out.append({
            "lit": s["lit"], "mean": mean, "std": std,
            "range": s["lmax"] - s["lmin"], "ncolors": len(s["colors"]),
        })
    return out


def _parity_expected(cell, uu, vv, wx, wy):
    if cell == 0:
        v = mx.perlin2(uu * 4.0 + 0.13, vv * 4.0 + 0.27) * 0.5 + 0.5
        return (v, v, v)
    if cell == 1:
        v = mx.cell_float2(uu * 6.0, vv * 6.0)
        return (v, v, v)
    if cell == 2:
        v = mx.worley2((uu * 5.0, vv * 5.0), 0.7, 0, 0)
        v = max(0.0, min(1.0, v))
        return (v, v, v)
    if cell == 3:
        v = mx.fractal3(uu * 3.0 + 0.2, vv * 3.0 + 0.1, 0.0,
                        4, 2.2, 0.55)
        v = max(0.0, min(1.0, v))
        return (v, v, v)
    if cell == 4:
        v = mx.perlin3(wx * 2.0 * 2.5 + 0.3, wy * 2.0 * 2.5 + 0.2,
                       0.1) * 0.5 + 0.5
        v = max(0.0, min(1.0, v))
        return (v, v, v)
    if cell == 5:
        v = mx.worley3((wx * 2.0 * 3.5, wy * 2.0 * 3.5, 0.0),
                       0.6, 1, 0)
        v = max(0.0, min(1.0, v))
        return (v, v, v)
    fid, rnd, pres, nrm = mx.flake(
        0.12, 0.6, 0.9, (uu, vv, 0.0),
        (0.0, 0.0, 1.0), (1.0, 0.0, 0.0), (0.0, 1.0, 0.0))
    if cell == 6:
        return (pres, pres, pres)
    if cell == 7:
        return (rnd, rnd, rnd)
    return tuple(nrm[k] * 0.5 + 0.5 for k in range(3))


def parity_check(path):
    w, h, bpp, rows = read_png(path)
    half_w = 7.2
    half_h = 4.8
    cells = [(-4.8, 2.5), (0.0, 2.5), (4.8, 2.5),
             (-4.8, 0.0), (0.0, 0.0), (4.8, 0.0),
             (-4.8, -2.5), (0.0, -2.5), (4.8, -2.5)]
    names = ["U2Perlin", "U2Cell", "U2Worley",
             "U2Fractal", "U3Perlin", "U3Worley",
             "FlakePresence", "FlakeRand", "FlakeNormal"]
    for cell, nm in enumerate(names):
        cx, cy = cells[cell]
        px0 = int(round(((cx - 0.6) / half_w + 1.0) / 2.0 * w))
        px1 = int(round(((cx + 0.6) / half_w + 1.0) / 2.0 * w))
        py0 = int(round((1.0 - (cy + 0.6) / half_h) / 2.0 * h))
        py1 = int(round((1.0 - (cy - 0.6) / half_h) / 2.0 * h))
        errs = []
        for py in range(py0 + 10, py1 - 10, 12):
            for px in range(px0 + 10, px1 - 10, 12):
                wx = ((px + 0.5) / w - 0.5) * 2.0 * half_w
                wy = (0.5 - (py + 0.5) / h) * 2.0 * half_h
                uu = (wx - (cx - 0.6)) / 1.2
                vv = (wy - (cy - 0.6)) / 1.2
                exp = _parity_expected(cell, uu, vv, wx, wy)
                got = rows[py][px * bpp:px * bpp + 3]
                e = max(abs(got[k] - mx.srgb8(0.03 + 0.92 * exp[k]))
                        for k in range(3))
                errs.append(e)
        errs.sort()
        med = errs[len(errs) // 2]
        p90 = errs[int(len(errs) * 0.9)]
        within = sum(1 for e in errs if e <= 12.0)
        emit("PARITY %s median=%.1f p90=%.1f within12=%d/%d"
             % (nm, med, p90, within, len(errs)))
        if med > 4.0 or within < int(len(errs) * 0.78):
            fail("%s parity mismatch: median=%.1f p90=%.1f "
                 "within12=%d/%d" % (nm, med, p90, within, len(errs)))


def main():
    emit("RESULT_BEGIN")
    try:
        write_fixture()
        geo = app.createNode("fr.inria.built-in.ReadGeo")
        geo.setScriptName("uni_geo")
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
            png = os.path.join(OUTD, "uni.png")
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
                st = cell_stats(png)
                names = ["U2Perlin", "U2Cell", "U2Worley",
                         "U2Fractal", "U3Perlin", "U3Worley",
                         "FlakePresence", "FlakeRand", "FlakeNormal"]
                for nm, s in zip(names, st):
                    emit("%s lit=%d mean=%.1f std=%.1f range=%.1f colors=%d"
                         % (nm, s["lit"], s["mean"], s["std"], s["range"],
                            s["ncolors"]))
                # Unified noise cells: non-flat grayscale, lit quad.
                for nm, s in zip(names[:6], st[:6]):
                    if s["lit"] < 200:
                        fail("%s cell not rendered (lit=%d)" % (nm, s["lit"]))
                    elif s["std"] < 5.0 or s["ncolors"] < 4 or \
                            s["range"] < 30.0:
                        fail("%s is flat/uniform: %r" % (nm, s))
                    else:
                        emit("PASS %s non-flat noise (std %.1f)" % (nm, s["std"]))
                # Flake presence/rand: sparse flaky pattern with variation.
                for nm, s in zip(names[6:8], st[6:8]):
                    if s["lit"] < 200:
                        fail("%s cell not rendered (lit=%d)" % (nm, s["lit"]))
                    elif s["std"] < 6.0 or s["ncolors"] < 10 or s["range"] < 40.0:
                        fail("%s is flat/uniform: %r" % (nm, s))
                    else:
                        emit("PASS %s flake variation (std %.1f)"
                             % (nm, s["std"]))
                # Flake normal: color varies around the base normal (+0.5 bias).
                fn = st[8]
                if fn["lit"] < 200:
                    fail("FlakeNormal cell not rendered (lit=%d)" % fn["lit"])
                elif fn["std"] < 3.0 or fn["ncolors"] < 10:
                    fail("FlakeNormal is flat: %r" % fn)
                else:
                    emit("PASS FlakeNormal colour variation (std %.1f, %d colors)"
                         % (fn["std"], fn["ncolors"]))
                parity_check(png)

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
