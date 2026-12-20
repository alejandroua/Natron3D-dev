#!/bin/bash
# Panoramic (VR) camera check: Camera3D Projection=Panoramic -> CyclesRender.
# Usage (MSYS2 shell):
#   tools/vr-tests/run_pano_camera_check.sh <path to NatronRenderer[.exe]>
# Needs oiiotool and python on PATH (same as run_vr_check.sh). Renders 15
# marker-sphere cases (12 projection cases + 3 spherical-stereo cases) at
# 512x256 via pano_camera_check.py, converts each EXR to PFM with oiiotool,
# then asserts the marker centroids against the Cycles projection formulas
# with pano_camera_analyze.py. The 12 projection cases are also rendered in
# Blender by run_blender_pano_crosscheck.sh as an end-to-end parity reference.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
RENDERER="${1:?path to NatronRenderer}"
O="$HERE/out"; mkdir -p "$O"
rm -f "$O"/pano_*.exr "$O"/pano_*.pfm
export VR_TEST_DIR="$HERE"

LOG="$O/_pano_camera.log"
"$RENDERER" -t "$HERE/pano_camera_check.py" > "$LOG" 2>&1
grep -a "^PANO" "$LOG" | cut -c1-300

if ! grep -aq "^PANO DONE_OK" "$LOG"; then
  echo "  FAIL render script did not finish (see $LOG)"
  tail -20 "$LOG"
  exit 1
fi

fail=0
for f in "$O"/pano_*.exr; do
  [ -s "$f" ] || { echo "  FAIL missing $f"; fail=1; continue; }
  oiiotool "$f" --ch R,G,B -o "${f%.exr}.pfm" > "$O/_pano_oiiotool.log" 2>&1 \
    || { echo "  FAIL oiiotool could not convert $f"; fail=1; }
done

python "$HERE/pano_camera_analyze.py" "$O" || fail=1

if [ "$fail" = 0 ]; then
  echo "PANO CAMERA CHECK PASSED"
else
  echo "PANO CAMERA CHECK FAILED"
  exit 1
fi
