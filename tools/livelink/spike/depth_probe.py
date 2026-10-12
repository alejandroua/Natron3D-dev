# M0-1b spike: bit-depth probe (runs INSIDE Blender) — v2, crash-resilient.
#
# Parts (run separately; each writes its own JSON incrementally so a hang/crash
# never loses earlier measurements):
#   --part a : display framebuffer: does FLOAT read carry more info than UBYTE?
#   --part b : GPUOffScreen precision + cost per format (RGBA8 / 16F / 32F)
#   --part c : draw_view3d() per engine (Workbench / EEVEE / Cycles)
#
# Run (GUI, self-quits):
#   blender.exe --factory-startup --window-geometry 60 40 1600 1000 \
#       --python depth_probe.py -- --part a --duration 30 --out results/depth_a.json

import bpy
import gpu
import json
import os
import sys
import time
from mathutils import Matrix

import numpy as np
from gpu_extras.batch import batch_for_shader

HERE = os.path.dirname(os.path.abspath(__file__))

RES = {"probe": "depth", "part": None, "errors": [], "steps": []}
S = {"reg": None, "style": None, "end_t": 0.0, "handler": None,
     "sub": 0, "sub_t0": 0.0, "off": None, "fbo": None, "shader": None,
     "batch": None, "samples": None, "engine_i": 0, "engines": None,
     "current": None, "last_t": 0.0}
P = {"part": "a", "duration": 30.0, "out": None}

ENGINES = [("WORKBENCH", "BLENDER_WORKBENCH", "SOLID"),
           ("EEVEE", "BLENDER_EEVEE", "RENDERED"),
           ("CYCLES", "CYCLES", "RENDERED")]


def parse_args():
    argv = sys.argv
    a = argv[argv.index("--") + 1:] if "--" in argv else []

    def opt(name, default):
        return a[a.index(name) + 1] if name in a and a.index(name) + 1 < len(a) else default

    P["part"] = opt("--part", "a").lower()
    P["duration"] = float(opt("--duration", "30"))
    P["out"] = opt("--out", os.path.join(HERE, "results", "depth_%s.json" % P["part"]))


def save():
    """Write-through: called after every measurement unit."""
    try:
        os.makedirs(os.path.dirname(os.path.abspath(P["out"])), exist_ok=True)
        with open(P["out"], "w") as fh:
            json.dump(RES, fh, indent=1, default=str)
    except Exception as e:
        RES["errors"].append("save: %s" % e)


def step(note, **kw):
    d = {"t": round(time.perf_counter() - S["t0"], 3), "note": note}
    d.update(kw)
    RES["steps"].append(d)
    save()


def find_v3d():
    for win in bpy.context.window_manager.windows:
        for area in win.screen.areas:
            if area.type == "VIEW_3D":
                for reg in area.regions:
                    if reg.type == "WINDOW":
                        return area, reg
    return None, None


def active_fb():
    return gpu.state.active_framebuffer_get()


NPDT = {"UBYTE": np.uint8, "FLOAT": np.float32, "f": np.float32}


def buf_to_np(buf, dt):
    try:
        return np.frombuffer(memoryview(buf), dtype=NPDT[dt])
    except Exception:
        try:
            return np.array(buf.to_list(), dtype=NPDT[dt])
        except Exception:
            return np.asarray(buf, dtype=NPDT[dt])


def probe_read(fb, w, h):
    last = None
    for style in ("5.x", "legacy"):
        try:
            if style == "5.x":
                buf = fb.read_color(0, 0, w, h, 4, 0, "UBYTE")
            else:
                buf = fb.read_color(0, 0, w, h, 4, "UBYTE", "UBYTE")
            if buf_to_np(buf, "UBYTE").size == w * h * 4:
                S["style"] = style
                RES["read_style"] = style
                return True
        except Exception as e:
            last = e
            RES.setdefault("read_errors", {})[style] = ("%s: %s" % (type(e).__name__, e))[:200]
    RES["read_last_error"] = str(last)
    return False


def read_np(fb, w, h, want):
    if S["style"] == "5.x":
        buf = fb.read_color(0, 0, w, h, 4, 0, want)
        dt = want
    else:
        dt = "UBYTE" if want == "UBYTE" else "FLOAT"
        buf = fb.read_color(0, 0, w, h, 4, dt, dt)
    return buf_to_np(buf, dt).reshape(h, w, 4)


def set_engine_and_shading(engine_id, shading):
    if engine_id:
        try:
            bpy.context.scene.render.engine = engine_id
        except Exception as e:
            RES["engine_unavailable"] = {"engine": engine_id, "error": str(e)}
            return False
    for win in bpy.context.window_manager.windows:
        for area in win.screen.areas:
            if area.type == "VIEW_3D":
                for sp in area.spaces:
                    if sp.type == "VIEW_3D":
                        sp.shading.type = shading
    return True


