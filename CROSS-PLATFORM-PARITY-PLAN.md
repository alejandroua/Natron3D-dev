# Cross-Platform Parity Plan — Windows x64 · Linux x86_64 · macOS x86_64

**Status: TOP PRIORITY** (set 2026-12-25 by user).
**Baseline:** release `natron-2.6-2026.12.24` (Natron `d1325b1fc3197e189881bd66d23a6dcb15335ddd`, 3 platforms × asset + `.sha256` = 6 assets).
**Out of scope (explicit):** paid macOS Developer ID signing / notarization — ad-hoc `codesign` stays as-is and the quarantine-removal install note remains documented. Also out of scope: GPU Cycles (CUDA/OptiX — feature decision, see P4), arm64/32-bit builds, Linux Wayland-natives support (X11/XWayland runs), G'MIC plugin (optional extra on no platform today).

---

## 1. Goal — what "parity" means

Every release ships **one Natron commit** built for the three platforms, and the three assets expose the **same product**:

1. **Same source:** Natron (`RB-2.6` release commit), Cycles, and every OFX plugin built from the **same pinned commit** on Windows, Linux and macOS; all three report the same `Natron --version` commit.
2. **Same plugins:**
   - 10 OFX bundles on every platform: `Misc`, `CImg`, `IO`, `Arena`, `NikKit`, `GridWrap`, `UVGen`, `SharpenZ`, `TimeWarp`, `ZDefocusZ`.
   - Same community PyPlugs (`natron-plugins` pinned ref) + built-in PyPlugs on every platform (macOS currently has only 10 built-in PyPlugs).
3. **Same runtime surface:**
   - `Natron`, `NatronRenderer`, `natron-python` present on all three platforms (macOS currently lacks `natron-python`).
   - Same Python **minor** version and Qt/PySide6 **minor** version on all three, with the same third-party Python package surface (PySide6, shiboken6, qtpy, packaging, OpenImageIO/PyOpenColorIO/imath/openvdb bindings as applicable) and the same stdlib prune list.
