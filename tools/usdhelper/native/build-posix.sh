#!/usr/bin/env bash
# Build the OpenUSD neutral-archive native helper on Linux or macOS.
#
# The helper is the same usdhelper_native.cpp used on Windows; it links against
# the OpenUSD shared library bundled in the PyPI usd-core wheel and the Python
# shared library (libusd_ms has unresolved Python symbols; the helper supplies
# them by linking libpython, exactly like the Windows build links python314.dll
# through usd_ms.dll).  Output is staged in build/stage-posix/:
#
#   usdhelper_native              the helper (rpath: $ORIGIN / @loader_path)
#   libusd_ms-*.so|libusd_ms.dylib, libtbb*.so|dylib, libpython3.*  runtime libs
#   pluginfo/                     pxr plugin registry (PXR_PLUGINPATH_NAME)
#
# Usage: tools/usdhelper/native/build-posix.sh
# Env:   USDHELPER_WHEEL   explicit usd-core wheel path
#        USDHELPER_PYTHON  Python interpreter whose shared library to link
#                          (default python3.13, else python3)
#        OPENUSD_SRC / TBB_INCLUDE  reuse header checkouts
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
natron="$(cd "$here/../../.." && pwd)"
workspace="$(cd "$natron/.." && pwd)"
deps="$here/.deps"
build="$here/build"
include="$build/include"
stage="$build/stage-posix"

os="$(uname -s)"
case "$os" in
  Linux)  platform=linux ;;
  Darwin) platform=macos ;;
  *) echo "build-posix.sh: unsupported OS $os" >&2; exit 2 ;;
esac

# ---- usd-core wheel --------------------------------------------------------
# Pinned wheel (same usd-core 26.11 release as Windows). vendor/ is gitignored;
# download it on demand (CI / fresh macOS checkout) unless USDHELPER_WHEEL is set.
if [ "$platform" = linux ]; then
  wheelName=usd_core-26.11-cp313-none-manylinux_2_27_x86_64.manylinux_2_28_x86_64.whl
  wheelUrl=https://files.pythonhosted.org/packages/49/d0/aade15c70521eb0e87b9e8b0ffbe2024633b37f7243d1b98482fc9fb6ec6/usd_core-26.11-cp313-none-manylinux_2_27_x86_64.manylinux_2_28_x86_64.whl
  wheelSha=da42ec136033a69975655b44c65c75c6a494ddc8f1e6a52d57cb7cd2dc4603a8
else
  wheelName=usd_core-26.11-cp313-none-macosx_10_15_universal2.whl
  wheelUrl=https://files.pythonhosted.org/packages/db/fe/51beb2e4b814abaac00f7e8998c2df7b2114df391c3b7c46679a4bf129e2/usd_core-26.11-cp313-none-macosx_10_15_universal2.whl
  wheelSha=e0eb21b39464f3bb4fed1393072fea3f19cf6ff5b2844f49832c6f075e5b1e2f
fi
wheel="${USDHELPER_WHEEL:-$here/../vendor/$wheelName}"
if [ ! -f "$wheel" ]; then
  echo "== downloading $wheelName"
  mkdir -p "$here/../vendor"
  curl -fsSL -o "$wheel" "$wheelUrl"
fi
if [ -z "${USDHELPER_WHEEL:-}" ]; then
  if command -v sha256sum >/dev/null 2>&1; then gotSha="$(sha256sum "$wheel" | cut -d' ' -f1)"
  else gotSha="$(shasum -a 256 "$wheel" | cut -d' ' -f1)"; fi
  if [ "$gotSha" != "$wheelSha" ]; then
    echo "build-posix.sh: $wheelName sha256 mismatch: $gotSha" >&2; exit 2
  fi
fi
if [ ! -f "$wheel" ]; then
  echo "build-posix.sh: usd-core wheel not found (set USDHELPER_WHEEL)" >&2
  exit 2
fi
echo "== usd-core wheel: $wheel"

