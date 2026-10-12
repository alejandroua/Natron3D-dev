# M0-1 spike: Blender 3D-viewport capture cost probe (runs INSIDE Blender).
#
# Measures gpu.framebuffer.read_color() cost per frame in a live viewport across
# shading modes / engines, alternating UBYTE and FLOAT reads, and determines the
# row order of the returned buffer (GL bottom-up vs top-down).
#
# Run (GUI, self-quits):
#   blender.exe --factory-startup --window-geometry 60 40 1600 1000 \
#       --python bl_capture_probe.py -- --duration 34 --out results/capture_probe.json

import bpy
import gpu
import json
import os
import sys
import time

import numpy as np
from gpu_extras.batch import batch_for_shader

HERE = os.path.dirname(os.path.abspath(__file__))

P = {}
RES = {"probe": "capture", "errors": [], "buckets": {}, "row_order": {}, "api": {}}

S = {
    "reg": None, "area": None, "read": None,        # read = (fmt, dt) working combo
    "bucket": "ROWTEST", "warm_until": 0.0, "alt": 0,
    "rowtest": False, "rowtest_tries": 0, "last_t": 0.0,
    "calls": 0, "err": 0, "t0": 0.0,
}


def parse_args():
    argv = sys.argv
    a = argv[argv.index("--") + 1:] if "--" in argv else []

    def opt(name, default):
        return a[a.index(name) + 1] if name in a and a.index(name) + 1 < len(a) else default

    return {
        "out": opt("--out", os.path.join(HERE, "results", "capture_probe.json")),
        "duration": float(opt("--duration", "34")),
        "fps": float(opt("--fps", "24")),
    }


def find_v3d():
    for win in bpy.context.window_manager.windows:
        for area in win.screen.areas:
            if area.type == "VIEW_3D":
                for reg in area.regions:
                    if reg.type == "WINDOW":
                        return area, reg
    return None, None


def active_fb():
    try:
        fb = gpu.framebuffer.active()
        if fb is not None:
            RES["api"]["active_fb"] = "gpu.framebuffer.active()"
            return fb
    except AttributeError:
        pass
    fb = gpu.state.active_framebuffer_get()
    RES["api"]["active_fb"] = "gpu.state.active_framebuffer_get()"
    return fb


NPDT = {"UBYTE": np.uint8, "FLOAT": np.float32, "f": np.float32}


def buf_to_np(buf, dt):
    try:
        mv = memoryview(buf)
        return np.frombuffer(mv, dtype=NPDT[dt])
    except Exception:
        try:
            return np.array(buf.to_list(), dtype=NPDT[dt])
        except Exception:
            return np.asarray(buf, dtype=NPDT[dt])


def probe_read(fb, w, h):
    t = getattr(gpu.types, "GPUFrameBuffer", None) or getattr(gpu.types, "GPUFramebuffer", None)
    if t is not None and getattr(t, "read_color", None):
        RES["api"]["read_color_doc"] = (t.read_color.__doc__ or "").strip()[:1500]
    last = None
    for style in ("5.x", "legacy"):
        try:
            if style == "5.x":
                buf = fb.read_color(0, 0, w, h, 4, 0, "UBYTE")     # slot arg added in 5.x
            else:
                buf = fb.read_color(0, 0, w, h, 4, "UBYTE", "UBYTE")
            arr = buf_to_np(buf, "UBYTE")
            if arr.size == w * h * 4:
                S["style"] = style
                RES["api"]["read_color_signature"] = (
                    "(x,y,w,h,4,slot=0,format='%s')" % "UBYTE" if style == "5.x"
                    else "(x,y,w,h,4,format='%s',type='%s')" % ("UBYTE", "UBYTE"))
                return True
        except Exception as e:
            last = e
            RES["api"].setdefault("read_color_errors", {})[style] = "%s: %s" % (type(e).__name__, e)[:200]
    RES["api"]["read_color_signature"] = None
    RES["api"]["read_color_last_error"] = str(last)
    return False


def read_np(fb, w, h, dt):
    t0 = time.perf_counter()
    if S["style"] == "5.x":
        buf = fb.read_color(0, 0, w, h, 4, 0, dt)
        sdt = dt
    else:
        sdt = "UBYTE" if dt == "UBYTE" else "FLOAT"
        buf = fb.read_color(0, 0, w, h, 4, sdt, sdt)
    t1 = time.perf_counter()
    arr = buf_to_np(buf, sdt)
    t2 = time.perf_counter()
    return arr, (t1 - t0) * 1000.0, (t2 - t1) * 1000.0


