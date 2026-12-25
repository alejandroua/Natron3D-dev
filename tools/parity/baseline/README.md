# Parity baseline — release `natron-2.6-2026.12.24`

Manifests collected from the three published assets of the 2026-12-24 release,
kept as the "before" picture for the P1–P3 parity work. Generated with
`collect-manifest.py` (schema 1) and compared with
`compare-manifests.py --allowlist ../allowlist.json`.

| File | Source | Probe |
|---|---|---|
| `parity-windows.json` | `Natron-2.6-windows-x86_64.zip` (staged install tree) | yes (live Windows probe) |
| `parity-linux.json` | `Natron-2.6-linux-x86_64.AppImage` (extracted AppDir) | no (structural only; collected on Windows) |
| `parity-macos.json` | `Natron-2.6-macos-x86_64.dmg` (`Natron.app`) | **yes** (live probe + smoke render on the macOS VM; artifacts in `automation/logs/parity-*d1325b1*`) |
| `baseline-report.md` | comparator output (re-run with the P2 allowlist) | 45 checks: 8 pass, 1 allowed (`python.stdlib_dirs`, Python-minor/OS exception), **36 DIFF** |

The `root` fields were replaced with the artifact names (the manifests were
collected from temporary extraction folders); `source_refs` for Windows/Linux
carry the pinned OFX refs and the unpinned `feature/cycles-deep` / default-branch
tips as recorded in `tools/win-build/config.sh` and the workflow files. Linux
and macOS package/Python versions are blank because their binaries cannot run on
Windows — the CI runs (Linux container, macOS VM) collect them live with
`--probe`.

## What the baseline reports (expected gaps, fixed by P1–P3)

- **macOS:** 3/10 OFX bundles (Misc, CImg, IO), 17 PyPlug files (10 built-in
  plugins) vs 1709, 1/9 OCIO configs (`natron` only), no `natron-python` launcher,
  no wgpu/OIDN CPU device module found in the bundle.
- **Source refs:** Cycles differs (`feature/cycles-deep` tip vs pinned
  `5e561fff`), OFX misc/io commits differ, Arena/NikKit/OFX Lab/community
  PyPlugs absent on macOS, Cycles and natron-plugins unpinned on Windows/Linux.
- **Versions:** Python 3.14.8 / 3.13 / 3.12; PySide6 6.11.2 / trimmed 6.8.3 /
  6.12.1; site-packages/dist-packages/PySide6 module sets differ.
- **Cycles / GPU features:** OpenPGL shipped only on Linux/macOS (Windows build
  has path guiding off; Linux portable configure enables it); `wgpu` +
  `FastVolumeRender` pass on all three (Linux links `wgpu_native.a` statically —
  detected by markers in the launcher binary, not by a separate `.so`); OIDN CPU
  device passes on all three (macOS 2.5.1 embeds CPU device in
  `libOpenImageDenoise.2.dylib`; Windows/Linux ship a separate module).
- **Windows-only excess:** `dist-packages/Ogre` (audit in P1-G).

Verdict lines are reproducible with:

```bash
python tools/parity/compare-manifests.py --allowlist tools/parity/allowlist.json \
    --out /tmp/parity-report.md tools/parity/baseline/parity-*.json
# exit 1: 36 differences (1 allowlisted: python.stdlib_dirs)
```