# ---- OpenUSD headers -------------------------------------------------------
OpenUsdSrc="${OPENUSD_SRC:-$deps/OpenUSD}"
if [ ! -f "$OpenUsdSrc/pxr/usd/usd/stage.h" ]; then
  echo "== cloning OpenUSD v26.11.1 headers (sparse pxr)"
  rm -rf "$OpenUsdSrc"
  git clone --depth 1 --branch v26.11.1 --filter=blob:none --sparse \
    https://github.com/PixarAnimationStudios/OpenUSD.git "$OpenUsdSrc"
  git -C "$OpenUsdSrc" config core.longpaths true
  git -C "$OpenUsdSrc" sparse-checkout set pxr
fi

# ---- oneTBB headers --------------------------------------------------------
TbbInclude="${TBB_INCLUDE:-}"
if [ -z "$TbbInclude" ]; then
  tbbRoot="$deps/oneTBB"
  if [ ! -f "$tbbRoot/include/tbb/concurrent_queue.h" ]; then
    echo "== downloading oneTBB v2021.12.0 headers"
    mkdir -p "$deps"
    zip="$deps/oneTBB.zip"
    [ -f "$zip" ] || curl -fsSL -o "$zip" "https://github.com/oneapi-src/oneTBB/archive/refs/tags/v2021.12.0.zip"
    extract="$deps/oneTBB_extract"
    rm -rf "$extract"; mkdir -p "$extract"
    unzip -oq "$zip" -d "$extract"
    src="$(find "$extract" -mindepth 1 -maxdepth 1 -type d | head -1)"
    rm -rf "$tbbRoot"; mv "$src" "$tbbRoot"; rm -rf "$extract"
  fi
  TbbInclude="$tbbRoot/include"
fi

# ---- extract wheel ---------------------------------------------------------
wheelDir="$deps/wheel-$platform"
if [ -d "$wheelDir" ]; then rm -rf "$wheelDir"; fi
mkdir -p "$wheelDir"
unzip -oq "$wheel" -d "$wheelDir"
if [ "$platform" = linux ]; then
  usdLib="$(ls "$wheelDir"/usd_core.libs/libusd_ms*.so | head -1)"
  tbbLib="$(ls "$wheelDir"/usd_core.libs/libtbb*.so* | head -1)"
  pluginfo="$wheelDir/pxr/pluginfo"
else
  usdLib="$wheelDir/pxr/.dylibs/libusd_ms.dylib"
  tbbLib="$(ls "$wheelDir"/pxr/.dylibs/libtbb*.dylib | head -1)"
  pluginfo="$wheelDir/pxr/pluginfo"
fi
[ -f "$usdLib" ] || { echo "build-posix.sh: libusd_ms not found in wheel" >&2; exit 2; }
[ -f "$tbbLib" ] || { echo "build-posix.sh: tbb lib not found in wheel" >&2; exit 2; }
echo "== libusd_ms: $usdLib"
echo "== tbb: $(basename "$tbbLib")"

# ---- generated headers -----------------------------------------------------
mkdir -p "$include/pxr/base/work" "$build"
python3 - "$OpenUsdSrc" "$include" <<'PY'
import sys, pathlib
src, dst = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
pxr = (src / "pxr" / "pxr.h.in").read_text()
for k, v in {
    "@PXR_MAJOR_VERSION@": "0", "@PXR_MINOR_VERSION@": "26", "@PXR_PATCH_VERSION@": "11",
    "@PXR_VERSION@": "2611", "@PXR_USE_NAMESPACES@": "1",
    "@PXR_EXTERNAL_NAMESPACE@": "pxr", "@PXR_INTERNAL_NAMESPACE@": "pxrInternal_v0_26_11",
    "@PXR_PYTHON_SUPPORT_ENABLED@": "0", "@PXR_PREFER_SAFETY_OVER_SPEED@": "0",
    "@PXR_ARCH_PREFER_TSC_TIMING@": "0", "@PXR_ARCH_SUPPORT_MALLOC_HOOKS@": "0",
}.items():
    pxr = pxr.replace(k, v)
(dst / "pxr" / "pxr.h").write_text(pxr)
impl = (src / "pxr" / "base" / "work" / "impl.h.in").read_text()
impl = impl.replace("@PXR_WORK_IMPL_HEADER@", '"pxr/base/work/workTBB/impl.h"')
(dst / "pxr" / "base" / "work" / "impl.h").write_text(impl)
PY

