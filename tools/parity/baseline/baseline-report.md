# Cross-platform parity report

Generated: 2026-12-25T08:34:04Z

Platforms: `windows` (Natron-2.6-windows-x86_64.zip (staged Natron-install)), `linux` (Natron-2.6-linux-x86_64.AppImage (extracted AppDir)), `macos` (Natron-2.6-macos-x86_64.dmg (Natron.app, live probe))

**Summary:** 45 check(s) — 8 pass, 0 allowed, 37 **DIFF**

| Check | windows | linux | macos | Result |
|---|---|---|---|---|
| Natron version | `2.6` | — | `2.6` | **DIFF** |
| Natron commit | `d1325b1fc3197e189881bd66d23a6dcb15335ddd` | — | `d1325b1fc3197e189881bd66d23a6dcb15335ddd` | **DIFF** |
| Natron branch | `RB-2.6` | — | `RB-2.6` | **DIFF** |
| Python minor | `3.14` | `3.13` | `3.12` | **DIFF** |
| Python version | `3.14.8` | — | — | **DIFF** |
| Python stdlib dir | `python3.14` | `python3.13` | `python3.12` | **DIFF** |
| Cycles GPU kernels | NO | NO | NO | PASS |
| PyPlugs files | 1709 item(s) | 1709 item(s) | 17 item(s) | **DIFF** |
| OCIO configs | 9 item(s) | 9 item(s) | 1 item(s) | **DIFF** |
| Python stdlib dirs | 191 item(s) | 185 item(s) | 200 item(s) | **DIFF** |
| site-packages | 13 item(s) | 4 item(s) | 4 item(s) | **DIFF** |
| dist-packages | 1 item(s) | 0 item(s) | 0 item(s) | **DIFF** |
| PySide6 modules | 49 item(s) | 8 item(s) | 46 item(s) | **DIFF** |
| OFX bundles | 10 bundle(s) | 10 bundle(s) | 3 bundle(s) | **DIFF** |
| launcher Natron | yes | yes | yes | PASS |
| launcher NatronRenderer | yes | yes | yes | PASS |
| launcher natron-python | yes | yes | NO | **DIFF** |
| Cycles OIDN CPU device | yes | yes | yes | PASS |
| Cycles OpenPGL | NO | yes | yes | **DIFF** |
| wgpu GPU support | yes | yes | yes | PASS |
| FastVolumeRender GPU node | yes | yes | yes | PASS |
| Python package pyside6 | `6.11.2` | — | — | **DIFF** |
| Python package shiboken6 | `6.11.2` | — | — | **DIFF** |
| Python package qtpy | `2.4.3` | — | — | **DIFF** |
| Python package packaging | `26.3` | — | — | **DIFF** |
| Python package OpenImageIO | `3.1.15.0` | — | — | **DIFF** |
| Python package PyOpenColorIO | `2.5.2` | — | — | **DIFF** |
| Python package imath | `3.2.3` | — | — | **DIFF** |
| Python package openvdb | `present` | — | — | **DIFF** |
| Source ref cycles.commit | — | — | `5e561fff0086fa72ec637dd22e7689be6262c9a3` | **DIFF** |
| Source ref cycles.ref | `feature/cycles-deep (tip, unpinned)` | `feature/cycles-deep (tip, unpinned)` | — | **DIFF** |
| Source ref natron-plugins | — | — | — | **DIFF** |
| Source ref natron-plugins.commit | — | — | — | **DIFF** |
| Source ref natron-plugins.ref | `default branch tip (unpinned)` | `default branch tip (unpinned)` | — | **DIFF** |
| Source ref natron.commit | `d1325b1fc3197e189881bd66d23a6dcb15335ddd` | `d1325b1fc3197e189881bd66d23a6dcb15335ddd` | `d1325b1fc3197e189881bd66d23a6dcb15335ddd` | PASS |
| Source ref nik-kit-natron | — | — | — | **DIFF** |
| Source ref nik-kit-natron.commit | `692201dde7e891895044a7ed224ffe6e37c0c66a` | `692201dde7e891895044a7ed224ffe6e37c0c66a` | — | **DIFF** |
| Source ref openfx-arena | — | — | — | **DIFF** |
| Source ref openfx-arena.commit | `49e4d5fc197a637196c1a7decab7f97751b867f6` | `49e4d5fc197a637196c1a7decab7f97751b867f6` | — | **DIFF** |
| Source ref openfx-io.commit | `31ebb488d0b4aec52e92ec94cdc30da277091d30` | `31ebb488d0b4aec52e92ec94cdc30da277091d30` | `407918b0ae12e1644c9b789f80a5a2aae2d322a6` | **DIFF** |
| Source ref openfx-misc.commit | `0abd46b5a8cbc98fa24579042129460d0aa87b8f` | `0abd46b5a8cbc98fa24579042129460d0aa87b8f` | `3ca4afdfa465bfd7bafcc4158e7e5191b409cb1f` | **DIFF** |
| Source ref openfx-upstream | — | — | — | **DIFF** |
| Source ref openfx-upstream.commit | `4249fe1b590a7e65caf4b1e4693b6b53220703f5` | `4249fe1b590a7e65caf4b1e4693b6b53220703f5` | — | **DIFF** |
| Source ref schema | — | — | `1` | **DIFF** |
| Source ref wgpu.version | `v27.0.4.0` | `v27.0.4.0` | `v27.0.4.0` | PASS |

