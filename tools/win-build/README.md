# Natron Windows build scripts (MSYS2)

`tools/win-build/` — push-button build of Natron RB-2.6 (Qt6 + Cycles + OFX plugins +
PyPlugs) into a clean, relocatable install folder. Run everything in the **MSYS2 MINGW64**
shell. (Distinct from `tools/jenkins/` and `tools/buildmaster/`, which are the Linux/CI
`build-natron.sh` scripts.)

> **`BUILDING.md` is the canonical reference.** These scripts are derived from it — every
> command, patch, and version pin in here should match what `BUILDING.md` documents. If the
> two ever disagree, **trust `BUILDING.md`** and fix the scripts. The scripts are convenience
> automation; the manual guide is the source of truth.

## Before you start (first time only)

1. **Install MSYS2** from https://www.msys2.org/ — accept the defaults (installs to `C:\msys64`).
2. **Open the *MINGW64* terminal.** From the Start menu choose **"MSYS2 MINGW64"** — not
   "MSYS2 MSYS" or "UCRT64". The prompt must show **MINGW64** in purple. (The build fails in
   the other shells.)
3. **Get the code** (need ~15 GB free on the build drive). In the MINGW64 shell:
   ```bash
   pacman -S --needed git          # if git isn't installed yet
   cd /d                           # pick a drive: /c = C:, /d = D:, ...
   git clone --branch RB-2.6 https://github.com/alejandroua/Natron3D-dev.git Natron
   cd Natron/tools/win-build
   ```

You don't edit any paths — `NATRON_ROOT` auto-detects from where you cloned.

## Quick start

From `Natron/tools/win-build` in the MINGW64 shell:

```bash
bash build-all.sh
```

This does everything: installs dependencies, clones the helper repos next to Natron, applies
patches, builds Cycles + Natron + plugins, and stages a ready-to-run install. Time:
**~30 min on a fast multi-core machine with dependencies already installed; 1–2 hours on a
cold setup** (first-time `pacman` downloads of Qt6/Boost/etc. on slower hardware). A clean run
leaves **~14 GB on the build drive** (the install you keep is **~1.7 GB**; the rest is the
build tree + sources, deletable afterward — see "Cleanup" below). `WITH_CYCLES=0` is well
under half that. When it finishes it prints:

```
Launch: .../Natron-install/App/Natron.exe     ← double-click this
```

**Only optional tweak:** to skip the long Cycles build, set `WITH_CYCLES=0` in `config.sh`
first (`nano config.sh`; Ctrl+O saves, Ctrl+X exits).

**If a phase fails**, it stops with a red message naming the phase. Fix the cause and re-run
`bash build-all.sh` — finished phases are skipped, so it resumes where it stopped.

## Phases (each idempotent and individually runnable)

| Phase | Does |
|---|---|
| `00-deps.sh`    | `pacman -Syu` + install all deps (`--needed`, so a no-op if present) |
| `01-clone.sh`   | clone Natron (branch tip) + cycles/openfx-misc/openfx-io/natron-plugins (pinned) |
| `02-patch.sh`   | apply `patches/*.patch` (openfx + cycles node-type mutex) + Cycles seds (FindTBB, M_PI) |
| `03-cycles.sh`  | configure + build Cycles (skipped if `WITH_CYCLES=0`) |
| `04-natron.sh`  | configure (Cycles flags conditional) + build Natron |
| `05-plugins.sh` | build openfx-misc (Misc.ofx, CImg.ofx) + openfx-io (IO.ofx) |
| `06-install.sh` | stage a clean `$INSTALL_DIR`: stripped shared `App/` (Natron.exe + NatronRenderer.exe + natron-python.exe + needed DLL closure) + Python + plugins + PyPlugs + OCIO |
| `07-verify.sh`  | launch the staged App/NatronRenderer.exe headless with a clean PATH; assert version + plugins + Cycles |
| `08-cleanup.sh` | **optional, destructive, NOT run by build-all** — after a verified install, delete the source/build trees (`Natron/ cycles/ openfx-misc/ openfx-io/ natron-plugins/`, ~10 GB); `Natron-install/` is self-contained. Prompts unless `--yes` |

