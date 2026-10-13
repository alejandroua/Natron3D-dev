# Natron LiveLink addon — control channel client + discovery heartbeat.
#
# All work runs from bpy.app.timers / handlers on the main thread (Blender
# engine constraint: no bpy calls from worker threads). The TCP socket uses
# short timeouts inside the timer tick — effectively non-blocking at 10 Hz.
#
# Flow (plan §4.2/4.3):
#   1. publish this session into ~/.Natron/livelink/sessions.json (heartbeat)
#   2. Natron's LiveLinkSource node auto-connects to the session (attaches the
#      shm, starts its TCP server) and writes control_port + receiver into the
#      entry (merge-preserving — we never clobber those)
#   3. we see control_port != 0 → connect → hello + meta
#   4. tick: recv seek/ping/bye; heartbeat; frame announcements happen from
#      the capture module (frame_change_post / publish)

import json
import os
import socket
import time

from . import shm as shm_mod


class ControlClient:
    """Main-thread-only TCP client driven by bpy.app.timers."""

    def __init__(self, shm_writer, get_status, log):
        self.shm = shm_writer            # ShmWriter (identity + registry)
        self.get_status = get_status     # callable -> status dict for meta/status
        self.log = log
        self.sock = None
        self.buf = b""
        self.connected = False
        self.stop = False
        self.last_heartbeat = 0.0
        self.suppress_until = 0.0        # after applying a seek (echo guard)
        self.last_applied_seek = None
        self.connect_attempts = 0
        self.on_heartbeat = None         # fn() -> None (assigned by the addon)
        # liveness: a half-open connection (peer gone, our stack unaware) is
        # detected by ping/pong — reconnects automatically after the drop
        self.last_ping_sent = 0.0
        self.last_pong = 0.0

    # ---- helpers ----

    def _registry_port_for(self, session_id):
        path = shm_mod.registry_path()
        try:
            with open(path) as f:
                data = json.load(f)
        except Exception:
            return 0
        for s in data.get("sessions", []):
            if isinstance(s, dict) and s.get("session_id") == session_id:
                try:
                    return int(s.get("control_port") or 0)
                except (TypeError, ValueError):
                    return 0
        return 0

    def send(self, obj):
        if not self.sock:
            return False
        data = (json.dumps(obj) + "\n").encode()
        try:
            self.sock.sendall(data)
            return True
        except socket.timeout:
            # receiver briefly busy (Natron's main thread rendering) — the
            # connection is fine; retry on the next tick instead of dropping
            return False
        except OSError:
            self._drop("send failed")
            return False

    def _drop(self, why):
        if self.sock:
            try:
                self.sock.close()
            except OSError:
                pass
        self.sock = None
        self.connected = False
        self.buf = b""
        self.log("control: %s" % why)

    # ---- timer API (bpy.app.timers must return a delay or None to stop) ----

    def tick(self):
        """One timer step. Returns seconds until the next tick."""
        try:
            return self._tick()
        except Exception as e:
            self.log("control tick error: %s" % e)
            self._drop("tick error")
            return 0.5

    def _tick(self):
        if self.stop:
            return None

        if not self.connected:
            # discovery: wait until Natron's node published its control port
            port = self._registry_port_for(self.shm.session_id)
            if not port:
                self.connect_attempts += 1
                if self.connect_attempts % 8 == 1:   # ~every 4 s
                    self.shm.write_registry(status="searching for Natron receiver…")
                return 0.5
            try:
                self.sock = socket.create_connection(("127.0.0.1", port), timeout=1.0)
            except OSError as e:
                self.connect_attempts += 1
                if self.connect_attempts % 8 == 1:
                    self.log("control connect failed: %s" % e)
                return 0.5
            self.sock.settimeout(0.02)
            self.buf = b""
            self.connected = True
            self.connect_attempts = 0
            self.last_ping_sent = 0.0
            self.last_pong = time.time()
            st = self.get_status()
            self.send({"type": "hello", "proto": 1, "role": "sender",
                       "session": self.shm.session_id, "app": "blender",
                       "version": self.shm.blender_version, "pid": os.getpid(),
                       "caps": ["frame", "meta", "pong", "seek"]})
            self.send_meta()
            self.shm.write_registry(status="connected to Natron")
            self.log("control: connected to Natron (port %d)" % port)
            return 0.05

        # connected: receive (short timeout), heartbeat, meta refresh
        now = time.time()
        if now - self.last_ping_sent > 2.0:
            self.last_ping_sent = now
            if not self.send({"type": "ping", "t_client": now}):
                return 0.5
            if self.last_pong and (now - self.last_pong) > 15.0:
                self.log("control: pong timeout — connection is half-open, reconnecting")
                self._drop("pong timeout")
                return 0.5
        try:
            chunk = self.sock.recv(4096)
            if not chunk:
                self._drop("receiver closed")
                return 0.5
            self.buf += chunk
            while b"\n" in self.buf:
                line, self.buf = self.buf.split(b"\n", 1)
                if line.strip():
                    self._handle(json.loads(line.decode()))
        except socket.timeout:
            pass
        except OSError as e:
            self._drop("recv: %s" % e)
            return 0.5

        if now - self.last_heartbeat > 1.0:
            self.last_heartbeat = now
            self.shm.write_registry(status=self._status_text())
            if self.on_heartbeat:
                try:
                    self.on_heartbeat()
                except Exception as e:
                    self.log("heartbeat error: %s" % e)
        return 0.05

    def _status_text(self):
        return "connected (frame %s)" % self.shm.last_blender_frame

    def send_meta(self):
        st = self.get_status()
        self.send({"type": "meta", "w": self.shm.w, "h": self.shm.h,
                   "format": self.shm.fmt and {"RGBA8": 0, "RGBA16": 1,
                                               "RGBA16F": 2, "RGBA32F": 3}[self.shm.fmt],
                   "fps": [st.get("fps_num", 24000), st.get("fps_den", 1000)],
                   "frame_start": st.get("frame_start", 1),
                   "frame_end": st.get("frame_end", 250),
                   "engine": st.get("engine", ""),
                   "scene": st.get("scene", ""),
                   "view_transform": st.get("view_transform", ""),
                   "color_space": st.get("color_space", ""),
                   "scale_pct": 100})

    def announce_frame(self, frame):
        if not self.connected or self.suppressed():
            return
        self.send({"type": "frame", "frame": int(frame), "src": "blender"})
        self.shm.last_blender_frame = int(frame)

    def suppressed(self):
        return time.time() < self.suppress_until

    # ---- incoming ----

    def _handle(self, msg):
        t = msg.get("type")
        self.msg_count = getattr(self, "msg_count", 0) + 1
        if self.msg_count <= 5 or self.msg_count % 200 == 0:
            self.log("msg #%d: %s" % (self.msg_count, t))
        if t == "ping":
            self.send({"type": "pong", "t_client": msg.get("t_client")})
        elif t == "pong":
            self.last_pong = time.time()
        elif t == "project":
            if self.on_project:
                self.on_project(msg.get("path", ""))
        elif t == "seek":
            self.seeks_received = getattr(self, "seeks_received", 0) + 1
            self.log("seek received: %s" % msg.get("frame"))
            self.on_seek(msg.get("frame", 0))
        elif t == "bye":
            reason = msg.get("reason", "")
            self.log("control: bye (%s)" % reason)
            self._drop("bye")
            if reason == "shutdown" and self.on_bye:
                self.on_bye()
        elif t == "meta_ack":
            pass

    # hooks assigned by the addon
    on_seek = None          # fn(frame:int) -> None  (scene.frame_set + suppression)
    on_bye = None           # fn() -> None           (auto-quit)
    on_project = None       # fn(path:str) -> None   (store the linked project)

    def close(self):
        self.stop = True
        self._drop("addon stopped")
