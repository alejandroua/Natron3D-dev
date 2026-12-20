#!/bin/bash
# VR / 360 spherical metadata writer check (VR_PLAN 4a WriteFFmpeg + 4b WriteOIIO).
# Usage (MSYS2 shell):
#   tools/vr-tests/run_vr_meta_check.sh <path to NatronRenderer[.exe]>
# Needs python with the OpenImageIO module and ffprobe on PATH. Renders a
# 1024x512 fixture through the built-in Write (WriteOIIO for EXR/JPEG/TIFF, the
# default WritePNG for PNG, WriteFFmpeg for MP4/MOV) with the VR / 360 knobs on
# (stereo top-bottom) and off (negative controls), then asserts GPano / XMP /
# ISOBMFF spherical+stereo metadata with vr_meta_analyze.py.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
RENDERER="${1:?path to NatronRenderer}"
O="$HERE/out/vr_meta"; mkdir -p "$O"
rm -f "$O"/vr_on.* "$O"/vr_off.* "$O"/band_*.png "$O"/*.png

python "$HERE/make_pano_ref.py" "$O" > /dev/null 2>&1 || { echo "  FAIL could not generate fixtures"; exit 1; }

LOG="$O/_vr_meta.log"
VR_META_SRC="$O/band_seam.png" VR_META_OUT="$O" \
  "$RENDERER" -t "$HERE/vr_meta_check.py" > "$LOG" 2>&1
grep -a "^VRMETA" "$LOG" | cut -c1-300

if ! grep -aq "^VRMETA DONE_OK" "$LOG"; then
  echo "  FAIL render script did not finish (see $LOG)"
  tail -20 "$LOG"
  exit 1
fi

if python "$HERE/vr_meta_analyze.py" "$O"; then
  echo "VR META CHECK PASSED"
else
  echo "VR META CHECK FAILED"
  exit 1
fi