def draw_cb():
    try:
        reg = S["reg"]
        if reg is None or reg.width == 0:
            return
        now = time.perf_counter()
        if now - S["last_t"] < 0.002:        # debounce duplicate callbacks
            return
        S["last_t"] = now
        S["calls"] += 1
        w, h = reg.width, reg.height
        fb = active_fb()
        if fb is None:
            return
        if S["read"] is None:
            if not probe_read(fb, w, h):
                return
        if S["rowtest"]:
            do_rowtest(fb, w, h)
            return
        if now < S["warm_until"]:
            return
        dt = "UBYTE" if S["alt"] == 0 else "FLOAT"
        S["alt"] ^= 1
        _, ms_r, ms_c = read_np(fb, w, h, dt)
        b = RES["buckets"].setdefault(S["bucket"], {}).setdefault(dt, {"ms": [], "conv": []})
        if len(b["ms"]) < 3000:
            b["ms"].append(ms_r)
            b["conv"].append(ms_c)
    except Exception as e:
        S["err"] += 1
        if len(RES["errors"]) < 20:
            RES["errors"].append(f"draw_cb: {type(e).__name__}: {e}")


def do_rowtest(fb, w, h):
    S["rowtest_tries"] += 1
    if S["rowtest_tries"] > 24:
        RES["row_order"]["failed"] = True
        RES["row_order"]["tries"] = S["rowtest_tries"]
        S["rowtest"] = False
        return
    try:
        # 1) draw known rects into the framebuffer (POST_PIXEL = pixel coords,
        #    origin bottom-left in GL)
        sh_name = None
        for cand in ("UNIFORM_COLOR", "2D_UNIFORM_COLOR", "3D_UNIFORM_COLOR"):
            try:
                gpu.shader.from_builtin(cand)
                sh_name = cand
                break
            except Exception:
                continue
        if sh_name is None:
            RES["row_order"]["error"] = "no uniform color shader"
            S["rowtest"] = False
            return
        import gpu_extras.batch as geb
        sh = gpu.shader.from_builtin(sh_name)
        top = [(0, h - 90), (w, h - 90), (w, h - 10), (0, h - 10)]
        bot = [(0, 10), (w, 10), (w, 90), (0, 90)]
        bt = batch_for_shader(sh, "TRI_FAN", {"pos": top})
        bb = batch_for_shader(sh, "TRI_FAN", {"pos": bot})
        sh.uniform_float("color", (1.0, 0.0, 0.0, 1.0))
        bt.draw(sh)
        sh.uniform_float("color", (0.0, 0.0, 1.0, 1.0))
        bb.draw(sh)
        # 2) read immediately — the fb now contains scene + our rects
        arr, _, _ = read_np(fb, w, h, "FLOAT")
        img = arr.reshape(h, w, 4)
        rp = np.percentile(img[..., 0], 95, axis=1)
        bp = np.percentile(img[..., 2], 95, axis=1)
        red = np.where(rp > 0.6)[0]
        blue = np.where(bp > 0.6)[0]
        if len(red) > 20 and len(blue) > 20:
            rm = float(np.median(red))
            bm = float(np.median(blue))
            RES["row_order"] = {
                "red_row_median": rm, "blue_row_median": bm,
                "red_rows": int(len(red)), "blue_rows": int(len(blue)),
                "conclusion": ("row0=bottom(GL); row index rises upward"
                               if rm > bm else "row0=top; row index falls downward"),
            }
            S["rowtest"] = False
            RES["api"]["rowtest_done_at_try"] = S["rowtest_tries"]
        elif S["rowtest_tries"] in (3, 12):
            RES["row_order"].setdefault("attempts", []).append(
                {"try": S["rowtest_tries"], "row_r_max": float(rp.max()),
                 "row_b_max": float(bp.max()),
                 "rows_r_gt_half": int((rp > 0.5).sum()), "rows_b_gt_half": int((bp > 0.5).sum())})
        if S["rowtest_tries"] == 3:
            # dump the captured frame for visual inspection
            try:
                dbg = bpy.data.images.new("rowdbg", width=w, height=h, alpha=False)
                dbg.pixels.foreach_set(img.reshape(-1).astype(np.float32))
                dbg.filepath_raw = os.path.join(HERE, "results", "rowtest_debug.png")
                dbg.file_format = "PNG"
                dbg.save()
                bpy.data.images.remove(dbg)
            except Exception as e:
                RES["row_order"]["png_error"] = str(e)
    except Exception as e:
        if len(RES["errors"]) < 20:
            RES["errors"].append(f"rowtest: {type(e).__name__}: {e}")
        S["rowtest"] = False


