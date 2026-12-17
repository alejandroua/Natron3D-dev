# Animated PointInstancer test (native helper archive + Cycles engine path).
#
# Run inside Natron's headless interpreter:
#   Natron-install\Renderer\NatronRenderer.exe \
#       Natron\tools\usd-samples\usd_instancer_test.py
#
# Fixture: make_usd_instancer_sample.py writes usd_instancer_anim.usda with two
# prototypes (ProtoA / ProtoB), protoIndices [0,1,0,1,0] at frame 1 changing to
# [1,1,0,1,1] at frame 11, and a positions track moving every instance +1 in Y
# between frames 1 and 11.
#
# Checks:
#  * helper archive rest transforms group 3 instances under ProtoA (x=0,4,8)
#    and 2 under ProtoB (x=2,6);
#  * each prototype carries anim.times [1/24, 11/24], per-time counts
#    (ProtoA [3,1], ProtoB [2,4]) and concatenated transform blocks whose
#    translations account for membership changes and +1 Y at the second sample;
#  * Cycles renders frame 1 and frame 11 through ReadGeo multi-emit native
#    instancing; the lit-pixel centroid shifts upward by the instance motion
#    (proving getInstancerAtTime reaches the renderer).
#
# Prints "INST RESULT DONE_OK".

import glob
import json
import os
import struct
import sys
import time
import zlib

MAGIC = b"USDARC1\n"
FAILS = []
TEMP = os.environ.get("TEMP") or os.environ.get("TMP") or "."
OUTD = os.path.join(TEMP, "natron_usd_instancer_test")


def emit(msg):
    sys.stderr.write("INST %s\n" % msg)
    sys.stderr.flush()


def fail(msg):
    FAILS.append(msg)
    emit("FAIL %s" % msg)


def find_script_dir():
    cands = []
    for a in sys.argv:
        if os.path.basename(str(a)) == "usd_instancer_test.py":
            cands.append(os.path.dirname(os.path.abspath(str(a))))
    probe = os.path.abspath(os.getcwd())
    while True:
        for sub in ("tools/usd-samples", "Natron/tools/usd-samples"):
            p = os.path.join(probe, *sub.split("/"))
            if os.path.isdir(p):
                cands.append(p)
        parent = os.path.dirname(probe)
        if parent == probe:
            break
        probe = parent
    for c in cands:
        if c and os.path.isdir(c):
            return os.path.abspath(c)
    return os.getcwd()


HERE = find_script_dir()
ASSETS = os.environ.get(
    "NATRON_USD_ASSETS",
    os.path.abspath(os.path.join(HERE, "..", "geoio-tests", "assets")),
)
FIXTURE = os.path.join(ASSETS, "usd_instancer_anim.usda")


def read_archive(path):
    with open(path, "rb") as f:
        if f.read(8) != MAGIC:
            raise RuntimeError("bad magic")
        (jlen,) = struct.unpack("<Q", f.read(8))
        manifest = json.loads(f.read(jlen))
        base = f.tell()
    return manifest, base


def newest_archive(match):
    best = None
    for p in glob.glob(os.path.join(TEMP, "natron_usd_*.usdarc")):
        try:
            manifest, base = read_archive(p)
        except Exception:
            continue
        if match(str(manifest.get("source", ""))):
            mt = os.path.getmtime(p)
            if best is None or mt > best[3]:
                best = (p, manifest, base, mt)
    return best


def f32(archive, base, ref):
    count = int(ref.get("count", 0))
    with open(archive, "rb") as f:
        f.seek(base + ref["offset"])
        raw = f.read(count * 4)
    return struct.unpack("<%df" % count, raw)


def translations(buf, n):
    return [(buf[i * 16 + 12], buf[i * 16 + 13], buf[i * 16 + 14])
            for i in range(n)]


def near3(a, b, tol=2e-4):
    return max(abs(a[k] - b[k]) for k in range(3)) <= tol


def png_stats(path):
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
    cnt = 0
    sx = 0.0
    sy = 0.0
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
                cnt += 1
                sx += x
                sy += y
    if cnt == 0:
        return (0, 0.0, 0.0, w, h)
    return (cnt, sx / cnt, sy / cnt, w, h)