# ------------------------------------------------------------------ part A

def make_sky_world():
    scene = bpy.context.scene
    w = scene.world or bpy.data.worlds.new("World")
    scene.world = w
    w.use_nodes = True
    nt = w.node_tree
    nt.nodes.clear()
    sky = nt.nodes.new("ShaderNodeTexSky")
    try:
        sky.sky_type = "NISHITA"
    except Exception:
        pass
    bg = nt.nodes.new("ShaderNodeBackground")
    out = nt.nodes.new("ShaderNodeOutputWorld")
    nt.links.new(sky.outputs["Color"], bg.inputs["Color"])
    nt.links.new(bg.outputs["Background"], out.inputs["Surface"])


def part_a_setup():
    make_sky_world()
    ok = set_engine_and_shading("BLENDER_EEVEE_NEXT", "RENDERED")
    if not ok:
        ok = set_engine_and_shading("BLENDER_EEVEE", "RENDERED")
    if not ok:
        set_engine_and_shading(None, "MATERIAL")
    RES["A"] = {"engine_ok": ok}
    S["current"] = "A_band"
    S["sub"] = 0
    step("part_a_setup", engine_ok=ok)


def part_a_tick(fb, w, h):
    """One read pair per draw callback; 12 pairs total."""
    S["sub"] += 1
    ub = read_np(fb, w, h, "UBYTE")
    fl = read_np(fb, w, h, "FLOAT")
    mid = slice(max(0, w // 2 - 8), w // 2 + 8)
    strip_u = ub[:, mid, 0].astype(np.uint8).ravel()
    strip_f = fl[:, mid, 0].astype(np.float32).ravel()
    d = RES.setdefault("A", {})
    d.setdefault("pairs", [])
    d["pairs"].append({
        "strip_unique_UBYTE": int(np.unique(strip_u).size),
        "strip_unique_FLOAT": int(np.unique(np.round(strip_f, 6)).size),
        "frame_unique_UBYTE": int(np.unique(ub[..., 0]).size),
        "frame_unique_FLOAT": int(np.unique(np.round(fl[..., 0], 6)).size),
        "mean_abs_diff_uf": float(np.abs(strip_f.astype(np.float64) - strip_u.astype(np.float64)).mean()),
    })
    save()
    if S["sub"] >= 12:
        su = max(p["strip_unique_UBYTE"] for p in d["pairs"])
        sf = max(p["strip_unique_FLOAT"] for p in d["pairs"])
        d["strip_unique_UBYTE_max"] = su
        d["strip_unique_FLOAT_max"] = sf
        d["verdict"] = ("FLOAT adds no info (same 8-bit source)" if sf <= su + 64 else
                        "FLOAT carries extra precision (display fb is >8-bit!)")
        RES["A_done"] = True
        step("part_a_complete", verdict=d["verdict"])


# ------------------------------------------------------------------ part B

def part_b_setup():
    names = ["SMOOTH_COLOR", "3D_SMOOTH_COLOR", "FLAT_COLOR", "3D_FLAT_COLOR"]
    shader = None
    for n in names:
        try:
            shader = gpu.shader.from_builtin(n)
            break
        except Exception:
            continue
    if shader is None:
        RES["B"] = {"error": "no gradient shader"}
        RES["B_done"] = True
        step("part_b_no_shader")
        return
    coords = [(-1.0, -1.0, 0.0), (1.0, -1.0, 0.0), (1.0, 1.0, 0.0), (-1.0, 1.0, 0.0)]
    colors = [(0.0, 0.0, 0.0, 1.0), (1.0, 0.0, 0.0, 1.0), (1.0, 1.0, 0.0, 1.0), (0.0, 1.0, 0.0, 1.0)]
    S["shader"] = shader
    S["batch"] = batch_for_shader(shader, "TRI_FAN", {"pos": coords, "color": colors})
    RES["B"] = {"shader": n}
    S["current"] = "B_fmt"
    S["sub"] = 0
    step("part_b_setup")


def part_b_tick(fb, w, h):
    """One format per draw callback: create offscreen, draw gradient, read, analyze."""
    fmts = ["RGBA8", "RGBA16F", "RGBA32F"]
    i = S["sub"]
    if i >= len(fmts):
        RES["B_done"] = True
        step("part_b_complete")
        return
    fmt = fmts[i]
    S["sub"] += 1
    d = RES.setdefault("B", {})
    entry = {}
    try:
        t0 = time.perf_counter()
        try:
            off = gpu.types.GPUOffScreen(1280, 720, format=fmt)
            entry["format_kwarg"] = "accepted"
        except Exception:
            off = gpu.types.GPUOffScreen(1280, 720)
            entry["format_kwarg"] = "rejected, default format"
        entry["create_ms"] = (time.perf_counter() - t0) * 1000.0
        t1 = time.perf_counter()
        with off.bind():
            fbo = active_fb()
            entry["viewport"] = fbo.viewport_get()
            fbo.clear(color=(0.0, 0.0, 0.0, 1.0))
            S["batch"].draw(S["shader"])
            buf = off_read(fbo, 1280, 720)
        entry["draw_read_ms"] = (time.perf_counter() - t1) * 1000.0
        arr = buf_to_np(buf, "FLOAT").reshape(720, 1280, 4)
        entry["corners"] = [list(arr[0, 0, :3]), list(arr[360, 640, :3]), list(arr[719, 1279, :3])]
        entry["unique_r_midband"] = int(np.unique(np.round(arr[:, 320:960, 0], 6)).size)
        entry["unique_r_whole"] = int(np.unique(np.round(arr[..., 0], 6)).size)
        # variant: explicit identity matrices (in case default state is not identity)
        if entry["unique_r_midband"] < 100:
            try:
                gpu.matrix.push()
                gpu.matrix.load_identity()
                gpu.matrix.load_projection_matrix(Matrix.Identity(4))
                with off.bind():
                    fbo2 = active_fb()
                    fbo2.clear(color=(0.0, 0.0, 0.0, 1.0))
                    S["batch"].draw(S["shader"])
                    buf2 = off_read(fbo2, 1280, 720)
                gpu.matrix.pop()
                arr2 = buf_to_np(buf2, "FLOAT").reshape(720, 1280, 4)
                entry["unique_r_midband_identity"] = int(np.unique(np.round(arr2[:, 320:960, 0], 6)).size)
                entry["corners_identity"] = [list(arr2[0, 0, :3]), list(arr2[360, 640, :3])]
            except Exception as e:
                entry["identity_variant_error"] = str(e)
        entry["precision_verdict"] = ("float-precision survived" if entry["unique_r_midband"] > 600
                                      else "flat/quantized (%d values)" % entry["unique_r_midband"])
        ts = []
        for _ in range(30):
            a = time.perf_counter()
            with off.bind():
                fbo2 = active_fb()
                S["batch"].draw(S["shader"])
                off_read(fbo2, 1280, 720)
            ts.append((time.perf_counter() - a) * 1000.0)
        entry["draw_read_ms_mean30"] = float(np.mean(ts))
        try:
            tb = off.texture_color.read()
            entry["texture_read"] = "ok len=%d" % len(bytes(memoryview(tb)))
        except Exception as e:
            entry["texture_read"] = "unavailable (%s)" % type(e).__name__
        off.free()
    except Exception as e:
        entry["error"] = f"{type(e).__name__}: {e}"
    d[fmt] = entry
    step("part_b_fmt", fmt=fmt, unique=entry.get("unique_r_midband"),
         ms=entry.get("draw_read_ms_mean30"), err=entry.get("error"))


def off_read(fbo, w, h):
    if S["style"] == "5.x":
        return fbo.read_color(0, 0, w, h, 4, 0, "FLOAT")
    return fbo.read_color(0, 0, w, h, 4, "FLOAT", "FLOAT")


# ------------------------------------------------------------------ part C

def part_c_setup():
    S["engines"] = ENGINES
    S["engine_i"] = 0
    S["sub"] = 0
    S["sub_t0"] = time.perf_counter()
    RES["C"] = {}
    try:
        off = gpu.types.GPUOffScreen(960, 540)
        S["off"] = off
        step("part_c_offscreen_created")
    except Exception as e:
        RES["C"] = {"error": "offscreen: %s" % e}
        RES["C_done"] = True
        step("part_c_offscreen_failed", err=str(e))


def part_c_master():
    """Runs from bpy.app.timers (NOT from a draw handler — draw_view3d is
    re-entrant into the draw manager and deadlocks there). One sample per tick."""
    label, engine, shading = S["engines"][S["engine_i"]]
    if S["sub"] == 0:
        if not set_engine_and_shading(engine, shading):
            RES["C"][label] = {"error": "engine unavailable"}
            step("part_c_engine_skip", engine=label)
            next_engine()
            return
        S["samples"] = []
        S["sub"] = 1
        S["sub_t0"] = time.perf_counter()
        step("part_c_engine_set", engine=label)
        return
    d = RES["C"].setdefault(label, {})
    try:
        scene = bpy.context.scene
        vl = bpy.context.view_layer
        area, reg = find_v3d()
        space = None
        for sp in area.spaces:
            if sp.type == "VIEW_3D":
                space = sp
        r3d = space.region_3d
        vm = r3d.view_matrix
        wm = r3d.window_matrix
        if callable(wm):
            wm = wm()          # method in older Blenders, property in 5.x
        t0 = time.perf_counter()
        err1 = None
        try:
            S["off"].draw_view3d(scene, vl, space, reg, vm, wm)
        except Exception as e1:
            err1 = "%s: %s" % (type(e1).__name__, e1)
            try:
                S["off"].draw_view3d(scene, vl, space, reg)
            except Exception as e2:
                d["error"] = "primary: %s | fallback: %s: %s" % (err1, type(e2).__name__, e2)
                step("part_c_engine_error", engine=label, err=d["error"])
                next_engine()
                return
        S["samples"].append((time.perf_counter() - t0) * 1000.0)
        d["samples_done"] = len(S["samples"])
        d["call_style"] = "legacy" if err1 else "5.x"
        save()
    except Exception as e:
        d["error"] = f"{type(e).__name__}: {e}"
        step("part_c_engine_error", engine=label, err=d["error"])
        next_engine()
        return
    if len(S["samples"]) >= 6:
        d["ms_mean"] = float(np.mean(S["samples"]))
        d["ms_p95"] = float(np.percentile(S["samples"], 95))
        d["n_samples"] = len(S["samples"])
        step("part_c_engine_done", engine=label, ms=d["ms_mean"])
        next_engine()
    elif time.perf_counter() - S["sub_t0"] > 8.0:
        S["samples"] = S["samples"] or [9999.0]
        d["ms_mean"] = float(np.mean(S["samples"]))
        d["degraded"] = True
        d["n_samples"] = len(S["samples"])
        step("part_c_engine_timeout", engine=label, ms=d["ms_mean"])
        next_engine()


def next_engine():
    S["engine_i"] += 1
    S["sub"] = 0
    S["sub_t0"] = time.perf_counter()
    if S["engine_i"] >= len(S["engines"]):
        RES["C_done"] = True
        step("part_c_complete")
        try:
            S["off"].free()
        except Exception:
            pass


# ------------------------------------------------------------------ plumbing

def draw_cb():
    try:
        reg = S["reg"]
        if reg is None or reg.width == 0:
            return
        now = time.perf_counter()
        if now - S["last_t"] < 0.002:
            return
        S["last_t"] = now
        if RES.get("all_done"):
            return
        fb = active_fb()
        if S["style"] is None and not probe_read(fb, reg.width, reg.height):
            return
        S["sub_t0"] = S.get("sub_t0") or now
        part = P["part"]
        donekey = {"a": "A_done", "b": "B_done", "c": "C_done"}[part]
        if RES.get(donekey):
            RES["all_done"] = True
            return
        if part == "a":
            part_a_tick(fb, reg.width, reg.height)
        elif part == "b":
            part_b_tick(fb, reg.width, reg.height)
        # part c runs from master_timer (draw_view3d must not nest in draw handlers)
        if RES.get(donekey):
            RES["all_done"] = True
    except Exception as e:
        if len(RES["errors"]) < 20:
            RES["errors"].append(f"draw_cb: {type(e).__name__}: {e}")
        save()


def master_timer():
    now = time.perf_counter()
    if now >= S["end_t"]:
        finish("timeout")
        return None
    if P["part"] == "c" and not RES.get("C_done"):
        part_c_master()                      # timer-driven (no draw-handler nesting)
        if RES.get("C_done"):
            RES["all_done"] = True
        return 0.25
    # pump redraws so the draw handler (which executes the work) fires regularly
    for win in bpy.context.window_manager.windows:
        for area in win.screen.areas:
            if area.type == "VIEW_3D":
                area.tag_redraw()
    if RES.get("all_done"):
        finish("complete")
        return None
    return 0.25


def finish(reason):
    RES["finish_reason"] = reason
    RES["duration_s"] = P["duration"]
    RES["region"] = [S["reg"].width, S["reg"].height] if S["reg"] else None
    save()
    try:
        if S["handler"]:
            bpy.types.SpaceView3D.draw_handler_remove(S["handler"], "WINDOW")
    except Exception:
        pass
    try:
        bpy.ops.wm.quit_blender()
    except Exception:
        pass


def retry_register():
    if S["handler"] is None:
        area, reg = find_v3d()
        if reg is not None:
            S["reg"] = reg
            S["handler"] = bpy.types.SpaceView3D.draw_handler_add(draw_cb, (), "WINDOW", "POST_PIXEL")
            S["t0"] = time.perf_counter()
            S["end_t"] = S["t0"] + P["duration"]
            if P["part"] == "a":
                part_a_setup()
            elif P["part"] == "b":
                part_b_setup()
            else:
                part_c_setup()
            bpy.app.timers.register(master_timer, first_interval=0.3, persistent=True)
            return None
        return 0.5
    return None


def main():
    parse_args()
    RES["part"] = P["part"]
    area, reg = find_v3d()
    if reg is None:
        bpy.app.timers.register(retry_register, first_interval=0.5, persistent=True)
    else:
        retry_register()


if __name__ == "__main__":
    main()
