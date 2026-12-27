#!/usr/bin/env bash
# Phase 00b — extra dependencies for Arena.ofx on macOS (parity with
# Windows/Linux).  Creates/updates the separate extra-deps conda prefix
# (ImageMagick 7.1.2-27, poppler, libxml2-devel, glib dev headers + autotools)
# and builds librevenge 0.0.5 + libcdr 0.1.9 from source into it (conda-forge
# does not package them).  SeExpr 2.11 is built by 05-plugins.sh into the same
# prefix.  The natron conda env is NOT modified.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"; source "$HERE/config.sh"; source "$HERE/lib.sh"
require_macos
export PATH="$CONDA_ENV/bin:$MINIFORGE/bin:$PATH"

EXTRA_PKGS=("imagemagick=7.1.2_27" poppler libxml2-devel glib autoconf automake libtool)
need_conda=0
[ -f "$EXTRA_DEPS_PREFIX/conda-meta/history" ] || need_conda=1
[ -f "$EXTRA_DEPS_PREFIX/include/ImageMagick-7/Magick++.h" ] || need_conda=1
[ -f "$EXTRA_DEPS_PREFIX/lib/glib-2.0/include/glibconfig.h" ] || need_conda=1
[ -d "$EXTRA_DEPS_PREFIX/include/libxml2" ] || need_conda=1
if [ "$need_conda" = "1" ]; then
  mkdir -p "$NATRON_ROOT"
  if [ ! -f "$EXTRA_DEPS_PREFIX/conda-meta/history" ]; then
    log "creating extra-deps prefix $EXTRA_DEPS_PREFIX"
    conda create -p "$EXTRA_DEPS_PREFIX" -c conda-forge --yes "${EXTRA_PKGS[@]}" || die "conda create extra-deps failed"
  else
    log "updating extra-deps prefix $EXTRA_DEPS_PREFIX"
    conda install -p "$EXTRA_DEPS_PREFIX" -c conda-forge --yes "${EXTRA_PKGS[@]}" || die "conda install extra-deps failed"
  fi
else
  ok "extra-deps prefix present ($EXTRA_DEPS_PREFIX)"
fi

export PATH="$EXTRA_DEPS_PREFIX/bin:$CONDA_ENV/bin:$PATH"
export PKG_CONFIG_PATH="$EXTRA_DEPS_PREFIX/lib/pkgconfig:$EXTRA_DEPS_PREFIX/share/pkgconfig:$CONDA_ENV/lib/pkgconfig:$CONDA_ENV/share/pkgconfig"
export CPPFLAGS="-I$EXTRA_DEPS_PREFIX/include -I$CONDA_ENV/include"
export LDFLAGS="-L$EXTRA_DEPS_PREFIX/lib -L$CONDA_ENV/lib"
export CC="${CC:-clang}" CXX="${CXX:-clang++}"

if pkg-config --exists librevenge-0.0 librevenge-generators-0.0 librevenge-stream-0.0; then
  ok "librevenge already installed in extra-deps"
else
  log "building librevenge 0.0.5"
  SRC="$NATRON_ROOT/tmp-librevenge"
  rm -rf "$SRC" && mkdir -p "$SRC"
  (
    cd "$SRC"
    curl -fsSL "https://dev-www.libreoffice.org/src/librevenge-0.0.5.tar.bz2" | tar xj
    cd librevenge-0.0.5
    ./configure --prefix="$EXTRA_DEPS_PREFIX" --disable-static --disable-werror --disable-tests --without-docs
    make -j"$(jobs_n)"
    make install
  ) || die "librevenge build failed"
fi

if pkg-config --exists libcdr-0.1; then
  ok "libcdr already installed in extra-deps"
else
  log "building libcdr 0.1.9"
  SRC="$NATRON_ROOT/tmp-libcdr"
  rm -rf "$SRC" && mkdir -p "$SRC"
  (
    cd "$SRC"
    curl -fsSL "https://dev-www.libreoffice.org/src/libcdr-0.1.9.tar.xz" | tar xJ
    cd libcdr-0.1.9
    ./configure --prefix="$EXTRA_DEPS_PREFIX" --disable-static --disable-werror --disable-tests --without-docs
    make -j"$(jobs_n)"
    make install
  ) || die "libcdr build failed"
fi

ok "Phase 00b (extra deps) complete — $EXTRA_DEPS_PREFIX"
