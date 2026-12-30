# tools/parity — cross-platform release parity gate

Implements **P0** of [`CROSS-PLATFORM-PARITY-PLAN.md`](../../CROSS-PLATFORM-PARITY-PLAN.md):
every staged release artifact gets a machine-readable manifest, and
`compare-manifests.py` fails when the Windows, Linux and macOS builds differ
outside the explicit allow-list.

## Files

| File | Purpose |
|---|---|
| `collect-manifest.py` | stdlib-only Python 3.8+ walker for a staged install (`bin/` tree (or legacy `App/`), AppImage AppDir / `squashfs-root`, `Natron.app` or DMG volume). Emits `parity-<platform>.json`. |
| `collect-refs.sh` | Writes the git commit of each sibling checkout (`natron`, `cycles`, `openfx-*`, `nik-kit-natron`, `openfx-upstream`, `natron-plugins`) + wgpu pin as JSON; missing repos are written as `null` so the comparator reports them. |
| `compare-manifests.py` | Compares N manifests against `allowlist.json`, writes a Markdown report + optional JSON summary; exits 1 on unexplained differences. |
| `allowlist.json` | Only OS-inherent differences go here, each with a reason. Everything else is a parity failure. |
| `smoke-render.py` | Run inside `NatronRenderer -t` on every platform: PySide6 PNG write, openfx-io Read→Write render, CyclesRender CPU render; prints `SMOKE PASS/FAIL …` + `SMOKE RESULT DONE_OK`. Env: `PARITY_SMOKE_DIR`. |
| `probe-plugins.py` | Run inside `NatronRenderer -t`: prints `PARITY_PLUGIN_IDS_JSON:[...]` (sorted unique plugin IDs) for cross-platform plugin-set comparison (P3-D). |
| `compare-smoke.py` | Compares `smoke-render.py` logs from the three platforms: requires `SMOKE RESULT DONE_OK`, exact `dims`, `max_rgb`/`mean_rgb` within tolerance (P3-C). |
| `matrix.json` | Pinned version matrix per platform + documented exceptions (Qt/PySide6 minor, Windows Python 3.14, OIDN, FFmpeg patch delta) + `contract_assertions`: per-platform regex assertions on manifest values, enforced by `compare-manifests.py` (P2-B). |
| `baseline/` | Manifests + report of the `natron-2.6-2026.12.24` release (baseline: 45 checks, 8 pass, 1 allowed, 36 DIFF; Windows + macOS live probes). |
| `../../PARITY.md` | The release contract (target versions, allowed exceptions, checklist). |

## What is compared (manifest schema 1)

- `natron.version`, `natron.commit`, `natron.branch` (from `NatronRenderer --version`, `--probe`)
- `launchers.natron`, `launchers.renderer`, `launchers.natron-python`, `launchers.natron-mcp` - all required present
- `ofx_bundles`: bundle name → `.ofx` binary names (10 bundles target)
- `pyplugs`: sorted relative file list (excluding `__pycache__`, `.git`, `.github`, `.DS_Store`, `*.pyc`)
- `ocio_configs`: sorted config directory names under `OpenColorIO-Configs/`
- `python.minor`, `python.version`, `python.stdlib_dir`
- `python.stdlib_dirs`, `python.site_packages`, `python.dist_packages`, `python.pyside6_modules`
- `python.packages.{pyside6,shiboken6,qtpy,packaging,OpenImageIO,PyOpenColorIO,imath,openvdb}` (probe)
- `usd_helper.present`, `usd_helper.pluginfo`, `usd_helper.version` (from
  `usdhelper_native --version` with `PXR_PLUGINPATH_NAME` pointing at the staged
  `pluginfo`/`plugInfo.json`; collected when `--probe` is used; skipped for
  older manifests without the field) — `present` and `pluginfo` required true,
  `version` must be identical across platforms
- `plugin_ids`: sorted unique plugin IDs from `probe-plugins.py` (collected automatically
  when `--probe` is used; skipped for older manifests without the field) — must match exactly
- `cycles.{oidn_device_cpu,openpgl,wgpu,fastvolume}` — required true (`wgpu`/`fastvolume`
  accept a separate wgpu native library or compiled-in markers, since Linux statically
  links `wgpu_native.a`; `oidn_device_cpu` accepts a separate device module or the
  `OIDN_DEVICE_CPU` marker embedded in `libOpenImageDenoise`, as in macOS conda builds);
  `cycles.cuda_kernels` — equal across platforms
- `source_refs.*`: every commit leaf from `collect-refs.sh` (cycles, all OFX repos, natron-plugins, wgpu version)

Info-only fields (not compared): `root`, `counts`, launcher paths/sizes, raw
version text.

Allow-list format (`allowlist.json`):

