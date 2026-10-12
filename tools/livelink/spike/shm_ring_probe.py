#!/usr/bin/env python3
"""M0-2 spike: cross-process shared-memory ring probe (pure Python).

Validates the LiveLink SHM protocol (plan §4.1) between two OS processes:
  * triple-buffered seqlock ring, latest-wins, never blocking
  * torn-frame detection via seq double-read + payload markers
  * end-to-end latency + throughput at 1080p for RGBA8 / RGBA16 / RGBA16F / RGBA32F

Two backends:
  * "tagname" (default) — Windows named mapping (mmap tagname == CreateFileMappingW),
    pure RAM, mirrors the final design; reader is read-write (it owns slot states).
  * "file" — file-backed mmap fallback (both processes open read-write).

Run standalone (orchestrator spawns writer+reader subprocesses):
    python shm_ring_probe.py
Single role (debugging):
    python shm_ring_probe.py --role writer --format RGBA8 --rate 24
Results: <dir>/results/shm_ring_results.json
"""

import argparse
import json
import mmap
import os
import struct
import subprocess
import sys
import time

import numpy as np

MAGIC = 0x4E4C4C31  # "NLL1"
HDR_SIZE = 256
SLOT_COUNT = 3
ST_FREE, ST_WRITING, ST_READABLE, ST_READING = 0, 1, 2, 3
READER_STALE_MS = 250.0

# header offsets (plan §4.1)
O_MAGIC, O_PROTO, O_HDR, O_FORMAT = 0, 4, 8, 12
O_W, O_H, O_BPP, O_SLOTS = 16, 20, 24, 28
O_SLOTS_OFF, O_STRIDE = 32, 40
O_SEQ, O_PUB = 48, 56
O_SLOT_STATE = 60          # u32 x3
O_LEASE = 72               # u64 x3
O_FRAME = 96
O_PID = 184

FORMATS = {"RGBA8": 0, "RGBA16": 1, "RGBA16F": 2, "RGBA32F": 3}
BPP = {"RGBA8": 4, "RGBA16": 8, "RGBA16F": 8, "RGBA32F": 16}
NPDT = {"RGBA8": np.uint8, "RGBA16": np.uint16, "RGBA16F": np.float16, "RGBA32F": np.float32}
VIEW_UINT = {"RGBA8": np.uint8, "RGBA16": np.uint16, "RGBA16F": np.uint16, "RGBA32F": np.uint32}


def align(x, a=256):
    return (x + a - 1) & ~(a - 1)


class Ring:
    def __init__(self, name, w, h, fmt, create, backend="tagname"):
        self.name, self.w, self.h, self.fmt = name, w, h, fmt
        self.bpp = BPP[fmt]
        self.stride_raw = w * h * self.bpp
        self.stride = align(self.stride_raw)
        self.L = self.stride_raw - 32  # payload data bytes between the 16-byte markers
        self.size = HDR_SIZE + SLOT_COUNT * self.stride
        self.is_writer = create
        self.backend = backend
        if backend == "tagname":
            self.m = mmap.mmap(-1, self.size, tagname=name)
        else:
            if create or not os.path.exists(name):
                with open(name, "wb") as f:
                    f.truncate(self.size)
            elif os.path.getsize(name) < self.size:
                with open(name, "r+b") as f:
                    f.truncate(self.size)
            self.f = open(name, "r+b")
            self.m = mmap.mmap(self.f.fileno(), self.size, access=mmap.ACCESS_WRITE)
        if create:
            struct.pack_into("<IIII", self.m, O_MAGIC, MAGIC, 1, HDR_SIZE, FORMATS[fmt])
            struct.pack_into("<IIII", self.m, O_W, w, h, self.bpp, SLOT_COUNT)
            struct.pack_into("<QQ", self.m, O_SLOTS_OFF, HDR_SIZE, self.stride)
            struct.pack_into("<I", self.m, O_PID, os.getpid())
            self.m.flush()

    def header_ready(self):
        return struct.unpack_from("<I", self.m, O_MAGIC)[0] == MAGIC

    def seq(self):
        return struct.unpack_from("<Q", self.m, O_SEQ)[0]

    def published(self):
        return struct.unpack_from("<I", self.m, O_PUB)[0]

    def slot_state(self, i):
        return struct.unpack_from("<I", self.m, O_SLOT_STATE + 4 * i)[0]

    def set_slot_state(self, i, st):
        struct.pack_into("<I", self.m, O_SLOT_STATE + 4 * i, st)

    def bump_seq(self):
        struct.pack_into("<Q", self.m, O_SEQ, self.seq() + 1)

    def close(self):
        try:
            if self.is_writer:
                self.m.flush()
        except Exception:
            pass
        self.m.close()
        if self.backend == "file":
            self.f.close()


