# Natron LiveLink — stream the Blender 3D viewport into a Natron node.
#
# The addon is a pure CLIENT: it captures the viewport and writes frames into
# the session's shared-memory ring; Natron's LiveLinkSource node owns the
# control-channel server. Discovery runs through ~/.Natron/livelink/sessions.json.
# All bpy work stays on the main thread (timers + handlers).

bl_info = {
    "name": "Natron LiveLink",
    "author": "Niik-l fork LiveLink project",
    "version": (0, 4, 0),
    "blender": (4, 0, 0),
    "location": "3D Viewport sidebar (N) > Natron Link",
    "description": "Stream the 3D viewport into Natron's LiveLinkSource node "
                   "(shared memory + control channel, two-way timeline)",
    "category": "System",
}

import os
import subprocess
import time

import bpy

from . import shm as shm_mod
from . import control as control_mod
from . import capture as capture_mod


def _log(msg):
    import tempfile
    print("[natron-livelink] %s" % msg)
    # GUI-mode Blender on Windows doesn't route prints to a capturable
    # stdout — mirror to a file. Preferred: the harness results dir; the
    # temp dir is the always-available fallback.
    try:
        rd = getattr(bpy.context.scene, "natron_link_results_dir", "")
    except Exception:
        rd = ""
    path = os.path.join(rd, "natron_livelink_addon.log") if rd else \
        os.path.join(tempfile.gettempdir(), "natron_livelink_addon.log")
    try:
        with open(path, "a") as f:
            f.write("[%s] %s\n" % (time.strftime("%H:%M:%S"), msg))
    except Exception:
        pass


class _State:
    """Addon-wide runtime state (one active session per .blend/Blender)."""

    writer = None          # shm.ShmWriter
    ctl = None             # control.ControlClient
    cap = None             # capture.CaptureEngine
    timer_running = False
    handlers = []          # (handler_list, function) tuples
    scrub_running = False


STATE = _State()


# ---- connect / disconnect ----

def _scene_label():
    sc = bpy.context.scene
    label = getattr(sc, "natron_link_scene_name", "")
    return label or sc.name


def _engine_name():
    try:
        eng = bpy.context.scene.render.engine
        return {"BLENDER_EEVEE": "EEVEE", "BLENDER_WORKBENCH": "WORKBENCH",
                "CYCLES": "CYCLES"}.get(eng, str(eng).replace("BLENDER_", ""))
    except Exception:
        return ""


def _view_transform():
    try:
        return bpy.context.scene.view_settings.view_transform
    except Exception:
        return ""


def _status_dict():
    sc = bpy.context.scene
    fps = float(sc.render.fps or 24) * float(sc.render.fps_base or 1.0)
    return {
        "fps_num": int(round(fps * 1000)),
        "fps_den": 1000,
        "frame_start": int(sc.frame_start),
        "frame_end": int(sc.frame_end),
        "engine": _engine_name(),
        "scene": _scene_label(),
        "view_transform": _view_transform(),
        "color_space": "sRGB",
    }


def _set_status(msg):
    _log(msg)
    try:
        bpy.context.scene.natron_link_status = msg
    except Exception:
        pass