## Differences

### `natron.version` — Natron version

- windows=`2.6`; linux=—; macos=`2.6`

### `natron.commit` — Natron commit

- windows=`d1325b1fc3197e189881bd66d23a6dcb15335ddd`; linux=—; macos=`d1325b1fc3197e189881bd66d23a6dcb15335ddd`

### `natron.branch` — Natron branch

- windows=`RB-2.6`; linux=—; macos=`RB-2.6`

### `python.minor` — Python minor

- windows=`3.14`; linux=`3.13`; macos=`3.12`

### `python.version` — Python version

- windows=`3.14.8`; linux=—; macos=—

### `python.stdlib_dir` — Python stdlib dir

- windows=`python3.14`; linux=`python3.13`; macos=`python3.12`

### `pyplugs` — PyPlugs files

- `macos` missing 1692: `.gitignore`, `BL/Color/bl_Bytes/README.md`, `BL/Color/bl_Bytes/bl_Bytes.png`, `BL/Color/bl_Bytes/bl_Bytes.py`, `BL/Color/bl_Bytes/bl_Bytes.xml`, `BL/Color/bl_Compress/README.md`, `BL/Color/bl_Compress/bl_Compress.png`, `BL/Color/bl_Compress/bl_Compress.py`, `BL/Color/bl_Compress/bl_Compress.xml`, `BL/Color/bl_Expand/README.md`, `BL/Color/bl_Expand/bl_Expand.png`, `BL/Color/bl_Expand/bl_Expand.py`, `BL/Color/bl_Expand/bl_Expand.xml`, `BL/Color/bl_Monochrome/README.md`, `BL/Color/bl_Monochrome/bl_Monochrome.png`, `BL/Color/bl_Monochrome/bl_Monochrome.py`, `BL/Color/bl_Monochrome/bl_Monochrome.xml`, `BL/Color/bl_Slice/README.md`, `BL/Color/bl_Slice/bl_Slice.png`, `BL/Color/bl_Slice/bl_Slice.py` …

### `ocio_configs` — OCIO configs

- `macos` missing 8: `aces_0.1.1`, `aces_0.7.1`, `aces_1.0.1`, `blender`, `blender-cycles`, `nuke-default`, `spi-anim`, `spi-vfx`

### `python.stdlib_dirs` — Python stdlib dirs

