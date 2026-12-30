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
| Launchers | `Natron`, `NatronRenderer`, `natron-python`, `natron-mcp` (optional MCP stdio shim; built-in MCP server is compiled into `Natron`) present on all three |
| Python | **3.13** on Linux (ASWF image) and macOS (pinned 3.13.18); **Windows exception 3.14.8** — MSYS2 archive PySide6 builds are cp312 (6.8.2–6.10.1) or cp314 (6.10.2–6.11.2), no cp313 build exists, so moving Windows to 3.13 would require rebuilding PySide6/Shiboken6 from source. Same stdlib prune (no `test`, `idlelib`, `tkinter`, `turtledemo`, `ensurepip`, `venv`, `pydoc_data`, `lib2to3`, `Tools`, `__pycache__`); `site-packages` = `PySide6` (8 modules: `QtAsyncio`, `QtConcurrent`, `QtCore`, `QtGui`, `QtNetwork`, `QtOpenGL`, `QtOpenGLWidgets`, `QtWidgets`), `shiboken6`, `qtpy`, `packaging`; no `dist-packages`; optional `OpenImageIO`/`PyOpenColorIO`/`imath`/`openvdb` Python bindings absent on all three (C++ only) |
| Qt / PySide6 | **major 6**, PySide6 matches Qt within a platform. **Exception (P2-A):** conda-forge cannot co-install Qt/PySide6 6.8.3 (ICU 75 / libxml2 2.13) with OIIO 3.1 / OCIO 2.5 / FFmpeg 8 (ICU 78), so macOS uses **6.12.1**; Linux ASWF image **6.8.3**; Windows **6.11.2** (archive has 6.8.x/6.11.x). See `tools/parity/matrix.json` |
| OpenImageIO / OpenColorIO | OIIO **3.1.x** (Windows + macOS 3.1.15, Linux image 3.1) / OCIO **2.5.2** (Linux image 2.5) |
| OpenEXR / OpenVDB | OpenEXR **3.4.x** (Windows 3.4.16, macOS 3.4.15) / OpenVDB **13.0.0** (Windows + macOS pinned, Linux image 13) |
| Embree / OIDN / OpenSubdiv | Embree **4.4.x** (Windows + macOS 4.4.1) / OIDN **2.5.x** on Linux + macOS (2.5.1), **Windows exception 2.3.3** (MSYS2 archive; no 2.5.x build) / OpenSubdiv **3.7.x** (macOS 3.7.0) |
| Alembic | **1.8.12** on all three (macOS + Linux source build, Windows archive) |
| OpenPGL / path guiding | OpenPGL **0.7.0** (Linux changed from v0.7.1), `WITH_CYCLES_PATH_GUIDING=ON` on all three |
| FFmpeg / wgpu-native | FFmpeg **8.x** (Windows + macOS 8.1.2; Linux 8.0.3 patch delta) / **wgpu-native v27.0.4.0** |
| Cycles devices | CPU only on all three (CUDA/OptiX/HIP/oneAPI/Metal OFF) — see Exceptions |
| OpenUSD helper | `usd-core 26.11` wheel + native helper **0.30.0** (`usdhelper_native --version` = `usdhelper_native 0.30.0  usd 26.11`) staged and working on all three: Windows `Natron-install/bin/usdhelper/usdhelper_native.exe`, Linux `usr/bin/usdhelper/usdhelper_native` (AppImage), macOS `Natron.app/Contents/Resources/usdhelper/usdhelper_native`; parity manifest `usd_helper.version` asserted by `matrix.json`, `present`/`pluginfo` required on all three |
| Verification | `tools/parity/collect-manifest.py` + `compare-manifests.py` + `compare-smoke.py` green on the three build artifacts; headless smoke render passes on all three; macOS watcher `parityGate=true` blocks upload on any unexplained diff; DMG contents verified mounted |

Exact pinned versions live in `tools/parity/matrix.json`; `compare-manifests.py`
reads the matrix contract assertions next to the allow-list and asserts the
manifests against them. Live 3-way report for `ff61a371a`
(`automation/logs/parity-ff61a37/`): 40 checks — 33 pass, 7 allowed, 0 DIFF;
smoke render identical on all three; 613 plugin IDs identical.
For the `Natron-2.7` USD merge (2026-12-28) the manifest also records
`usd_helper` (`present`, `pluginfo`, `version`) and the comparator requires the
same helper version on Windows, Linux and macOS (Linux/macOS build via
`tools/usdhelper/native/build-posix.sh`, staged by `tools/linux/package.sh`
and `tools/mac-build/{05-plugins,06-bundle}.sh`).

