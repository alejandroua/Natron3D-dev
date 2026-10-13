# Natron LiveLink addon — viewport capture.
#
# Tier A (default, 8-bit): POST_PIXEL draw handler reads the active
# framebuffer (UBYTE, display-referred what-you-see) and publishes it.
# Tier B (RGBA16F/RGBA32F): bpy.app.timers-driven GPUOffScreen re-render via
# draw_view3d — REAL float depth, but a re-render per frame (per M0-1b:
# Workbench ~5 ms, Cycles ~9 ms, EEVEE ~49 ms; NEVER call draw_view3d from a
# draw handler — it re-enters the draw manager and deadlocks Blender).
#
# Row order: framebuffer row 0 = bottom (GL) — matches Natron images, no flip.

import time

import bpy
import gpu
import numpy as np


def find_v3d():
    """First 3D viewport (area, window-region) or (None, None)."""
    for win in bpy.context.window_manager.windows:
        for area in win.screen.areas:
            if area.type == "VIEW_3D":
                for reg in area.regions:
                    if reg.type == "WINDOW":
                        return area, reg
    return None, None


def find_v3d_space(area):
    for sp in area.spaces:
        if sp.type == "VIEW_3D":
            return sp
    return None


def active_fb():
    try:
        fb = gpu.framebuffer.active()
        if fb is not None:
            return fb
    except AttributeError:
        pass
    return gpu.state.active_framebuffer_get()


def buf_to_np(buf):
    try:
        return np.frombuffer(memoryview(buf), dtype=np.uint8)
    except Exception:
        return np.asarray(buf.to_list(), dtype=np.uint8)