def _do_connect():
    st = STATE
    if st.writer is not None:
        _set_status("already connected")
        return True
    try:
        import uuid
        session_id = str(uuid.uuid4())
        shm_name = "Local\\natron-livelink-" + session_id

        # ring size = the 3D viewport we will capture (fixed for the session;
        # a viewport resize re-creates the session via the resized swap)
        area, reg = capture_mod.find_v3d()
        w = reg.width if reg else 1280
        h = reg.height if reg else 720

        bd = getattr(bpy.context.scene, "natron_link_bit_depth", "RGBA8")
        tier = "A" if bd == "RGBA8" else "B"
        _log("connect: scene=%r bit_depth=%r tier=%s viewport=%dx%d"
             % (bpy.context.scene.name, bd, tier, w, h))
        st.writer = shm_mod.ShmWriter(shm_name, w, h, bd)
        st.writer.session_id = session_id
        st.writer.blender_version = bpy.app.version_string
        st.writer.scene_name = _scene_label()
        st.writer.engine = _engine_name()
        st.writer.last_blender_frame = bpy.context.scene.frame_current
        sd = _status_dict()
        st.writer.open(fps_num=sd["fps_num"], fps_den=sd["fps_den"],
                       frame_start=sd["frame_start"], frame_end=sd["frame_end"],
                       view_transform=sd["view_transform"], color_space="sRGB",
                       session_id=session_id, pid=os.getpid())
        st.writer.write_registry(status="waiting for Natron receiver…")

        st.ctl = control_mod.ControlClient(st.writer, _status_dict, _log)
        st.ctl.on_seek = _apply_seek
        st.ctl.on_bye = _on_bye
        st.ctl.on_heartbeat = _write_results
        st.ctl.on_project = _on_project
        st.cap = capture_mod.CaptureEngine(st.writer, st.ctl, _log)
        st.cap.set_min_interval(int(getattr(bpy.context.scene,
                                            "natron_link_min_interval_ms", 8)))
        st.cap.start(tier)
        _start_tick()
        _set_status("session %s — waiting for Natron…" % session_id[:8])
        return True
    except Exception:
        import traceback
        _log("connect failed:\n%s" % traceback.format_exc())
        # leave a clean state so the next attempt can succeed
        try:
            _do_disconnect()
        except Exception:
            pass
        return False


def _do_disconnect():
    import traceback
    _log("disconnect called from:\n%s" %
         "".join(traceback.format_stack()[:-1]))
    st = STATE
    _stop_tick()
    if st.cap:
        st.cap.stop()
        st.cap = None
    if st.ctl:
        st.ctl.close()
        st.ctl = None
    if st.writer:
        st.writer.write_registry(status="disconnected")
        st.writer.close()
        st.writer = None
    _set_status("disconnected")


def _apply_seek(frame):
    """Natron asked Blender to change frame. Natron's timeline wins over the
    local playback loop (auto-scrub stops). Echo suppression: the
    frame_change_post handler must not re-announce a seek we applied."""
    sc = bpy.context.scene
    if int(frame) == int(sc.frame_current):
        return
    _set_auto_scrub(False)
    if STATE.ctl:
        STATE.ctl.suppress_until = time.time() + 0.5
        STATE.ctl.last_applied_seek = int(frame)
    sc.frame_set(int(frame))


def _on_bye():
    _do_disconnect()
    if getattr(bpy.context.scene, "natron_link_auto_quit", True):
        _log("bye reason=shutdown — quitting Blender")
        bpy.ops.wm.quit_blender()


def _on_project(path):
    """The node told us which Natron project this session streams into
    (sent on connect and whenever the project is saved under a new path)."""
    if not path:
        return
    try:
        bpy.context.scene.natron_link_project_path = path
        _log("linked Natron project: %s" % path)
        _set_status("linked project: %s" % os.path.basename(path))
    except Exception as e:
        _log("project store error: %s" % e)


def _write_results():
    """Periodic state dump for the autonomous test harness (bl_session/e2e)."""
    import json
    rd = getattr(bpy.context.scene, "natron_link_results_dir", "")
    if not rd:
        return
    try:
        ctl = STATE.ctl
        data = {
            "announced": ctl.shm.last_blender_frame if ctl else None,
            "applied_seek": ctl.last_applied_seek if ctl else None,
            "seeks_received": getattr(ctl, "seeks_received", 0) if ctl else 0,
            "scene_frame": int(bpy.context.scene.frame_current),
            "connected": bool(ctl and ctl.connected),
            "published": STATE.writer.published if STATE.writer else 0,
            "frame_max": getattr(STATE.writer, "last_frame_max", None),
            "frame_unique": getattr(STATE.writer, "last_frame_unique", None),
        }
        path = os.path.join(rd, "blender_last.json")
        tmp = path + ".tmp"
        with open(tmp, "w") as f:
            json.dump(data, f)
        os.replace(tmp, path)
    except Exception as e:
        _log("results write error: %s" % e)


# ---- main tick (timers drive everything) ----

