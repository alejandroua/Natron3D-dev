"""Headless cross-platform smoke render for parity checks (P0-F).

Run inside the bundled renderer (same invocation on Windows / Linux / macOS):

    PARITY_SMOKE_DIR=/tmp/parity-smoke NatronRenderer -t tools/parity/smoke-render.py

It checks the product surface every platform must have:
  1. PySide6 Qt PNG write/read (Qt image plugins bundled)
  2. openfx-io Read -> Write render through the Natron engine
  3. CyclesRender CPU render of a minimal Sphere/Light/Camera scene (lit pixel)

Prints `SMOKE PASS/FAIL <name>` lines, a final `SMOKE RESULT DONE_OK` when
everything passed, and exits 0/1.  Output files stay in PARITY_SMOKE_DIR.
"""
import os
import sys
import time

OUT = os.environ.get("PARITY_SMOKE_DIR")
if not OUT:
    print("SMOKE FAIL PARITY_SMOKE_DIR not set")
    sys.stdout.flush()
    os._exit(2)
os.makedirs(OUT, exist_ok=True)

_a = app1 if "app1" in globals() else app  # noqa: F821 - provided by NatronRenderer -t
FAILS = []


def emit(msg):
    print("SMOKE " + msg)
    sys.stdout.flush()


def check(name, cond):
    emit(("PASS " if cond else "FAIL ") + name)
    if not cond:
        FAILS.append(name)


def wait_file(path, timeout, min_size=4096):
    """Wait until a writer has produced a real image (not its tiny header stub)."""
    t0 = time.time()
    last = -1
    stable = 0
    while time.time() - t0 < timeout:
        sz = os.path.getsize(path) if os.path.isfile(path) else 0
        if sz >= min_size and sz == last:
            stable += 1
            if stable >= 4:
                return True
        else:
            stable = 0
            last = sz
        time.sleep(0.25)
    return False


try:
    # 1. Qt image write through the bundled imageformats plugins.
    from PySide6.QtGui import QColor, QImage

    w = h = 64
    qimg = QImage(w, h, QImage.Format_RGBA8888)
    for y in range(h):
        for x in range(w):
            qimg.setPixelColor(x, y, QColor((x * 4) % 256, (y * 4) % 256, 128, 255))
    inp = os.path.join(OUT, "input.png")
    ok_qt = bool(qimg.save(inp, "PNG")) and os.path.isfile(inp) and os.path.getsize(inp) > 0
    check("qt_png_write", ok_qt)

    # 2. CyclesRender CPU render of a minimal lit scene.  Do this before creating
    # any Read/Write nodes: a first Read node can resize the project format,
    # which made the Cycles writer output an empty frame.
    try:
        sphere = _a.createNode("fr.inria.built-in.Sphere3D")
        light = _a.createNode("fr.inria.built-in.Light3D")
        p = light.getParam("intensity")
        if p is not None:
            p.setValue(25.0)
        for k, v in (("translateX", 3.0), ("translateY", 4.0), ("translateZ", 5.0)):
            p = light.getParam(k)
            if p is not None:
                p.setValue(v)
        camera = _a.createNode("fr.inria.built-in.Camera3D")
        for k, v in (("translateY", 0.5), ("translateZ", 6.0)):
            p = camera.getParam(k)
            if p is not None:
                p.setValue(v)
        scene = _a.createNode("fr.inria.built-in.Scene3D")
        scene.connectInput(0, sphere)
        scene.connectInput(1, light)
        cyc = _a.createNode("fr.inria.built-in.CyclesRender")
        if cyc is None:
            raise RuntimeError("CyclesRender node missing")
        cyc.getParam("samples").setValue(2)
        cyc.connectInput(1, scene)
        cyc.connectInput(2, camera)
        out2 = os.path.join(OUT, "cycles.png")
        if os.path.isfile(out2):
            os.remove(out2)
        w2 = _a.createWriter(out2)
        w2.connectInput(0, cyc)
        _a.getProjectParam("frameRange").setValue(1, 0)
        _a.getProjectParam("frameRange").setValue(1, 1)
        _a.render(w2, 1, 1)
        ok2 = wait_file(out2, 240, 4096)
        lit = False
        max_rgb = -1
        if ok2:
            ri = QImage(out2)
            if not ri.isNull() and ri.width() > 0 and ri.height() > 0:
                total = 0
                count = 0
                for y in range(0, ri.height(), max(1, ri.height() // 32)):
                    for x in range(0, ri.width(), max(1, ri.width() // 32)):
                        c = ri.pixel(x, y)
                        r = (c >> 16) & 255
                        g = (c >> 8) & 255
                        b = c & 255
                        total += r + g + b
                        count += 3
                        v = (r + g + b) // 3
                        if v > max_rgb:
                            max_rgb = v
                lit = max_rgb > 8
                emit("STATS cycles dims=%dx%d max_rgb=%d mean_rgb=%.2f" % (
                    ri.width(), ri.height(), max_rgb, (total / count) if count else 0.0))
        check("cycles_cpu_render(max_rgb=%d,size=%d)" % (max_rgb, os.path.getsize(out2) if os.path.isfile(out2) else 0),
              ok2 and os.path.getsize(out2) > 0 and lit)
    except Exception as e:  # noqa: BLE001
        check("cycles_exception(%r)" % (e,), False)

    # 3. openfx-io Read -> Write round trip through the Natron engine.
    try:
        reader = _a.createReader(inp)
        out1 = os.path.join(OUT, "read_write.png")
        if os.path.isfile(out1):
            os.remove(out1)
        writer = _a.createWriter(out1)
        check("io_create_reader_writer", reader is not None and writer is not None)
        if reader is not None and writer is not None:
            writer.connectInput(0, reader)
            _a.getProjectParam("frameRange").setValue(1, 0)
            _a.getProjectParam("frameRange").setValue(1, 1)
            _a.render(writer, 1, 1)
            ok1 = wait_file(out1, 120)
            check("io_read_write", ok1 and os.path.getsize(out1) > 0)
            if ok1:
                ri1 = QImage(out1)
                if not ri1.isNull() and ri1.width() > 0 and ri1.height() > 0:
                    total = 0
                    count = 0
                    mx = 0
                    for yy in range(0, ri1.height(), max(1, ri1.height() // 32)):
                        for xx in range(0, ri1.width(), max(1, ri1.width() // 32)):
                            cc = ri1.pixel(xx, yy)
                            r = (cc >> 16) & 255
                            g = (cc >> 8) & 255
                            b = cc & 255
                            total += r + g + b
                            count += 3
                            mx = max(mx, r, g, b)
                    emit("STATS io_read_write dims=%dx%d max_rgb=%d mean_rgb=%.2f" % (
                        ri1.width(), ri1.height(), mx, (total / count) if count else 0.0))
    except Exception as e:  # noqa: BLE001
        check("io_read_write_exception(%r)" % (e,), False)
except Exception as e:  # noqa: BLE001
    import traceback
    traceback.print_exc()
    FAILS.append("exception:%r" % (e,))

emit("FAILS=%r" % (FAILS,))
if not FAILS:
    emit("RESULT DONE_OK")
try:
    sys.stdout.flush()
    sys.stderr.flush()
except Exception:
    pass
os._exit(0 if not FAILS else 1)