```json
{
  "schema": 1,
  "ignore_keys": ["some.key.pattern.*"],
  "allowed_differences": {
    "python.packages.pyside6": {
      "reason": "why this platform may differ (link to plan/task)",
      "patterns": {
        "windows": "6\\.11\\.[0-9]+",
        "linux": "6\\.8\\.[0-9]+",
        "macos": "6\\.12\\.[0-9]+"
      }
    },
    "python.stdlib_dirs": {
      "reason": "why this check is ignored",
      "ignore": true
    }
  }
}
```

An entry supports `values` (exact per-platform expected values), `patterns`
(regex full-match per platform) or `ignore: true`; every entry carries a
`reason` mirrored in `PARITY.md`. Current exceptions: Windows Python 3.14 /
Linux+macOS 3.13, Qt/PySide6 minor per platform, pure-Python `packaging` patch
drift, and `python.stdlib_dirs` (Python-minor/OS-specific modules; the shared
prune list is enforced by the build scripts and `site_packages`/`pyside6_modules`
are checked exactly).

Matrix assertions (`matrix.json` → `contract_assertions`) are checked
independently of cross-platform equality: each key lists either a regex per
platform (`{"windows": "...", "linux": "...", "macos": "..."}`) or
`{"any": "..."}` for the same value on every platform. `compare-manifests.py`
auto-loads `matrix.json` from the allow-list directory (override with
`--matrix <path>`) and reports them as `matrix.<key>` rows. The pinned values are Python minor
(3.14 Windows / 3.13 Linux+macOS), PySide6/shiboken6 minor per platform, qtpy
2.4.x, wgpu `v27.0.4.0`, and the unified Cycles commit `b4e2d9e7…`.

## Usage

```bash
# 1. Source refs (from the workspace holding the sibling checkouts)
bash tools/parity/collect-refs.sh /path/to/workspace parity-refs.json

# 2. Manifest from a staged install
python3 tools/parity/collect-manifest.py \
    --root /path/to/Natron-install --platform windows --probe \
    --refs parity-refs.json --out parity-windows.json

# 3. Compare three manifests
python3 tools/parity/compare-manifests.py \
    --allowlist tools/parity/allowlist.json --out parity-report.md \
    --json-out parity-report.json \
    parity-windows.json parity-linux.json parity-macos.json
```

`--root` layouts understood:

- **windows**: `Natron-install/` (`bin/Natron.exe`, `bin/natron-python.exe`, `bin/usdhelper/usdhelper_native.exe`, `lib/python3.14`, `Plugins/OFX/Natron/*.ofx.bundle`, `Plugins/PyPlugs`, `Resources/OpenColorIO-Configs`)
- **linux**: AppImage AppDir / `squashfs-root` (`usr/bin/...`, helper at `usr/bin/usdhelper/usdhelper_native`) or the `package.sh` tree (`bin/...`, helper at `bin/usdhelper/usdhelper_native`)
- **macos**: `Natron.app` or a directory containing it (mounted DMG), e.g. `--root /Volumes/Natron/Natron.app`; helper at `Contents/Resources/usdhelper/usdhelper_native`

Pass `--probe` where the binaries can run (same OS); omit it for offline
inspection of a foreign-platform tree. Without `--probe`, version fields are
`null` and the comparator reports them as differences.

## Where it runs (P0 wiring)

- **Windows Build** (`.github/workflows/windows-build.yml`): after build, collects
  refs + manifest from `Natron-install/`, uploads internal artifact `parity-windows`.
- **Linux Portable** (`.github/workflows/linux-portable.yml`): inside the build
  container, extracts `Natron-$NAME.AppImage` with `--appimage-extract`, collects
  refs + manifest from `squashfs-root`, uploads internal artifact `parity-linux`.
- **macOS watcher** (`automation/mac-build-watcher.ps1`): after the VM build,
  mounts `dist/Natron.dmg` read-only on the VM (`hdiutil attach -nobrowse
  -readonly -mountpoint …`), runs the collector + smoke render against the
  mounted `Natron.app` (P1-H), copies `parity-macos-<short>.json`,
  `parity-refs-macos-<short>.json` and `parity-smoke-macos-<short>.log` into
  `automation/logs/`, downloads the `parity-windows` / `parity-linux` artifacts
  of the same commit, and runs `compare-manifests.py` + `compare-smoke.py`
  (`automation/logs/parity-<short>/`). `parityGate: true` (default in
  `automation/mac-build-watcher.json`) blocks the upload on any failure/DIFF.

These manifests are **internal CI artifacts**, never release assets. The
comparator + smoke comparison are the release gate: live 3-way report for
`ff61a371a` is `automation/logs/parity-ff61a37/` (40 checks — 33 pass, 7
allowed, 0 DIFF before the six matrix assertion rows; smoke PASS with 0 diffs;
613 plugin IDs identical).
