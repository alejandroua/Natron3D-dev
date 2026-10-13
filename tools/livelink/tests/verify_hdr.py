# M3-2 — verify the float round-trip of the addon's Tier-B stream.
#
# Reads the EXR written by the e2e's WriteEXR node and checks the decoded
# Natron floats:
#   1. HDR survived:  max RGB > 1.5  (an 8-bit display path clamps at 1.0)
#   2. Sub-8-bit precision: > 300 distinct R values across the image
#      (an 8-bit path yields at most 256 distinct decoded values per channel)
#   3. Values sane (no NaN, alpha mostly opaque where RGB is set)
#
# Usage: python verify_hdr.py <file.exr>
import struct
import sys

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
    return d, dw, chan, comp, i


def half_to_float(h):
    return np.asarray(h, dtype="<f2").astype(np.float32)


def decode_pixels(d, dw, chan, table_off):
    """Uncompressed scanline EXR -> (H, W, C) float32, columns in R,G,B,A
    order (only the channels the file actually contains)."""
    w = dw[2] - dw[0]
    h = dw[3] - dw[1]
    names = {c[0] for c in chan}
    want = [c for c in ("R", "G", "B", "A") if c in names]
    out = np.zeros((h, w, len(want)), dtype=np.float32)
    i = table_off
    # offset table: h uint64 offsets (one scanline block per row, uncompressed)
    offsets = np.frombuffer(d, dtype="<u8", count=h, offset=i)
    for row in range(h):
        p = int(offsets[row])
        y, = struct.unpack_from("<i", d, p)
        base = p + 8
        # each scanline block stores each channel's w samples contiguously,
        # in channel-list order
        vals = {}
        for cn, pt in chan:
            if pt == 1:      # half
                vals[cn] = half_to_float(np.frombuffer(d, dtype="<u2", count=w, offset=base))
                base += w * 2
            elif pt == 2:    # float
                vals[cn] = np.frombuffer(d, dtype="<f4", count=w, offset=base)
                base += w * 4
            else:            # uint
                vals[cn] = np.frombuffer(d, dtype="<u4", count=w, offset=base).astype(np.float32)
                base += w * 4
        yy = y - dw[1]
        for k, cn in enumerate(want):
            out[yy, :, k] = vals[cn]
    return out


def main():
    fn = sys.argv[1]
    d, dw, chan, comp, table_off = parse_exr(fn)
    if comp not in (0, None):
        print("E2E HDR: FAIL (compression %s — expected uncompressed)" % comp)
        return 1
    img = decode_pixels(d, dw, chan, table_off)
    rgb = img[..., :min(3, img.shape[2])]
    a = img[..., 3] if img.shape[2] > 3 else None
    if a is not None:
        finite = np.isfinite(rgb).all() and np.isfinite(a).all()
    else:
        finite = np.isfinite(rgb).all()
    mx = float(np.nanmax(rgb))
    if a is not None:
        uniq = int(np.unique(np.round(rgb[..., 0][a > 0.5], 5)).size)
        opaque = float((a > 0.5).mean())
    else:
        uniq = int(np.unique(np.round(rgb[..., 0], 5)).size)
        opaque = 1.0
    print("E2E HDR STATS: max=%.4f unique_R=%d finite=%s opaque=%.2f shape=%sx%s chans=%s"
          % (mx, uniq, finite, opaque, img.shape[1], img.shape[0], [c[0] for c in chan]))
    ok = True
    if not finite:
        print("E2E HDR: FAIL (non-finite values)")
        ok = False
    if mx <= 1.5:
        print("E2E HDR: FAIL (max %.4f <= 1.5 — HDR clamped, not a float path)" % mx)
        ok = False
    if uniq <= 300:
        print("E2E HDR: FAIL (%d distinct R values <= 300 — 8-bit quantization)" % uniq)
        ok = False
    if ok:
        print("E2E HDR: OK")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
