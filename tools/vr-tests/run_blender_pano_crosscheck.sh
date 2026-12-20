#!/bin/bash
# End-to-end Blender cross-check for the panoramic camera: renders the same
# marker cases as pano_camera_check.py with Blender's Cycles (blender_pano_ref.py:
# projection cases + multiview spherical stereo left/right views) and asserts
# them with the SAME expected-value table (pano_camera_analyze.py).
# Usage (MSYS2 shell):
#   tools/vr-tests/run_blender_pano_crosscheck.sh "<path to blender[.exe]>"
# Needs oiiotool and python on PATH (same as run_vr_check.sh).
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
BLENDER="${1:?path to blender}"
B="$HERE/out/blender"; mkdir -p "$B"
rm -f "$B"/pano_*.exr "$B"/pano_*.pfm

SCRIPT_WIN="$HERE/blender_pano_ref.py"
OUT_WIN="$B"
if command -v cygpath >/dev/null 2>&1; then
  SCRIPT_WIN="$(cygpath -w "$SCRIPT_WIN")"
  OUT_WIN="$(cygpath -w "$OUT_WIN")"
fi

"$BLENDER" --background --factory-startup --python "$SCRIPT_WIN" -- "$OUT_WIN" > "$B/_blender.log" 2>&1
grep -a "^BPANO" "$B/_blender.log" | cut -c1-300

if ! grep -aq "^BPANO DONE_OK" "$B/_blender.log"; then
  echo "  FAIL blender script did not finish (see $B/_blender.log)"
  tail -20 "$B/_blender.log"
  exit 1
fi

fail=0
for f in "$B"/pano_*.exr; do
  [ -s "$f" ] || { echo "  FAIL missing $f"; fail=1; continue; }
  oiiotool "$f" --ch R,G,B -o "${f%.exr}.pfm" > "$B/_oiiotool.log" 2>&1 \
    || { echo "  FAIL oiiotool could not convert $f"; fail=1; }
done

python "$HERE/pano_camera_analyze.py" "$B" || fail=1

if [ "$fail" = 0 ]; then
  echo "BLENDER PANO CROSSCHECK PASSED"
else
  echo "BLENDER PANO CROSSCHECK FAILED"
  exit 1
fi
