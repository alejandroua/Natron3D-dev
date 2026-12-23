# macOS patches

The branches are authoritative.  The `cycles/` and `openfx-misc/` series are
kept here in portable form for the two external repositories; there is no
Natron series: an exported `natron/` copy only duplicated the commits already in
the `mac-port` branch history.

## Branches

| Repo | Branch | Base | Contents |
|---|---|---|---|
| `Niik-l/Natron` | `mac-port` | `RB-2.6` @ `8b19f59` | the whole port |
| `alejandroua/cycles` | `macos-debug` | `Niik-l/cycles` @ `6899775` | NanoVDB 32.x fix + `NATRON_DEEP_DEBUG` / `NATRON_GUIDING_DEBUG` reports |
| `alejandroua/openfx-misc` | `macos` | `NatronGitHub/openfx-misc` @ `0abd46b5` | link flags, no `-bundle` for CImg |
| `NatronGitHub/openfx-io` | `407918b0` | upstream, untouched | — |

`tools/mac-build/config.sh` pins the exact commits: Cycles
`5e561fff0086fa72ec637dd22e7689be6262c9a3` (`macos-debug`) and openfx-misc
`3ca4afdfa465bfd7bafcc4158e7e5191b409cb1f` (`macos`).  The Cycles branch is
what `tools/mac-build/03-cycles.sh` clones.  The NanoVDB fix is required with
NanoVDB ≥ 32 (`nanogrid.size()` was removed); the debug reports are env-gated
(`NATRON_DEEP_DEBUG=1`, `NATRON_GUIDING_DEBUG=1`) and are the instrumentation
used to verify deep output and path guiding.

Path guiding is opt-in at run time: set `NATRON_CYCLES_GUIDING=1` to enable the
OpenPGL integrator (default off on every platform, like the other
`NATRON_CYCLES_*` switches).

## Patch series (portable)

```
cycles/       applies to alejandroua/cycles (fork of Niik-l/cycles) @ 6899775
openfx-misc/  applies to NatronGitHub/openfx-misc @ 0abd46b5
```

```sh
git -C ../cycles switch -c macos-debug 6899775
git -C ../cycles am ../Natron/patches/macos/cycles/*.patch
git -C ../openfx-misc switch -c macos 0abd46b5
git -C ../openfx-misc am ../Natron/patches/macos/openfx-misc/*.patch
```

The series is a faithful export of those branches.  To refresh them:

```sh
git -C ../cycles format-patch -o ../Natron/patches/macos/cycles 6899775..HEAD
git -C ../openfx-misc format-patch -o ../Natron/patches/macos/openfx-misc 0abd46b5..HEAD
```

## What the Natron `mac-port` branch changes

- **Build fixes** — `glad`/`<OpenGL/gl3.h>` include order in `Global/GLIncludes.h`
  (without it every legacy entry point is silently skipped), `GLint`
  internalformat in the glad typedefs, `#ifdef NATRON_CYCLES` around
  `KnobPassTable` references and `CyclesRenderPass::refreshSettingsInfo`,
  Alembic guards in `ReadGeo` / `ReadAlembicArchive`, missing `bool` returns in
  `TraceMask.cpp`, `khrplatform.h` placement.
- **Core-profile viewers** — `Gui/GLCompat.{h,cpp}` emulates the fixed-function
  pipeline on macOS's 4.1 core context; the 2D viewer, 3D viewport, VR viewer
  and histogram shaders are ported to `#version 410 core`, and the app sets a
  global 4.1 core `QSurfaceFormat`.  The compat macros are compiled on macOS
  only; Windows/Linux keep the native fixed-function path.
- **wgpu-native / Cycles** — the `elseif(APPLE)` link path and dylib copies for
  SplatRender, FastVolumeRender and the LensDefocus GPU scatter; Cycles deep
  film refresh, OpenSubdiv and runtime opt-in path guiding
  (`NATRON_CYCLES_GUIDING=1`).
- **Runtime fixes** — bounded waits in `Engine/FileSystemModel.cpp` (the Read
  dialog hung for 46 s and looked like a crash), a Read-splat hint, test hooks
  behind the `NATRON_ENABLE_TEST_HOOKS` CMake option (off by default).
- **Packaging** — `Global/MacBundlePaths.h`, `tools/macos-bundle.py`,
  `tools/macos-dmg.sh`, the `.icns` copy, `build-mac/` + `dist/` in `.gitignore`.

The build recipe itself lives in `tools/mac-build/`; see
[`tools/mac-build/README.md`](../../tools/mac-build/README.md).