def _tick():
    st = STATE
    try:
        if st.ctl:
            st.ctl.tick()
        if st.writer and st.writer.m is not None:
            st.writer.touch_heartbeat()
            _check_resize()
            _check_engine_change()
        _maybe_resession()
        # liveness breadcrumb: proves the timer loop is running
        st.tick_count = getattr(st, "tick_count", 0) + 1
        if st.tick_count % 200 == 0:   # every ~10 s at 20 Hz
            _log("tick alive (%s publishes)" %
                 (st.writer.published if st.writer else 0))
        if st.tick_count % 40 == 0 and st.writer is not None:   # ~2 s
            try:
                if st.ctl and st.ctl.connected:
                    msg = "streaming %d frames (%dx%d %s)" % (
                        st.writer.published, st.writer.w, st.writer.h,
                        st.writer.fmt)
                else:
                    msg = "session up — waiting for Natron…"
                if bpy.context.scene.natron_link_status != msg:
                    bpy.context.scene.natron_link_status = msg
            except Exception:
                pass
    except Exception:
        import traceback
        _log("addon tick traceback:\n%s" % traceback.format_exc())
    return 0.05


_resize_pending = [0.0]       # debounce timestamp
_pending_resession = [None]   # (retry_at, reason) or None


def _check_resize():
    """Detect a viewport resize / bit-depth change and request a re-session
    (the SHM ring is fixed-size; the node swaps sessions on the 'resized'
    control message — no staleness wait)."""
    st = STATE
    if st.writer is None or st.writer.m is None:
        return
    area, reg = capture_mod.find_v3d()
    if area is None or reg is None:
        return   # e.g. mid-fullscreen-transition: retry on a later tick
    bd = getattr(bpy.context.scene, "natron_link_bit_depth", "RGBA8")
    size_ok = (reg.width, reg.height) == (st.writer.w, st.writer.h)
    fmt_ok = bd == st.writer.fmt
    if size_ok and fmt_ok:
        _resize_pending[0] = 0.0
        return
    reason = ("viewport %dx%d" % (reg.width, reg.height)
              if not size_ok else "bit depth %s" % bd)
    now = time.time()
    if not _resize_pending[0]:
        _resize_pending[0] = now
        return
    if now - _resize_pending[0] > 0.5 and _pending_resession[0] is None:
        _log("re-creating the session: %s (ring %dx%d %s)"
             % (reason, st.writer.w, st.writer.h, st.writer.fmt))
        _resize_pending[0] = 0.0
        _pending_resession[0] = (now, reason)


def _maybe_resession():
    """Execute a pending re-session (resize / bit-depth change), with retry."""
    if _pending_resession[0] is None:
        return
    when, reason = _pending_resession[0]
    if time.time() < when:
        return
    _pending_resession[0] = None
    st = STATE
    if st.writer is None:
        return   # not connected — nothing to swap
    # tell the node to swap immediately (it detaches and re-scans instead of
    # waiting for heartbeat staleness)
    if st.ctl and st.ctl.connected:
        st.ctl.send({"type": "resized", "reason": reason})
    _do_disconnect()
    if not _do_connect():
        _log("re-session failed — retrying in 1 s")
        _pending_resession[0] = (time.time() + 1.0, reason)


def _check_engine_change():
    """Engine switch → re-send meta (the node's Status shows the new engine;
    the stream itself needs no change)."""
    st = STATE
    eng = _engine_name()
    if eng and st.writer.engine != eng:
        st.writer.engine = eng
        if st.ctl and st.ctl.connected:
            st.ctl.send_meta()
            _log("engine changed to %s — meta re-sent" % eng)


def _start_tick():
    if not STATE.timer_running:
        STATE.timer_running = True
        bpy.app.timers.register(_tick, first_interval=0.1)


def _stop_tick():
    if STATE.timer_running:
        STATE.timer_running = False
        try:
            bpy.app.timers.unregister(_tick)
        except Exception:
            pass


# ---- auto-scrub (hands-free testing) ----

def _auto_scrub_tick():
    try:
        if not STATE.scrub_running:
            return None
        sc = bpy.context.scene
        nxt = sc.frame_current + 1
        if nxt > sc.frame_end:
            nxt = sc.frame_start
        sc.frame_set(nxt)
        return 1.0 / max(1.0, float(sc.render.fps or 24))
    except Exception:
        import traceback
        _log("auto-scrub traceback:\n%s" % traceback.format_exc())
        return None


