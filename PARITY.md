# PARITY.md — cross-platform release contract

Companion to [`CROSS-PLATFORM-PARITY-PLAN.md`](CROSS-PLATFORM-PARITY-PLAN.md).
This is the single place that records the **target versions**, the **explicit
exceptions**, and the **release checklist**. Anything that differs between the
Windows zip, the Linux AppImage and the macOS DMG must either be fixed or be
listed under *Exceptions* here **and** in `tools/parity/allowlist.json`.

## Target state (one release commit, three platforms)

| Area | Target |
|---|---|
| Natron source | one `RB-2.6` commit on all three; `NatronRenderer --version` prints the same commit/branch |
| Cycles source | one pinned `alejandroua/cycles` commit on all three (merge of `feature/cycles-deep` + `macos-debug` fixes) |
| OFX plugins | 10 bundles: `Misc`, `CImg`, `IO`, `Arena`, `NikKit`, `GridWrap`, `UVGen`, `SharpenZ`, `TimeWarp`, `ZDefocusZ`, from the same pinned commits (`openfx-misc`, `openfx-io`, `openfx-arena`, `nik-kit-natron`, upstream OpenFX for `ofxlab`) |
| PyPlugs | built-in + community `natron-plugins` (pinned commit), identical file list across platforms |
| OCIO configs | full `Natron-v2.4` config set (9 config dirs: `natron`, `aces_*`, `blender*`, `nuke-default`, `spi-*`) on all three |
| Launchers | `Natron`, `NatronRenderer`, `natron-python` present on all three |
| Python | **3.13** on Linux (ASWF image) and macOS (pinned 3.13.18); **Windows exception 3.14.8** — MSYS2 archive PySide6 builds are cp312 (6.8.2–6.10.1) or cp314 (6.10.2–6.11.2), no cp313 build exists, so moving Windows to 3.13 would require rebuilding PySide6/Shiboken6 from source. Same stdlib prune (no `test`, `idlelib`, `tkinter`, `turtledemo`, `ensurepip`, `venv`, `pydoc_data`, `lib2to3`, `Tools`, `__pycache__`); `site-packages` = `PySide6` (8 modules: `QtAsyncio`, `QtConcurrent`, `QtCore`, `QtGui`, `QtNetwork`, `QtOpenGL`, `QtOpenGLWidgets`, `QtWidgets`), `shiboken6`, `qtpy`, `packaging`; no `dist-packages`; optional `OpenImageIO`/`PyOpenColorIO`/`imath`/`openvdb` Python bindings absent on all three (C++ only) |
| Qt / PySide6 | **major 6**, PySide6 matches Qt within a platform. **Exception (P2-A):** conda-forge cannot co-install Qt/PySide6 6.8.3 (ICU 75 / libxml2 2.13) with OIIO 3.1 / OCIO 2.5 / FFmpeg 8 (ICU 78), so macOS uses **6.12.1**; Linux ASWF image **6.8.3**; Windows **6.11.2** (archive has 6.8.x/6.11.x). See `tools/parity/matrix.json` |
| OpenImageIO / OpenColorIO | OIIO **3.1.x** (macOS 3.1.15) / OCIO **2.5.2** (Linux image 2.5) |
| OpenEXR / OpenVDB | OpenEXR **3.4.x** (macOS 3.4.15) / OpenVDB **13.x** (macOS 13.2.0) |
| Embree / OIDN / OpenSubdiv | Embree **4.4.x** (macOS 4.4.1) / OIDN **2.5.x** on macOS (2.5.1), Windows archive 2.3.3 pending exception or rebuild / OpenSubdiv **3.7.x** (macOS 3.7.0) |
| OpenPGL / path guiding | OpenPGL **0.7.0** (Linux changed from v0.7.1), `WITH_CYCLES_PATH_GUIDING=ON` on all three |
| FFmpeg / wgpu-native | FFmpeg **8.x** (Windows + macOS 8.1.2; Linux 8.0.3 patch delta) / **wgpu-native v27.0.4.0** |
| Cycles devices | CPU only on all three (CUDA/OptiX/HIP/oneAPI/Metal OFF) — see Exceptions |
| Verification | `tools/parity/collect-manifest.py` + `compare-manifests.py` green on the three build artifacts; shared headless smoke render passes on all three |

Exact pinned versions live in `tools/parity/matrix.json` once P2-B lands;
`compare-manifests.py` asserts the manifest against the contract.

## Exceptions (OS-inherent or deliberate)

| What | Why | Where tracked |
|---|---|---|
| Binary formats / file suffixes (`.exe`/`.dll` vs ELF/`.so` vs Mach-O/`.dylib`) | OS ABI | ignored by comparator (not a parity key) |
| Layout prefixes (`App/`+`lib/` sitting next to the exe on Windows, `usr/bin/` in the AppImage, `Contents/MacOS/`+`Resources/` in `Natron.app`) | Natron path resolution per OS | `tools/parity/README.md` layout mapping |
| Windows Python **3.14.8** (Linux/macOS 3.13) | MSYS2 archive has no cp313 PySide6/Shiboken6 build (only cp312 6.8.2–6.10.1 and cp314 6.10.2–6.11.2); Python/PySide6 ABI must match per platform | P2-C decision; accepted exception |
| MCP bridge / tooling not bundled on any platform | MCP is a separate side app, not part of Natron (user decision 2026-12-25, P1-D) | omitted from Windows zip, Linux AppImage and macOS DMG |
| macOS ad-hoc signature only (no Developer ID / notarization) | **out of scope** (paid Apple Developer Program) | install note: right-click Open or `xattr -dr com.apple.quarantine /Applications/Natron.app` |
| GPU Cycles (CUDA/OptiX) OFF everywhere | parity state is CPU-only; enabling CUDA is a separate feature decision (Windows needs MSVC/CUDA toolkit) | P4-A |
| arm64 builds, G'MIC, paid signing | out of scope | P4-B |
| Qt plugin/platform details (`platforms/windows` vs `xcb` vs `cocoa`) | OS windowing | not a parity key |

## Release checklist (from `CROSS-PLATFORM-PARITY-PLAN.md` §4)

1. All three artifacts built from the same pushed commit `X`; `NatronRenderer --version` prints `X` on all three.
2. `parity-windows.json`, `parity-linux.json`, `parity-macos.json` collected and compared:
   `python tools/parity/compare-manifests.py --allowlist tools/parity/allowlist.json ...` exits 0 (only allowed exceptions).
3. Smoke render / plugin probe (`tools/parity/smoke-render.py`, P0-F) passes on all three.
4. 6 release assets (AppImage, AppImage.sha256, DMG, DMG.sha256, zip, zip.sha256) in order;
   `automation/upload-release-assets.ps1 -ParityReportJson <report.json>` accepted; no internal artifacts.
5. `Tests` / `Build Installer` / `Build pacman repo` workflows remain disabled; workflows never publish releases.