class Writer:
    def __init__(self, ring, rate):
        self.r, self.rate = ring, rate
        self.published = 0
        self.dropped = 0
        self.pub_ms, self.gen_ms, self.chk_ms, self.copy_ms = [], [], [], []
        self.t_start = self.t_end = 0.0
        self.dt = NPDT[ring.fmt]
        self.n = self.r.L // np.dtype(self.dt).itemsize
        self.base = (np.arange(self.n, dtype=np.uint16) % 251).astype(self.dt)
        self.vu = VIEW_UINT[ring.fmt]

    def publish(self, frame_id):
        r = self.r
        slot = -1
        for i in range(SLOT_COUNT):
            st = r.slot_state(i)
            if st == ST_FREE:
                slot = i
                break
            if st == ST_READING:
                lease = struct.unpack_from("<Q", r.m, O_LEASE + 8 * i)[0]
                if (time.perf_counter_ns() - lease) > READER_STALE_MS * 1e6:
                    slot = i
                    break
        if slot < 0:
            self.dropped += 1
            return False

        t1 = time.perf_counter_ns()
        r.set_slot_state(slot, ST_WRITING)
        off = HDR_SIZE + slot * r.stride
        tg0 = time.perf_counter_ns()
        if self.dt == np.uint8:
            data = self.base + (frame_id & 0xFF)          # stays uint8, wraps mod 256
        else:
            data = (self.base + np.float32(frame_id % 16)).astype(self.dt, copy=False)
        tg1 = time.perf_counter_ns()
        chk = int(np.sum(data.view(self.vu), dtype=np.uint64) & 0xFFFFFFFF)
        tc1 = time.perf_counter_ns()
        t_ready = time.perf_counter_ns()
        mv = memoryview(r.m)
        pay = mv[off:off + r.stride]
        pay[0:16] = struct.pack("<QQ", t_ready, frame_id)
        pay[16:16 + r.L] = memoryview(data).cast("B")
        pay[r.stride - 16:r.stride] = struct.pack("<QI4x", frame_id, chk)
        r.set_slot_state(slot, ST_READABLE)
        struct.pack_into("<I", r.m, O_PUB, slot)
        struct.pack_into("<I", r.m, O_FRAME, frame_id & 0xFFFFFFFF)
        r.bump_seq()
        self.published += 1
        te = time.perf_counter_ns()
        self.pub_ms.append((te - t1) / 1e6)
        self.gen_ms.append((tg1 - tg0) / 1e6)
        self.chk_ms.append((tc1 - tg1) / 1e6)
        self.copy_ms.append((te - t_ready) / 1e6)
        return True

    def run(self, frames, file_out):
        interval = 0.0 if self.rate <= 0 else 1.0 / self.rate
        next_t = time.perf_counter()
        self.t_start = next_t
        for f in range(frames):
            if interval > 0:
                delay = next_t - time.perf_counter()
                if delay > 0:
                    time.sleep(delay)
                else:
                    next_t = time.perf_counter()
                next_t += interval
            self.publish(f)
        self.t_end = time.perf_counter()
        self.write_stats(file_out)

    def write_stats(self, path):
        wall = self.t_end - self.t_start
        stats = {
            "role": "writer", "format": self.r.fmt, "w": self.r.w, "h": self.r.h,
            "rate_requested": self.rate, "published": self.published, "dropped": self.dropped,
            "pub_ms_mean": f_mean(self.pub_ms), "gen_ms_mean": f_mean(self.gen_ms),
            "chk_ms_mean": f_mean(self.chk_ms), "publish_ms_mean": f_mean(self.copy_ms),
            "pub_ms_p95": float(np.percentile(self.pub_ms, 95)) if self.pub_ms else 0.0,
            "achieved_fps": (self.published / wall) if wall > 0 else 0.0,
        }
        json.dump(stats, open(path, "w"), indent=1)