def _set_auto_scrub(on):
    st = STATE
    if on and not st.scrub_running:
        st.scrub_running = True
        bpy.app.timers.register(_auto_scrub_tick, first_interval=0.5)
        _set_status("auto-scrub running")
    elif not on and st.scrub_running:
        st.scrub_running = False
        try:
            bpy.app.timers.unregister(_auto_scrub_tick)
        except Exception:
            pass


# ---- handlers ----

def _on_frame_change(scene):
    st = STATE
    if st.writer and st.writer.m is not None:
        sd = _status_dict()
        st.writer.update_meta(sd["fps_num"], sd["fps_den"], sd["frame_start"],
                              sd["frame_end"], 0, sd["view_transform"], "sRGB")


def _on_depsgraph_update(scene, depsgraph):
    st = STATE
    if st.cap:
        st.cap.scene_dirty = True
    if st.writer:
        st.writer.set_scene_dirty(True)


def _on_load_post(dummy):
    if STATE.ctl and STATE.ctl.connected:
        STATE.ctl.send_meta()


def _add_handler(fn, callback):
    STATE.handlers.append((fn, callback))
    fn.append(callback)


def _register_handlers():
    if STATE.handlers:
        return
    _add_handler(bpy.app.handlers.frame_change_post, _on_frame_change)
    _add_handler(bpy.app.handlers.depsgraph_update_post, _on_depsgraph_update)
    _add_handler(bpy.app.handlers.load_post, _on_load_post)


def _unregister_handlers():
    for fn, cb in list(STATE.handlers):
        try:
            fn.remove(cb)
        except Exception:
            pass
    STATE.handlers = []


# ---- operators ----

def _detect_natron_exe():
    """Best-effort Natron executable discovery for the Launch button."""
    env = os.environ.get("NATRON_LIVELINK_NATRON")
    if env and os.path.isfile(env):
        return env
    import glob
    home = os.path.expanduser("~")
    candidates = []
    candidates += glob.glob(os.path.join(home, "Documents", "*", "App",
                                         "Natron.exe"))
    candidates += glob.glob("C:/Program Files/Natron*/bin/Natron.exe")
    candidates += glob.glob("C:/Program Files/Natron*/Natron.exe")
    candidates += glob.glob(os.path.join(home, "Documents", "Natron*",
                                         "App", "Natron.exe"))
    for c in candidates:
        if os.path.isfile(c):
            return c
    return ""


def get_prefs():
    try:
        return bpy.context.preferences.addons[__package__].preferences
    except Exception:
        return None


def _natron_exe():
    prefs = get_prefs()
    p = getattr(prefs, "natron_exe_path", "") if prefs else ""
    if p and os.path.isfile(p):
        return p
    return _detect_natron_exe()


def _launch_natron():
    exe = _natron_exe()
    if not exe:
        _log("launch: Natron executable not found — set it in the addon "
             "preferences or the NATRON_LIVELINK_NATRON env var")
        _set_status("launch failed: Natron exe not found")
        return False
    proj = getattr(bpy.context.scene, "natron_link_project_path", "")
    args = [exe]
    if proj and os.path.isfile(proj):
        args.append(proj)
    try:
        subprocess.Popen(args, cwd=os.path.dirname(exe) or None)
        _log("launched Natron: %s" % " ".join(args))
        _set_status("launching Natron…")
        return True
    except OSError as e:
        _log("launch failed: %s" % e)
        _set_status("launch failed: %s" % e)
        return False


class NATRON_OT_livelink_launch_natron(bpy.types.Operator):
    bl_idname = "natron.livelink_launch_natron"
    bl_label = "Launch Natron"
    bl_description = "Start a new Natron instance; it auto-connects to this " \
                     "session and reopens the linked project (if saved)"

    def execute(self, context):
        _launch_natron()
        return {"FINISHED"}


