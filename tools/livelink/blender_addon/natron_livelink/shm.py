# Natron LiveLink addon — shared-memory ring writer (sender side).
#
# Wire format is PROTOCOL.md §4.1 / LiveLinkProtocol.h: 256-byte header +
# 3 slots of [16B head | pixels | 16B footer], triple-buffered, latest-wins,
# seq written LAST. Byte-compatible with the fake sender and the C++ reader.
#
# Windows: named mapping via mmap(tagname=...) ≙ CreateFileMappingW; the C++
# side is create-or-open, so either process may come up first.
# Linux (M4): /dev/shm file + mmap.

import json
import os
import struct
import time

import numpy as np

# ---- header offsets (LiveLinkProtocol.h) ----
O_MAGIC, O_PROTO, O_HDR, O_FORMAT = 0, 4, 8, 12
O_W, O_H, O_BPP, O_SLOTS = 16, 20, 24, 28
O_SLOTS_OFF, O_STRIDE = 32, 40
O_SEQ, O_PUB = 48, 56
O_SLOT_STATE, O_LEASE = 60, 72
O_FRAME, O_FPS_NUM, O_FPS_DEN = 96, 100, 104
O_FRAME_START, O_FRAME_END, O_FLAGS = 108, 112, 116
O_VIEW_TRANSFORM, O_COLOR_SPACE, O_PID = 120, 152, 184
O_SCALE, O_HEARTBEAT, O_SESSION = 188, 192, 200

MAGIC = 0x4E4C4C31          # "NLL1"
HDR_SIZE = 256
SLOT_COUNT = 3

ST_FREE, ST_WRITING, ST_READABLE, ST_READING = 0, 1, 2, 3
READER_STALE_MS = 250

FORMATS = {"RGBA8": 0, "RGBA16": 1, "RGBA16F": 2, "RGBA32F": 3}
BPP = {"RGBA8": 4, "RGBA16": 8, "RGBA16F": 8, "RGBA32F": 16}
NPDT = {"RGBA8": np.uint8, "RGBA16": np.uint16, "RGBA16F": np.float16, "RGBA32F": np.float32}
CHKDT = {"RGBA8": np.uint8, "RGBA16": np.uint16, "RGBA16F": np.uint16, "RGBA32F": np.uint32}


def align(x, a=256):
    return (x + a - 1) & ~(a - 1)


def registry_path():
    return os.path.join(os.path.expanduser("~"), ".Natron", "livelink", "sessions.json")


