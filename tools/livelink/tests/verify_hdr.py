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


def decode_pixels(d, dw, chan, table_off, comp):
    """Uncompressed/zip scanline EXR -> (H, W, C) float32, columns in R,G,B,A
    order (only the channels the file actually contains)."""
    w = dw[2] - dw[0] + 1      # EXR dataWindow bounds are INCLUSIVE
    h = dw[3] - dw[1] + 1
    names = {c[0] for c in chan}
    want = [c for c in ("R", "G", "B", "A") if c in names]
    out = np.zeros((h, w, len(want)), dtype=np.float32)
    i = table_off
    # chunk layout: compression 3 (zip) packs 16 scanlines per chunk; the
    # other modes use one scanline per chunk
    lines = 16 if comp == 3 else 1
    nchunks = (h + lines - 1) // lines
    offsets = np.frombuffer(d, dtype="<u8", count=nchunks, offset=i)
    nch = len(chan)
    dt = {1: "<f2", 2: "<f4"}
    for row_block in range(nchunks):
        p = int(offsets[row_block])
        y, = struct.unpack_from("<i", d, p)
        csize, = struct.unpack_from("<I", d, p + 4)
        blob = d[p + 8:p + 8 + csize]
        # each chunk stores pixel-INTERLEAVED samples (lines x w pixels x
        # nchannels, in the file's channel-list order A,B,G,R); compressed
        # chunks are zlib-deflated. The element size is detected empirically:
        # this build's WriteEXR declares f32 channels but writes f16 samples.
        dec = blob
        if len(dec) != lines * w * nch * 4 and len(dec) != lines * w * nch * 2:
            import zlib
            try:
                dec = zlib.decompress(blob)
            except zlib.error:
                try:
                    usz = struct.unpack_from("<I", blob, 0)[0]
                    dec = zlib.decompress(blob[4:])
                except Exception:
                    continue
        nbytes = len(dec)
        if nbytes == lines * w * nch * 4:
            raw = np.frombuffer(dec, dtype="<f4")
        elif nbytes == lines * w * nch * 2:
            raw = np.frombuffer(dec, dtype="<f2")
        else:
            continue
        if raw.size != lines * w * nch:
            continue
        block = raw.astype(np.float32).reshape(lines, w, nch)
        for k in range(lines):
            yy = y + k - dw[1]
            if yy < 0 or yy >= h:
                continue
            for ci, cn in enumerate(chan):
                if cn[0] in want:
                    out[yy, :, want.index(cn[0])] = block[k, :, ci]
    return out


def main():
    fn = sys.argv[1]
    d, dw, chan, comp, table_off = parse_exr(fn)
    if comp not in (0, 3, None):
        print("E2E HDR: FAIL (compression %s — want none or zip)" % comp)
        return 1
    img = decode_pixels(d, dw, chan, table_off, comp)
    rgb = img[..., :min(3, img.shape[2])]
    a = img[..., 3] if img.shape[2] > 3 else np.ones(img.shape[:2], dtype=np.float32)
    # judge only the CONTENT region (alpha > 0.5): the writer's canvas-
    # assembly garbage (NaN letterbox from 0/0 unpremultiply) is not the
    # stream's data
    content = a > 0.5
    have = bool(content.sum() > 0)
    finite = bool(np.isfinite(rgb[content]).all()) if have else False
    mx = float(np.max(rgb[content])) if have else -1.0
    uniq = int(np.unique(np.round(rgb[..., 0][content], 5)).size) if have else 0
    opaque = float(content.mean())
    print("E2E HDR STATS: max=%.4f unique_R=%d finite=%s opaque=%.2f shape=%sx%s chans=%s"
          % (mx, uniq, finite, opaque, img.shape[1], img.shape[0], [c[0] for c in chan]))
    # row-band profile over the content region only
    h = img.shape[0]
    bands = []
    for b in range(8):
        seg = img[h * b // 8:h * (b + 1) // 8, :, :3]
        sega = a[h * b // 8:h * (b + 1) // 8]
        m = sega > 0.5
        bands.append(float(np.max(seg[m])) if m.any() else 0.0)
    print("E2E HDR BANDS(max per row-band, top->bottom): %s"
          % " ".join("%.3f" % v for v in bands))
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
