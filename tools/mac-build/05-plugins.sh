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
  -DCMAKE_PREFIX_PATH="$CONDA_ENV;$EXTRA_DEPS_PREFIX"
  -DCMAKE_OSX_DEPLOYMENT_TARGET="$DEPLOYMENT_TARGET"
  -DBUILD_TESTING=OFF
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5)
ARENA_CMAKE=(-G Ninja -DCMAKE_BUILD_TYPE=Release
  -DCMAKE_PREFIX_PATH="$EXTRA_DEPS_PREFIX;$CONDA_ENV"
  -DCMAKE_OSX_DEPLOYMENT_TARGET="$DEPLOYMENT_TARGET"
  -DBUILD_TESTING=OFF
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5)

# Extra deps (Arena: ImageMagick/poppler in extra-deps, libcdr/librevenge from
# Homebrew; SeExpr installed into extra-deps below).
export PKG_CONFIG_PATH="$EXTRA_DEPS_PREFIX/lib/pkgconfig:$EXTRA_DEPS_PREFIX/share/pkgconfig:/usr/local/lib/pkgconfig:/usr/local/share/pkgconfig:$CONDA_ENV/lib/pkgconfig:$CONDA_ENV/share/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"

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

log "SeExpr $SEEXPR_VERSION: build + install into extra-deps (IO.ofx SeExpr nodes)"
if [ -f "$EXTRA_DEPS_PREFIX/include/SeExpression.h" ] && ls "$EXTRA_DEPS_PREFIX"/lib/libSeExpr.dylib >/dev/null 2>&1; then
  ok "SeExpr already installed in $EXTRA_DEPS_PREFIX"
else
  SEEXPR_SRC="$NATRON_ROOT/tmp-seexpr"
  rm -rf "$SEEXPR_SRC" && mkdir -p "$SEEXPR_SRC"
  curl -fsSL "https://github.com/wdas/SeExpr/archive/refs/tags/v$SEEXPR_VERSION.tar.gz" | tar xz -C "$SEEXPR_SRC" \
    || die "SeExpr $SEEXPR_VERSION download failed"
  (
    cd "$SEEXPR_SRC/SeExpr-$SEEXPR_VERSION"
    for pt in "$NATRON_DIR"/tools/jenkins/include/patches/SeExpr/000*.patch; do
      patch -Np1 -i "$pt" || exit 1
    done
    mkdir -p build && cd build
    cmake .. -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_INSTALL_PREFIX="$EXTRA_DEPS_PREFIX" -DCMAKE_INSTALL_LIBDIR=lib \
      -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DCMAKE_CXX_STANDARD=14 \
      -DCMAKE_CXX_FLAGS="-fPIC -Wno-error" \
      -DCMAKE_OSX_DEPLOYMENT_TARGET="$DEPLOYMENT_TARGET" || exit 1
    cmake --build . -j"$(jobs_n)" || exit 1
    cmake --install . || exit 1
  ) || die "SeExpr $SEEXPR_VERSION build/install failed"
  ok "SeExpr $SEEXPR_VERSION installed in $EXTRA_DEPS_PREFIX"
fi

log "openfx-io: configure + build + install"
apply_patch "$OPENFX_IO_DIR" "$PATCHES/openfx-io.patch"
cmake -S "$OPENFX_IO_DIR" -B "$OPENFX_IO_DIR/build" "${CMAKE_COMMON[@]}"
cmake --build "$OPENFX_IO_DIR/build" -j"$(jobs_n)"
cmake --install "$OPENFX_IO_DIR/build" --prefix "$OPENFX_IO_DIR/build"
[ -f "$OPENFX_IO_DIR/build/IO.ofx.bundle/Contents/MacOS/IO.ofx" ] \
  || die "openfx-io incomplete (IO.ofx.bundle/Contents/MacOS/IO.ofx missing)"
ok "openfx-io bundle built (IO.ofx, with SeExpr)"

log "openfx-arena: configure + build + install"
apply_patch "$OPENFX_ARENA_DIR" "$PATCHES/openfx-arena.patch"
cmake -S "$OPENFX_ARENA_DIR" -B "$OPENFX_ARENA_DIR/build" "${ARENA_CMAKE[@]}"
cmake --build "$OPENFX_ARENA_DIR/build" -j"$(jobs_n)"
cmake --install "$OPENFX_ARENA_DIR/build" --prefix "$OPENFX_ARENA_DIR/build"
[ -f "$OPENFX_ARENA_DIR/build/Arena.ofx.bundle/Contents/MacOS/Arena.ofx" ] \
  || die "openfx-arena incomplete (Arena.ofx.bundle/Contents/MacOS/Arena.ofx missing)"
ok "openfx-arena bundle built (Arena.ofx)"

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

log "OpenUSD helper: build for macOS (usd-core 26.11 wheel + conda libpython)"
PATH="$CONDA_ENV/bin:$PATH" USDHELPER_PYTHON="$CONDA_ENV/bin/python3" \
  bash "$NATRON_DIR/tools/usdhelper/native/build-posix.sh"
[ -x "$NATRON_DIR/tools/usdhelper/native/build/stage-posix/usdhelper_native" ] \
  || die "OpenUSD helper missing (tools/usdhelper/native/build/stage-posix/usdhelper_native)"
ver="$(cd "$NATRON_DIR/tools/usdhelper/native/build/stage-posix" && \
  ARCH_AVOID_JIT=1 PXR_PLUGINPATH_NAME="$PWD/pluginfo" ./usdhelper_native --version 2>/dev/null || true)"
case "$ver" in
  usdhelper_native*) ok "OpenUSD helper built ($ver)" ;;
  *) die "OpenUSD helper --version failed: $ver" ;;
esac

ok "Phase 05 (plugins) complete"