class CaptureEngine:
    """Owns the draw handler / Tier-B timer and feeds the shm writer."""

    def __init__(self, shm_writer, control, log):
        self.shm = shm_writer
        self.ctl = control
        self.log = log
        self.handler = None
        self.tier = None            # "A" | "B" | None
        self.min_interval = 0.008   # s between publishes (unless scene_dirty)
        self.last_publish = 0.0
        self.last_announced = None
        self.scene_dirty = False
        self.warned = False
        self.offscreen = None
        self._timer_running = False

    # ---- lifecycle ----

    def start(self, tier):
        self.stop()
        self.tier = tier
        if tier == "A":
            self.handler = bpy.types.SpaceView3D.draw_handler_add(
                self._draw_cb, (), "WINDOW", "POST_PIXEL")
            # Tier A publishes from the viewport's draw handler — drive
            # continuous redraws so a STATIC scene still streams (the draw
            # handler only fires when the viewport repaints)
            self._timer_running = True
            bpy.app.timers.register(self._tier_a_redraw, first_interval=0.05)
            self.log("capture: Tier A (viewport framebuffer, 8-bit, 30 Hz live)")
        else:
            self._timer_running = True
            bpy.app.timers.register(self._tierb_tick, first_interval=0.1)
            self.log("capture: Tier B (GPUOffScreen %s re-render)" % self.shm.fmt)

    def _tier_a_redraw(self):
        """Timer: tag the 3D viewport for redraw (~30 Hz) so Tier A streams
        continuously even when nothing moves in the scene."""
        try:
            if self.tier == "A":
                area, reg = find_v3d()
                if area is not None:
                    area.tag_redraw()
                return 1.0 / 30.0
        except Exception:
            pass
        return None

    def stop(self):
        if self.handler:
            try:
                bpy.types.SpaceView3D.draw_handler_remove(self.handler, "WINDOW")
            except Exception:
                pass
            self.handler = None
        if self._timer_running:
            for cb in (self._tierb_tick, self._tier_a_redraw):
                try:
                    bpy.app.timers.unregister(cb)
                except Exception:
                    pass
            self._timer_running = False
        self._release_offscreen()
        self.tier = None

    def set_min_interval(self, ms):
        self.min_interval = max(0.001, ms / 1000.0)

    # ---- Tier A: draw handler ----

    def _draw_cb(self):
        try:
            self._draw_cb_inner()
        except Exception as e:
            if not self.warned:
                self.warned = True
                self.log("capture error: %s: %s" % (type(e).__name__, e))

    def _draw_cb_inner(self):
        reg = bpy.context.region
        if reg is None or reg.width == 0 or reg.height == 0:
            return
        if self.shm.m is None:
            # first call: size the ring to the actual viewport
            self.shm.open_for(bpy.context.scene, reg.width, reg.height)
        if reg.width != self.shm.w or reg.height != self.shm.h:
            if not self.warned:
                self.warned = True
                self.log("capture: viewport %dx%d != ring %dx%d — skipped "
                         "(reconnect after resizing to change capture size)"
                         % (reg.width, reg.height, self.shm.w, self.shm.h))
            return
        fb = active_fb()
        if fb is None:
            return
        now = time.perf_counter()
        if now - self.last_publish < self.min_interval and not self.scene_dirty:
            return
        buf = fb.read_color(0, 0, self.shm.w, self.shm.h, 4, 0, "UBYTE")
        arr = buf_to_np(buf)
        if arr.size != self.shm.w * self.shm.h * 4:
            return
        img = np.frombuffer(arr, dtype=np.uint8).reshape(self.shm.h, self.shm.w, 4)
        self._dbg_n = getattr(self, "_dbg_n", 0) + 1
        if self._dbg_n % 60 == 1:   # ~2 s at 30 Hz: content probe
            try:
                self.shm.last_frame_max = float(img[..., 0].max())
                self.shm.last_frame_unique = int(np.unique(
                    img[::7, ::7, 0]).size)
                self.log("TierA frame stats: mean=%.1f max=%d alpha_mean=%.1f (8-bit)"
                         % (float(img[..., :3].mean()), int(img[..., 0].max()),
                            float(img[..., 3].mean())))
            except Exception:
                pass
        frame_id = self.shm.published + 1
        bf = bpy.context.scene.frame_current
        if self.shm.publish(img, frame_id, bf):
            self.last_publish = now
            self.scene_dirty = False
            self.shm.set_scene_dirty(False)
            self.ctl.announce_frame(bf)
            self.last_announced = bf

    # ---- Tier B: offscreen re-render from a timer ----

    def _tierb_tick(self):
        try:
            self._tierb_tick_inner()
        except Exception as e:
            if not self.warned:
                self.warned = True
                self.log("TierB error: %s: %s" % (type(e).__name__, e))
        if self._timer_running and self.tier == "B":
            return 1.0 / 30.0   # 30 Hz ceiling for the re-render path
        return None

    def _tierb_tick_inner(self):
        scene = bpy.context.scene
        area, reg = find_v3d()
        if area is None or reg is None:
            return
        if self.shm.m is None:
            self.shm.open_for(scene, reg.width, reg.height)
        if reg.width != self.shm.w or reg.height != self.shm.h:
            return
        space = find_v3d_space(area)
        if space is None or space.region_3d is None:
            return
        now = time.perf_counter()
        if now - self.last_publish < max(self.min_interval, 1.0 / 30.0) and not self.scene_dirty:
            return
        if self.offscreen is None:
            import gpu.types  # noqa: F401  (registers gpu.types attrs)
            self.offscreen = gpu.types.GPUOffScreen(self.shm.w, self.shm.h,
                                                    format=self.shm.fmt)
        r3d = space.region_3d
        vm = r3d.view_matrix
        wm = r3d.window_matrix
        if callable(wm):
            wm = wm()
        with self.offscreen.bind():
            self.offscreen.draw_view3d(scene, bpy.context.view_layer,
                                       space, reg, vm, wm)
            buf = self.offscreen.texture_color.read()
        channels = 4
        raw = memoryview(buf)
        npx = self.shm.w * self.shm.h * channels
        # the read-back dtype depends on the driver/API (half vs float) —
        # decide by byte length, then normalize to the ring's format
        if raw.nbytes == npx * 2:
            src_dt = np.float16
        elif raw.nbytes == npx * 4:
            src_dt = np.float32
        else:
            return
        arr = np.frombuffer(raw, dtype=src_dt)
        img = arr.reshape(self.shm.h, self.shm.w, channels)
        self._dbg_n = getattr(self, "_dbg_n", 0) + 1
        if self._dbg_n % 60 == 1:   # ~2 s at 30 Hz: content probe
            try:
                # writer-independent precision evidence: the pristine captured
                # frame, before any writer touches it
                r = img[..., 0]
                self.shm.last_frame_max = float(r.max())
                self.shm.last_frame_unique = int(np.unique(
                    np.round(r[::7, ::7], 5)).size)
                self.log("TierB frame stats: mean=%.4f max=%.3f uniqR=%d fmt=%s dims=%dx%d"
                         % (float(img[..., :3].mean()), float(r.max()),
                            self.shm.last_frame_unique,
                            self.shm.fmt, self.shm.w, self.shm.h))
            except Exception:
                pass
        frame_id = self.shm.published + 1
        bf = scene.frame_current
        if self.shm.publish(img, frame_id, bf):
            self.last_publish = now
            self.scene_dirty = False
            self.shm.set_scene_dirty(False)
            self.ctl.announce_frame(bf)
            self.last_announced = bf

    def _release_offscreen(self):
        self.offscreen = None