# ---- Python shared library -------------------------------------------------
pyExe="${USDHELPER_PYTHON:-$(command -v python3.13 || command -v python3)}"
pyInfo="$("$pyExe" - <<'PY'
import sys, sysconfig
print(sysconfig.get_config_var("LIBDIR") or "")
print(sysconfig.get_config_var("LDLIBRARY") or "")
print("%d.%d" % sys.version_info[:2])
PY
)"
pyLibDir="$(printf '%s\n' "$pyInfo" | sed -n 1p)"
pyLibName="$(printf '%s\n' "$pyInfo" | sed -n 2p)"
pyVer="$(printf '%s\n' "$pyInfo" | sed -n 3p)"
pyLib="$pyLibDir/$pyLibName"
if [ ! -f "$pyLib" ]; then
  # Fedora ships the versioned file without the .so development symlink.
  pyLib="$(ls "$pyLibDir"/libpython"$pyVer".so* "$pyLibDir"/libpython"$pyVer".dylib 2>/dev/null | head -1 || true)"
fi
if [ -z "$pyLib" ] || [ ! -f "$pyLib" ]; then
  echo "build-posix.sh: libpython for $pyExe not found (need Python 3.13; set USDHELPER_PYTHON)" >&2
  exit 2
fi
# Resolve development symlinks (libpython3.13.so -> libpython3.13.so.1.0):
# the helper's DT_NEEDED carries the SONAME, so stage/copy the real file name.
pyLib="$(readlink -f "$pyLib" 2>/dev/null || echo "$pyLib")"
echo "== python $pyVer: $pyLib"

# ---- compile ---------------------------------------------------------------
cxx="${CXX:-$( [ "$platform" = macos ] && echo clang++ || echo g++ )}"
common=(-std=c++17 -O2 -fPIC
  -I "$include" -I "$OpenUsdSrc" -I "$TbbInclude" -I "$natron/libs/nlohmann_json")
out="$build/usdhelper_native"
echo "== compiling with $cxx"
if [ "$platform" = linux ]; then
  "$cxx" "${common[@]}" "$here/usdhelper_native.cpp" \
    "$usdLib" "$tbbLib" "$pyLib" \
    -Wl,-rpath,'$ORIGIN' -lpthread -ldl -o "$out"
else
  "$cxx" "${common[@]}" "$here/usdhelper_native.cpp" \
    "$usdLib" "$tbbLib" "$pyLib" \
    -Wl,-rpath,@loader_path -o "$out"
fi

# ---- stage runtime ---------------------------------------------------------
rm -rf "$stage"; mkdir -p "$stage"
cp "$out" "$stage/usdhelper_native"
cp "$usdLib" "$stage/"
cp "$tbbLib" "$stage/"
cp "$pyLib" "$stage/"
cp -a "$pluginfo" "$stage/pluginfo"
if [ "$platform" = macos ]; then
  # The usd-core wheel's dylibs carry absolute install names
  # (/DLC/pxr/.dylibs/...) that only exist on the wheel builder. Re-point the
  # helper and the dylib ids at @rpath + @loader_path so stage-posix is
  # relocatable (the presence of libusd_ms/libtbb next to the helper and the
  # app's nested code signing finish the job).
  usdName="$(basename "$usdLib")"; tbbName="$(basename "$tbbLib")"; pyName="$(basename "$pyLib")"
  usdId="$(otool -D "$usdLib" | sed -n 2p)"; tbbId="$(otool -D "$tbbLib" | sed -n 2p)"
  install_name_tool -id "@rpath/$usdName" "$stage/$usdName"
  install_name_tool -id "@rpath/$tbbName" "$stage/$tbbName"
  install_name_tool -id "@rpath/$pyName" "$stage/$pyName"
  install_name_tool -change "$usdId" "@rpath/$usdName" "$stage/usdhelper_native"
  install_name_tool -change "$tbbId" "@rpath/$tbbName" "$stage/usdhelper_native"
  install_name_tool -add_rpath "@loader_path" "$stage/usdhelper_native" 2>/dev/null || true
else
  # The wheel's libusd_ms has RUNPATH $ORIGIN/lib; mirror libtbb there so a
  # plain `ldd` on libusd_ms (AppImage distro test) resolves without the
  # helper's own $ORIGIN lookup.
  mkdir -p "$stage/lib"
  cp "$tbbLib" "$stage/lib/"
fi
echo "== staged in $stage"
ls -la "$stage"
