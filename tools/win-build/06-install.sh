#!/usr/bin/env bash
# Phase 06 — assemble a clean, relocatable install into $INSTALL_DIR.
# Layout mirrors what Natron resolves relative to its binary:
#   bin/Natron.exe, bin/NatronRenderer.exe, bin/natron-python.exe + shared DLLs/Qt plugins
#   lib/pythonX.Y ;  Plugins/ ;  Resources/
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"; source "$HERE/config.sh"; source "$HERE/lib.sh"
require_mingw

B="$NATRON_ROOT/Natron/build-qt6"
I="$INSTALL_DIR"
PYV="$(py_ver)"   # e.g. 3.14
[ -f "$B/App/Natron.exe" ] || die "build output missing ($B/App/Natron.exe) — run 04-natron.sh first"

log "Staging install into $I (python $PYV)"
# Start from clean staging dirs so files removed by newer packaging (the old
# duplicate Renderer/ tree, the 830-DLL sweep, stale plugins) do not linger.
# Resources/ (OCIO configs) is kept across re-stages.
rm -rf "$I/App" "$I/bin" "$I/Renderer" "$I/Plugins/OFX/Natron" "$I/Plugins/PyPlugs"
mkdir -p "$I/bin/platforms" "$I/bin/imageformats" "$I/bin/tls" "$I/lib" \
         "$I/Plugins/OFX/Natron" "$I/Plugins/PyPlugs" "$I/Resources"

# OIDN loads its CPU device module at runtime by the UN-prefixed name, but
# MSYS2 ships it lib-prefixed — without this copy, Cycles denoise fails with
# "unsupported device type: CPU".
fix_oidn() { # dir
  if [ ! -f "$1/OpenImageDenoise_device_cpu.dll" ] && [ -f "$1/libOpenImageDenoise_device_cpu.dll" ]; then
    cp "$1/libOpenImageDenoise_device_cpu.dll" "$1/OpenImageDenoise_device_cpu.dll"
    ok "$(basename "$1"): staged un-prefixed OIDN CPU device module"
  fi
}

# RelWithDebInfo embeds the full DWARF in the exes and OFX plugins (the GUI
# binary alone is ~1.96 GB before stripping, and the OFX plugins carry ~280 MB
# of debug info).  The release bundle is stripped with --strip-unneeded (no
# COFF symbols / DWARF); full-symbol binaries stay in build-qt6 for dev
# debugging.
stage_exe() { # src dst
  cp "$1" "$2"
  strip --strip-unneeded "$2"
}

# --- Binaries: GUI, headless renderer and natron-python share bin/ ---
log "bin: Natron.exe + NatronRenderer.exe + natron-python.exe (shared layout)"
stage_exe "$B/App/Natron.exe" "$I/bin/Natron.exe"
if [ "${STAGE_RENDERER:-1}" = "1" ]; then
  [ -f "$B/Renderer/NatronRenderer.exe" ] || die "build output missing ($B/Renderer/NatronRenderer.exe)"
  stage_exe "$B/Renderer/NatronRenderer.exe" "$I/bin/NatronRenderer.exe"
fi
if [ -f "$B/PythonBin/natron-python.exe" ]; then
  stage_exe "$B/PythonBin/natron-python.exe" "$I/bin/natron-python.exe"
else
  warn "natron-python.exe not found in $B/PythonBin (launcher omitted)"
fi
# Optional stdio <-> HTTP shim for MCP clients that only speak stdio.
if [ -f "$B/App/natron-mcp.exe" ]; then
  stage_exe "$B/App/natron-mcp.exe" "$I/bin/natron-mcp.exe"
else
  warn "natron-mcp.exe not found in $B/App (MCP stdio shim omitted)"
fi