class NATRON_OT_livelink_detect_exe(bpy.types.Operator):
    bl_idname = "natron.livelink_detect_exe"
    bl_label = "Auto-detect"
    bl_description = "Search common locations for the Natron executable"

    def execute(self, context):
        exe = _detect_natron_exe()
        if exe:
            prefs = get_prefs()
            if prefs:
                prefs.natron_exe_path = exe
            self.report({"INFO"}, "Found: %s" % exe)
        else:
            self.report({"WARNING"}, "Natron executable not found")
        return {"FINISHED"}


class NatronLinkPreferences(bpy.types.AddonPreferences):
    bl_idname = __package__

    natron_exe_path: bpy.props.StringProperty(
        name="Natron executable",
        description="Path to Natron.exe launched by the Launch Natron button "
                    "(empty = auto-detect; the NATRON_LIVELINK_NATRON env "
                    "var also works)",
        subtype="FILE_PATH",
        default="")

    def draw(self, context):
        layout = self.layout
        col = layout.column()
        col.prop(self, "natron_exe_path")
        col.operator("natron.livelink_detect_exe", text="Auto-detect")


class NATRON_OT_livelink_connect(bpy.types.Operator):
    bl_idname = "natron.livelink_connect"
    bl_label = "Connect to Natron"
    bl_description = "Create the LiveLink session and stream this viewport to Natron"

    def execute(self, context):
        _do_connect()
        return {"FINISHED"}


class NATRON_OT_livelink_disconnect(bpy.types.Operator):
    bl_idname = "natron.livelink_disconnect"
    bl_label = "Disconnect"
    bl_description = "Stop streaming and remove the session"

    def execute(self, context):
        _do_disconnect()
        return {"FINISHED"}


class NATRON_OT_livelink_auto_scrub(bpy.types.Operator):
    bl_idname = "natron.livelink_auto_scrub"
    bl_label = "Toggle Auto-Scrub"
    bl_description = "Play the timeline over the scene range (hands-free testing)"

    def execute(self, context):
        _set_auto_scrub(not STATE.scrub_running)
        return {"FINISHED"}


class NATRON_PT_livelink_panel(bpy.types.Panel):
    bl_label = "Natron Link"
    bl_space_type = "VIEW_3D"
    bl_region_type = "UI"
    bl_category = "Natron Link"

    def draw(self, context):
        layout = self.layout
        try:
            self._draw_inner(context, layout)
        except Exception as e:
            import traceback
            col = layout.column(align=True)
            box = col.box()
            box.label(text="panel error:", icon="ERROR")
            msg = "".join(traceback.format_exception_only(type(e), e)).strip()
            for i in range(0, len(msg), 40):
                box.label(text=msg[i:i + 40])

    def _draw_inner(self, context, layout):
        p = context.scene
        col = layout.column()
        col.label(text="v%d.%d.%d" % bl_info["version"])
        col.label(text=p.natron_link_status or "idle")
        row = col.row(align=True)
        row.operator("natron.livelink_connect", icon="LINKED", text="Connect")
        row.operator("natron.livelink_disconnect", icon="UNLINKED", text="Stop")
        col.prop(p, "natron_link_auto_connect")
        col.prop(p, "natron_link_bit_depth")
        col.prop(p, "natron_link_min_interval_ms")
        col.operator("natron.livelink_launch_natron")
        if p.natron_link_project_path:
            col.label(text="project: %s" % p.natron_link_project_path)
        col.prop(p, "natron_link_auto_quit")


_classes = (NATRON_OT_livelink_connect, NATRON_OT_livelink_disconnect,
            NATRON_OT_livelink_auto_scrub, NATRON_PT_livelink_panel,
            NATRON_OT_livelink_launch_natron, NATRON_OT_livelink_detect_exe,
            NatronLinkPreferences)


