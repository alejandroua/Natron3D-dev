#!/usr/bin/env bash
# Phase 05 — OFX plugins: openfx-io (Read/Write/OIIO) and openfx-misc
# (Grade, Merge, Blur, ...).  On macOS the OFX scanner only looks inside
# .ofx.bundle/Contents/MacOS, which both projects' CMake already produces.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"; source "$HERE/config.sh"; source "$HERE/lib.sh"
require_macos; use_env

PATCHES="$NATRON_DIR/tools/win-build/patches"
apply_patch() { # repo patch-file
  local repo="$1" pf="$2"
  if git -C "$repo" apply --reverse --check "$pf" 2>/dev/null; then ok "$(basename "$repo"): $(basename "$pf") already applied"; return; fi
  git -C "$repo" apply --check "$pf" 2>/dev/null || die "$(basename "$repo"): $(basename "$pf") does not apply cleanly"
  git -C "$repo" apply "$pf"; ok "$(basename "$repo"): applied $(basename "$pf")"
}

CMAKE_COMMON=(-G Ninja -DCMAKE_BUILD_TYPE=Release
  -DCMAKE_PREFIX_PATH="$CONDA_ENV"
  -DCMAKE_OSX_DEPLOYMENT_TARGET="$DEPLOYMENT_TARGET"
  -DBUILD_TESTING=OFF
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5)

log "openfx-misc: fetch CImg.h"
apply_patch "$OPENFX_MISC_DIR" "$PATCHES/openfx-misc.patch"
(cd "$OPENFX_MISC_DIR/CImg" && make CImg.h)

# OpenMP off: CImg includes omp.h, which is present in the env but not on the
# include path, and the plugin does not need it.
log "openfx-misc: configure + build"
cmake -S "$OPENFX_MISC_DIR" -B "$OPENFX_MISC_DIR/build" "${CMAKE_COMMON[@]}" \
  -DCMAKE_DISABLE_FIND_PACKAGE_OpenMP=TRUE
cmake --build "$OPENFX_MISC_DIR/build" -j"$(jobs_n)"

# Misc/CImg are SHARED targets, so the build leaves bare Misc.ofx / CImg.ofx at
# the top of the build dir.  macOS hosts only scan .ofx.bundle, and openfx-misc
# assembles the bundles (Info.plist + Resources/*.png) from its install() rules —
# install back into the build dir, which is the layout the bundler expects.
log "openfx-misc: install the .ofx.bundle layout"
cmake --install "$OPENFX_MISC_DIR/build" --prefix "$OPENFX_MISC_DIR/build"
for b in Misc CImg; do
  [ -f "$OPENFX_MISC_DIR/build/$b.ofx.bundle/Contents/MacOS/$b.ofx" ] \
    || die "openfx-misc incomplete ($b.ofx.bundle/Contents/MacOS/$b.ofx missing)"
done
ok "openfx-misc bundles installed (Misc.ofx, CImg.ofx)"

log "openfx-io: configure + build"
cmake -S "$OPENFX_IO_DIR" -B "$OPENFX_IO_DIR/build" "${CMAKE_COMMON[@]}"
cmake --build "$OPENFX_IO_DIR/build" -j"$(jobs_n)"
[ -d "$OPENFX_IO_DIR/build/Plugins/IO.ofx.bundle" ] || die "openfx-io incomplete (IO.ofx.bundle missing)"
ok "openfx-io built (IO.ofx)"

log "nik-kit-natron: configure + build + install"
apply_patch "$NIK_KIT_DIR" "$PATCHES/nik-kit-natron.patch"
cmake -S "$NIK_KIT_DIR" -B "$NIK_KIT_DIR/build" "${CMAKE_COMMON[@]}"
cmake --build "$NIK_KIT_DIR/build" -j"$(jobs_n)"
cmake --install "$NIK_KIT_DIR/build" --prefix "$NIK_KIT_DIR/build"
[ -f "$NIK_KIT_DIR/build/NikKit.ofx.bundle/Contents/MacOS/NikKit.ofx" ] \
  || die "nik-kit-natron incomplete (NikKit.ofx.bundle/Contents/MacOS/NikKit.ofx missing)"
ok "nik-kit-natron bundle built (NikKit.ofx)"

log "ofxlab: build (GridWrap, UVGen, SharpenZ, TimeWarp, ZDefocusZ)"
OFXLAB_JOBS="$(jobs_n)" bash "$NATRON_DIR/ofxlab/build.sh" "$OPENFX_UPSTREAM_DIR" "$OFXLAB_BUILD_DIR"
OFXLAB_BUNDLES="$OFXLAB_BUILD_DIR/bundles"
rm -rf "$OFXLAB_BUNDLES"
for p in GridWrap UVGen SharpenZ TimeWarp ZDefocusZ; do
  [ -f "$OFXLAB_BUILD_DIR/$p.ofx" ] || die "ofxlab incomplete ($p.ofx missing)"
  mkdir -p "$OFXLAB_BUNDLES/$p.ofx.bundle/Contents/MacOS"
  cp "$OFXLAB_BUILD_DIR/$p.ofx" "$OFXLAB_BUNDLES/$p.ofx.bundle/Contents/MacOS/$p.ofx"
  cat > "$OFXLAB_BUNDLES/$p.ofx.bundle/Contents/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple Computer//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleExecutable</key>
	<string>$p.ofx</string>
	<key>CFBundleInfoDictionaryVersion</key>
	<string>6.0</string>
	<key>CFBundlePackageType</key>
	<string>BNDL</string>
	<key>CFBundleVersion</key>
	<string>0.1.0</string>
</dict>
</plist>
EOF
done
ok "ofxlab bundles staged (5 plugins)"

ok "Phase 05 (plugins) complete"