def each_v3d(fn):
    for win in bpy.context.window_manager.windows:
        for area in win.screen.areas:
            if area.type == "VIEW_3D":
                for sp in area.spaces:
                    if sp.type == "VIEW_3D":
                        fn(sp)


def set_shading(sh):
    each_v3d(lambda sp: setattr(sp.shading, "type", sh))


PHASES = [
    {"label": "P1_SOLID", "shading": "SOLID", "engine": None},
    {"label": "P2_MATERIAL", "shading": "MATERIAL", "engine": None},
    {"label": "P3_EEVEE", "shading": "RENDERED", "engine": "BLENDER_EEVEE"},
    {"label": "P4_CYCLES", "shading": "RENDERED", "engine": "CYCLES"},
    {"label": "P5_SOLID", "shading": "SOLID", "engine": None},
]
phase_idx = [0]
phase_until = [0.0]


def phase_timer():
    now = time.perf_counter()
    if now >= S["end_t"]:
        finish()
        return None
    if S["rowtest"] or now < phase_until[0]:
        return 0.25
    ph = PHASES[phase_idx[0] % len(PHASES)]
    phase_idx[0] += 1
    phase_until[0] = now + P["duration"] / len(PHASES)
    ok = True
    if ph["engine"]:
        try:
            bpy.context.scene.render.engine = ph["engine"]
            RES["api"]["engine_%s" % ph["label"]] = ph["engine"]
        except Exception as e:
            ok = False
            RES["api"]["engine_%s" % ph["label"]] = "unavailable (%s)" % type(e).__name__
    if ok or not ph["engine"]:
        set_shading(ph["shading"])
        S["bucket"] = ph["label"]
        S["warm_until"] = now + 0.7
    return 0.25


def scrub_timer():
    scene = bpy.context.scene
    f = scene.frame_current + 1
    if f > 240:
        f = 1
    scene.frame_set(f)
    return 1.0 / P["fps"]


def rowtest_kick():
    S["rowtest"] = True
    return None


def finish():
    try:
        if S["handler"]:
            SpaceView3D.draw_handler_remove(S["handler"], "WINDOW")
    except Exception:
        pass
    # aggregate
    agg = {}
    mp = 0.0
    if S["reg"]:
        mp = (S["reg"].width * S["reg"].height) / 1e6
    for label, dts in RES["buckets"].items():
        agg[label] = {}
        for dt, d in dts.items():
            ms = np.array(d["ms"])
            conv = np.array(d["conv"])
            mean = float(ms.mean()) if len(ms) else 0.0
            agg[label][dt] = {
                "n": len(ms),
                "read_ms_mean": mean,
                "read_ms_p95": float(np.percentile(ms, 95)) if len(ms) else 0.0,
                "conv_ms_mean": float(conv.mean()) if len(conv) else 0.0,
                "region_mp": mp,
                "est_1080p_ms": mean * (2.0736 / mp) if mp > 0 else 0.0,
            }
    RES["buckets"] = agg
    RES["region"] = [S["reg"].width, S["reg"].height] if S["reg"] else None
    RES["draw_calls"] = S["calls"]
    RES["draw_errors"] = S["err"]
    RES["duration_s"] = P["duration"]
    os.makedirs(os.path.dirname(P["out"]), exist_ok=True)
    with open(P["out"], "w") as fh:
        json.dump(RES, fh, indent=1, default=str)
    try:
        bpy.ops.wm.quit_blender()
    except Exception:
        pass


def main():
    global P
    P = parse_args()
    S["t0"] = time.perf_counter()
    S["end_t"] = S["t0"] + P["duration"]
    area, reg = find_v3d()
    if reg is None:
        bpy.app.timers.register(retry_register, first_interval=0.5, persistent=True)
        return
    register_all()


def retry_register():
    if S["handler"] is None:
        area, reg = find_v3d()
        if reg is not None:
            register_all()
            return None
        return 0.5
    return None


def register_all():
    area, reg = find_v3d()
    if reg is not None:
        S["area"], S["reg"] = area, reg
        S["handler"] = SpaceView3D.draw_handler_add(draw_cb, (), "WINDOW", "POST_PIXEL")
        bpy.app.timers.register(scrub_timer, first_interval=0.5, persistent=True)
        bpy.app.timers.register(rowtest_kick, first_interval=1.0)
        bpy.app.timers.register(phase_timer, first_interval=2.0, persistent=True)
    return None


from bpy.types import SpaceView3D  # noqa: E402

if __name__ == "__main__":
    S["handler"] = None
    main()
