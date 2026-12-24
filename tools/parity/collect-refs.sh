#!/usr/bin/env bash
# Write the source refs of the sibling checkouts next to Natron as JSON, to be
# merged into a parity manifest (collect-manifest.py --refs ...).
#
#   bash collect-refs.sh <workspace-root> <out-json>
#
# <workspace-root> is the directory holding the Natron checkout (`Natron` or
# `natron`) plus the sibling repos: cycles, openfx-misc, openfx-io,
# openfx-arena, nik-kit-natron, openfx-upstream, natron-plugins.
# A repo that is not checked out is written as null so the parity comparator
# reports it as a gap. WGPU_VERSION can override the wgpu-native pin.
set -euo pipefail

[ $# -eq 2 ] || { echo "usage: $0 <workspace-root> <out-json>" >&2; exit 2; }
WS="$(cd "$1" && pwd)"
OUT="$2"
mkdir -p "$(dirname "$OUT")"

NATRON_DIR=""
if [ -d "$WS/Natron/.git" ] || [ -f "$WS/Natron/.git" ]; then NATRON_DIR="$WS/Natron"
elif [ -d "$WS/natron/.git" ] || [ -f "$WS/natron/.git" ]; then NATRON_DIR="$WS/natron"
elif git -C "$WS" rev-parse --git-dir >/dev/null 2>&1; then NATRON_DIR="$WS"; WS="$(cd "$WS/.." && pwd)"
fi

repo_entry() { # key dir
  local key="$1" dir="$2" sha=""
  if [ -n "$dir" ] && [ -d "$dir" ] && git -C "$dir" rev-parse --git-dir >/dev/null 2>&1; then
    sha="$(git -C "$dir" rev-parse HEAD 2>/dev/null || true)"
  fi
  if [ -n "$sha" ]; then
    printf '  "%s": {\n    "commit": "%s"\n  },\n' "$key" "$sha"
  else
    printf '  "%s": null,\n' "$key"
  fi
}

{
  echo "{"
  echo '  "schema": 1,'
  repo_entry "natron" "$NATRON_DIR"
  for r in cycles openfx-misc openfx-io openfx-arena nik-kit-natron openfx-upstream natron-plugins; do
    repo_entry "$r" "$WS/$r"
  done
  printf '  "wgpu": {\n    "version": "%s"\n  }\n' "${WGPU_VERSION:-v27.0.4.0}"
  echo "}"
} > "$OUT"

echo "refs written: $OUT"
