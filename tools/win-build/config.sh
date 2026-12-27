# =====================================================================
# win-build — configuration.  EDIT THIS FILE, then run ./build-all.sh
# (run everything in the MSYS2 *MINGW64* shell)
# =====================================================================

# Parent dir holding your Natron checkout + sibling builds (cycles/, openfx-*/, etc.).
# Auto-detected from this file's location: ../../.. = the folder that contains Natron/.
# Advanced: override by exporting NATRON_ROOT before running.
_CFG_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NATRON_ROOT="${NATRON_ROOT:-$(cd "$_CFG_DIR/../../.." && pwd)}"

# Clean, self-contained, relocatable install folder (built fresh from outputs).
INSTALL_DIR="$NATRON_ROOT/Natron-install"

# 1 = build Cycles path tracer + CyclesRender node;  0 = skip Cycles entirely.
WITH_CYCLES=1

# 1 = Cycles can also render on NVIDIA GPUs (CyclesRender Device = GPU (CUDA)); 0 = CPU only (the
# GPU choice then falls back to the CPU with a warning). Needs the CUDA Toolkit (13.x) and Visual
# Studio 2022's C++ tools on the build machine (nvcc uses cl.exe for the GPU kernels only); users
# need nothing but an NVIDIA driver, 580 or newer. Adds ~20 min to the Cycles build, ~35 MB.
WITH_CUDA=0
# GPU kernels: sm_75 GTX 16 / RTX 20, sm_86 RTX 30, sm_89 RTX 40, sm_120 RTX 50; compute_75 = PTX that
# newer cards compile on first use (needs a driver at least as new as the toolkit). CUDA 13 can't
# build sm_50..sm_70 (GTX 900 / 1000, Volta): those cards render on the CPU.
CUDA_ARCHS="sm_75;sm_86;sm_89;sm_120;compute_75"
CUDA_DIR="/c/Program Files/NVIDIA GPU Computing Toolkit/CUDA/v13.4"
VCVARS='C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat'

# 1 = also stage a standalone NatronRenderer.exe;  0 = GUI only.
STAGE_RENDERER=1

# Parallel jobs.  "auto" = nproc.  Natron's moc/autogen phase is capped (see lib.sh).
JOBS="auto"
NATRON_JOBS=""          # leave empty to derive from JOBS (capped at 8 for moc safety)

# ---- Source refs -----------------------------------------------------
# Natron tracks the consolidated dev branch (Tip = Natron-2.7 @ alejandroua/Natron3D-USD).
NATRON_BRANCH="Natron-2.7"
# Dependencies are PINNED to the 2026-05-25 known-good build so the patches apply.
# Fork of Niik-l/cycles. Branch tip carries the deep-EXR output API (deep_output_driver.h
# etc.; = v5.0.0 + deep port 787be0655 + MinGW fixes) and the NODE_DEFINE mutex init-order fix
# (4e576f7e4; see patches/cycles-node-type-mutex.patch for the backport guard).
CYCLES_REPO="https://github.com/alejandroua/cycles.git"
# Pinned commit: feature/cycles-deep + macos-debug fixes (NanoVDB 32.x bufferSize,
# NATRON_DEEP_DEBUG/NATRON_GUIDING_DEBUG reports) + NODE_DEFINE mutex init fix,
# merged with the Natron-2.7 line: MaterialX noise/flake kernel node (MatXProcNode)
# + MinGW M_PI/TBB12/lazy node-type mutex (merge of natron-deep, 2026-12-27).
# Same commit is used by Windows, Linux and macOS (tools/mac-build/config.sh).
CYCLES_REF="b4e2d9e7f73b565feb0a15e4444256b6909f5168"
# openfx-misc: alejandroua fork = upstream 0abd46b + macOS -Wl,-exported_symbols_list
# CMake fix (3ca4afd); used by Windows, Linux and macOS so all three build the same commit.
OPENFX_MISC_REPO="https://github.com/alejandroua/openfx-misc.git"
OPENFX_MISC_REF="3ca4afdfa465bfd7bafcc4158e7e5191b409cb1f"
OPENFX_IO_REF="31ebb488d0b4aec52e92ec94cdc30da277091d30"
# openfx-arena (Arena.ofx: ReadSVG, ReadPSD, ReadKrita, ReadCDR, ReadPDF, Text, Magick
# filters) — master @ 2026-07-16; patched to C++20 for MSYS2 poppler (patches/openfx-arena.patch).
OPENFX_ARENA_REF="49e4d5fc197a637196c1a7decab7f97751b867f6"
# nik-kit-natron (NikKit.ofx: this fork's own OpenFX tools, menu group "Nik Kit"; its pyplugs/
# ship under Plugins/PyPlugs/NikKit). No patch. https://github.com/Niik-l/nik-kit-natron
NIK_KIT_REF="692201dde7e891895044a7ed224ffe6e37c0c66a"
# Upstream ASWF OpenFX, used only to build the OFX Lab plugins in ofxlab/ (GridWrap, UVGen,
# SharpenZ, TimeWarp, ZDefocusZ), which are written against the upstream Support library and
# not against libs/OpenFX. https://github.com/AcademySoftwareFoundation/openfx
OFXLAB_OPENFX_REF="4249fe1b590a7e65caf4b1e4693b6b53220703f5"
# natron-plugins is content only (no patch); pinned so all three platforms ship the
# same community PyPlugs (was b0c499fb6391024f54be9f26ed41b5cf7475d574 tip).
NATRON_PLUGINS_REF="b0c499fb6391024f54be9f26ed41b5cf7475d574"

# ---- Toolchain location ---------------------------------------------
MINGW="/c/msys64/mingw64"