- `linux` missing 12: `EXTERNALLY-MANAGED`, `Tools`, `_ast_unparse.py`, `_py_warnings.py`, `_sysconfig_vars__win32_.json`, `_sysconfigdata__win32_.py`, `annotationlib.py`, `build-details.json`, `compression`, `config-3.14`, `string`, `tkinter`
- `linux` extra 6: `_compression.py`, `_sysconfigdata__linux_x86_64-linux-gnu.py`, `config-3.13-x86_64-linux-gnu`, `pydoc_data`, `string.py`, `venv`
- `macos` missing 19: `EXTERNALLY-MANAGED`, `Tools`, `_android_support.py`, `_apple_support.py`, `_ast_unparse.py`, `_colorize.py`, `_ios_support.py`, `_opcode_metadata.py`, `_py_warnings.py`, `_pyrepl`, `_sysconfig_vars__win32_.json`, `_sysconfigdata__win32_.py`, `annotationlib.py`, `build-details.json`, `compression`, `config-3.14`, `pathlib`, `string`, `sysconfig`
- `macos` extra 28: `_compression.py`, `_sysconfigdata__darwin_darwin.py`, `_sysconfigdata__darwin_darwin.py.orig`, `_sysconfigdata_x86_64_apple_darwin13_4_0.py`, `aifc.py`, `cgi.py`, `cgitb.py`, `chunk.py`, `config-3.12-darwin`, `crypt.py`, `ensurepip`, `idlelib`, `imghdr.py`, `lib2to3`, `mailcap.py`, `nntplib.py`, `pathlib.py`, `pipes.py`, `pydoc_data`, `sndhdr.py` …

### `python.site_packages` — site-packages

- `linux` missing 9: `OpenImageIO`, `PyOpenColorIO`, `README.txt`, `caca`, `clang`, `imath.pyd`, `imathnumpy.pyd`, `openvdb.cp314-mingw_x86_64_msvcrt_gnu.pyd`, `shiboken6_generator`
- `macos` missing 9: `OpenImageIO`, `PyOpenColorIO`, `README.txt`, `caca`, `clang`, `imath.pyd`, `imathnumpy.pyd`, `openvdb.cp314-mingw_x86_64_msvcrt_gnu.pyd`, `shiboken6_generator`

### `python.dist_packages` — dist-packages

- `linux` missing 1: `Ogre`
- `macos` missing 1: `Ogre`

### `python.pyside6_modules` — PySide6 modules

- `linux` missing 41: `Qt3DAnimation`, `Qt3DCore`, `Qt3DExtras`, `Qt3DInput`, `Qt3DLogic`, `Qt3DRender`, `QtAxContainer`, `QtBluetooth`, `QtCharts`, `QtDataVisualization`, `QtDesigner`, `QtHelp`, `QtHttpServer`, `QtLocation`, `QtMultimedia`, `QtMultimediaWidgets`, `QtNetworkAuth`, `QtNfc`, `QtPositioning`, `QtPrintSupport` …
- `macos` missing 8: `QtAxContainer`, `QtBluetooth`, `QtHttpServer`, `QtLocation`, `QtNfc`, `QtPositioning`, `QtSerialBus`, `QtTextToSpeech`
- `macos` extra 5: `QtDBus`, `QtGraphs`, `QtGraphsWidgets`, `QtLabsStyleKit`, `QtQmlFeatures`

### `ofx_bundles` — OFX bundles

- `Arena`: windows=Arena.ofx; linux=Arena.ofx; macos=None
- `GridWrap`: windows=GridWrap.ofx; linux=GridWrap.ofx; macos=None
- `NikKit`: windows=NikKit.ofx; linux=NikKit.ofx; macos=None
- `SharpenZ`: windows=SharpenZ.ofx; linux=SharpenZ.ofx; macos=None
- `TimeWarp`: windows=TimeWarp.ofx; linux=TimeWarp.ofx; macos=None
- `UVGen`: windows=UVGen.ofx; linux=UVGen.ofx; macos=None
- `ZDefocusZ`: windows=ZDefocusZ.ofx; linux=ZDefocusZ.ofx; macos=None

