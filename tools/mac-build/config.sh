# =====================================================================
# mac-build — configuration.  EDIT THIS FILE, then run ./build-all.sh
# (macOS 14+, Xcode command line tools, Miniforge3 for your CPU)
# =====================================================================

_CFG_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# The Natron checkout this script lives in, and the directory holding its
# sibling builds (cycles/, openfx-io/, openfx-misc/, openpgl/, wgpu/, ...).
# Override NATRON_ROOT if your dependencies live somewhere else.
NATRON_DIR="${NATRON_DIR:-$(cd "$_CFG_DIR/../.." && pwd)}"
NATRON_ROOT="${NATRON_ROOT:-$(cd "$NATRON_DIR/.." && pwd)}"

BUILD_DIR="${BUILD_DIR:-$NATRON_DIR/build-mac}"
DIST_DIR="${DIST_DIR:-$NATRON_DIR/dist}"

MINIFORGE="${MINIFORGE:-$HOME/miniforge3}"
CONDA_ENV_NAME="${CONDA_ENV_NAME:-natron}"
CONDA_ENV="$MINIFORGE/envs/$CONDA_ENV_NAME"

# One floor for every component, so a single bundle runs on macOS 14/15/26.
# Do not raise it per-component: the bundler and the release notes assume 14.0.
DEPLOYMENT_TARGET="${DEPLOYMENT_TARGET:-14.0}"

# What goes into the app.  None of it needs a GPU toolchain: Natron's
# CyclesRenderer selects devices with DEVICE_MASK_CUDA only, so the macOS
# build is CPU Cycles regardless.
WITH_CYCLES=1         # CyclesRender: CPU path tracing + deep + OpenSubdiv + guiding
WITH_FASTVOLUME=1     # SplatRender, FastVolumeRender, LensDefocus GPU (wgpu/Metal)
WITH_OPENPGL=1        # Cycles path guiding library (runtime opt-in: NATRON_CYCLES_GUIDING=1)
NATRON_ENABLE_TEST_HOOKS=OFF  # ON: build the env-gated GUI test hooks (NATRON_GRAB_* etc.)

CYCLES_DIR="$NATRON_ROOT/cycles"
CYCLES_BUILD_DIR="$CYCLES_DIR/build"
OPENPGL_PREFIX="$NATRON_ROOT/openpgl-install"
WGPU_DIR="$NATRON_ROOT/wgpu"
OPENFX_IO_DIR="$NATRON_ROOT/openfx-io"
OPENFX_MISC_DIR="$NATRON_ROOT/openfx-misc"
OPENFX_ARENA_DIR="$NATRON_ROOT/openfx-arena"
NIK_KIT_DIR="$NATRON_ROOT/nik-kit-natron"
OPENFX_UPSTREAM_DIR="$NATRON_ROOT/openfx-upstream"
OFXLAB_BUILD_DIR="$NATRON_ROOT/ofxlab-build"

JOBS="${JOBS:-auto}"             # "auto" = sysctl -n hw.ncpu
NATRON_JOBS="${NATRON_JOBS:-}"   # empty = JOBS, capped at 8 (moc/autogen race)

# ---- Source refs -----------------------------------------------------
# Pinned commits (previously branch tips); see patches/macos/README.md.
# Fork of Niik-l/cycles carrying the macos-debug and feature/cycles-deep branches.
CYCLES_REPO="https://github.com/alejandroua/cycles.git"
# Same pinned commit as Windows/Linux: feature/cycles-deep + macos-debug fixes
# (P3-A), merged with the Natron-2.7 line (MaterialX kernel node, 2026-12-27).
CYCLES_REF="b4e2d9e7f73b565feb0a15e4444256b6909f5168"
OPENFX_MISC_REPO="https://github.com/alejandroua/openfx-misc.git"
OPENFX_MISC_REF="3ca4afdfa465bfd7bafcc4158e7e5191b409cb1f"  # macos: -Wl,-exported_symbols_list, no -bundle
OPENFX_IO_REPO="https://github.com/NatronGitHub/openfx-io.git"
# Same pinned commit as Windows/Linux + tools/win-build/patches/openfx-io.patch
# (P1-B; macOS-specific -Wl,-exported_symbols_list and FindSeExpr2 fixes are in the patch).
OPENFX_IO_REF="31ebb488d0b4aec52e92ec94cdc30da277091d30"
# OFX plugins shared with Windows/Linux (same pins as tools/win-build/config.sh).
OPENFX_ARENA_REPO="https://github.com/NatronGitHub/openfx-arena.git"
OPENFX_ARENA_REF="49e4d5fc197a637196c1a7decab7f97751b867f6"
NIK_KIT_REPO="https://github.com/Niik-l/nik-kit-natron.git"
NIK_KIT_REF="692201dde7e891895044a7ed224ffe6e37c0c66a"
OFXLAB_OPENFX_REPO="https://github.com/AcademySoftwareFoundation/openfx.git"
OFXLAB_OPENFX_REF="4249fe1b590a7e65caf4b1e4693b6b53220703f5"
# Community PyPlugs, same pinned commit as Windows/Linux (tools/win-build/config.sh).
NATRON_PLUGINS_REPO="https://github.com/NatronGitHub/natron-plugins.git"
NATRON_PLUGINS_REF="b0c499fb6391024f54be9f26ed41b5cf7475d574"
NATRON_PLUGINS_DIR="$NATRON_ROOT/natron-plugins"
OPENPGL_VERSION="v0.7.0"
WGPU_VERSION="v27.0.4.0"
ALEMBIC_VERSION="1.8.12"   # same as Windows/Linux (P2)
OCIO_CONFIGS_TAG="Natron-v2.4"
# Extra dependency prefix for Arena (ImageMagick/poppler from conda-forge) and
# SeExpr (built from source; IO.ofx SeExpr nodes); Homebrew supplies libcdr /
# librevenge in /usr/local. See 05-plugins.sh.
EXTRA_DEPS_PREFIX="${EXTRA_DEPS_PREFIX:-$NATRON_ROOT/extra-deps}"
SEEXPR_VERSION="2.11"
