#!/usr/bin/env python3
"""Fake LiveLink sender — the Python↔C++ contract driver for M1 testing.

Emulates what the real Blender addon does (cards M1/M2 test path) WITHOUT
Blender: publishes synthetic frames into the shared-memory ring (final slot
layout: [16B head][pixels][16B footer], stride = align256(32 + w*h*bpp)) and
registers itself in ~/.Natron/livelink/sessions.json with heartbeats so the
LiveLinkSource node can discover and pair with it.

Run while a Natron with a LiveLinkSource node (Auto-connect on) is open:
    python fake_sender.py --w 1280 --h 720 --format RGBA8 --fps 24 --duration 60
"""

import argparse
import json
import mmap
import os
import socket
import struct
import sys
import time
import uuid

import numpy as np

MAGIC = 0x4E4C4C31
HDR_SIZE = 256
SLOT_COUNT = 3
ST_FREE, ST_WRITING, ST_READABLE, ST_READING = 0, 1, 2, 3
READER_STALE_MS = 250.0

O_MAGIC, O_PROTO, O_HDR, O_FORMAT = 0, 4, 8, 12
O_W, O_H, O_BPP, O_SLOTS = 16, 20, 24, 28
O_SLOTS_OFF, O_STRIDE = 32, 40
O_SEQ, O_PUB = 48, 56
O_SLOT_STATE, O_LEASE = 60, 72
O_FRAME, O_FPS_NUM, O_FPS_DEN = 96, 100, 104
O_FRAME_START, O_FRAME_END, O_FLAGS = 108, 112, 116
O_VIEW_TRANSFORM, O_COLOR_SPACE, O_PID = 120, 152, 184
O_SCALE, O_HEARTBEAT, O_SESSION = 188, 192, 200

FORMATS = {"RGBA8": 0, "RGBA16": 1, "RGBA16F": 2, "RGBA32F": 3}
BPP = {"RGBA8": 4, "RGBA16": 8, "RGBA16F": 8, "RGBA32F": 16}
NPDT = {"RGBA8": np.uint8, "RGBA16": np.uint16, "RGBA16F": np.float16, "RGBA32F": np.float32}


def align(x, a=256):
    return (x + a - 1) & ~(a - 1)


