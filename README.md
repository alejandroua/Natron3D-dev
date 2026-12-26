# Natron fork — 3D / Cycles / Deep / Particles / Volumes / VR / Cross-platform

[![GPL2 License](http://img.shields.io/:license-gpl2-blue.svg?)](LICENSE.txt)

This fork is a significantly reworked version of Natron, based on two repositories:

- [NatronGitHub/Natron](https://github.com/NatronGitHub/Natron) — the open-source node-based 2D compositor
- [Niik-l/Natron](https://github.com/Niik-l/Natron) — adds a 3D system, the Cycles renderer + Cycles deep, a deep-compositing pipeline, a particle system, volumes, and an early 3D camera tracker

The main goal of the reworked code is a common base and feature parity across Linux, Windows and macOS.

The Windows, Linux and macOS releases are built from the same source commit and checked automatically before publishing.

**What matches across all three platforms**
- Same Natron, Cycles and OFX source revisions
- Same 10 OFX bundles, community PyPlugs, full Natron-v2.4 OCIO config set (9 configs) and launchers (`Natron`, `NatronRenderer`, `natron-python`)
- Same 613 plugins and matching headless render smoke-test results
- Every release is gated by an automated parity check; if anything unexplained differs, the release is blocked

**Known, documented differences**
- Python: 3.14 on Windows, 3.13 on Linux and macOS
- Qt/PySide6: 6.11.2 on Windows, 6.8.3 on Linux, 6.12.1 on macOS
- Minor library patch versions differ per platform (listed in [PARITY.md](PARITY.md) and [tools/parity/allowlist.json](tools/parity/allowlist.json))
- Cycles rendering is CPU-only on all three platforms; GPU rendering is not included

**Not included**
- No arm64 builds or G'MIC
- macOS builds are ad-hoc signed, not notarized — on first launch right-click **Open**, or run `xattr -dr com.apple.quarantine /Applications/Natron.app`

Full details: [CROSS-PLATFORM-PARITY-PLAN.md](CROSS-PLATFORM-PARITY-PLAN.md) and [PARITY.md](PARITY.md).

- **Download:** [Releases](https://github.com/alejandroua/Natron3D-dev/releases) — Linux AppImage, Windows portable archive (`.zip`), macOS DMG
- **3D viewport navigation:** Maya/Nuke bindings by default; Blender and legacy presets, colours and startup defaults under Preferences → 3D Viewport ([wiki page](https://github.com/Niik-l/Natron/wiki/3D-Viewport-Preferences))
- **Bugs / ideas:** [Issues](https://github.com/alejandroua/Natron3D-dev/issues) · **Chat / screenshare help:** [Discord](https://discord.gg/vZQNeJHqKB) (confirmed bugs still go to Issues so they stay tracked with the fix)

## A disclaimer

This project is a mix of native code from the original Natron project and vibe-coded additions and optimizations.

## Requirements

- Windows 10 or 11, 64-bit; 64-bit Linux with glibc 2.28 or newer; or macOS 14 (Sonoma) or newer on Intel x86_64 (Apple Silicon via Rosetta 2).
- A GPU with OpenGL 4.3 on Windows/Linux (macOS uses the system OpenGL 4.1 core profile). FastVolumeRender uses wgpu: a Vulkan driver on Windows/Linux, Metal on macOS.
- Cycles renders on the CPU in the shipped builds.

## Installing

**Windows.** Download the `.zip` from the [Releases page](https://github.com/alejandroua/Natron3D-dev/releases), extract it anywhere, and run `App/Natron.exe`. The archive contains Natron (`App/Natron.exe`), `App/NatronRenderer.exe` for command-line rendering, `App/natron-python.exe` for Python scripting, the 10 bundled OpenFX plugins (openfx-io, openfx-misc providing both `Misc.ofx` and `CImg.ofx`, openfx-arena for SVG/PSD/PDF/Krita/CDR import, Text and ImageMagick filters, Nik Kit, and the OFX Lab nodes GridWrap, UVGen, SharpenZ, TimeWarp, ZDefocusZ), the community PyPlugs and the full Natron-v2.4 OCIO config set (9 configs, including ACES 0.1.1/0.7.1/1.0.1). Nothing is written outside the folder except Natron's own settings.

**Linux.** Download the AppImage from the same [Releases page](https://github.com/alejandroua/Natron3D-dev/releases) (each numbered release carries all three platforms, built from the same commit), make it executable and run it:

```sh
chmod +x Natron-2.6-linux-x86_64.AppImage
./Natron-2.6-linux-x86_64.AppImage
```

It bundles the same things as the Windows archive: Qt, Python, OpenImageIO/OpenColorIO, OpenVDB, Cycles, FFmpeg (with x264/x265), the same 10 OpenFX plugins, PyPlugs and the same 9 Natron-v2.4 OCIO configs. It needs only what a desktop provides (X11, Mesa or a vendor GL driver, fontconfig). On a Wayland desktop it runs through XWayland. Inside a container without FUSE, add `--appimage-extract-and-run`. `NatronRenderer` and `natron-python` are inside the AppImage: run `./Natron-*.AppImage --appimage-extract`, then use `squashfs-root/usr/bin/NatronRenderer` and `squashfs-root/usr/bin/natron-python`. Each release names the commit it was built from.

**macOS.** Download the `.dmg` from the same [Releases page](https://github.com/alejandroua/Natron3D-dev/releases), open it, drag `Natron.app` into Applications, and launch it. The build is ad-hoc signed, not notarized, so on first launch right-click `Natron.app` → **Open**, or run:

```sh
xattr -dr com.apple.quarantine /Applications/Natron.app
```

The app is self-contained (no Homebrew or environment variables needed) and includes the same 10 OpenFX plugins, PyPlugs and the full Natron-v2.4 OCIO config set (9 configs, including ACES 0.1.1/0.7.1/1.0.1); `NatronRenderer` and `natron-python` are in `Natron.app/Contents/MacOS/`. It is x86_64 only and runs under Rosetta 2 on Apple Silicon.

**Optional, but recommended:**

- **Optional: ACES 2.0 OCIO config (not bundled).** The archives bundle the 9-config Natron-v2.4 set (`nuke-default`, `blender`, `blender-cycles`, `natron`, `spi-anim`, `spi-vfx`, `aces_0.1.1`, `aces_0.7.1`, `aces_1.0.1`); ACES 2.0 is newer and not part of that set. If your pipeline needs ACES 2.0 — the reference config this fork's GPU OCIO ACES views were tested on — download the ACES 2.0 studio config from the [OpenColorIO-Config-ACES releases](https://github.com/AcademySoftwareFoundation/OpenColorIO-Config-ACES/releases) and point Natron at it: Preferences → Color → OpenColorIO config → Custom, then choose the `.ocio` file. (If an `OCIO` environment variable is set on your machine, Natron offers it as the "Environment variable (OCIO)" entry and uses it by default; picking any other entry overrides the variable for Natron only, so other apps such as Blender keep theirs.)
- **OpenRV** for the *Open in RV* buttons on Write and CyclesRenderPass. Get a build from the [OpenRV releases](https://github.com/AcademySoftwareFoundation/OpenRV/releases), then either set the `NATRON_RV_PATH` environment variable to the executable (`rv.exe` on Windows, `rv` on Linux) or fill in the RV Executable knob on the node. On Linux the OpenRV project publishes no binaries: build it from source (Rocky 8/9 are the supported targets) or use a distribution package, then point `NATRON_RV_PATH` at the resulting `rv`. The buttons themselves are platform-neutral.

To build from source, see [BUILDING.md](BUILDING.md) for Windows (MSYS2 / MinGW with automated scripts under `tools/win-build/`) and Linux (GitHub Actions workflows documented in the same file); macOS build steps are in [tools/mac-build/README.md](tools/mac-build/README.md).

## Contributing

Bugs and feature requests go to this fork's [issue tracker](https://github.com/alejandroua/Natron3D-dev/issues) — the forms ask for the build version, the area involved and your OCIO config, which is usually what's needed to reproduce a report. Bugs that also happen in official Natron belong [upstream](https://github.com/NatronGitHub/Natron/issues).

Development happens on `RB-2.6`; see [GIT_WORKFLOW.md](GIT_WORKFLOW.md) for the branch and commit conventions. Pull requests are welcome against `RB-2.6`.

There's a `.git-hooks` directory in the root with a `pre-commit` hook that checks code style (`astyle`):

```shell
mkdir -p .git/hooks
ln -s ../../.git-hooks/pre-commit .git/hooks/pre-commit
```

---

## About Natron

Natron is a free, open-source (GPLv2) video compositor, similar in functionality to Adobe After Effects, Foundry's Nuke, or Blackmagic Fusion. This fork is based on the NatronGitHub project; everything below is theirs.

- Website: https://natrongithub.github.io
- Source code: https://github.com/NatronGitHub/Natron
- Forum: https://discuss.pixls.us/c/software/natron
- Discord: https://discord.gg/cpMj5p3Fv5
- User documentation: https://natron.readthedocs.io/

### Features

- 32-bit floating-point linear color processing pipeline.
- Color management handled by [OpenColorIO](https://opencolorio.org/).
- Dozens of video and image formats supported such as: H264, DNxHR, EXR, DPX, TIFF, JPG, PNG through [OpenImageIO](https://github.com/OpenImageIO/oiio) and [FFmpeg](https://ffmpeg.org/).
- Support for many free, open-source, and commercial OpenFX plugins—currently almost all features of OpenFX v1.4 are supported.
  - [OpenFX-IO](https://github.com/NatronGitHub/openfx-io), [OpenFX-Misc](https://github.com/NatronGitHub/openfx-misc) and [OpenFX-Arena](https://github.com/NatronGitHub/openfx-arena) (ReadSVG, ReadPSD, ReadPDF, ReadKrita, ReadCDR, Text, ImageMagick filters) are bundled in this fork's releases on all three platforms (Windows, Linux, macOS), plus [nik-kit-natron](https://github.com/Niik-l/nik-kit-natron), the fork's testing ground for new tools (a separate repo so this one stays uncluttered), under the **Nik Kit** menu, and the OFX Lab plugins (GridWrap, UVGen, SharpenZ, TimeWarp, ZDefocusZ); upstream Natron also ships [OpenFX-G'MIC](https://github.com/NatronGitHub/openfx-gmic), which this fork does not build
  - [All OFX products from RevisionFX](http://www.revisionfx.com), [Boris FX](https://borisfx.com/) OpenFX plugins including Sapphire, [Furnace by The Foundry](http://www.thefoundry.co.uk/products/furnace/), and many more.
- Intuitive user interface: Natron aims not to break habits by providing an intuitive and familiar user interface. It is possible to customize and separate the graphical user interface on any number of screens. You can re-use your layouts and share your layout files (.nl).
- Performance: In Natron, anything you do produces real-time feedback in the viewer thanks to the optimized multi-threaded rendering pipeline and support for proxy rendering (computing at a lower resolution to speed up rendering).
- Multi-task: Natron can render multiple graphs at the same time. It can also be used as a background process in headless mode.
- Recover easily from bugs: Natron's auto-save system detects inactivity and saves your work for yourself. Natron is also able to render frames in a separate process, meaning that any crash in the main application would not crash the ongoing render (and the other way around).
- Project files saved in XML and easily editable by humans.
- Fast & interactive viewer - Smooth & accurate zooming/panning even for very large image sizes (tested on 27k x 30k images).
- Real-time playback: Natron offers real-time playback with excellent performance thanks to its RAM/Disk cache. Once a frame is rendered it can be reproduced instantly afterward, even for large image sizes.
- Animate your visual effects: Natron offers a simple and efficient way to deal with keyframes with a very accurate and intuitive Curve Editor as well as a Dope Sheet to quickly edit your motion graphics.
- Command-line rendering: Natron is capable of running without a GUI for batch rendering with scripts or on a render farm.
- Rotoscoping, rotopainting, and tracking support
- Multi-view workflow: Natron saves time by keeping all the views in the same stream. You can separate the views at any time with the OneView node.
- Python scripting integration: parameter expressions, user-defined parameters, node groups as Python scripts, a script editor, Python callbacks on internal events, and PySide integration so the interface is extensible with new menus and windows.
- Multi-channel compositing: Natron can manipulate multi-layered EXR files thanks to OpenImageIO. Users can choose to work with any layer or channel on any node, new custom layers can also be created.