def _autostart():
    """Agent mode: auto_connect set by a startup script connects immediately.

    A startup script can YIELD mid-way (viewport/world ops let timers fire),
    so autostart waits for the natron_link_config_ready sentinel before
    connecting — otherwise bit_depth/auto_scrub/results_dir may not be set
    yet."""
    try:
        sc = bpy.context.scene
        if not getattr(sc, "natron_link_config_ready", False):
            if getattr(sc, "natron_link_auto_connect", False):
                return 0.25   # script still running — retry shortly
            return None
        _log("autostart: auto_connect=%r bit_depth=%r scrub=%r scene=%r"
             % (getattr(sc, "natron_link_auto_connect", False),
                getattr(sc, "natron_link_bit_depth", "<missing>"),
                getattr(sc, "natron_link_auto_scrub", False), sc.name))
        if getattr(sc, "natron_link_auto_connect", False):
            _do_connect()
            if getattr(sc, "natron_link_auto_scrub", False):
                _set_auto_scrub(True)
    except Exception as e:
        _log("autostart error: %s" % e)
    return None


_PROP_DEFS = {
    "natron_link_auto_connect": lambda: bpy.props.BoolProperty(
        name="Auto-connect",
        description="Pair with the first available Natron receiver automatically",
        default=False),
    "natron_link_bit_depth": lambda: bpy.props.EnumProperty(
        name="Bit depth",
        description="RGBA8 uses the live viewport framebuffer (Tier A, "
                    "display-referred 8-bit). RGBA16F/RGBA32F re-render the "
                    "viewport offscreen for real float depth (Tier B, ~5-49 ms "
                    "per frame depending on engine).",
        items=[("RGBA8", "RGBA 8-bit (live fb)", "Tier A"),
               ("RGBA16F", "RGBA 16-bit float (offscreen)", "Tier B"),
               ("RGBA32F", "RGBA 32-bit float (offscreen)", "Tier B")],
        default="RGBA8"),
    "natron_link_auto_quit": lambda: bpy.props.BoolProperty(
        name="Auto-quit on bye",
        description="Quit Blender when Natron sends bye reason=shutdown",
        default=True),
    "natron_link_auto_scrub": lambda: bpy.props.BoolProperty(
        name="Auto-scrub",
        description="Play the timeline over the scene range for hands-free testing",
        default=False),
    "natron_link_scene_name": lambda: bpy.props.StringProperty(
        name="Scene label",
        description="Scene name shown in Natron's session browser",
        default=""),
    "natron_link_min_interval_ms": lambda: bpy.props.IntProperty(
        name="Min publish interval (ms)",
        description="Throttle between viewport captures",
        default=8, min=1, max=1000),
    "natron_link_status": lambda: bpy.props.StringProperty(
        name="Status",
        description="LiveLink connection status",
        default="idle"),
    "natron_link_results_dir": lambda: bpy.props.StringProperty(
        name="Results dir",
        description="Directory for the test harness state dump (blender_last.json)",
        default=""),
    "natron_link_config_ready": lambda: bpy.props.BoolProperty(
        name="Config ready",
        description="Set to True as the LAST step of an agent-mode startup "
                    "script; autostart waits for it (the script may yield "
                    "mid-way, letting timers fire early)",
        default=False),
    # saved in the .blend: the Natron project this scene streams into
    # (pushed by the node over the control channel)
    "natron_link_project_path": lambda: bpy.props.StringProperty(
        name="Natron project",
        description="The Natron project (.ntp) this scene streams into, "
                    "reported by the node; a Natron launched from here "
                    "reopens it",
        default=""),
}


def register():
    for c in _classes:
        try:
            bpy.utils.register_class(c)
        except Exception as e:
            _log("register_class %s failed: %s" % (c.__name__, e))
    for name, mk in _PROP_DEFS.items():
        try:
            setattr(bpy.types.Scene, name, mk())
        except Exception as e:
            _log("register prop %s failed: %s" % (name, e))
    _register_handlers()
    # autostart after a tick so the scene/viewport are ready
    bpy.app.timers.register(_autostart, first_interval=0.5)


def unregister():
    try:
        _do_disconnect()   # bpy.context may already be tearing down at quit
    except Exception:
        pass
    _stop_tick()
    _unregister_handlers()
    for c in reversed(_classes):
        try:
            bpy.utils.unregister_class(c)
        except Exception:
            pass
    for name in _PROP_DEFS:
        try:
            delattr(bpy.types.Scene, name)
        except Exception:
            pass


if __name__ == "__main__":
    register()
