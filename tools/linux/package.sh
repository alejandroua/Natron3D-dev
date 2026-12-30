#!/usr/bin/env bash
# Assemble the Linux install tree from a CI build, strip it, and write the
# tarballs. Layout mirrors tools/win-build/06-install.sh; Natron resolves its
# bundled plugins as <exe dir>/../Plugins/{OFX/Natron,PyPlugs}.
#
# Usage: package.sh <workspace> <name-suffix>
#   <workspace> holds natron/build, openfx-misc/build, openfx-io/build and
#   natron-plugins/.
# Produces:
#   <workspace>/dist/Natron                          stripped install tree
#   <workspace>/Natron-<suffix>.tar.gz               that tree
#   <workspace>/Natron-<suffix>-debug-symbols.tar.gz the stripped debug info
set -euo pipefail

[ $# -eq 2 ] || { echo "Usage: $0 <workspace> <name-suffix>"; exit 2; }
R="$(readlink -f "$1")"
V="$2"
B="$R/natron/build"; D="$R/dist/Natron"; G="$R/dist/debug"
cd "$R"

rm -rf "$R/dist"
mkdir -p "$D/bin" "$D/Plugins/OFX/Natron" "$D/Plugins/PyPlugs" "$D/Resources" "$G"
cp "$B/App/Natron" "$B/Renderer/NatronRenderer" "$B/PythonBin/natron-python" "$D/bin/"
if [ -x "$B/App/natron-mcp" ]; then
    cp "$B/App/natron-mcp" "$D/bin/"
else
    echo "::warning::natron-mcp stdio shim not built ($B/App/natron-mcp missing)"
fi

for p in Misc CImg IO Arena NikKit; do
    src=$(find openfx-misc/build openfx-io/build openfx-arena/build nik-kit-natron/build -name "$p.ofx" -type f | head -1)
    [ -n "$src" ] || { echo "::error::$p.ofx not found for packaging"; exit 1; }
    d="$D/Plugins/OFX/Natron/$p.ofx.bundle/Contents/Linux-x86-64"
    mkdir -p "$d"; cp "$src" "$d/"
done

for p in GridWrap UVGen SharpenZ TimeWarp ZDefocusZ; do
    [ -f "ofxlab-build/$p.ofx" ] || { echo "::error::$p.ofx not found for packaging"; exit 1; }
    d="$D/Plugins/OFX/Natron/$p.ofx.bundle/Contents/Linux-x86-64"
    mkdir -p "$d"; cp "ofxlab-build/$p.ofx" "$d/"
done

# Arena.ofx's ImageMagick (built into /usr/local for the portable build) reads
# its config (delegates, colors, policy) from etc/ImageMagick-7; ship it like
# the Windows package does. AppRun points MAGICK_CONFIGURE_PATH at it.
for e in /usr/local/etc/ImageMagick-7 /etc/ImageMagick-7; do
    if [ -d "$e" ]; then mkdir -p "$D/etc"; cp -r "$e" "$D/etc/"; break; fi
done

cp -r "$B/Plugins/PyPlugs/." "$D/Plugins/PyPlugs/"
cp -r natron-plugins/. "$D/Plugins/PyPlugs/"
rm -rf "$D/Plugins/PyPlugs/.git" "$D/Plugins/PyPlugs/.github"
# nik-kit-natron's PyPlugs (menu group "Nik Kit") in their own folder
if ls nik-kit-natron/pyplugs/*/ >/dev/null 2>&1; then
    mkdir -p "$D/Plugins/PyPlugs/NikKit"
    cp -r nik-kit-natron/pyplugs/*/ "$D/Plugins/PyPlugs/NikKit/"
fi

# Licences: Natron's GPL + the vendored MIT libraries ReadGeo links (cgltf, ufbx).
# MIT requires the licence text to accompany binary distributions.
mkdir -p "$D/Licenses"
cp natron/LICENSE.txt "$D/Licenses/Natron-LICENSE.txt"
cp natron/libs/cgltf/LICENSE "$D/Licenses/cgltf-LICENSE.txt"
cp natron/libs/ufbx/LICENSE "$D/Licenses/ufbx-LICENSE.txt"

curl -fsSL https://github.com/NatronGitHub/OpenColorIO-Configs/archive/Natron-v2.4.tar.gz \
    | tar -xz -C "$D/Resources"
mv "$D/Resources/OpenColorIO-Configs-Natron-v2.4" "$D/Resources/OpenColorIO-Configs"

# OpenUSD native helper (tools/usdhelper/native/build-posix.sh stages the
# binary + wheel libs + pluginfo; ReadGeo discovers it at <exe dir>/usdhelper).
USDHELPER_STAGE="$R/natron/tools/usdhelper/native/build/stage-posix"
if [ ! -x "$USDHELPER_STAGE/usdhelper_native" ]; then
    echo "::error::OpenUSD helper not built - run tools/usdhelper/native/build-posix.sh first"
    exit 1
fi
mkdir -p "$D/bin/usdhelper"
cp -a "$USDHELPER_STAGE/." "$D/bin/usdhelper/"
usdver="$(cd "$D/bin/usdhelper" && ARCH_AVOID_JIT=1 PXR_PLUGINPATH_NAME="$PWD/pluginfo" ./usdhelper_native --version 2>/dev/null || true)"
case "$usdver" in
    usdhelper_native*) echo "  OpenUSD helper: $usdver" ;;
    *) echo "::error::OpenUSD helper --version failed in staged tree: $usdver"; exit 1 ;;
esac

# Strip every binary; keep its debug info in a separate .debug file linked
# back by name (gdb finds it when placed next to the binary). The USD helper's
# wheel libs are pre-stripped and keep their own rpaths; leave them intact.
while IFS= read -r f; do
    n=$(basename "$f")
    objcopy --only-keep-debug "$f" "$G/$n.debug"
    strip --strip-debug --strip-unneeded "$f"
    objcopy --add-gnu-debuglink="$G/$n.debug" "$f"
done < <(find "$D/bin" "$D/Plugins/OFX" -type f \( -path '*/bin/*' -o -name '*.ofx' \) -not -path "$D/bin/usdhelper/*")
du -sh "$D" "$G"

tar -C "$R/dist" -czf "$R/Natron-$V.tar.gz" Natron
tar -C "$R/dist" -czf "$R/Natron-$V-debug-symbols.tar.gz" debug
ls -la "$R"/Natron-"$V"*.tar.gz
