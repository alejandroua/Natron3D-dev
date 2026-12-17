# Dedicated UsdLuxShapingAPI IES profile test (archive + Import Lights + Cycles).
#
# Run inside Natron's headless interpreter:
#   Natron-install\Renderer\NatronRenderer.exe \
#       Natron\tools\usd-samples\usd_ies_render_test.py
#
# Writes a tiny IES file + inline USD fixture under %TEMP%/natron_usd_ies_render:
# a SphereLight carrying inputs:shaping:ies:file, angleScale=0.75 and
# normalize=true, plus a cube. Loads via ReadGeo, triggers Import Lights, checks
# the helper carried iesFile/iesAngleScale/iesNormalize into Light3D's knobs,
# then renders with Cycles and verifies the image is non-empty.
# Prints "IES R RESULT DONE_OK".

import os
import struct
import sys
import time
import zlib

TMP = os.environ.get("TEMP") or os.environ.get("TMP") or r"C:\Windows\Temp"
OUTD = os.path.join(TMP, "natron_usd_ies_render")
IES = os.path.join(OUTD, "ies_test.ies")
FIXTURE = os.path.join(OUTD, "ies_light.usda")
FAILS = []


def emit(m):
    sys.stderr.write("IES R %s\n" % m)
    sys.stderr.flush()


def fail(m):
    FAILS.append(m)
    emit("FAIL %s" % m)


def write_fixture():
    if not os.path.isdir(OUTD):
        os.makedirs(OUTD)
    with open(IES, "w", encoding="ascii") as f:
        f.write(
            "IESNA:LM-63-2002\n"
            "[TEST] Natron USD IES\n"
            "TILT=NONE\n"
            "1 1000 1 2 1 1 0 0.1 0.1 0 1 1 0\n"
            "0 90\n"
            "0\n"
            "1000 1000\n")
    pts = [(-1, -1, -1), (1, -1, -1), (1, 1, -1), (-1, 1, -1),
           (-1, -1, 1), (1, -1, 1), (1, 1, 1), (-1, 1, 1)]
    faces = [[0, 1, 2, 3], [4, 7, 6, 5], [0, 4, 5, 1],
             [1, 5, 6, 2], [2, 6, 7, 3], [3, 7, 4, 0]]
    pts_s = ", ".join("(%.3f, %.3f, %.3f)" % p for p in pts)
    idx = ", ".join(str(i) for f in faces for i in f)
    usda = """#usda 1.0
(
    defaultPrim = "root"
    metersPerUnit = 1
    upAxis = "Y"
)
def Xform "root"
{
    def Mesh "Cube"
    {
        int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]
        int[] faceVertexIndices = [%s]
        point3f[] points = [%s]
        uniform token subdivisionScheme = "none"
    }
    def SphereLight "IesKey"
    {
        float inputs:intensity = 500
        float inputs:radius = 0.05
        asset inputs:shaping:ies:file = @ies_test.ies@
        float inputs:shaping:ies:angleScale = 0.75
        bool inputs:shaping:ies:normalize = 1
        double3 xformOp:translate = (0, 0, 4)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
}
""" % (idx, pts_s)
    with open(FIXTURE, "w", encoding="utf-8") as f:
        f.write(usda)


def png_lit_count(path):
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
            w, h, _depth, ctype = struct.unpack(">IIBB", chunk[:10])
        elif typ == b"IDAT":
            idat += chunk
        pos += 12 + ln
    bpp = {0: 1, 2: 3, 6: 4}.get(ctype, 4)
    raw = zlib.decompress(idat)
    stride = w * bpp + 1
    prev = bytearray(w * bpp)
    lit = 0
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
            if cur[i] + cur[i + 1] + cur[i + 2] > 24:
                lit += 1
    return lit


def main():
    emit("RESULT_BEGIN")
    try:
        write_fixture()
        geo = app.createNode("fr.inria.built-in.ReadGeo")
        geo.setScriptName("ies_geo")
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
            geo.getParam("importLights").trigger()
            time.sleep(1.2)
            light = None
            for n in list(app.getChildren()):
                try:
                    if n.getLabel() == "IesKey" and \
                            n.getPluginID() == "fr.inria.built-in.Light3D":
                        light = n
                        break
                except Exception:
                    pass
            if light is None:
                fail("no imported IesKey Light3D")
            else:
                ies_val = str(light.getParam("iesFile").get() or "")
                emit("iesFile=%r" % ies_val)
                if not ies_val.replace("\\", "/").endswith("ies_test.ies"):
                    fail("iesFile knob=%r" % ies_val)
                try:
                    ang = float(light.getParam("iesAngleScale").get())
                    if abs(ang - 0.75) > 1e-4:
                        fail("iesAngleScale=%r != 0.75" % ang)
                    norm = bool(light.getParam("iesNormalize").get())
                    if not norm:
                        fail("iesNormalize knob not set")
                except Exception as exc:
                    fail("IES knobs read error: %s" % exc)

                cam = app.createNode("fr.inria.built-in.Camera3D")
                cam.getParam("translateX").setValue(0.0)
                cam.getParam("translateY").setValue(0.0)
                cam.getParam("translateZ").setValue(8.0)
                cam.getParam("focalLength").setValue(35.0)
                cam.getParam("hAperture").setValue(36.0)
                cam.getParam("vAperture").setValue(24.0)
                scene = app.createNode("fr.inria.built-in.Scene3D")
                scene.connectInput(0, geo)
                scene.connectInput(1, light)
                cyc = app.createNode("fr.inria.built-in.CyclesRender")
                cyc.connectInput(1, scene)
                cyc.connectInput(2, cam)
                try:
                    cyc.getParam("FastRenderMode").setValue(True)
                except Exception:
                    pass
                try:
                    cyc.getParam("samples").setValue(4)
                except Exception:
                    pass
                png = os.path.join(OUTD, "ies_render.png")
                if os.path.isfile(png):
                    os.remove(png)
                app.getProjectParam("frameRange").setValue(1, 0)
                app.getProjectParam("frameRange").setValue(1, 1)
                w = app.createWriter(png)
                w.connectInput(0, cyc)
                try:
                    w.getParam("formatType").set("PNG")
                except Exception:
                    pass
                app.render(w, 1, 1)
                for _ in range(600):
                    if os.path.isfile(png) and os.path.getsize(png) > 1024:
                        time.sleep(0.5)
                        break
                    time.sleep(0.25)
                if not os.path.isfile(png):
                    fail("IES render produced no output")
                else:
                    lit = png_lit_count(png)
                    emit("lit=%d" % lit)
                    if lit < 100:
                        fail("IES render too dark/unlit (%d)" % lit)
    except Exception as exc:
        fail("exception: %s" % exc)
    try:
        c = app.createNode("fr.inria.built-in.Constant")
        wd = app.createWriter(os.path.join(OUTD, "_dummy.png"))
        wd.connectInput(0, c)
    except Exception:
        pass
    emit("RESULT_END")
    if FAILS:
        emit("RESULT FAILED %d" % len(FAILS))
        sys.exit(1)
    emit("RESULT DONE_OK")
    return 0


main()