### `launchers.natron-python` — launcher natron-python

- required on all platforms: windows=True, linux=True, macos=False

### `cycles.openpgl` — Cycles OpenPGL

- required on all platforms: windows=False, linux=True, macos=True

### `python.packages.pyside6` — Python package pyside6

- windows=`6.11.2`; linux=—; macos=—

### `python.packages.shiboken6` — Python package shiboken6

- windows=`6.11.2`; linux=—; macos=—

### `python.packages.qtpy` — Python package qtpy

- windows=`2.4.3`; linux=—; macos=—

### `python.packages.packaging` — Python package packaging

- windows=`26.3`; linux=—; macos=—

### `python.packages.OpenImageIO` — Python package OpenImageIO

- windows=`3.1.15.0`; linux=—; macos=—

### `python.packages.PyOpenColorIO` — Python package PyOpenColorIO

- windows=`2.5.2`; linux=—; macos=—

### `python.packages.imath` — Python package imath

- windows=`3.2.3`; linux=—; macos=—

### `python.packages.openvdb` — Python package openvdb

- windows=`present`; linux=—; macos=—

### `source_refs.cycles.commit` — Source ref cycles.commit

- windows=—; linux=—; macos=`5e561fff0086fa72ec637dd22e7689be6262c9a3`

### `source_refs.cycles.ref` — Source ref cycles.ref

- windows=`feature/cycles-deep (tip, unpinned)`; linux=`feature/cycles-deep (tip, unpinned)`; macos=—

### `source_refs.natron-plugins` — Source ref natron-plugins

- windows=—; linux=—; macos=—

### `source_refs.natron-plugins.commit` — Source ref natron-plugins.commit

- windows=—; linux=—; macos=—

### `source_refs.natron-plugins.ref` — Source ref natron-plugins.ref

- windows=`default branch tip (unpinned)`; linux=`default branch tip (unpinned)`; macos=—

### `source_refs.nik-kit-natron` — Source ref nik-kit-natron

- windows=—; linux=—; macos=—

### `source_refs.nik-kit-natron.commit` — Source ref nik-kit-natron.commit

- windows=`692201dde7e891895044a7ed224ffe6e37c0c66a`; linux=`692201dde7e891895044a7ed224ffe6e37c0c66a`; macos=—

### `source_refs.openfx-arena` — Source ref openfx-arena

- windows=—; linux=—; macos=—

### `source_refs.openfx-arena.commit` — Source ref openfx-arena.commit

- windows=`49e4d5fc197a637196c1a7decab7f97751b867f6`; linux=`49e4d5fc197a637196c1a7decab7f97751b867f6`; macos=—

### `source_refs.openfx-io.commit` — Source ref openfx-io.commit

- windows=`31ebb488d0b4aec52e92ec94cdc30da277091d30`; linux=`31ebb488d0b4aec52e92ec94cdc30da277091d30`; macos=`407918b0ae12e1644c9b789f80a5a2aae2d322a6`

### `source_refs.openfx-misc.commit` — Source ref openfx-misc.commit

- windows=`0abd46b5a8cbc98fa24579042129460d0aa87b8f`; linux=`0abd46b5a8cbc98fa24579042129460d0aa87b8f`; macos=`3ca4afdfa465bfd7bafcc4158e7e5191b409cb1f`

### `source_refs.openfx-upstream` — Source ref openfx-upstream

- windows=—; linux=—; macos=—

### `source_refs.openfx-upstream.commit` — Source ref openfx-upstream.commit

- windows=`4249fe1b590a7e65caf4b1e4693b6b53220703f5`; linux=`4249fe1b590a7e65caf4b1e4693b6b53220703f5`; macos=—

### `source_refs.schema` — Source ref schema

- windows=—; linux=—; macos=`1`