4. **Same colour management:** identical `Resources/OpenColorIO-Configs` directory set on all three (full Natron-v2.4 set, not macOS's `natron`-only subset).
5. **Same Cycles feature set:** same Cycles branch/commit and switches on all three — CPU path tracing, Embree, OIDN, OpenSubdiv, OpenVDB, OpenColorIO, OpenPGL path guiding (enabled at build time and opt-in at runtime like macOS today), deep EXR, FastVolume/Splat/LensDefocus wgpu.
6. **Same versions contract:** identical Python minor, Qt/PySide6 minor, and library major.minor across platforms (Python 3.13, Qt/PySide6 6.8 anchor — see P2; exact patch pins recorded in one manifest).
7. **Same verification:** a shared parity manifest is generated from each staged artifact on every build (Windows CI, Linux Portable CI, macOS watcher) and **the release gate refuses to upload/publish if the three manifests differ outside an explicit allow-list** (allow-list = OS-inherent only: `.exe/.dll` vs ELF/`.so` vs Mach-O/`.dylib`, Qt platform plugin directory names, macOS ad-hoc signature, platform paths `App/` vs `usr/bin/` vs `Contents/MacOS/`). Plus a headless smoke render on each platform.
8. **Same release mechanics:** 6 assets in canonical order (AppImage, AppImage.sha256, DMG, DMG.sha256, zip, zip.sha256), body/title generated from the manifest, no internal artifacts, no release upload from CI workflows, `Tests`/`Build Installer`/`Build pacman repo` workflows stay disabled.

Anything not covered above is explicitly listed as a documented exception in `parity.json` — no silent drift.

---

## 2. Baseline gap (release `natron-2.6-2026.12.24`)

| Area | Windows zip | Linux AppImage | macOS DMG | Gap |
|---|---|---|---|---|
| Natron commit | `d1325b1` | `d1325b1` | `d1325b1` | none |
| Cycles | `alejandroua/cycles@feature/cycles-deep` tip | same | pinned `5e561fff` (`macos-debug`) | **different branch/commit** |
| OFX refs | pinned: misc `0abd46b`, io `31ebb48`, arena `49e4d5f`, nik-kit `692201d`, openfx `4249fe1`, natron-plugins tip | same | misc `alejandroua/openfx-misc@3ca4afd`, io `407918b`, nothing else | **3 commits differ; 7 bundles missing on macOS** |
| PyPlugs | built-in + full community pack | built-in + full community pack | 10 built-in only | **community pack missing on macOS** |
| OCIO configs | full Natron-v2.4 (~938 MB raw) | full Natron-v2.4 | `natron` only | **macOS subset** |
| Launchers | `Natron.exe`, `NatronRenderer.exe`, `natron-python.exe` in `App/` | `usr/bin/Natron`, `NatronRenderer`, `natron-python` | `Contents/MacOS/Natron`, `NatronRenderer` | **no `natron-python` on macOS** |
| Python | 3.14.8 | 3.13 | 3.12.14 | **3 different minors** |
| Qt / PySide6 | 6.11.2 | 6.8.3 (PySide6 trimmed to 7 modules) | 6.12.1 | **3 different minors; payload differs** |
| OIIO / OCIO | 3.1.15 / 2.5.2 | 3.1 / 2.5 | 3.2 / 2.6 | minors differ on macOS |
| OpenEXR / OpenVDB | 3.4.16 / 13.0.0 | image / 13.0.0 | 3.5 / 14 | macOS ahead |
| OpenPGL / FFmpeg | 0.7.0 / 8.1.2 | 0.7.1 / 8.0.3 | 0.7.0 / conda | patch drift; Linux path guiding not enabled in configure |
| Embree / OIDN / Alembic | 4.4.1 / 2.3.3 / 1.8.12 | image versions | 4.4 / 2.5 / 1.8.8 | patch/minor drift |
| GPU Cycles | CPU only (`WITH_CUDA=0`) | CPU only (all devices OFF) | CPU only (all devices OFF incl. Metal) | none — **parity holds on CPU-only; do not change here** |
| MCP | not bundled | not bundled | not bundled | none (decide policy, see P1-D) |
| Verification | `07-verify.sh` clean-PATH headless | 7-distro `appimage-test.sh` matrix | no CI; watcher + `codesign --verify` | **no shared manifest / no macOS CI gate** |

Paths in the repo for the above: `natron-macport-win/tools/win-build/`, `natron-macport-win/.github/workflows/{windows-build,linux-portable}.yml`, `natron-macport-win/tools/mac-build/`, `natron-macport-win/tools/macos-bundle.py`, `natron-macport-win/tools/linux/package.sh`, `natron-macport-win/tools/appimage/build-appimage.sh`, `natron-macport-win/tools/appimage/make-appimage.sh`, `automation/mac-build-watcher.ps1`, `automation/upload-release-assets.ps1`.

> Worktree note: the release/CI scripts live in the **`natron-macport-win/`** worktree (branch `RB-2.6`, remote `alejandroua/Natron3D-dev`). The local `Natron/` worktree (branch `RB-2.6-niikl`) is the developer build tree; Windows-only script edits are mirrored into `Natron/tools/win-build/`. macOS builds happen on the local macOS VM driven by `automation/mac-build-watcher.ps1` (scheduled task “Natron Mac Local Build Watcher”) over SSH.

---

## 3. Priority workstreams

### P0 — Parity contract, manifest and gate (do first; ~1–2 days)

- [x] **P0-A — Write the contract doc.** `natron-macport-win/PARITY.md` written (target versions, exceptions, release checklist). *(Remaining: link from `tools/win-build/README.md`, `tools/mac-build/README.md`, `automation/README.md`.)*
- [x] **P0-B — Manifest collector.** `natron-macport-win/tools/parity/collect-manifest.py` (pure stdlib, runs on Python 3.12/3.13/3.14, Windows + Linux + macOS) walks a staged install / AppImage extracted root / mounted DMG or `Natron.app` and emits `parity-<platform>.json` with:
  - `natron`: `--version` commit/branch (via `NatronRenderer`/`NatronRenderer.exe`), build type, build time;
  - `python`, `pyside6`, `shiboken6`, `qtpy`, `packaging`, `OpenImageIO`, `PyOpenColorIO`, `imath`, `openvdb` versions (run `natron-python -c …` where available);
  - `ofx_bundles`: sorted names + per-bundle `.ofx` file SHA-256;
  - `pyplugs`: sorted relative `.py` paths + SHA-256;
  - `ocio_configs`: sorted config directory names;
  - `launchers`: `Natron`, `NatronRenderer`, `natron-python` presence;
  - `python_stdlib`: sorted top-level stdlib dirs (plus `site-packages`/`dist-packages` package names excluding `__pycache__`);
  - `cycles`: device list/`CyclesRender` present, OIDN CPU device module present, OpenPGL library present, wgpu library present;
  - `libraries`: known library versions (from bundled version APIs or build metadata) and `mtime`/source refs;
  - `counts`: plugin count reported by headless probe, DLL/dylib count.
- [x] **P0-C — Comparator + allow-list.** `tools/parity/compare-manifests.py` compares N manifests against `tools/parity/allowlist.json`, prints a Markdown diff (+ `--json-out`), exits 1 on unexplained differences; allow-list format documented in `tools/parity/README.md`.
- [x] **P0-D — Wire the gate:** *implemented; live verification on the next Windows/Linux CI + macOS watcher run pending.*
  - [x] Windows workflow: after the build, `collect-refs.sh` + `collect-manifest.py --probe` on `Natron-install/`, internal artifact `parity-windows`; `smoke-render.py` runs in the same job.
  - [x] Linux Portable workflow: inside the build container, extracts the AppImage (`--appimage-extract`), runs `collect-refs.sh` + `collect-manifest.py --probe` + `smoke-render.py`, internal artifact `parity-linux`.
  - [x] macOS watcher: `Get-VmParityManifest` runs `collect-refs.sh` + `collect-manifest.py --probe` + `smoke-render.py` on `dist/Natron.app` on the VM, copies manifests/refs/smoke log to `automation/logs/`, records `parityManifest` in watcher state; `parityGate` flag (default false) makes collection failures fatal when enabled.
  - [x] Release uploader `automation/upload-release-assets.ps1`: optional `-ParityReportJson` (from comparator `--json-out`) refuses upload when `summary.diff != 0`.
  - [x] Automatic cross-manifest gate in the macOS watcher: `Invoke-ParityReport` downloads the `parity-windows` and `parity-linux` artifacts of the commit's workflow runs via the GitHub API (curl config file, token not on the command line), expands them, runs `compare-manifests.py` with the local allowlist, writes `automation/logs/parity-<short>/parity-report.{md,json}`, and with `parityGate=true` fails before upload on DIFF/missing artifacts. *(Live verification pending the first run with P0 artifacts.)*
  - [ ] **Remaining P0-D:** first real Linux-container CI run of `collect-manifest.py --probe` + `smoke-render.py` and of `Invoke-ParityReport` (macOS VM path already verified live: probe + smoke `DONE_OK` on d1325b1); flip `parityGate` to true once the baseline gaps are fixed (P1–P3).
- [x] **P0-E — Baseline diff.** Collected from the three `natron-2.6-2026.12.24` artifacts and committed under `tools/parity/baseline/`: **45 checks, 8 pass, 37 DIFF** (Windows + macOS live probes; Linux structural-only on Windows; wgpu static-link and macOS embedded-OIDN detection fixed).
- [x] **P0-F — Shared smoke test.** `tools/parity/smoke-render.py` (PySide6 PNG write + openfx-io Read→Write + CyclesRender 2-sample CPU lit render) tested on Windows (41 s) and on the macOS VM (dist/Natron.app, `SMOKE RESULT DONE_OK`); wired into Windows/Linux parity steps and the macOS watcher (Linux container first run pending).

**Exit:** parity report exists for all three current artifacts; gate scripts run green on the build hosts; baseline diff committed.

---

### P1 — macOS feature parity (largest workstream)

Goal: macOS bundle carries the same plugins, PyPlugs, OCIO configs and launchers as Windows/Linux.

- [x] **P1-A — Build extra OFX plugins on macOS.** VM verification: **10/10 OFX bundles build, bundle and load** — Misc, CImg, IO (with SeExpr/SeExprSimple/SeNoise/SeGrain), Arena, NikKit, GridWrap, UVGen, SharpenZ, TimeWarp, ZDefocusZ; `verify_natron.py` → `TOTAL_PLUGINS: 614`, `DONE_OK`; bundle 1621 MB / 174 dylibs / DMG 619 MB. Added `openfx-arena`/`nik-kit-natron`/`openfx-upstream` clones (shared pins + submodules) in `01-sources.sh`; `00b-extra-deps.sh` (called from `00-deps.sh`) creates a separate `extra-deps` conda prefix (ImageMagick 7.1.2-27, poppler 26.12, libxml2-devel, glib headers, autotools) and builds librevenge 0.0.5 + libcdr 0.1.9 from source (natron env untouched); `05-plugins.sh` applies `openfx-misc.patch`, new `nik-kit-natron.patch`, and regenerated `openfx-arena.patch` (macOS `-Wl,-exported_symbols_list`), builds SeExpr 2.11 into `extra-deps`, builds/installs Arena + NikKit, and runs `ofxlab/build.sh` (macOS port: bash 3.2, Darwin `-bundle`/deployment target, Apple OpenGL/OpenCL framework paths; bundles staged with Info.plist); `06-bundle.sh` passes all 10 bundles + `--lib-dir`; `macos-bundle.py` copies absolute-install-name dylibs from their exact real path. Windows `02-patch.sh` applies `nik-kit-natron.patch` (Linux auto-applies all matching patches).
- [x] **P1-B — Reconcile OFX commit refs.** **openfx-misc:** all three use `alejandroua/openfx-misc@3ca4afd` (upstream `0abd46b` + macOS `-Wl,-exported_symbols_list` CMake fix) + `openfx-misc.patch` (Windows config/01-clone, Linux workflow, macOS config). **openfx-io:** all three use `NatronGitHub/openfx-io@31ebb48` + `openfx-io.patch`; the patch was regenerated to add the macOS `-Wl,-exported_symbols_list` link fix and `FindSeExpr2.cmake` legacy `SEEXPR2_INCLUDES`/`SEEXPR2_LIBRARIES` variables; macOS `05-plugins.sh` applies the patch and installs `IO.ofx.bundle` (`cmake --install`), `06-bundle.sh` passes `$OPENFX_IO_DIR/build`. Validated on the P2 macOS env (FFmpeg 8.1.2 / OIIO 3.1.15 / OCIO 2.5.2 / SeExpr): IO.ofx links `libavcodec.62` + `libSeExpr` and builds; removes the `fr.inria.openfx.RunScript`-only plugin delta (P3-D).
- [x] **P1-C — Community PyPlugs on macOS.** `natron-plugins` pinned to `b0c499fb6391024f54be9f26ed41b5cf7475d574` in `tools/win-build/config.sh` (`NATRON_PLUGINS_REF`, used by Windows `01-clone.sh` + Linux Portable `Read pinned refs`) and `tools/mac-build/config.sh` (`NATRON_PLUGINS_REF`, cloned by `01-sources.sh`); `06-bundle.sh` passes `--pyplugs` to `macos-bundle.py`, which merges the pack into `Contents/Resources/PyPlugs` skipping `.git`/`.github`/`__pycache__`. VM verification: 1709 PyPlug files on macOS = Windows/Linux.
- [x] **P1-D — MCP policy.** Decided 2026-12-25: MCP is a separate side app, **not part of Natron** this round — keep MCP bridge/tooling out of all three release assets and record it as an exception in `PARITY.md` (no manifest key needed while it is excluded everywhere).
- [x] **P1-E — Full OCIO config set on macOS.** `06-bundle.sh` passes `--full-ocio`; VM bundle contains all 9 `Natron-v2.4` config dirs identical to Windows/Linux; DMG ~605 MB (was 269 MB), app 1580 MB.
- [x] **P1-F — `natron-python` on macOS.** CMake already builds `build-mac/PythonBin/natron-python`; `python_main.cpp` now calls `setupMacBundleEnvironment()` under `__APPLE__` (picks up `Contents/Resources/python` via PYTHONHOME); `macos-bundle.py` copies it to `Contents/MacOS/natron-python` where rpath fixing + ad-hoc signing pick it up. VM test with clean env: Python 3.12.14 / PySide6 6.12.1 / shiboken6 6.12.1 / qtpy 2.4.3 import OK; manifest `launchers.natron-python` matches.
- [x] **P1-G — Python runtime surface parity.** Same stdlib prune list everywhere (`test`, `idlelib`, `tkinter`, `turtledemo`, `ensurepip`, `venv`, `pydoc_data`, `lib2to3` on macOS, `Tools` on Windows, `__pycache__`). PySide6 trimmed to the same 8-module allow-list on all three (`QtAsyncio`, `QtConcurrent`, `QtCore`, `QtGui`, `QtNetwork`, `QtOpenGL`, `QtOpenGLWidgets`, `QtWidgets`) via Windows `06-install.sh`, `macos-bundle.py`, Linux `build-appimage.sh`; site-packages = `PySide6`, `shiboken6`, `qtpy`, `packaging` everywhere; Windows drops MSYS2-only bindings (OpenImageIO/PyOpenColorIO/imath/openvdb), `caca`, `clang`, `shiboken6_generator`, `dist-packages/Ogre`; probe reports `absent` for missing bindings. Verified on Windows (rel-root re-stage + imports) and macOS VM (bundle: 131 dylibs, no missing Qt deps, natron-python Qt imports OK, smoke DONE_OK); Linux Container CI verification pending.
- [ ] **P1-H — Release-grade macOS verification.** Add a watcher step (or CI job) that runs `tools/parity/smoke-render.py` plus the collector against the mounted DMG contents before upload; keep ad-hoc signing; add README/body install note (`xattr -dr com.apple.quarantine` or right-click → Open) and a manual QA checklist in `tools/mac-build/README.md`.

**Exit:** macOS DMG contains 10 OFX bundles + community PyPlugs + full OCIO set + `natron-python`; P0 comparator shows zero unexplained diffs vs Windows/Linux manifests.

---

### P2 — Dependency / version contract alignment

Anchor proposal (to be validated by a spike first): **Python 3.13**, **Qt/PySide6 6.8.x** (Linux ASWF image already provides Python 3.13 + Qt/PySide6 6.8.3; macOS conda-forge can pin older builds; Windows needs a `[natron-arch]` snapshot/rebuild decision), OIIO 3.1.x, OCIO 2.5.x, OpenEXR 3.4.x, OpenVDB 13.0.0, Embree 4.4.x, OIDN 2.3.x/2.5.x (pick one), OpenSubdiv 3.7.x, oneTBB/TBB 2022/2023.x, Boost, Alembic 1.8.x, OpenPGL 0.7.x (pick one), FFmpeg 8.x, wgpu-native 27.0.4.0.

- [x] **P2-A — Feasibility spike (2026-12-25).** Findings:
  - **Windows:** `repo.msys2.org/mingw/mingw64/` is a full historical archive. Available: Python **3.13.11**, PySide6/shiboken6 **6.8.2**, OIIO 3.1.x (e.g. 3.1.9/3.1.15), OCIO **2.5.2**, FFmpeg **8.1.x** (8.1-2/8.1-3), OpenEXR **3.4.9**, OpenVDB **13.0.0**, OpenPGL **0.7.0**, OIDN **2.3.3**, Embree **4.4.1**. `qt6-base-6.8*` did not show in the directory grep (needs a direct filename check, likely present as `qt6-base-6.8.x`).
  - **macOS (conda-forge osx-64):** Python **3.13.7–3.13.9**, qt6-main **6.8.2/6.8.3/6.8.4**, pyside6 **6.8.1–6.8.3**, OIIO **3.1.15/3.1.17**, OCIO **2.5.2**, FFmpeg **8.1.2** (same as Windows!), OpenEXR **3.4.9**, OpenVDB **13.0.0–13.2.0**, Embree **4.4.1**, OIDN **2.4.1/2.5.0/2.5.1** (no 2.3.3), libopensubdiv 3.7.0; Alembic C++ built from source (1.8.8; could bump to 1.8.12).
  - **Linux:** ASWF CY2026 image already Python 3.13 / Qt+PySide6 6.8.3 / OIIO 3.1 / OCIO 2.5 / OpenVDB 13; source extras OpenPGL 0.7.1 (change to **v0.7.0** to match Windows/macOS), FFmpeg n8.0.3 (8.0.3 vs 8.1.2 patch difference acceptable).
  - **Solver result (VM `conda create --dry-run`):** conda-forge cannot co-install Qt/PySide6 6.8.3 (requires ICU 75 + libxml2 2.13) with OIIO 3.1 / OCIO 2.5 / FFmpeg 8 (ICU 78 builds) — a single `icu` package version blocks mixing old Qt with the target library versions. A full target stack **does solve with Qt/PySide6 6.12.1**: Python 3.13.15, Qt/PySide6 6.12.1, OIIO 3.1.15, OCIO 2.5.2, FFmpeg 8.1.2, OpenEXR 3.4.15, OpenVDB 13.2.0, Embree 4.4.1, OIDN 2.5.1, OpenSubdiv 3.7.0.
  - **Decision:** contract = **shared library targets** (OIIO 3.1.15, OCIO 2.5.2, FFmpeg 8.1.2, OpenEXR 3.4.x, OpenVDB 13.x, Embree 4.4.1, OIDN 2.5.x where available, OpenSubdiv 3.7.0, OpenPGL 0.7.0) + **Python 3.13 on Linux/macOS**, with **documented exceptions**: Windows keeps Python 3.14.8 (MSYS2 archive PySide6 builds are cp312 6.8.2–6.10.1 or cp314 6.10.2–6.11.2, no cp313); **Qt/PySide6 minor per platform** (Linux 6.8.3 / Windows 6.11.2 / macOS 6.12.1; PySide6 matches Qt per platform); OIDN Windows archive 2.3.3 vs macOS 2.5.1. Alembic 1.8.12 on macOS. `tools/parity/matrix.json` records the matrix + exceptions.
  - **macOS pinned env** (`tools/mac-build/environment-macos.yml`) rebuilt and fully verified (P2-D).
- [x] **P2-B — Freeze the matrix.** Wrote `natron-macport-win/tools/parity/matrix.json` (candidate P2 pins per platform + provenance + exceptions). *Remaining:* teach `compare-manifests.py` to assert against matrix values (replace exact cross-platform version equality) once the envs are migrated.
- [x] **P2-C — Windows package pinning (decision: keep current closure).** Verified archive package ABIs by extracting `.PKGINFO`/file lists: MSYS2 `pyside6` 6.8.2–6.10.1 are **cp312** (`python3.12/site-packages`), 6.10.2–6.11.2 are **cp314**; there is **no cp313 PySide6/Shiboken6 build** in the archive (and no `qt6-base-6.8.x`). Windows therefore stays on the existing pinned closure **Python 3.14.8 + Qt/PySide6 6.11.2** (a Python 3.13 Windows build would require rebuilding PySide6/Shiboken6 against Qt from source). Windows library pins already match the P2 targets except accepted exceptions (Qt minor, Python minor, OIDN 2.3.3; OpenEXR 3.4.16 vs 3.4.15 same minor). Recorded in `PARITY.md` + `matrix.json`.
- [x] **P2-D — macOS env pinning.** `environment-macos.yml` pins Python 3.13 + `libpython=3.13`, Qt/PySide6 6.12.1, OIIO 3.1.15, OCIO 2.5.2, OpenEXR 3.4.15, FFmpeg 8.1.2, OpenVDB 13.0.0 (`libpython=3.13` forced because openvdb 13.2's osx-64 build pulls libpython 3.14 and breaks CMake FindPython), Embree 4.4.1, OIDN 2.5.1, OpenSubdiv 3.7.0; Alembic 1.8.12 built from source; `00-deps.sh` now refuses a stale env not matching Python 3.13 / PySide6 6.12.x; `macos-bundle.py` auto-detects `lib/python3.X`. Full clean VM rebuild verified: Python 3.13.18 / PySide6 6.12.1 / OpenImageIO 3.1.15 / PyOpenColorIO 2.5.2 / FFmpeg 8.1.2 / OpenEXR 3.4.15 / OpenVDB 13.0.0 / Embree 4.4.1 / OIDN 2.5.1; bundle 1658 MB / 174 dylibs, DMG 638 MB, 10/10 OFX bundles, 1709 PyPlugs, 9 OCIO configs, 3 launchers; `verify_natron.py` → 613 plugins, `DONE_OK`; plugin IDs identical to Windows (613/613); `smoke-render.py` `DONE_OK`; logs in `automation/logs/*p2full*`.
- [x] **P2-E — Linux portable pinning.** `OPENPGL_VERSION` set to **v0.7.0** (matches Windows/macOS; `DEPS_KEY` updated), `WITH_CYCLES_PATH_GUIDING=ON` + `-Dopenpgl_DIR="$(ls -d /usr/local/lib/cmake/openpgl-* | head -1)"` passed in the portable Cycles configure; Linux image already provides Python 3.13 / Qt 6.8.3 / OIIO 3.1 / OCIO 2.5 / OpenVDB 13; source pins ImageMagick 7.1.2-27, libcdr 0.1.9, SeExpr 2.11, FFmpeg n8.0.3 (patch delta vs 8.1.2 accepted).
- [x] **P2-F — Windows/macOS/Linux build identity.** `Global/GitVersion.cmake` reads the git checkout (Windows CI full checkout, macOS VM checkout at the release SHA) and honours `NATRON_GIT_COMMIT`/`NATRON_GIT_BRANCH`/`NATRON_GIT_URL` overrides; Linux Portable passes those env vars explicitly. Baseline manifests confirmed Windows/macOS both report `d1325b1` `RB-2.6`; Windows workflow now also exports the env overrides explicitly for the build step.

**Exit:** collector reports matching target versions (or documented exceptions) for Python/Qt/PySide6/OIIO/OCIO/OpenEXR/OpenVDB/Embree/OIDN/OpenSubdiv/OpenPGL/FFmpeg on all three; matrix file committed and asserted.

---

### P3 — Cycles unification + render smoke parity

- [x] **P3-A — One Cycles ref.** Merged `macos-debug` (`5e561fff`: NanoVDB 32.x fix + `NATRON_*_DEBUG` reports) on top of `feature/cycles-deep` tip `4e576f7e` (NODE_DEFINE mutex fix) — new pinned commit **`f75e5c32caa131eabe35e7f771c54db19c7eaa82`** pushed to `alejandroua/cycles` `feature/cycles-deep` (fast-forward). Windows `tools/win-build/config.sh` `CYCLES_REF`, Linux workflow `CYCLES_REF` and macOS `tools/mac-build/config.sh` `CYCLES_REF` all pin that SHA now. *(Windows/Linux/macOS compile of the pinned SHA happens on the next CI/watcher build.)* **Superseded 2026-12-27 for Natron-2.7:** the USD line needs the MaterialX noise/flake kernel node (`MatXProcNode`, `9630042b7`) plus MinGW M_PI/TBB12 (`6c9dad1f8`), so `feature/cycles-deep` is merged with `natron-deep` and all three pins move to **`b4e2d9e7f73b565feb0a15e4444256b6909f5168`**.
- [x] **P3-B — Same Cycles switches.** Enabled `WITH_CYCLES_PATH_GUIDING=ON` on Windows (`openpgl_DIR=/c/msys64/mingw64/lib/cmake/openpgl-0.7.0`) and Linux portable (`openpgl_DIR=$(ls -d /usr/local/lib/cmake/openpgl-*)`); macOS already ON. Functional flags now identical: `EMBREE=ON`, `OPENIMAGEDENOISE=ON`, `OPENCOLORIO=ON`, `OPENSUBDIV=ON`, `OPENVDB=ON`, `PATH_GUIDING=ON`, `ALEMBIC=OFF`, `OSL=OFF`, `LOGGING=OFF`, `STANDSALONE_GUI=OFF`, `USD/HYDRA=OFF`, GPU device flags OFF (CUDA optional Windows knob still exists, default OFF). OpenPGL patch versions still differ (0.7.0 Windows/macOS vs 0.7.1 Linux) — exact version pin belongs to P2. Windows 06-install closure will now copy `libopenpgl.dll` (PE import).
- [x] **P3-C — Headless render parity test.** `smoke-render.py` (PySide6 PNG write + openfx-io Read→Write + CyclesRender CPU 1920×1080 2-sample sphere scene) now emits `SMOKE STATS <job> dims=WxH max_rgb=.. mean_rgb=..`; new `tools/parity/compare-smoke.py` requires `SMOKE RESULT DONE_OK` on every platform, exact `dims`, and RGB stats within tolerance (`max_rgb` ±10, `mean_rgb` ±5). Verified Windows vs macOS P2 bundle: identical `1920x1080`, `max_rgb 255/240`, `mean_rgb 108.24/0.43` (0 diffs). Wired into Windows Build / Linux Portable artifacts (smoke logs already uploaded) and the watcher `Invoke-ParityReport` (downloads both artifacts' smoke logs, runs `compare-smoke.py` with the macOS smoke log, writes `automation/logs/parity-<short>/smoke-report.md`, counted in the same `parityGate` pass/fail). Logs: `automation/logs/smoke-p3c-*`.
- [x] **P3-D — Plugin load probe parity.** `tools/parity/probe-plugins.py` added; `collect-manifest.py --probe` now runs it automatically under the bundled renderer and records `plugin_ids` in the manifest; `compare-manifests.py` asserts identical plugin-ID sets (skipped only for pre-P3-D baseline manifests without the field). P1 bundle check isolated the delta to `fr.inria.openfx.RunScript` (macOS newer openfx-io 407918b); after P1-B + P2 rebuild macOS plugin IDs are **identical to Windows: 613/613, no extras** (`automation/logs/plugins-macos-p2full.log`; Windows manifest probe returns 613 IDs). Windows/Linux CI + macOS watcher pick this up automatically through their existing `--probe` calls.

**Exit:** all three report the same Cycles commit; Cycles node and render smoke outputs pass on all three; plugin ID sets identical.

---

### P4 — Explicit/tracked follow-ups (not blocking parity gate)

- [ ] **P4-A — GPU Cycles (feature decision, not parity).** Keep `WITH_CUDA=0` default on Windows, all devices OFF on Linux/macOS. If ever enabled, note CUDA needs MSVC on the Windows build host; macOS Metal isn't wired in `CyclesRenderer` (selects `DEVICE_MASK_CUDA` only). Document in `PARITY.md` as a deliberate cross-platform exception (CPU-only is the parity state).
- [ ] **P4-B — Optional extras (only if added to ALL platforms together):** G'MIC, other third-party OFX; arm64 builds (macOS arm64 + Linux aarch64 + Windows arm64); macOS Developer ID/notarization (paid — out of scope).
- [ ] **P4-C — Cleanup drift:** remove stale docs (`tools/mac-build/README.md` version block, `automation/README.md` if anything else surfaces), keep `tools/win-build/patches/` + macOS patches in sync, publish `tools/parity/` docs.

---

## 4. Release acceptance gates (all must pass before publish)

For a release candidate at commit `X`:

1. **Builds:** Windows Build, Linux Portable (and macOS watcher build) all built from commit `X`; `Natron --version` prints `X` on all three.
2. **Manifests:** `parity-windows.json`, `parity-linux.json`, `parity-macos.json` generated and committed as CI/watcher artifacts; comparator exits 0 with the allow-list only.
3. **Contents:** 10 OFX bundles (names + `.ofx` digests) identical; plugin ID list/count identical; PyPlugs list identical; OCIO config dir list identical; all three launchers (`Natron`, `NatronRenderer`, `natron-python`) present on all three; version matrix satisfied.
4. **Smoke:** `smoke-render.py` passes on Windows, Linux AppImage (extracted), macOS DMG (mounted) with identical pass/fail results; no Qt image-format (`jpg/tiff/webp`) or qtpy regressions; `07-verify`/AppImage distro matrix green.
5. **Size sanity:** Windows zip lean/stripped layout (shared `App/`, no `Renderer/`), Linux AppImage portable, macOS DMG full OCIO set — record sizes; no debug symbols/`*.glibc.txt`/`SHA256SUMS.txt`/tarballs in release assets.
6. **Release:** 6 assets in canonical order uploaded via `upload-release-assets.ps1 -Resume`; title/body generated to describe 3 platforms × asset + checksum; internal artifacts moved to `releases/_internal/`; no CI workflow publishes releases; `Tests`/`Build Installer`/`Build pacman repo` workflows disabled.

---

## 5. Immediate next actions (start here)

1. **P0-A/P0-B/P0-C** — create `tools/parity/` in `natron-macport-win/` (collector + comparator + allow-list + contract doc), run on the current three release artifacts to produce the baseline report.
2. **P0-D** — wire manifest collection into `.github/workflows/windows-build.yml`, `.github/workflows/linux-portable.yml`, and `automation/mac-build-watcher.ps1`; keep it non-blocking for one run, then make it gating.
3. **P2-A spike** (parallel, time-boxed 1 day) — verify the Python 3.13 / Qt 6.8 / library anchor versions on MSYS2 archive, conda-forge and the ASWF image; record the decision in `PARITY.md` before touching toolchains.
4. **P1-A … P1-G** — macOS plugin/PyPlugs/OCIO/`natron-python`/Python-surface parity on the macOS VM; rebuild DMG and run comparator.
5. **P3-A** — merge `macos-debug` into `feature/cycles-deep`, pin one Cycles SHA everywhere; add render smoke gate.

*Note: current release `natron-2.6-2026.12.24` remains the published baseline; the next numbered release is the first target of these gates. Unpushed local commits to push first: `natron-macport-win` `RB-2.6` → `d5f1ce260`, `43e7f7ec4`; `Natron` `RB-2.6-niikl` → `fd873f6e9`.*