`build-all.sh` runs 00→07, tee-ing each phase to `logs/<phase>.log`, and stops loudly on failure.

## After building — two folders, two purposes

A finished build leaves **two copies of `Natron.exe` / `NatronRenderer.exe`**:

| Folder | Role | Who needs it |
|---|---|---|
| `Natron/build-qt6/` | **develop + run here.** Edit code, `mingw32-make`, launch `build-qt6/App/Natron.exe` from the MINGW64 shell. Incremental rebuilds = seconds to minutes. | developers |
| `Natron-install/` | **shippable, relocatable bundle.** A deliberate self-contained copy with DLLs + Python + plugins staged in. Phase 07 proves it launches with a clean PATH. | distribution / non-dev users / standalone QA |

They're **different deliverables, not redundant builds.** For a developer iterating on code,
`Natron-install/` is the deployment artifact and not needed for day-to-day work — you can
delete it and re-stage when you next want a clean bundle.

## Cleanup — reclaim disk after a successful build

After a clean script run the drive holds ~14 GB. Only `Natron-install/` (~1.7 GB) is needed to
*run* Natron — phase 07 proves it's self-contained.

**If you only want to run Natron and won't touch the code** — delete everything except
`Natron-install/` (reclaims ~12 GB):

```bash
rm -rf Natron/build-qt6 cycles openfx-misc openfx-io natron-plugins
# Or even the whole source checkout if you keep Natron-install/ elsewhere:
# rm -rf Natron
```

`Natron-install/` can be moved, copied to another drive, or zipped and run on another machine.

**If you plan to edit the code** — keep `Natron/build-qt6/`. It enables fast incremental
rebuilds (`mingw32-make` recompiles just what changed, seconds to minutes, vs. ~30 min from
scratch). After rebuilding, re-run `06-install.sh` to re-stage the new exes into
`Natron-install/`. If you later delete `build-qt6/` and want to develop again, regenerate it
with `cmake .. -G "MinGW Makefiles"` (the first rebuild is then a full one).

> **Why the duplicate?** `06-install.sh` *copies* `Natron.exe` / `NatronRenderer.exe` from
> `build-qt6/` into `Natron-install/App/`, strips them (`--strip-unneeded`), and stages only
> the DLL closure + Python + plugins they need around them — that's the relocatable bundle.
> `NatronRenderer.exe` and `natron-python.exe` live next to `Natron.exe`, sharing one DLL and
> plugin set instead of duplicating the whole closure. The full-symbol build tree stays
> available for dev debugging.

## config.sh knobs