# --- Qt platform / image-format / TLS plugins (shared by all bin/ exes) ---
cp "$MINGW/share/qt6/plugins/platforms/qwindows.dll" "$I/bin/platforms/"
# Qt image-format plugins: Qt has only PNG/BMP/PPM built in; JPEG, TIFF, WebP, SVG,
# GIF, ICO... are plugins. Natron itself reads images through OpenImageIO, but
# PySide6 scripts and PyPlugs using QImage/QPixmap had no JPEG writer in the
# portable (user report 2026-10-04). The Linux AppImage already bundles the set.
cp "$MINGW"/share/qt6/plugins/imageformats/*.dll "$I/bin/imageformats/"
# Qt TLS backend: without it Qt network access fails with "No functional TLS
# backend was found" and the update check crashes the GUI.
if ls "$MINGW"/share/qt6/plugins/tls/*.dll >/dev/null 2>&1; then
  cp "$MINGW"/share/qt6/plugins/tls/*.dll "$I/bin/tls/"
else
  warn "Qt TLS plugins not found in $MINGW/share/qt6/plugins/tls"
fi

# FastVolumeRender runtime: wgpu-native isn't an MSYS2 package, so the DLL
# must come from the build's wgpu dir (only present when the node was built).
if [ -f "$NATRON_ROOT/wgpu/wgpu_native.dll" ]; then
  cp "$NATRON_ROOT/wgpu/wgpu_native.dll" "$I/bin/"
  ok "staged wgpu_native.dll (FastVolumeRender)"
fi

# Cycles GPU kernels (WITH_CUDA=1): Cycles loads them from lib/ next to the exe.
KDIR="$NATRON_ROOT/cycles/build/src/kernel"
if [ "${WITH_CUDA:-0}" = "1" ] && ls "$KDIR"/kernel_*.zst >/dev/null 2>&1; then
  mkdir -p "$I/bin/lib"
  cp "$KDIR"/kernel_*.zst "$I/bin/lib/"
  ok "staged $(ls "$KDIR"/kernel_*.zst | wc -l) Cycles GPU kernels (bin/lib)"
fi

# --- Python standard library (+ PySide6, qtpy live in its site-packages) ---
log "Python stdlib (lib/python$PYV)"
cp -r "$MINGW/lib/python$PYV" "$I/lib/python$PYV"
# Drop test/dev-only payload from the stdlib copy: the 148 MB test suite,
# 15 MB bytecode cache, IDLE/turtle/tk GUI demos, ensurepip/venv and pydoc data.
# The same prune list is used by Linux (build-appimage.sh) and macOS
# (macos-bundle.py) so all three bundles expose the same stdlib surface.
rm -rf "$I/lib/python$PYV/test" "$I/lib/python$PYV/idlelib" \
       "$I/lib/python$PYV/tkinter" "$I/lib/python$PYV/turtledemo" \
       "$I/lib/python$PYV/ensurepip" "$I/lib/python$PYV/venv" \
       "$I/lib/python$PYV/pydoc_data" "$I/lib/python$PYV/Tools"
find "$I/lib/python$PYV" -type d -name __pycache__ -prune -exec rm -rf {} +

# Keep one Python package surface on all three platforms: PySide6 allow-list
# (same modules as the Linux AppImage / macOS bundle), shiboken6, qtpy,
# packaging.  Drop MSYS2-only extras (OpenImageIO/PyOpenColorIO/imath/openvdb
# .pyd bindings, caca, clang, shiboken6_generator) and the Ogre dist-packages
# binding that Linux/macOS do not ship (Ogre DLLs stay in bin/ if OIIO needs them).
SP="$I/lib/python$PYV/site-packages"
PY_SIDE_KEEP="QtAsyncio QtConcurrent QtCore QtGui QtNetwork QtOpenGL QtOpenGLWidgets QtWidgets"
for entry in "$SP"/PySide6/*; do
  [ -e "$entry" ] || continue
  base="$(basename "$entry")"
  mod="${base%%.*}"
  case "$mod" in
    Qt*)
      case " $PY_SIDE_KEEP " in
        *" $mod "*) ;;
        *) rm -rf "$entry" ;;
      esac ;;
  esac
done
rm -rf "$SP/OpenImageIO" "$SP/PyOpenColorIO" "$SP/README.txt" "$SP/caca" "$SP/clang" \
       "$SP"/imath*.pyd "$SP"/openvdb*.pyd "$SP/shiboken6_generator" \
       "$SP"/*.dist-info "$SP"/*.egg-info \
       "$I/lib/python$PYV/dist-packages"
find "$I/lib/python$PYV" -type d -name __pycache__ -prune -exec rm -rf {} +

# --- OpenUSD helper (bundled CPython 3.14 embeddable + usd-core wheel) ---
# The MSYS2 Python cannot load the MSVC usd-core wheel (it links python314.dll,
# while MSYS2 ships libpython3.14.dll), so ship the official embeddable runtime
# plus the cp314 wheel. Staged at bin/usdhelper; ReadGeo auto-discovers it, so
# the OpenUSD import path is on by default with no environment variables. Only
# the native helper runs; the wheel supplies usd_ms.dll + pxr pluginfo.
USDH_SRC="$NATRON_ROOT/Natron/tools/usdhelper"
USDH_VENDOR="$USDH_SRC/vendor"
USDH_PYZIP="$USDH_VENDOR/python-3.14.0-embed-amd64.zip"
USDH_WHEEL="$USDH_VENDOR/usd_core-26.11-cp314-none-win_amd64.whl"
USDH_NP_WHEEL="$USDH_VENDOR/numpy-2.5.5-cp314-cp314-win_amd64.whl"
if [ -f "$USDH_PYZIP" ] && [ -f "$USDH_WHEEL" ]; then
  log "OpenUSD helper (python 3.14 embeddable + usd-core 26.11)"
  rm -rf "$I/bin/usdhelper"
  mkdir -p "$I/bin/usdhelper/python/Lib/site-packages"
  # Native helper only: usdhelper.py is intentionally NOT staged.
  ( cd "$I/bin/usdhelper/python" && unzip -oq "$USDH_PYZIP" )
  ( cd "$I/bin/usdhelper/python/Lib/site-packages" && unzip -oq "$USDH_WHEEL" )
  # NumPy accelerates the helper's large-mesh primvar expansion (optional; the
  # helper falls back to pure Python when it is absent).
  if [ -f "$USDH_NP_WHEEL" ]; then
    ( cd "$I/bin/usdhelper/python/Lib/site-packages" && unzip -oq "$USDH_NP_WHEEL" )
  fi
  printf 'python314.zip\n.\nLib/site-packages\nimport site\n' \
    > "$I/bin/usdhelper/python/python314._pth"
  # Native helper (MSVC + usd_ms.dll). This is the sole USD import path; the
  # embeddable Python + wheel above only supply usd_ms.dll and its resources.
  USDH_NATIVE="$USDH_SRC/native/build/usdhelper_native.exe"
  if [ -f "$USDH_NATIVE" ]; then
    cp "$USDH_NATIVE" "$I/bin/usdhelper/"
    for f in usd_ms.dll tbb12.dll tbbmalloc.dll tbbmalloc_proxy.dll; do
      [ -f "$I/bin/usdhelper/python/Lib/site-packages/pxr/$f" ] && \
        cp "$I/bin/usdhelper/python/Lib/site-packages/pxr/$f" "$I/bin/usdhelper/"
    done
    for f in python314.dll vcruntime140.dll vcruntime140_1.dll; do
      [ -f "$I/bin/usdhelper/python/$f" ] && \
        cp "$I/bin/usdhelper/python/$f" "$I/bin/usdhelper/"
    done
    # The CRT runtime built for the helper's compiler wins over the older
    # embeddable-Python copies: vcruntime140*.dll/msvcp140*.dll from MSVC redist.
    for f in msvcp140.dll msvcp140_1.dll msvcp140_2.dll msvcp140_atomic_wait.dll \
             msvcp140_codecvt_ids.dll vcruntime140.dll vcruntime140_1.dll \
             vcruntime140_threads.dll concrt140.dll; do
      [ -f "$USDH_SRC/native/build/$f" ] && \
        cp "$USDH_SRC/native/build/$f" "$I/bin/usdhelper/"
    done
    ok "native OpenUSD helper staged (usdhelper_native.exe)"
  else
    rm -f "$I/bin/usdhelper/usdhelper_native.exe"
    warn "native OpenUSD helper not built (run tools/usdhelper/native/build-msvc.ps1) - ReadGeo USD import will be unavailable"
  fi
  usdver=""
  if [ -f "$I/bin/usdhelper/usdhelper_native.exe" ]; then
    # usd_ms.dll resolves plugInfo at DLL-load time: both variables must be set
    # on the environment of the helper process (not just inside it).
    PXRPLUG="$(cygpath -m "$I/bin/usdhelper/python/Lib/site-packages/pxr/pluginfo")"
    usdver="$(cd "$I/bin/usdhelper" && ARCH_AVOID_JIT=1 PXR_PLUGINPATH_NAME="$PXRPLUG" ./usdhelper_native.exe --version 2>&1 || true)"
  fi
  if [ -n "$usdver" ] && grep -q usdhelper_native <<<"$usdver"; then
    ok "OpenUSD helper staged (usd $usdver)"
  elif [ -f "$I/bin/usdhelper/usdhelper_native.exe" ]; then
    warn "OpenUSD helper staged but --version failed (staged runtime mismatch?) — ReadGeo USD import will be unavailable"
    [ -n "$usdver" ] && warn "  helper output: $usdver"
  fi
else
  warn "OpenUSD helper vendor files missing (tools/usdhelper/vendor) — skipping; ReadGeo USD import will be unavailable"
fi

# --- OFX plugins into .ofx.bundle/Contents/Win64 ---
log "OFX plugins (Misc, CImg, IO, Arena, NikKit, OFX Lab)"
install_ofx() { # name srcpath
  local n="$1" src="$2" d="$I/Plugins/OFX/Natron/$1.ofx.bundle/Contents/Win64"
  mkdir -p "$d"; cp "$src" "$d/$1.ofx"
}
install_ofx Misc "$NATRON_ROOT/openfx-misc/build/Misc.ofx"
install_ofx CImg "$NATRON_ROOT/openfx-misc/build/CImg.ofx"
install_ofx IO   "$NATRON_ROOT/openfx-io/build/IO.ofx"
install_ofx Arena "$NATRON_ROOT/openfx-arena/build/Arena.ofx"
install_ofx NikKit "$NATRON_ROOT/nik-kit-natron/build/NikKit.ofx"
for p in GridWrap UVGen SharpenZ TimeWarp ZDefocusZ; do
  src="$NATRON_ROOT/ofxlab-build/$p.ofx"
  if [ -f "$src" ]; then install_ofx "$p" "$src"; else log "SKIP optional ofxlab plugin $p (not built)"; fi
done
# Arena needs ImageMagick's config files (delegates, colors, policy) at runtime;
# MSYS2 ImageMagick resolves <dll dir>/../etc.
if [ -d "$MINGW/etc/ImageMagick-7" ]; then
  mkdir -p "$I/etc"
  cp -r "$MINGW/etc/ImageMagick-7" "$I/etc/"
fi

# --- PyPlugs: built-ins (from the build's POST_BUILD) + community pack ---
log "PyPlugs (built-in + community)"
if [ -d "$B/Plugins/PyPlugs" ]; then
  cp -r "$B/Plugins/PyPlugs/." "$I/Plugins/PyPlugs/"
else
  warn "no built-in PyPlugs found in build tree"
fi
cp -r "$NATRON_ROOT/natron-plugins/." "$I/Plugins/PyPlugs/"
# nik-kit-natron's PyPlugs (menu group "Nik Kit") live in their own folder
if ls "$NATRON_ROOT/nik-kit-natron/pyplugs"/*/ >/dev/null 2>&1; then
  mkdir -p "$I/Plugins/PyPlugs/NikKit"
  cp -r "$NATRON_ROOT/nik-kit-natron/pyplugs"/*/ "$I/Plugins/PyPlugs/NikKit/"
fi
# Drop the upstream .git metadata — it shouldn't ship in a deployable
# bundle (and adds ~100 MB of dead weight).
rm -rf "$I/Plugins/PyPlugs/.git"

# --- Licences: Natron's GPL + the vendored MIT libraries ReadGeo links (cgltf, ufbx) ---
# MIT requires the licence text to accompany binary distributions.
log "Licenses"
mkdir -p "$I/Licenses"
cp "$NATRON_ROOT/Natron/LICENSE.txt" "$I/Licenses/Natron-LICENSE.txt"
cp "$NATRON_ROOT/Natron/libs/cgltf/LICENSE" "$I/Licenses/cgltf-LICENSE.txt"
cp "$NATRON_ROOT/Natron/libs/ufbx/LICENSE" "$I/Licenses/ufbx-LICENSE.txt"

# --- Runtime DLL closure (only what bin/, OFX and Python actually load) ---
log "Runtime DLL closure"
"$MINGW/bin/python3.exe" "$HERE/copy-runtime-dlls.py" "$MINGW/bin" "$I/bin" "$I"
fix_oidn "$I/bin"
for f in libOpenImageDenoise_device_cpu.dll OpenImageDenoise_device_cpu.dll Codec_STBI.dll; do
  [ -f "$I/bin/$f" ] || die "runtime DLL closure missed bin/$f"
done

# --- Strip remaining PE binaries (DLLs, OFX, Python extension modules) ---
log "Stripping staged PE binaries"
find "$I/bin" "$I/Plugins/OFX" -type f \( -name '*.exe' -o -name '*.dll' -o -name '*.ofx' \) -print0 \
  | xargs -0 -r -n 32 strip --strip-unneeded
find "$I/lib/python$PYV" -type f \( -name '*.pyd' -o -name '*.dll' \) -print0 \
  | xargs -0 -r -n 32 strip --strip-unneeded
ok "staged PE binaries stripped"

# --- OpenColorIO configs: reuse local copy if present, else download (non-fatal) ---
if [ -d "$I/Resources/OpenColorIO-Configs" ]; then
  ok "OCIO configs already present"
elif [ -d "$B/Resources/OpenColorIO-Configs" ]; then
  log "OCIO configs (reusing local copy)"; cp -r "$B/Resources/OpenColorIO-Configs" "$I/Resources/OpenColorIO-Configs"
else
  log "OCIO configs (downloading Natron-v2.4)"
  if ( cd "$I/Resources" \
       && curl -L -s -S https://github.com/NatronGitHub/OpenColorIO-Configs/archive/Natron-v2.4.tar.gz -o ocio.tgz \
       && tar xzf ocio.tgz && mv OpenColorIO-Configs-Natron-v2.4 OpenColorIO-Configs && rm -f ocio.tgz ); then
    ok "OCIO configs installed"
  else
    warn "OCIO download failed — Natron still runs (color presets unavailable). Re-run 06 to retry."
  fi
fi

ok "Phase 06 (install) complete — staged at $I ($(ls "$I/bin"/*.dll | wc -l) shared bin DLLs, bin size $(du -sh "$I/bin" | cut -f1))"