class Sender:
    def __init__(self, args):
        self.args = args
        self.session_id = args.session_id or str(uuid.uuid4())
        self.shm_name = args.shm_name or ("Local\\natron-livelink-" + self.session_id)
        self.w, self.h, self.fmt = args.w, args.h, args.format
        self.bpp = BPP[self.fmt]
        self.stride_raw = self.w * self.h * self.bpp
        self.stride = align(32 + self.stride_raw)          # final layout
        self.size = HDR_SIZE + SLOT_COUNT * self.stride
        self.published = self.dropped = 0
        self.pub_ms = []

        # create-or-open the named mapping (Windows named section, pure RAM)
        self.m = mmap.mmap(-1, self.size, tagname=self.shm_name)
        struct.pack_into("<IIII", self.m, O_MAGIC, MAGIC, 1, HDR_SIZE, FORMATS[self.fmt])
        struct.pack_into("<IIII", self.m, O_W, self.w, self.h, self.bpp, SLOT_COUNT)
        struct.pack_into("<QQ", self.m, O_SLOTS_OFF, HDR_SIZE, self.stride)
        struct.pack_into("<I", self.m, O_PID, os.getpid())
        vt = b"AgX".ljust(32, b"\0")
        cs = b"sRGB".ljust(32, b"\0")
        self.m[O_VIEW_TRANSFORM:O_VIEW_TRANSFORM + 32] = vt
        self.m[O_COLOR_SPACE:O_COLOR_SPACE + 32] = cs
        sid = self.session_id.encode()[:39].ljust(40, b"\0")
        self.m[O_SESSION:O_SESSION + 40] = sid
        struct.pack_into("<I", self.m, O_FRAME_START, args.frame_start)
        struct.pack_into("<I", self.m, O_FRAME_END, args.frame_end)
        struct.pack_into("<I", self.m, O_FPS_NUM, int(args.fps * 1000))
        struct.pack_into("<I", self.m, O_FPS_DEN, 1000)
        self.m.flush()
        self.write_registry()          # register immediately (heartbeat refreshes in run())

        n = self.stride_raw // np.dtype(NPDT[self.fmt]).itemsize
        self.base = (np.arange(n, dtype=np.uint16) % 251).astype(NPDT[self.fmt])

    def write_registry(self):
        path = os.path.join(os.path.expanduser("~"), ".Natron", "livelink", "sessions.json")
        os.makedirs(os.path.dirname(path), exist_ok=True)
        data = {"sessions": []}
        if os.path.exists(path):
            try:
                with open(path) as f:
                    data = json.load(f)
            except Exception:
                data = {"sessions": []}
        now = int(time.time() * 1000)
        # Read-modify-write OUR entry only, preserving fields owned by the
        # receiver (control_port + receiver) — Natron publishes its TCP port
        # there and the addon needs it to survive our heartbeats.
        existing = next((s for s in data.get("sessions", [])
                         if isinstance(s, dict) and s.get("session_id") == self.session_id), None)
        mine = dict(existing) if isinstance(existing, dict) else {}
        mine.update({
            "session_id": self.session_id,
            "created_ms": mine.get("created_ms", now),
            "last_heartbeat_ms": now,
            "shm_name": self.shm_name,
            "sender": {"app": "blender", "version": "5.2.0-fake-sender",
                       "pid": os.getpid(), "scene": self.args.scene,
                       "engine": "FAKE"},
        })
        mine.setdefault("control_port", 0)
        data["sessions"] = [s for s in data.get("sessions", [])
                            if not (isinstance(s, dict) and s.get("session_id") == self.session_id)]
        data["sessions"].append(mine)
        tmp = path + ".tmp"
        with open(tmp, "w") as f:
            json.dump(data, f, indent=1)
        for _ in range(5):
            try:
                os.replace(tmp, path)
                break
            except PermissionError:
                time.sleep(0.2)  # a reader (Natron/another sender) held the file
        # periodic results file for the e2e assertion (next to this script)
        try:
            res_dir = os.path.join(os.path.dirname(os.path.abspath(__file__)), "results")
            os.makedirs(res_dir, exist_ok=True)
            with open(os.path.join(res_dir, "last_announced.json"), "w") as f2:
                json.dump({"frame": getattr(self, "ctl_announced", None),
                           "session": self.session_id}, f2)
        except Exception:
            pass

    # ---- control channel client (Natron is the server; see PROTOCOL.md 4.2) ----

    def _registry_port(self):
        path = os.path.join(os.path.expanduser("~"), ".Natron", "livelink", "sessions.json")
        try:
            with open(path) as f:
                data = json.load(f)
        except Exception:
            return 0
        for s in data.get("sessions", []):
            if isinstance(s, dict) and s.get("session_id") == self.session_id:
                try:
                    return int(s.get("control_port") or 0)
                except (TypeError, ValueError):
                    return 0
        return 0

    def ctl_send(self, obj):
        with self.ctl_lock:
            sock = self.ctl_sock
        if not sock:
            return False
        try:
            with self.ctl_lock:
                sock.sendall((json.dumps(obj) + "\n").encode())
            return True
        except OSError:
            return False

    def ctl_send_frame(self, frame):
        if self.ctl_send({"type": "frame", "frame": int(frame), "src": "blender"}):
            self.ctl_announced = int(frame)

    def ctl_loop(self):
        # wait for the Natron receiver to publish its control port
        while not self.ctl_stop.is_set():
            port = self._registry_port()
            if port:
                break
            self.ctl_stop.wait(0.5)
        if self.ctl_stop.is_set():
            return
        try:
            sock = socket.create_connection(("127.0.0.1", port), timeout=3)
        except OSError as e:
            print(f"[fake-sender] control connect failed: {e}")
            return
        sock.settimeout(2.0)
        with self.ctl_lock:
            self.ctl_sock = sock
        print(f"[fake-sender] control connected to port {port}")
        self.ctl_send({"type": "hello", "proto": 1, "role": "sender",
                       "session": self.session_id, "app": "blender",
                       "version": "5.2.0-fake-sender", "pid": os.getpid(),
                       "caps": ["frame", "meta", "pong"]})
        self.ctl_send({"type": "meta", "w": self.w, "h": self.h,
                       "format": FORMATS[self.fmt],
                       "fps": [int(self.args.fps * 1000), 1000],
                       "frame_start": self.args.frame_start,
                       "frame_end": self.args.frame_end,
                       "engine": "FAKE", "scene": self.args.scene,
                       "view_transform": "AgX", "color_space": "sRGB",
                       "scale_pct": 100})
        buf = b""
        while not self.ctl_stop.is_set():
            try:
                chunk = sock.recv(4096)
                if not chunk:
                    break
                buf += chunk
                while b"\n" in buf:
                    line, buf = buf.split(b"\n", 1)
                    if not line.strip():
                        continue
                    try:
                        msg = json.loads(line.decode())
                    except Exception:
                        continue
                    t = msg.get("type")
                    if t == "ping":
                        if not self.ctl_send({"type": "pong", "t_client": msg.get("t_client")}):
                            return
                    elif t == "seek":
                        pass  # M3: Natron->Blender seeks
                    elif t == "bye":
                        print("[fake-sender] bye received")
                        self.ctl_stop.set()
                        return
            except socket.timeout:
                continue
            except OSError:
                break
        print("[fake-sender] control loop ended")

    def publish(self, frame_id):
        t1 = time.perf_counter_ns()
        # Slot pick: prefer the two slots after the currently published one
        # (natural ring order); steal READABLE/stale-READING slots if needed.
        # NEVER stall: if all 3 slots are pinned (fresh READING leases), drop.
        pub = struct.unpack_from("<I", self.m, O_PUB)[0]
        slot = -1
        for i in (1, 2, 0):
            cand = (pub + i) % SLOT_COUNT
            st = struct.unpack_from("<I", self.m, O_SLOT_STATE + 4 * cand)[0]
            if st == ST_FREE or st == ST_READABLE:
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
        if dt == np.uint8:
            data = self.base + (frame_id & 0xFF)
        else:
            data = (self.base + np.float32(frame_id % 16)).astype(dt, copy=False)
        chk = int(np.sum(data.view({"RGBA8": np.uint8, "RGBA16": np.uint16,
                                    "RGBA16F": np.uint16, "RGBA32F": np.uint32}[self.fmt]),
                         dtype=np.uint64) & 0xFFFFFFFF)
        t_ready = time.perf_counter_ns()
        mv = memoryview(self.m)
        pay = mv[off:off + self.stride]
        pay[0:16] = struct.pack("<QQ", t_ready, frame_id)
        pay[16:16 + self.stride_raw] = memoryview(data).cast("B")
        pay[16 + self.stride_raw:16 + self.stride_raw + 16] = struct.pack("<QI4x", frame_id, chk)
        self.m[O_SLOT_STATE + 4 * slot:O_SLOT_STATE + 4 * slot + 4] = struct.pack("<I", ST_READABLE)
        self.m[O_PUB:O_PUB + 4] = struct.pack("<I", slot)
        self.m[O_FRAME:O_FRAME + 4] = struct.pack("<I", frame_id & 0xFFFFFFFF)
        self.m[O_HEARTBEAT:O_HEARTBEAT + 8] = struct.pack("<Q", int(time.time() * 1000))
        s = struct.unpack_from("<Q", self.m, O_SEQ)[0]
        self.m[O_SEQ:O_SEQ + 8] = struct.pack("<Q", s + 1)
        self.published += 1
        self.pub_ms.append((time.perf_counter_ns() - t1) / 1e6)
        return True

    def run(self):
        interval = 0.0 if self.args.fps <= 0 else 1.0 / self.args.fps
        t_end = time.perf_counter() + self.args.duration if self.args.duration > 0 else None
        next_t = time.perf_counter()
        last_hb = 0.0
        f = self.args.frame_start
        # control-channel state (Natron = TCP server, we are the client)
        import threading
        self.ctl_stop = threading.Event()
        self.ctl_sock = None
        self.ctl_lock = threading.Lock()
        self.ctl_announced = None
        threading.Thread(target=self.ctl_loop, daemon=True).start()
        print(f"[fake-sender] session {self.session_id}")
        print(f"[fake-sender] shm {self.shm_name}  {self.w}x{self.h} {self.fmt} @ {self.args.fps}fps")
        try:
            while True:
                if t_end and time.perf_counter() >= t_end:
                    break
                if interval > 0:
                    delay = next_t - time.perf_counter()
                    if delay > 0:
                        time.sleep(delay)
                    else:
                        next_t = time.perf_counter()
                    next_t += interval
                self.publish(f)
                self.ctl_send_frame(f)
                f += 1
                if f > self.args.frame_end:
                    f = self.args.frame_start
                if time.perf_counter() - last_hb > 1.0:
                    last_hb = time.perf_counter()
                    self.write_registry()
        except KeyboardInterrupt:
            pass
        import statistics
        if self.pub_ms:
            print(f"[fake-sender] published={self.published} dropped={self.dropped} "
                  f"pub_ms_mean={statistics.mean(self.pub_ms):.2f}")
        if self.ctl_announced is not None:
            print(f"[fake-sender] announced_last_frame={self.ctl_announced}")
        self.ctl_stop.set()
        with self.ctl_lock:
            if self.ctl_sock:
                try:
                    self.ctl_sock.close()
                except OSError:
                    pass
                self.ctl_sock = None
        # results file for the e2e assertion (announced frame at exit)
        try:
            out_dir = os.path.dirname(os.path.abspath(__file__))
            with open(os.path.join(out_dir, "results", "last_announced.json"), "w") as f2:
                json.dump({"frame": self.ctl_announced, "session": self.session_id}, f2)
        except Exception:
            pass
        self.write_registry()
        # leave the last frame on the ring for the node to keep showing
        print("[fake-sender] done")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--w", type=int, default=1280)
    ap.add_argument("--h", type=int, default=720)
    ap.add_argument("--format", default="RGBA8", choices=list(FORMATS))
    ap.add_argument("--fps", type=float, default=24.0, help="0 = max rate")
    ap.add_argument("--duration", type=float, default=0.0, help="seconds; 0 = run until Ctrl+C")
    ap.add_argument("--scene", default="fake_scene")
    ap.add_argument("--session-id", default="")
    ap.add_argument("--shm-name", default="")
    ap.add_argument("--frame-start", type=int, default=1)
    ap.add_argument("--frame-end", type=int, default=240)
    Sender(ap.parse_args()).run()


if __name__ == "__main__":
    main()