- `NATRON_ROOT` — parent dir for sources + builds
- `INSTALL_DIR` — clean deployable output (default `$NATRON_ROOT/Natron-install`)
- `WITH_CYCLES` — `1` full Cycles build / `0` skip (faster, no CyclesRender node)
- `WITH_CUDA` — `1` Cycles also renders on NVIDIA GPUs (CyclesRender / RenderPass /
  CyclesRenderSettings Device = GPU (CUDA)); `0` (default) CPU only, where Device = GPU falls back
  with a warning. Needs, on the build machine only: the CUDA Toolkit 13.x (`CUDA_DIR`) and Visual
  Studio 2022's C++ tools (`VCVARS`; nvcc compiles the GPU kernels with cl.exe, everything else stays
  MinGW). `CUDA_ARCHS` picks the card generations (default GTX 16 / RTX 20, RTX 30, 40, 50, plus PTX
  for newer cards); ~20 min more Cycles build, ~35 MB of kernels staged in `App/lib/`.
  Users need only an NVIDIA driver **580 or newer**; the PTX fallback (cards newer
  than the list) needs a driver at least as new as the toolkit. CUDA 13 can't build GTX 900 / 1000
  kernels: those cards stay on the CPU. LensDefocus / DeepDefocus Device = GPU needs none of this
  (wgpu, staged with FastVolumeRender's `wgpu_native.dll`).
- `STAGE_RENDERER` — `1` also stage standalone `NatronRenderer.exe` into `App/` (shared DLLs)
- `JOBS` / `NATRON_JOBS` — parallelism (`auto`=nproc; Natron capped at 8 for moc safety)
- Pinned dep refs (`CYCLES_REF`, `OPENFX_*_REF`) — keep the patches applying

## Patches

`patches/openfx-io.patch`, `patches/openfx-misc.patch` and `patches/openfx-arena.patch`
are git diffs against the pinned refs (OIIO 3.x / FFmpeg 8.x fixes; empty
`CMAKE_SYSTEM_PROCESSOR` fix; pangoft2). `patches/cycles-node-type-mutex.patch` is
a git diff against the Cycles branch fixing a static-initialization-order bug
(`std::mutex` locked before construction — benign on glibc, fatal on winpthreads).
Other Cycles fixes are `sed`s in `02-patch.sh`, mirroring BUILDING.md.

**If a patch ever stops applying** (you bumped a pinned ref and upstream moved the lines),
02 fails loudly. Regenerate from a hand-fixed tree:

```bash
git -C $NATRON_ROOT/openfx-io diff > tools/win-build/patches/openfx-io.patch
```

## Notes / gotchas baked in

- Runs under **MSYS2 git** (mingw64 on PATH). Idempotency for `cycles-mingw.patch` uses a
  content sentinel, not `git apply --reverse --check` (that check differs across git builds).
- `pacman -Syu` may demand you reopen the MINGW64 terminal; `00-deps.sh` warns if so — reopen and re-run it.
- **Don't skip the full `-Syu`.** MSYS2 doesn't support partial upgrades: `pacman -S`'ing
  packages without it can leave soname mismatches (e.g. a newer OpenImageIO wanting
  `libopenjph-0.28.dll` while `openjph` is still 0.27 → `NatronRenderer.exe` exits 127 at
  runtime). If you hit a missing transitive DLL, `pacman -S <pkg>` it and re-run
  `06-install.sh` to re-bundle. See `BUILDING.md` §2.
- Cycles statically links into Natron, so the unstripped build-tree exes are large (~2 GB
  each with DWARF); `06-install.sh` strips the staged bundle (App/ ~550 MB including the
  ~245-DLL runtime closure; full install ~1.7 GB including the 938 MB OCIO configs).

## GitHub Actions

The `RB-2.6` branch builds Windows and Linux binaries on GitHub-hosted runners:

- **Windows Build** (`.github/workflows/windows-build.yml`, manual trigger): restores
  the archived MINGW64 toolchain with `tools/win-build/ci/bootstrap-msys2.ps1`, runs
  phases `01-clone` through `07-verify`, and uploads
  `Natron-2.6-windows-x86_64.zip` (+ `.sha256`) plus `windows-logs`.
- **Linux Portable** (`.github/workflows/linux-portable.yml`, manual trigger): ASWF
  Rocky 8 image, builds the portable `Natron-2.6-linux-x86_64.AppImage` (plus internal
  tarball/debug-symbol build artifacts), then runs the AppImage smoke tests across the
  distro matrix. Releases publish only the AppImage + `.sha256`.
- **Linux Build** (`.github/workflows/linux-build.yml`, manual trigger): Fedora 44
  build producing `Natron-fedora44-<build-type>.tar.gz` for CI validation.
- The older inherited workflows (`Tests`, `Build Installer`, `Build pacman repo`,
  `GPU Test Image`) are upstream Qt5/pacman workflows, not used by this fork's
  RB-2.6 builds.

### Cross-platform parity gate

The release contract is `PARITY.md` (target versions, exceptions, checklist); the
manifest collector/comparator and headless smoke render live in `tools/parity/`
(see `tools/parity/README.md`). Windows Build collects `Natron-install/` with
`--probe`, runs `tools/parity/smoke-render.py`, and uploads the internal
`parity-windows` artifact (never a release asset). Linux Portable and the macOS
watcher produce `parity-linux` / `parity-macos` equivalents; the baseline report
is `tools/parity/baseline/baseline-report.md`.

## Tested (2026-05-25)

Validated live: patches apply to pristine source under both Git-for-Windows and MSYS2 git;
`02-patch` idempotent; `06-install` stages a correct 6 GB folder; `07-verify` passes
standalone (Natron 2.6, 539 plugins, CyclesRender, openfx-io/CImg, qtpy OK). Build phases
00/01/03/04/05 are the exact commands from the verified 2026-05-25 manual build, wrapped
with config + logging.
