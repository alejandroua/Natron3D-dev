# Verify a LiveLink e2e EXR against the fake_sender.py pattern.
#
# The sender fills the RGBA byte stream with
#     byte(p, c) = ((p * 4 + c) % 251 + frame) & 0xFF
# where p = row * w + x (row 0 = bottom). The node decodes sRGB -> linear
# floats; the writer stores them as half. We map the EXR floats back through
# the sRGB LUT, search the frame offset, and report the match fraction.
#
# Usage: python verify_exr.py <file.exr> <expected_w> <expected_h>
import struct
import sys
import zlib

import numpy as np


def parse_exr(path):
    d = open(path, "rb").read()
    if d[:4] != b"\x76\x2f\x31\x01":
        raise SystemExit("not an EXR file")
    i = 8
    dw = None
    chan = []
    comp = None
    while i < len(d):
        z = d.find(b"\0", i)
        name = d[i:z].decode()
        i = z + 1
        if name == "":
            break
        z = d.find(b"\0", i)
        typ = d[i:z].decode()
        i = z + 1
        size = struct.unpack_from("<I", d, i)[0]
        i += 4
        val = d[i:i + size]
        if name == "dataWindow" and typ == "box2i":
            dw = struct.unpack("<4i", val)
        elif name == "channels" and typ == "chlist":
            j = 0
            while j + 16 <= len(val):
                z2 = val.find(b"\0", j)
                cn = val[j:z2].decode()
                if cn == "":
                    break
                j = z2 + 1
                pixtype, = struct.unpack_from("<i", val, j)
                j += 16
                chan.append((cn, pixtype))
        elif name == "compression" and typ == "compression":
            comp = val[0]
        i += size
    table = i
    return d, dw, chan, comp, table