class ShmWriter:
    """Create-or-open the session's named ring and publish frames into it."""

    def __init__(self, shm_name, w, h, fmt="RGBA8"):
        self.shm_name = shm_name
        self.w = int(w)
        self.h = int(h)
        self.fmt = fmt
        self.bpp = BPP[fmt]
        self.stride_raw = self.w * self.h * self.bpp
        self.stride = align(32 + self.stride_raw)
        self.size = HDR_SIZE + SLOT_COUNT * self.stride
        self.published = 0
        self.dropped = 0
        self.pub_ms = []
        self.m = None
        self.base = None
        # identity/state fields owned by the addon (set by the control module)
        self.session_id = ""
        self.blender_version = ""
        self.scene_name = ""
        self.engine = ""
        self.last_blender_frame = 0

    registry_path = staticmethod(lambda: registry_path())

    def open(self, fps_num=24000, fps_den=1000, frame_start=1, frame_end=250,
             view_transform="AgX", color_space="sRGB", session_id="", pid=0):
        import mmap
        self.m = mmap.mmap(-1, self.size, tagname=self.shm_name)
        struct.pack_into("<IIII", self.m, O_MAGIC, MAGIC, 1, HDR_SIZE, FORMATS[self.fmt])
        self._write_meta(fps_num, fps_den, frame_start, frame_end,
                         view_transform, color_space, session_id, pid)
        n = self.stride_raw // np.dtype(NPDT[self.fmt]).itemsize
        self.base = (np.arange(n, dtype=np.uint16) % 251).astype(NPDT[self.fmt])
        self.write_registry()

    def _write_meta(self, fps_num, fps_den, frame_start, frame_end,
                    view_transform, color_space, session_id, pid):
        struct.pack_into("<IIII", self.m, O_W, self.w, self.h, self.bpp, SLOT_COUNT)
        struct.pack_into("<QQ", self.m, O_SLOTS_OFF, HDR_SIZE, self.stride)
        struct.pack_into("<I", self.m, O_PID, pid)
        vt = view_transform.encode()[:31].ljust(32, b"\0")
        cs = color_space.encode()[:31].ljust(32, b"\0")
        self.m[O_VIEW_TRANSFORM:O_VIEW_TRANSFORM + 32] = vt
        self.m[O_COLOR_SPACE:O_COLOR_SPACE + 32] = cs
        sid = session_id.encode()[:39].ljust(40, b"\0")
        self.m[O_SESSION:O_SESSION + 40] = sid
        struct.pack_into("<I", self.m, O_FRAME_START, frame_start & 0xFFFFFFFF)
        struct.pack_into("<I", self.m, O_FRAME_END, frame_end & 0xFFFFFFFF)
        struct.pack_into("<I", self.m, O_FPS_NUM, fps_num & 0xFFFFFFFF)
        struct.pack_into("<I", self.m, O_FPS_DEN, fps_den & 0xFFFFFFFF)
        self.m.flush()

    def update_meta(self, fps_num, fps_den, frame_start, frame_end, flags,
                    view_transform, color_space):
        """Rewrite the informational header fields (engine switch, resize, ...)."""
        if self.m is None:
            return
        vt = view_transform.encode()[:31].ljust(32, b"\0")
        cs = color_space.encode()[:31].ljust(32, b"\0")
        self.m[O_VIEW_TRANSFORM:O_VIEW_TRANSFORM + 32] = vt
        self.m[O_COLOR_SPACE:O_COLOR_SPACE + 32] = cs
        struct.pack_into("<I", self.m, O_FRAME_START, frame_start & 0xFFFFFFFF)
        struct.pack_into("<I", self.m, O_FRAME_END, frame_end & 0xFFFFFFFF)
        struct.pack_into("<I", self.m, O_FPS_NUM, fps_num & 0xFFFFFFFF)
        struct.pack_into("<I", self.m, O_FPS_DEN, fps_den & 0xFFFFFFFF)
        struct.pack_into("<I", self.m, O_FLAGS, flags & 0xFFFFFFFF)
        self.m.flush()

    def set_scene_dirty(self, dirty):
        if self.m is None:
            return
        cur = struct.unpack_from("<I", self.m, O_FLAGS)[0]
        val = (cur | 1) if dirty else (cur & ~1)
        struct.pack_into("<I", self.m, O_FLAGS, val & 0xFFFFFFFF)

    def touch_heartbeat(self):
        """Refresh the writer heartbeat WITHOUT publishing a frame — an
        idle-but-alive Blender must not be misjudged as dead by the
        receiver's sender-death detection (M3-3)."""
        if self.m is not None:
            self.m[O_HEARTBEAT:O_HEARTBEAT + 8] = struct.pack(
                "<Q", int(time.time() * 1000))

    def publish(self, pixels, frame_id, blender_frame):
        """pixels: contiguous numpy array (h, w, 4) in the ring's dtype.
        Rows are bottom-up (GL convention) — matches Natron images, no flip."""
        t1 = time.perf_counter_ns()
        pub = struct.unpack_from("<I", self.m, O_PUB)[0]
        slot = -1
        for i in (1, 2, 0):
            cand = (pub + i) % SLOT_COUNT
            st = struct.unpack_from("<I", self.m, O_SLOT_STATE + 4 * cand)[0]
            if st in (ST_FREE, ST_READABLE):
                slot = cand
                break
            if st == ST_READING:
                lease = struct.unpack_from("<Q", self.m, O_LEASE + 8 * cand)[0]
                if (time.perf_counter_ns() - lease) > READER_STALE_MS * 1e6:
                    slot = cand
                    break
        if slot < 0:
            self.dropped += 1
            return False
        self.m[O_SLOT_STATE + 4 * slot:O_SLOT_STATE + 4 * slot + 4] = struct.pack("<I", ST_WRITING)
        off = HDR_SIZE + slot * self.stride
        dt = NPDT[self.fmt]
        data = np.ascontiguousarray(pixels.astype(dt, copy=False))
        chk = int(np.sum(data.view(CHKDT[self.fmt]), dtype=np.uint64) & 0xFFFFFFFF)
        t_ready = time.perf_counter_ns()
        mv = memoryview(self.m)
        pay = mv[off:off + self.stride]
        pay[0:16] = struct.pack("<QQ", t_ready, frame_id)
        pay[16:16 + self.stride_raw] = memoryview(data).cast("B")
        pay[16 + self.stride_raw:16 + self.stride_raw + 16] = struct.pack("<QI4x", frame_id, chk)
        self.m[O_SLOT_STATE + 4 * slot:O_SLOT_STATE + 4 * slot + 4] = struct.pack("<I", ST_READABLE)
        self.m[O_PUB:O_PUB + 4] = struct.pack("<I", slot)
        self.m[O_FRAME:O_FRAME + 4] = struct.pack("<I", blender_frame & 0xFFFFFFFF)
        self.m[O_HEARTBEAT:O_HEARTBEAT + 8] = struct.pack("<Q", int(time.time() * 1000))
        s = struct.unpack_from("<Q", self.m, O_SEQ)[0]
        self.m[O_SEQ:O_SEQ + 8] = struct.pack("<Q", s + 1)
        self.published += 1
        self.pub_ms.append((time.perf_counter_ns() - t1) / 1e6)
        return True

    def open_for(self, scene, w, h):
        """Deferred open with the actual viewport size (only when not open)."""
        if self.m is not None:
            return
        self.w = int(w)
        self.h = int(h)
        self.bpp = BPP[self.fmt]
        self.stride_raw = self.w * self.h * self.bpp
        self.stride = align(32 + self.stride_raw)
        self.size = HDR_SIZE + SLOT_COUNT * self.stride
        sd_fps = scene.render.fps or 24
        fps_num = int(round(sd_fps * (scene.render.fps_base or 1.0) * 1000))
        self.open(fps_num=fps_num, fps_den=1000,
                  frame_start=scene.frame_start, frame_end=scene.frame_end,
                  view_transform=scene.view_settings.view_transform,
                  color_space="sRGB", session_id=self.session_id,
                  pid=os.getpid())

    def close(self):
        if self.m is not None:
            try:
                self.m.close()
            except Exception:
                pass
            self.m = None

    # ---- discovery registry (own entry only, merge-preserving) ----

    def write_registry(self, sender_extra=None, status=None):
        path = registry_path()
        os.makedirs(os.path.dirname(path), exist_ok=True)
        data = {"sessions": []}
        if os.path.exists(path):
            try:
                with open(path) as f:
                    data = json.load(f)
            except Exception:
                data = {"sessions": []}
        now = int(time.time() * 1000)
        existing = next((s for s in data.get("sessions", [])
                         if isinstance(s, dict) and s.get("session_id") == self.session_id), None)
        mine = dict(existing) if isinstance(existing, dict) else {}
        sender = {"app": "blender", "version": self.blender_version,
                  "pid": os.getpid(), "scene": self.scene_name,
                  "engine": self.engine}
        if sender_extra:
            sender.update(sender_extra)
        mine.update({
            "session_id": self.session_id,
            "created_ms": mine.get("created_ms", now),
            "last_heartbeat_ms": now,
            "shm_name": self.shm_name,
            "sender": sender,
        })
        if status is not None:
            mine["status"] = status
        mine.setdefault("control_port", 0)
        data["sessions"] = [s for s in data.get("sessions", [])
                            if not (isinstance(s, dict) and s.get("session_id") == self.session_id)]
        data["sessions"].append(mine)
        tmp = path + ".tmp"
        try:
            with open(tmp, "w") as f:
                json.dump(data, f, indent=1)
            for _ in range(5):
                try:
                    os.replace(tmp, path)
                    break
                except PermissionError:
                    time.sleep(0.2)
        except OSError:
            pass