def f_mean(v):
    return float(np.mean(v)) if v else 0.0


class Reader:
    def __init__(self, ring, idle_exit=3.0):
        self.r = ring
        self.last_seq = -1
        self.received = 0
        self.torn = 0
        self.bad = 0
        self.first_error = None
        self.gaps = []
        self.lat_ms = []
        self.copy_ms = []
        self.idle_exit = idle_exit
        self.first_seen = self.last_seen = None

    def read_once(self):
        r = self.r
        s0 = r.seq()
        if s0 == self.last_seq:
            return False
        idx = r.published()
        if r.slot_state(idx) != ST_READABLE:
            return False
        r.set_slot_state(idx, ST_READING)
        struct.pack_into("<Q", r.m, O_LEASE + 8 * idx, time.perf_counter_ns())
        off = HDR_SIZE + idx * r.stride
        t0c = time.perf_counter_ns()
        data = bytes(memoryview(r.m)[off:off + r.stride_raw])
        t1c = time.perf_counter_ns()
        r.set_slot_state(idx, ST_FREE)
        s1, ps = r.seq(), r.published()
        if s1 != s0 or ps != idx:
            self.torn += 1
            self.last_seq = s1
            return True
        t_ready, fid0 = struct.unpack_from("<QQ", data, 0)
        fid1, chk = struct.unpack_from("<QI", data, r.stride_raw - 16)
        body = np.frombuffer(data, dtype=VIEW_UINT[r.fmt], offset=16,
                             count=self.r.L // np.dtype(VIEW_UINT[r.fmt]).itemsize)
        calc = int(np.sum(body, dtype=np.uint64) & 0xFFFFFFFF)
        if fid0 != fid1 or calc != chk:
            self.bad += 1
        if self.last_seq >= 0 and s0 - self.last_seq > 1:
            self.gaps.append(s0 - self.last_seq - 1)
        self.last_seq = s1
        self.received += 1
        self.lat_ms.append((t1c - t_ready) / 1e6)
        self.copy_ms.append((t1c - t0c) / 1e6)
        now = time.perf_counter()
        if self.first_seen is None:
            self.first_seen = now
        self.last_seen = now
        return True

    def run(self, file_out):
        spins = 0
        errs = 0
        while True:
            try:
                self.read_once()
            except Exception as exc:
                self.bad += 1
                if self.first_error is None:
                    self.first_error = f"{type(exc).__name__}: {exc}"
                errs += 1
                if errs > 50:
                    break
            spins += 1
            if spins % 64 == 0:
                time.sleep(0)
            if self.received > 0 and (time.perf_counter() - self.last_seen) > self.idle_exit:
                break
            if self.received == 0 and spins > 5_000_000:
                break
        self.write_stats(file_out)

    def write_stats(self, path):
        lat = np.array(self.lat_ms) if self.lat_ms else np.array([0.0])
        cop = np.array(self.copy_ms) if self.copy_ms else np.array([0.0])
        dur = (self.last_seen - self.first_seen) if self.first_seen else 0.0
        stats = {
            "role": "reader", "format": self.r.fmt, "w": self.r.w, "h": self.r.h,
            "received": self.received, "torn": self.torn, "bad_payload": self.bad,
            "first_error": self.first_error,
            "dropped_by_writer_backlog": int(sum(self.gaps)),
            "lat_ms_mean": float(lat.mean()), "lat_ms_p50": float(np.percentile(lat, 50)),
            "lat_ms_p95": float(np.percentile(lat, 95)),
            "copy_ms_mean": float(cop.mean()),
            "achieved_fps": self.received / dur if dur > 0 else 0.0,
        }
        json.dump(stats, open(path, "w"), indent=1)


def run_role(role, args, out):
    if role == "writer":
        ring = Ring(args.name, args.width, args.height, args.format, create=True, backend=args.backend)
        Writer(ring, args.rate).run(args.frames, out)
    else:
        ring = Ring(args.name, args.width, args.height, args.format, create=False, backend=args.backend)
        t0 = time.perf_counter()
        while not ring.header_ready():          # wait for the writer's header
            if time.perf_counter() - t0 > 10.0:
                json.dump({"role": "reader", "error": "writer header never appeared"}, open(out, "w"))
                return 1
            time.sleep(0.005)
        Reader(ring, idle_exit=args.idle_exit).run(out)
    ring.close()
    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--role", choices=["writer", "reader"])
    ap.add_argument("--name", default="NLL1_spike")
    ap.add_argument("--backend", default="tagname", choices=["tagname", "file"])
    ap.add_argument("--width", type=int, default=1920)
    ap.add_argument("--height", type=int, default=1080)
    ap.add_argument("--format", default="RGBA8", choices=list(FORMATS))
    ap.add_argument("--rate", type=float, default=24.0, help="fps; 0 = as fast as possible")
    ap.add_argument("--frames", type=int, default=180)
    ap.add_argument("--idle-exit", type=float, default=3.0)
    ap.add_argument("--out", default=None)
    args = ap.parse_args()

    here = os.path.dirname(os.path.abspath(__file__))
    resdir = os.path.join(here, "results")
    os.makedirs(resdir, exist_ok=True)

    if args.role:
        out = args.out or os.path.join(resdir, f"shm_{args.role}_{args.format}_{int(args.rate)}.json")
        sys.exit(run_role(args.role, args, out))

    configs = [
        ("RGBA8", 24.0, 240), ("RGBA8", 0.0, 120),
        ("RGBA16", 24.0, 240), ("RGBA16F", 24.0, 180), ("RGBA32F", 24.0, 120),
    ]
    agg = []
    for fmt, rate, frames in configs:
        tag = f"{fmt}_{int(rate)}"
        wf = os.path.join(resdir, f"shm_writer_{tag}.json")
        rf = os.path.join(resdir, f"shm_reader_{tag}.json")
        for p in (wf, rf):
            if os.path.exists(p):
                os.remove(p)
        name = f"NLL1_spike_{fmt.replace('RGBA', '')}"
        rw = subprocess.Popen([sys.executable, os.path.abspath(__file__), "--role", "writer",
                               "--name", name, "--format", fmt, "--rate", str(rate),
                               "--frames", str(frames), "--out", wf])
        rr = subprocess.Popen([sys.executable, os.path.abspath(__file__), "--role", "reader",
                               "--name", name, "--format", fmt, "--idle-exit", "3.0", "--out", rf])
        rw.wait(timeout=300)
        rr.wait(timeout=300)
        w = json.load(open(wf)) if os.path.exists(wf) else {"error": "missing"}
        r = json.load(open(rf)) if os.path.exists(rf) else {"error": "missing"}
        agg.append({"format": fmt, "rate": rate, "writer": w, "reader": r})
        if "error" in r or "error" in w:
            print(f"[{fmt}@{rate}] ERROR: {w.get('error')} / {r.get('error')}")
            continue
        print(f"[{fmt}@{int(rate) or 'max'}] w_pub={w['published']} drop={w['dropped']} "
              f"pub_ms={w['pub_ms_mean']:.2f} (gen {w['gen_ms_mean']:.2f} chk {w['chk_ms_mean']:.2f} "
              f"pub-only {w['publish_ms_mean']:.2f}) | r_recv={r['received']} torn={r['torn']} "
              f"bad={r['bad_payload']} lat_mean={r['lat_ms_mean']:.2f} p95={r['lat_ms_p95']:.2f} "
              f"copy={r['copy_ms_mean']:.2f}")

    with open(os.path.join(resdir, "shm_ring_results.json"), "w") as fh:
        json.dump({"python": sys.version.split()[0], "numpy": np.__version__,
                   "platform": sys.platform, "configs": agg}, fh, indent=1)
    print("done ->", os.path.join(resdir, "shm_ring_results.json"))


if __name__ == "__main__":
    main()