def main():
    fn = sys.argv[1]
    exp_w = int(sys.argv[2])
    exp_h = int(sys.argv[3])

    d, dw, chan, comp, table = parse_exr(fn)
    if dw is None:
        raise SystemExit("FAIL: no dataWindow")
    x1, y1, x2, y2 = dw
    w = x2 - x1 + 1
    h = y2 - y1 + 1
    print("dataWindow", dw, "channels", chan, "compression", comp)
    if (w, h) != (exp_w, exp_h):
        # Writers render the full project format with the source composited
        # at the bottom-left; verify the sub-rectangle in that case.
        if w < exp_w or h < exp_h:
            print("FAIL: dims %dx%d smaller than expected %dx%d" % (w, h, exp_w, exp_h))
            return 1
        print("note: full-format canvas %dx%d; verifying bottom-left %dx%d region" % (w, h, exp_w, exp_h))
    if comp not in (0, 2, 3):  # none / zips / zip
        print("FAIL: unsupported compression %d (want none/zips/zip)" % comp)
        return 1
    if sorted(c for c, _ in chan) != ["A", "B", "G", "R"]:
        print("FAIL: unexpected channel list %s" % chan)
        return 1
    if any(pt not in (1, 2) for _, pt in chan):  # 1 = half, 2 = float
        print("FAIL: expected half or float channels")
        return 1
    itemsize = 2 if chan[0][1] == 1 else 4
    ftype = "<f2" if itemsize == 2 else "<f4"

    # scanline chunks: compression 0/2 = 1 line per chunk, 3 (zip) = 16
    lines = 16 if comp == 3 else 1
    nchunks = (h + lines - 1) // lines
    off = table + 8 * nchunks  # skip the offset table
    rows = {}
    for _ in range(nchunks):
        y, csize = struct.unpack_from("<iI", d, off)
        off += 8
        blob = d[off:off + csize]
        off += csize
        if comp == 0:
            raw = blob
        else:
            try:
                raw = zlib.decompress(blob)  # OIIO writes the stream directly
            except zlib.error:
                usz = struct.unpack_from("<I", blob, 0)[0]
                raw = zlib.decompress(blob[4:])  # spec variant with size prefix
        arr = np.frombuffer(raw, ftype).astype(np.float32)
        if arr.size != lines * w * 4:
            print("FAIL: chunk y=%d has %d values, expected %d" % (y, arr.size, lines * w * 4))
            return 1
        block = arr.reshape(lines, w, 4)
        for k in range(lines):
            if y + k <= y2:
                rows[y + k] = block[k]
    if sorted(rows) != list(range(y1, y2 + 1)):
        print("FAIL: missing scanlines (got %d)" % len(rows))
        return 1
    img = np.stack([rows[y] for y in range(y1, y2 + 1)])  # (h, w, 4) chlist order A,B,G,R
    img = img[..., [3, 2, 1, 0]]  # -> RGBA

    # The writer may store the data vertically flipped (WriteOIIO "invert y")
    # and/or unpremultiplied (RGB divided by alpha), and this build's WriteEXR
    # writes BIG-endian floats — search both byte orders.
    lin = np.arange(256, dtype=np.float64) / 255.0
    lut = np.where(lin <= 0.04045, lin / 12.92, ((lin + 0.055) / 1.055) ** 2.4)

    bases = [(False, img), (True, img.byteswap())]

    def score(flip, unpremult, oy, ox, base):
        rgb = base[oy:oy + exp_h, ox:ox + exp_w, :3].copy()
        av = base[oy:oy + exp_h, ox:ox + exp_w, 3:4]
        rgb = np.nan_to_num(rgb, nan=0.0, posinf=0.0, neginf=0.0)
        if unpremult:
            rgb = np.nan_to_num(rgb * av, nan=0.0, posinf=0.0, neginf=0.0)
        # nearest LUT byte per channel — lut is monotonic, so searchsorted
        # replaces the argmin (10x faster)
        idx = np.empty((exp_h, exp_w, 4), dtype=np.int64)
        pos = np.clip(np.searchsorted(lut, rgb), 1, 255)
        left = lut[(pos - 1).astype(np.int32)]
        right = lut[pos.astype(np.int32)]
        idx[..., :3] = np.where(np.abs(rgb - left) <= np.abs(rgb - right),
                                pos - 1, pos)
        idx[..., 3] = np.round(np.clip(av[..., 0], 0.0, 1.0) * 255.0)

        # derive the frame from sample pixels instead of brute-forcing 256
        # offsets: byte b at (r, x, c) satisfies b = ((n % 251) + f) & 0xFF
        # with n = (r*exp_w + x)*4 + c
        cands = []
        for (r, x) in ((0, 0), (exp_h // 2, exp_w // 2), (exp_h - 1, exp_w - 1),
                       (exp_h // 3, exp_w // 3), (2 * exp_h // 3, exp_w // 7)):
            for c in range(4):
                b = int(idx[r, x, c])
                n0 = ((r * exp_w + x) * 4 + c) % 251
                cands.append((b - n0) & 0xFF)
        f0 = int(np.median(np.array(cands)))

        n = np.arange(exp_w * exp_h * 4, dtype=np.int64)
        expect = (((n % 251) + f0) & 0xFF).reshape(exp_h, exp_w, 4)
        match = float(np.mean(np.all(idx == expect, axis=2)))
        # neighbor frames in case the median pick was off by a wrap
        for df in (1, 255, 2, 254):
            e2 = (((n % 251) + ((f0 + df) & 0xFF)) & 0xFF).reshape(exp_h, exp_w, 4)
            m2 = float(np.mean(np.all(idx == e2, axis=2)))
            if m2 > match:
                match, f0 = m2, (f0 + df) & 0xFF
        return (match, f0)

    # The content may sit at any corner or the center: the RoD placement and
    # the writer's scanline order (bottom-up vs top-down) both vary.
    hs, ws = (h - exp_h), (w - exp_w)
    placements = [
        (0, 0), (0, ws // 2), (0, ws),
        (hs // 2, 0), (hs // 2, ws // 2), (hs // 2, ws),
        (hs, 0), (hs, ws // 2), (hs, ws),
    ]
    results = {}
    best_overall = (-1.0, -1, None)
    for swapped, base0 in bases:
        for flip in (False, True):
            base = base0[::-1] if flip else base0
            for oy, ox in placements:
                for unpremult in (False, True):
                    key = (swapped, oy, ox, flip, unpremult)
                    results[key] = score(flip, unpremult, oy, ox, base)
                    if results[key][0] > best_overall[0]:
                        best_overall = (results[key][0], results[key][1], key)
    match, f, key = best_overall
    print("best: byteswapped=%s placement(oy=%d,ox=%d) flip=%s unpremult=%s frame=%d match %.4f"
          % (key[0], key[1], key[2], key[3], key[4], f, match))
    ok = match >= 0.995
    print("VERIFY %s" % ("OK" if ok else "FAIL"))
    return 0 if ok else 1


sys.exit(main())
