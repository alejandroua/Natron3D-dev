#!/usr/bin/env python
"""Generate the synthetic equirectangular fixtures for the VR tools check (pure stdlib,
16-bit PNG via struct+zlib — same trick as tools/geoio-tests/probe_iso.py).

All fixtures are 1024x512 (2:1 equirectangular):
  band_seam.png  vertical white band on the 0/360 wrap seam (columns 0..15)
  band_mid.png   the same band in the middle (columns 496..511)
  glow_src.png   a centered white square (the glow/threshold source)
  depth_src.png  two bands: one at the focus depth (x~200), one far (x~824)
  depth_ramp.png depth ramp value = x/W (0..1 left to right)
  lw_fg.png      RGBA: opaque dark square centered, rest transparent (light-wrap fg)
  lw_bg.png      RGB: flat bright background (the light to wrap)

Usage: python make_pano_ref.py <out dir>
"""
import math
import os
import struct
import sys
import zlib

W, H = 1024, 512


def chunk(tag, data):
    c = struct.pack(">I", len(data)) + tag + data
    return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)


def write_png(path, width, height, color_type, bit16_rows):
    # color_type: 0 = gray, 2 = RGB, 6 = RGBA; bit depth 16.
    # bit16_rows: list of rows, each a bytes of big-endian 16-bit samples.
    raw = bytearray()
    for row in bit16_rows:
        raw.append(0)  # filter: none
        raw += row
    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 16, color_type, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(raw), 6))
    png += chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


def gray_row(fn):
    row = bytearray()
    for x in range(W):
        v = int(max(0.0, min(1.0, fn(x))) * 65535.0 + 0.5)
        row += struct.pack(">H", v)
    return bytes(row)


def rgba_row(fn):
    row = bytearray()
    for x in range(W):
        r, g, b, a = fn(x)
        for v in (r, g, b, a):
            row += struct.pack(">H", int(max(0.0, min(1.0, v)) * 65535.0 + 0.5))
    return bytes(row)


def band_columns(lo, hi):  # [lo, hi) white
    return lambda x: 1.0 if lo <= x < hi else 0.0


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "."
    if not os.path.isdir(out):
        os.makedirs(out)

    # Seam-centered band: 8 columns on each side of the 0/360 wrap, so the blur blob
    # is symmetric around the seam and the two edge strips are comparable.
    def seam_band(x):
        return 1.0 if (x >= W - 8 or x < 8) else 0.0
    rows = [gray_row(seam_band) for _ in range(H)]
    write_png(os.path.join(out, "band_seam.png"), W, H, 0, rows)

    rows = [gray_row(band_columns(496, 512)) for _ in range(H)]
    write_png(os.path.join(out, "band_mid.png"), W, H, 0, rows)

    def glow_square(x):
        return 1.0 if 480 <= x < 544 else 0.0
    rows = [gray_row(glow_square) for _ in range(H)]
    # limit the square vertically: rows outside 224..287 are black
    rows = [row if 224 <= y < 288 else gray_row(lambda x: 0.0) for y, row in enumerate(rows)]
    write_png(os.path.join(out, "glow_src.png"), W, H, 0, rows)

    def depth_bands(x):
        v = 0.0
        if 192 <= x < 208:
            v = 1.0
        elif 816 <= x < 832:
            v = 1.0
        return v
    rows = [gray_row(depth_bands) for _ in range(H)]
    write_png(os.path.join(out, "depth_src.png"), W, H, 0, rows)

    rows = [gray_row(lambda x: float(x) / W) for _ in range(H)]
    write_png(os.path.join(out, "depth_ramp.png"), W, H, 0, rows)

    def fg(x, y):
        inside = (448 <= x < 576) and (192 <= y < 320)
        return (0.1, 0.1, 0.1, 1.0) if inside else (0.0, 0.0, 0.0, 0.0)
    rows = [rgba_row(lambda x: fg(x, y)) for y in range(H)]
    write_png(os.path.join(out, "lw_fg.png"), W, H, 6, rows)

    # RGB, not RGBA: write as color type 2
    rows = []
    for _ in range(H):
        row = bytearray()
        for x in range(W):
            for _c in range(3):
                row += struct.pack(">H", int(0.9 * 65535.0 + 0.5))
        rows.append(bytes(row))
    write_png(os.path.join(out, "lw_bg.png"), W, H, 2, rows)

    # Smooth horizontal gradient, periodic across the 0/360 seam: chromatic
    # aberration must keep the two seam columns continuous.
    def sine_rgba(x):
        v = 0.5 + 0.45 * math.sin(2.0 * math.pi * x / W)
        return (v, v, v, 1.0)
    rows = [rgba_row(lambda x: sine_rgba(x)) for _ in range(H)]
    write_png(os.path.join(out, "sine_seam.png"), W, H, 6, rows)

    # ---- Stereo layouts for the stereo-aware VR tools -------------------------
    # Top-Bottom (over-under): 1024x1024 = two 1024x512 equirect eyes; PNG top
    # half (rows 0..511) = left eye, bottom half (rows 512..1023) = right eye.
    TBW, TBH = W, H * 2
    black = gray_row(lambda x: 0.0)
    # 1) top eye carries the mid vertical band (blur/glow/CA source); bottom eye black
    top_mid = [gray_row(band_columns(496, 512)) for _ in range(H)]
    bot_black = [black for _ in range(H)]
    write_png(os.path.join(out, "stereo_tb_mid.png"), TBW, TBH, 0, top_mid + bot_black)
    # 2) top eye has a white strip along its own bottom edge (the rows just above
    #    the eye boundary): a stereo-aware vertical clamp keeps it out of the
    #    bottom eye, a naive blur bleeds across the boundary
    strip = [gray_row(lambda x: 1.0) for _ in range(8)]
    top_edge = [black for _ in range(H - 8)] + strip
    write_png(os.path.join(out, "stereo_tb_edge.png"), TBW, TBH, 0, top_edge + bot_black)
    # 3) background for LightWrap: white top eye, black bottom eye
    white = gray_row(lambda x: 1.0)
    write_png(os.path.join(out, "stereo_tb_bg.png"), TBW, TBH, 0,
              [white for _ in range(H)] + bot_black)
    # 4) fully transparent RGBA foreground (wrap mask = 1 everywhere)
    write_png(os.path.join(out, "stereo_tb_fg.png"), TBW, TBH, 6,
              [rgba_row(lambda x: (0.0, 0.0, 0.0, 0.0)) for _ in range(TBH)])
    # 5) depth for DepthBlur: far (1.0) in the top eye, near (0.0) in the bottom eye
    write_png(os.path.join(out, "stereo_tb_depth.png"), TBW, TBH, 0,
              [white for _ in range(H)] + bot_black)

    # Side-by-Side: 1024x256 = two 512x256 equirect eyes; left half (cols
    # 0..511) = left eye, right half = right eye. White band on the left eye's
    # OWN seam (cols 0..7 and 504..511); the right eye stays black.
    SW, SH = W, H // 2
    def sbs_seam(x):
        return 1.0 if (x < 8 or 504 <= x < 512) else 0.0
    rows = [gray_row(sbs_seam) for _ in range(SH)]
    write_png(os.path.join(out, "stereo_sbs_seam.png"), SW, SH, 0, rows)

    print("PANO_FIXTURES_OK " + out)


if __name__ == "__main__":
    main()