## Exceptions (OS-inherent or deliberate)

| What | Why | Where tracked |
|---|---|---|
| Binary formats / file suffixes (`.exe`/`.dll` vs ELF/`.so` vs Mach-O/`.dylib`) | OS ABI | ignored by comparator (not a parity key) |
| Layout prefixes (`bin/`+`lib/` sitting next to the exe on Windows, `usr/bin/` in the AppImage, `Contents/MacOS/`+`Resources/` in `Natron.app`) | Natron path resolution per OS | `tools/parity/README.md` layout mapping |
| Windows Python **3.14.8** (Linux 3.13.14 / macOS 3.13.18) | MSYS2 archive has no cp313 PySide6/Shiboken6 build (only cp312 6.8.2–6.10.1 and cp314 6.10.2–6.11.2); Python/PySide6 ABI must match per platform | P2-C decision; accepted exception |
| Qt/PySide6 **6.8.3 Linux / 6.11.2 Windows / 6.12.1 macOS** | conda-forge cannot co-install Qt 6.8.3 (ICU 75) with OIIO 3.1 / OCIO 2.5 / FFmpeg 8 (ICU 78); MSYS2 archive has no cp313 PySide6; ASWF CY2026 image pins 6.8.3 | P2-A/P2-D; accepted exception |
| Windows OIDN **2.3.3** (Linux/macOS 2.5.1) | MSYS2 archive carries 2.3.3; CPU device API used by Cycles is compatible | P2-C; accepted exception |
| `packaging` patch version (Windows 26.3, Linux/macOS 26.4) | Pure-Python package from each platform's package set | allowlist.json |
| `python.stdlib_dirs` | Module list follows Python 3.13 vs 3.14 + OS-specific modules; shared prune list enforced by build scripts, `site_packages`/`pyside6_modules` checked exactly | allowlist.json |
| MCP | Built-in MCP server (all 36 native tools + Preferences page, on by default) is compiled into `Natron`; the optional `natron-mcp` stdio↔HTTP shim is bundled as `bin/natron-mcp.exe`, `usr/bin/natron-mcp`, `Contents/MacOS/natron-mcp`; parity manifest checks its launcher presence | OS-level modal scanning in the shim: Win32 (Windows), Accessibility + CGWindowList (macOS, Accessibility permission needed to dismiss), X11 (Linux; Wayland reports unsupported). P1-D policy superseded by the built-in MCP feature. |
| macOS ad-hoc signature only (no Developer ID / notarization) | **out of scope** (paid Apple Developer Program) | install note: right-click Open or `xattr -dr com.apple.quarantine /Applications/Natron.app` |
| GPU Cycles (CUDA/OptiX) OFF everywhere | parity state is CPU-only; enabling CUDA is a separate feature decision (Windows needs MSVC/CUDA toolkit) | P4-A |
| arm64 builds, G'MIC, paid signing | out of scope | P4-B |
| Qt plugin/platform details (`platforms/windows` vs `xcb` vs `cocoa`) | OS windowing | not a parity key |
| OpenUSD helper runtime supply (`python314.dll`+`usd_ms.dll` on Windows vs `libusd_ms*.so`/`.dylib` + `libpython3.13` on POSIX) | wheel contents / OS ABI; the helper version, `pluginfo` presence and staged layout are identical | `usd_helper.{present,pluginfo,version}` compared; `matrix.json` asserts the version |

## Release checklist (from `CROSS-PLATFORM-PARITY-PLAN.md` §4)

1. All three artifacts built from the same pushed commit `X`; `NatronRenderer --version` prints `X` on all three.
2. `parity-windows.json`, `parity-linux.json`, `parity-macos.json` collected and compared:
   `python tools/parity/compare-manifests.py --allowlist tools/parity/allowlist.json ...` exits 0 (only allowed exceptions).
3. Smoke render / plugin probe (`tools/parity/smoke-render.py`, P0-F) passes on all three.
4. 6 release assets (AppImage, AppImage.sha256, DMG, DMG.sha256, zip, zip.sha256) in order;
   `automation/upload-release-assets.ps1 -ParityReportJson <report.json>` accepted; no internal artifacts.
5. `Tests` / `Build Installer` / `Build pacman repo` workflows remain disabled; workflows never publish releases.