def check_archive():
    found = newest_archive(
        lambda s: s.replace("\\", "/").endswith("usd_instancer_anim.usda"))
    if not found:
        fail("no instancer archive")
        return
    archive, manifest, base, _ = found
    insts = manifest.get("instancers") or []
    if len(insts) != 1:
        fail("instancers %d != 1" % len(insts))
        return
    protos = insts[0].get("prototypes") or []
    by_name = {str(p.get("name", "")): p for p in protos}
    a = by_name.get("ProtoA")
    b = by_name.get("ProtoB")
    if a is None or b is None:
        fail("missing ProtoA/ProtoB: %r" % list(by_name))
        return
    if int(a.get("instanceCount", -1)) != 3 or \
            int(b.get("instanceCount", -1)) != 2:
        fail("instance counts A=%r B=%r" %
             (a.get("instanceCount"), b.get("instanceCount")))
        return
    if len(a.get("meshIndices") or []) != 1 or \
            len(b.get("meshIndices") or []) != 1:
        fail("prototype mesh count unexpected")
    a_rest = f32(archive, base, a["transforms"])
    b_rest = f32(archive, base, b["transforms"])
    if len(a_rest) != 3 * 16 or len(b_rest) != 2 * 16:
        fail("rest transform sizes A=%d B=%d" %
             (len(a_rest), len(b_rest)))
        return
    for got, want in zip(translations(a_rest, 3),
                         [(0, 0, 0), (4, 0, 0), (8, 0, 0)]):
        if not near3(got, want):
            fail("ProtoA rest %r != %r" % (got, want))
            return
    for got, want in zip(translations(b_rest, 2),
                         [(2, 0, 0), (6, 0, 0)]):
        if not near3(got, want):
            fail("ProtoB rest %r != %r" % (got, want))
            return

    cases = (
        ("ProtoA", a, [3, 1], (0, 4, 8), (4,)),
        ("ProtoB", b, [2, 4], (2, 6), (0, 2, 6, 8)),
    )
    for name, proto, counts_want, xs0, xs1 in cases:
        anim = proto.get("anim")
        if not anim:
            fail("%s has no anim" % name)
            continue
        times = anim.get("times") or []
        if len(times) != 2 or abs(times[0] - 1.0 / 24.0) > 1e-9 or \
                abs(times[1] - 11.0 / 24.0) > 1e-9:
            fail("%s anim times %r" % (name, times))
            continue
        counts = anim.get("counts") or []
        if counts != counts_want:
            fail("%s anim counts %r != %r" %
                 (name, counts, counts_want))
            continue
        buf = f32(archive, base, anim["transforms"])
        want_len = (counts[0] + counts[1]) * 16
        if len(buf) != want_len:
            fail("%s anim transforms %d != %d" %
                 (name, len(buf), want_len))
            continue
        n0 = counts[0]
        n1 = counts[1]
        t0 = translations(buf[:n0 * 16], n0)
        t1 = translations(buf[n0 * 16:(n0 + n1) * 16], n1)
        for i, x in enumerate(xs0):
            if i >= len(t0) or not near3(t0[i], (x, 0, 0)):
                fail("%s anim frame1[%d] %r" % (name, i, t0[i] if i < len(t0) else None))
                break
        for i, x in enumerate(xs1):
            if i >= len(t1) or not near3(t1[i], (x, 1, 0)):
                fail("%s anim frame11[%d] %r" % (name, i, t1[i] if i < len(t1) else None))
                break
        emit("PASS %s rest/animated transforms + membership" % name)


def render_frame(cyc, fr):
    os.makedirs(OUTD, exist_ok=True)
    p = os.path.join(OUTD, "instancer_f%04d.png" % fr)
    if os.path.isfile(p):
        os.remove(p)
    app.getProjectParam("frameRange").setValue(fr, 0)
    app.getProjectParam("frameRange").setValue(fr, 1)
    w = app.createWriter(p)
    w.connectInput(0, cyc)
    try:
        w.getParam("formatType").set("PNG")
    except Exception:
        pass
    app.render(w, fr, fr)
    for _ in range(600):
        if os.path.isfile(p) and os.path.getsize(p) > 1024:
            time.sleep(0.5)
            return p
        time.sleep(0.25)
    return None


def check_engine_render(geo):
    try:
        cam = app.createNode("fr.inria.built-in.Camera3D")
        cam.getParam("translateX").setValue(4.0)
        cam.getParam("translateY").setValue(0.5)
        cam.getParam("translateZ").setValue(20.0)
        cam.getParam("focalLength").setValue(50.0)
        cam.getParam("hAperture").setValue(36.0)
        cam.getParam("vAperture").setValue(24.0)
        light = app.createNode("fr.inria.built-in.Light3D")
        light.getParam("translateX").setValue(4.0)
        light.getParam("translateY").setValue(5.0)
        light.getParam("translateZ").setValue(10.0)
        light.getParam("intensity").setValue(500.0)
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

        p1 = render_frame(cyc, 1)
        p11 = render_frame(cyc, 11)
        if not p1 or not p11:
            fail("instancer render missing output (f1=%r f11=%r)" %
                 (p1, p11))
            return
        s1 = png_stats(p1)
        s11 = png_stats(p11)
        emit("frame1 lit=%d centre=(%.1f,%.1f) %dx%d" %
             (s1[0], s1[1], s1[2], s1[3], s1[4]))
        emit("frame11 lit=%d centre=(%.1f,%.1f) %dx%d" %
             (s11[0], s11[1], s11[2], s11[3], s11[4]))
        if s1[0] < 50 or s11[0] < 50:
            fail("instancer render has too few lit pixels")
        elif not (s11[2] < s1[2] - 8.0):
            fail("instancer frame11 centroid y %.1f did not move up from %.1f"
                 % (s11[2], s1[2]))
        else:
            emit("PASS animated transforms reach Cycles")
    except Exception as exc:
        fail("engine render exception: %s" % exc)


def main():
    emit("RESULT_BEGIN")
    if not os.path.isfile(FIXTURE):
        fail("missing usd_instancer_anim.usda")
    else:
        geo = app.createNode("fr.inria.built-in.ReadGeo")
        geo.setScriptName("instancer_geo")
        geo.getParam("outputSingleMesh").setValue(0)
        geo.getParam("filename").setValue(FIXTURE)
        t0 = time.time()
        info = ""
        while time.time() - t0 < 180.0:
            info = str(geo.getParam("info").get() or "")
            if "| USD" in info or "error" in info.lower():
                break
            time.sleep(0.25)
        if "| USD" not in info:
            fail("instancer parse failed: %r" % info)
        else:
            check_archive()
            check_engine_render(geo)

    try:
        c = app.createNode("fr.inria.built-in.Constant")
        w = app.createWriter(os.path.join(OUTD, "_dummy.png"))
        w.connectInput(0, c)
    except Exception:
        pass

    emit("RESULT_END")
    if FAILS:
        emit("RESULT FAILED %d" % len(FAILS))
        sys.exit(1)
    emit("RESULT DONE_OK")
    return 0


main()
