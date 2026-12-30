#!/usr/bin/env python3
"""Assemble a self-contained Natron.app for macOS.

    python3 tools/macos-bundle.py --build build-mac --out dist

Copies the app, resources, PyPlugs and the OFX bundles into the bundle, then
collects every non-system dylib into Contents/Frameworks, points the Mach-O
images at @rpath, and ad-hoc signs the result. No environment variables are
needed to run it (Global/MacBundlePaths.h derives them from the bundle).
"""

import argparse
import os
import re
import shutil
import struct
import subprocess
import sys

SYSTEM_PREFIXES = ("/usr/lib/", "/System/", "/Library/Apple/")

OTOOL_LINE = re.compile(r"^\s+(\S+) \(compatibility version")


def run(cmd, check=True):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if check and r.returncode != 0:
        raise RuntimeError("%s failed: %s%s" % (" ".join(cmd), r.stdout, r.stderr))
    return r


def deps(path):
    out = run(["otool", "-L", path]).stdout
    res = []
    for line in out.splitlines()[1:]:
        m = OTOOL_LINE.match(line)
        if m:
            res.append(m.group(1))
    return res


def is_macho(path):
    try:
        with open(path, "rb") as f:
            magic = f.read(4)
    except OSError:
        return False
    return magic in (b"\xcf\xfa\xed\xfe", b"\xce\xfa\xed\xfe", b"\xca\xfe\xba\xbe", b"\xbf\xba\xfe\xca")


PYSIDE6_KEEP = ("QtAsyncio", "QtConcurrent", "QtCore", "QtGui", "QtNetwork",
                "QtOpenGL", "QtOpenGLWidgets", "QtWidgets")

STDLIB_SKIP = ("site-packages", "test", "idlelib", "tkinter", "turtledemo",
               "ensurepip", "venv", "pydoc_data", "lib2to3", "__pycache__")


def copy_pyside6(src, dst, keep):
    """Copy only the PySide6 modules on the cross-platform allow-list.

    Full PySide6 drags in Qt modules (3D, Multimedia, Quick3D, WebEngine, ...)
    that are neither bundled nor needed; Linux keeps the same allow-list in
    build-appimage.sh.  Non-Qt support files/dirs (support/, __init__.py, ...)
    are copied; __pycache__ is skipped.
    """
    if not os.path.isdir(src):
        return
    os.makedirs(dst, exist_ok=True)
    for name in sorted(os.listdir(src)):
        s = os.path.join(src, name)
        base = name.split(".")[0]
        if name == "__pycache__":
            continue
        if base.startswith("Qt") and base not in keep:
            continue
        t = os.path.join(dst, name)
        if os.path.isdir(s):
            copy_tree(s, t, skip_dirs=("__pycache__",))
        else:
            shutil.copy2(os.path.realpath(s) if os.path.islink(s) else s, t)


def copy_tree(src, dst, skip_dirs=()):
    if not os.path.isdir(src):
        return
    for root, dirs, files in os.walk(src):
        if skip_dirs:
            dirs[:] = [d for d in dirs if d not in skip_dirs]
        for d in dirs:
            rel = os.path.relpath(os.path.join(root, d), src)
            os.makedirs(os.path.join(dst, rel), exist_ok=True)
        for f in files:
            s = os.path.join(root, f)
            rel = os.path.relpath(s, src)
            t = os.path.join(dst, rel)
            os.makedirs(os.path.dirname(t), exist_ok=True)
            if os.path.islink(s):
                link = os.readlink(s)
                target = os.path.realpath(s)
                src_real = os.path.realpath(src)
                if (not os.path.isabs(link) and os.path.exists(target)
                        and (target == src_real or target.startswith(src_real + os.sep))):
                    # symlink internal to the copied tree: keep it as a symlink
                    if os.path.lexists(t):
                        os.remove(t)
                    os.symlink(link, t)
                    continue
                # Symlink to a target outside the copied tree (e.g. conda
                # fontconfig conf.d -> ../../../share/fontconfig/conf.avail):
                # copy the target's content. Leaving the relative link behind
                # created dangling symlinks in the bundle, which makes
                # codesign --verify fail with "No such file or directory".
                if os.path.exists(target):
                    shutil.copy2(target, t)
                continue
            shutil.copy2(s, t)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--build", default="build-mac")
    ap.add_argument("--out", default="dist")
    ap.add_argument("--env", default=os.path.expanduser("~/miniforge3/envs/natron"))
    ap.add_argument("--full-ocio", action="store_true",
                    help="ship every OCIO config (all Natron-v2.4 configs; aces_1.0.1 alone is ~830 MB)")
    ap.add_argument("--ofx", action="append", metavar="DIR",
                    help="directory holding *.ofx.bundle (repeatable; default: "
                         "~/openfx-io/build/Plugins and ~/openfx-misc/build)")
    ap.add_argument("--pyplugs", action="append", metavar="DIR",
                    help="extra PyPlugs directory merged over build/Plugins/PyPlugs "
                         "(e.g. the pinned community natron-plugins checkout; repeatable)")
    ap.add_argument("--lib-dir", action="append", metavar="DIR",
                    help="extra directory searched for @rpath/@loader_path dylibs "
                         "(e.g. an extra-deps conda prefix lib; repeatable)")
    ap.add_argument("--usdhelper", metavar="DIR", default=None,
                    help="staged OpenUSD helper directory (build-posix.sh stage-posix); "
                         "copied to Contents/Resources/usdhelper")
    args = ap.parse_args()
    if not args.ofx:
        args.ofx = [os.path.expanduser("~/openfx-io/build/Plugins"),
                    os.path.expanduser("~/openfx-misc/build")]

    E = args.env
    root = os.path.dirname(os.path.abspath(args.build))
    app_src = os.path.join(args.build, "App", "Natron.app")
    app = os.path.join(args.out, "Natron.app")
    contents = os.path.join(app, "Contents")
    frameworks = os.path.join(contents, "Frameworks")

    if not os.path.isdir(app_src):
        sys.exit("no %s - build first" % app_src)

    # Never delete --out itself: only the previous Natron.app inside it is
    # replaced. This used to rmtree(args.out), so passing the wrong --out wiped
    # an unrelated directory. Refuse an --out that would replace the build's own
    # app bundle or that points at a filesystem/user root.
    out_abs = os.path.abspath(args.out)
    app_abs = os.path.abspath(app)
    if app_abs == os.path.abspath(app_src) or app_abs == out_abs:
        sys.exit("--out would replace the build's own Natron.app (%s)" % app)
    if out_abs in (os.path.abspath(os.sep), os.path.abspath(os.path.expanduser("~"))):
        sys.exit("refusing to bundle into %s" % args.out)
    os.makedirs(args.out, exist_ok=True)
    if os.path.isdir(app):
        # Finder and Spotlight recreate .DS_Store inside the tree as fast as
        # rmtree deletes it, so its final rmdir dies with ENOTEMPTY ("Directory
        # not empty") before anything is bundled. Retry, clearing whatever came
        # back, and fail with a readable message instead of a traceback.
        for _ in range(3):
            shutil.rmtree(app, ignore_errors=True)
            if not os.path.isdir(app):
                break
            for name in os.listdir(app):
                try:
                    os.remove(os.path.join(app, name))
                except OSError:
                    pass
            try:
                os.rmdir(app)
            except OSError:
                pass
        if os.path.isdir(app):
            sys.exit("cannot clear %s - something keeps writing into it" % app)
    copy_tree(app_src, app)
    # stale intermediate binary from older builds (the real one is Natron)
    stale = os.path.join(contents, "MacOS", "Natron-bin")
    if os.path.exists(stale) and os.path.exists(os.path.join(contents, "MacOS", "Natron")):
        os.remove(stale)

    # natron-python: the Python launcher next to Natron / NatronRenderer, sharing
    # the same Contents/Frameworks dylibs and Contents/Resources/python tree
    # (parity with the Windows App/natron-python.exe and Linux usr/bin/natron-python).
    py_launcher = os.path.join(args.build, "PythonBin", "natron-python")
    if os.path.isfile(py_launcher):
        shutil.copy2(py_launcher, os.path.join(contents, "MacOS", "natron-python"))
    else:
        print("  !! natron-python launcher not found at %s" % py_launcher)

    # natron-mcp: the stdio <-> HTTP shim for MCP clients (parity with the
    # Windows App/natron-mcp.exe and Linux usr/bin/natron-mcp). It is a small
    # QtCore/QtNetwork console executable; the dylib collector below scans
    # every Mach-O already present in Contents/MacOS, so its Qt dependencies
    # are bundled like the other launchers'.
    mcp_shim = os.path.join(args.build, "App", "natron-mcp")
    if os.path.isfile(mcp_shim):
        shutil.copy2(mcp_shim, os.path.join(contents, "MacOS", "natron-mcp"))
    else:
        print("  !! natron-mcp shim not found at %s" % mcp_shim)

    # OpenUSD helper: Contents/Resources/usdhelper (ReadGeo discovers
    # <Contents>/Resources/usdhelper/usdhelper_native). Self-contained from
    # tools/usdhelper/native/build-posix.sh: helper + libusd_ms/libtbb +
    # libpython3.13 + pluginfo with @loader_path rpaths. Kept under Resources
    # (like the Python runtime) so codesign seals it as data instead of
    # treating a directory under Contents/MacOS as nested code.
    usdhelper_dir = None
    if args.usdhelper:
        if os.path.isdir(args.usdhelper) and os.path.isfile(os.path.join(args.usdhelper, "usdhelper_native")):
            usdhelper_dir = os.path.join(contents, "Resources", "usdhelper")
            os.makedirs(os.path.dirname(usdhelper_dir), exist_ok=True)
            if os.path.isdir(usdhelper_dir):
                shutil.rmtree(usdhelper_dir)
            copy_tree(args.usdhelper, usdhelper_dir)
        else:
            print("  !! OpenUSD helper not found: %s" % args.usdhelper)

    # --- resources -------------------------------------------------------
    res = os.path.join(contents, "Resources")
    os.makedirs(res, exist_ok=True)
    copy_tree(os.path.join(root, "Resources"), res)
    ocio_src = os.path.join(args.build, "Resources", "OpenColorIO-Configs")
    ocio_dst = os.path.join(res, "OpenColorIO-Configs")
    if os.path.isdir(ocio_src):
        configs = sorted(os.listdir(ocio_src)) if args.full_ocio else ["natron"]
        for cfg in configs:
            copy_tree(os.path.join(ocio_src, cfg), os.path.join(ocio_dst, cfg))
    copy_tree(os.path.join(E, "etc", "fonts"), os.path.join(res, "etc", "fonts"))
    # CFBundleIconFile is Icon.icns; without the file Finder shows a generic icon
    icon = os.path.join(root, "Gui", "Resources", "Images", "natronIcon.icns")
    if os.path.exists(icon):
        shutil.copy2(icon, os.path.join(res, "Icon.icns"))
    # fontconfig still needs the env's font files on some setups
    fonts_conf = os.path.join(res, "etc", "fonts", "fonts.conf")
    if os.path.exists(fonts_conf):
        txt = open(fonts_conf).read().replace(E, ".")
        open(fonts_conf, "w").write(txt)

    # --- plugins ---------------------------------------------------------
    plugins = os.path.join(contents, "PlugIns")
    os.makedirs(plugins, exist_ok=True)
    # PyPlugs are plain Python/PNG resources, not code: keep them under
    # Resources and expose the historical Contents/PlugIns/PyPlugs path via a
    # relative symlink. A real directory there stops codesign: entries under
    # PlugIns are treated as nested code, so the outer signature fails on the
    # first .png ("code object is not signed at all") and the whole .app stays
    # unsigned.
    pyplugs_skip = ("__pycache__", ".git", ".github")
    pyplugs_src = os.path.join(args.build, "Plugins", "PyPlugs")
    pyplugs_dst = os.path.join(res, "PyPlugs")
    copy_tree(pyplugs_src, pyplugs_dst, skip_dirs=pyplugs_skip)
    for extra in (args.pyplugs or []):
        if os.path.isdir(extra):
            copy_tree(extra, pyplugs_dst, skip_dirs=pyplugs_skip)
        else:
            print("  !! PyPlugs dir not found: %s" % extra)
    if os.path.isdir(pyplugs_dst):
        pyplugs_link = os.path.join(plugins, "PyPlugs")
        if os.path.islink(pyplugs_link) or os.path.exists(pyplugs_link):
            if os.path.isdir(pyplugs_link) and not os.path.islink(pyplugs_link):
                shutil.rmtree(pyplugs_link)
            else:
                os.remove(pyplugs_link)
        os.symlink("../Resources/PyPlugs", pyplugs_link)
    ofx = os.path.join(plugins, "OFX")
    os.makedirs(ofx, exist_ok=True)
    for src in args.ofx:
        if not os.path.isdir(src):
            continue
        for name in os.listdir(src):
            if name.endswith(".ofx.bundle"):
                copy_tree(os.path.join(src, name), os.path.join(ofx, name))

    # --- python ----------------------------------------------------------
    # Keep the Python runtime tree under Resources, not Frameworks: codesign
    # treats every directory under Contents/Frameworks as a nested code bundle
    # and rejects Frameworks/python ("bundle format unrecognized"), which
    # blocked signing the outer app entirely. Global/MacBundlePaths.h points
    # PYTHONHOME at the same Resources/python location.
    pyhome = os.path.join(res, "python")
    # stdlib without site-packages (numpy/pip/setuptools/sqlalchemy are not used
    # by Natron itself and pull openblas/lapack, ~400 MB)
    py_dirs = sorted(d for d in os.listdir(os.path.join(E, "lib"))
                     if d.startswith("python3.") and os.path.isdir(os.path.join(E, "lib", d)))
    if not py_dirs:
        sys.exit("no lib/python3.X directory in %s" % E)
    py_dir = py_dirs[-1]  # e.g. python3.13 (pinned by environment-macos.yml)
    libdst = os.path.join(pyhome, "lib", py_dir)
    for entry in os.listdir(os.path.join(E, "lib", py_dir)):
        if entry in STDLIB_SKIP:
            continue
        src = os.path.join(E, "lib", py_dir, entry)
        dst = os.path.join(libdst, entry)
        if os.path.isdir(src):
            copy_tree(src, dst, skip_dirs=("__pycache__",))
        else:
            os.makedirs(libdst, exist_ok=True)
            shutil.copy2(src, dst) if not os.path.islink(src) else None
    # PySide6/shiboken6 ARE required at runtime: libshiboken imports
    # PySide6.QtCore to initialise the bindings even when no user script uses it.
    # qtpy is what Engine/AppManager.cpp imports on startup to reach the same
    # bindings from the Python side; without it every launch logs
    # "Failed to import qtpy.QtCore" and PyPlugs that use Qt cannot run.
    # packaging is qtpy's only dependency.
    sp = os.path.join(pyhome, "lib", py_dir, "site-packages")
    for pkg in ("PySide6", "shiboken6", "qtpy", "packaging"):
        srcpkg = os.path.join(E, "lib", py_dir, "site-packages", pkg)
        if not os.path.isdir(srcpkg):
            continue
        if pkg == "PySide6":
            copy_pyside6(srcpkg, os.path.join(sp, pkg), PYSIDE6_KEEP)
        else:
            copy_tree(srcpkg, os.path.join(sp, pkg), skip_dirs=("__pycache__",))

    # --- dylibs ----------------------------------------------------------
    os.makedirs(frameworks, exist_ok=True)
    search = [os.path.join(E, "lib"), os.path.join(E, "lib", "qt6", "lib"),
              os.path.join(os.path.expanduser("~"), "openpgl-install", "lib"),
              os.path.join(os.path.expanduser("~"), "wgpu", "lib"),
              os.path.join(args.build, "App", "Natron.app", "Contents", "MacOS"),
              os.path.join(args.build, "Renderer")]
    # Extra dependency prefixes (e.g. natron/extra-deps for Arena's
    # ImageMagick/poppler/SeExpr) come first so @rpath deps resolve there.
    search = [d for d in (args.lib_dir or [])] + search

    def find_lib(name):
        for d in search:
            p = os.path.join(d, name)
            if os.path.exists(p):
                return os.path.realpath(p)
        return None

    machos = []
    for base, dirs, files in os.walk(contents):
        # The OpenUSD helper is self-contained in Resources/usdhelper (its
        # @loader_path rpath resolves libusd_ms/libtbb/libpython beside it);
        # keep the Frameworks dylib collector out of that directory.
        if usdhelper_dir and (base == usdhelper_dir or base.startswith(usdhelper_dir + os.sep)):
            dirs[:] = []
            continue
        for f in files:
            p = os.path.join(base, f)
            if os.path.isfile(p) and not os.path.islink(p) and is_macho(p):
                machos.append(p)

    copied = {}
    queue = list(machos)
    while queue:
        m = queue.pop()
        for dep in deps(m):
            if dep.startswith(SYSTEM_PREFIXES):
                continue
            name = os.path.basename(dep)
            if name == os.path.basename(m) or name.endswith(".ofx"):
                continue  # the image's own install name
            if name not in copied:
                # Absolute install names (Homebrew /usr/local/opt/.../, conda
                # prefix libs) are copied from that exact path when it exists on
                # the build host, avoiding ABI mixups with same-named libs in
                # other prefixes; @rpath/@loader_path names use the search list.
                src = None
                if os.path.isabs(dep) and os.path.exists(dep):
                    src = os.path.realpath(dep)
                if src is None:
                    src = find_lib(name)
                if src is None:
                    print("  !! missing dep %s (needed by %s)" % (name, os.path.basename(m)))
                    continue
                dst = os.path.join(frameworks, name)
                shutil.copy2(src, dst)
                copied[name] = dst
                queue.append(dst)
            dst = copied[name]
            if not dep.startswith("@rpath/"):
                run(["install_name_tool", "-change", dep, "@rpath/" + name, m], check=False)

    # every dylib: identity + rpath so the images find each other
    for name, path in copied.items():
        run(["install_name_tool", "-id", "@rpath/" + name, path], check=False)
        run(["install_name_tool", "-add_rpath", "@loader_path", path], check=False)

    # executables: the app and the CLI renderer
    exes = [os.path.join(contents, "MacOS", n)
            for n in os.listdir(os.path.join(contents, "MacOS"))
            if is_macho(os.path.join(contents, "MacOS", n))]
    renderer_src = os.path.join(args.build, "Renderer", "NatronRenderer")
    if os.path.exists(renderer_src):
        shutil.copy2(renderer_src, os.path.join(contents, "MacOS", "NatronRenderer"))
        exes.append(os.path.join(contents, "MacOS", "NatronRenderer"))
    for exe in exes:
        run(["install_name_tool", "-add_rpath", "@executable_path/../Frameworks", exe], check=False)

    # OFX bundles: their binaries live deeper, add the matching rpath
    for base, dirs, files in os.walk(ofx):
        if not base.endswith("MacOS"):
            continue
        for f in files:
            p = os.path.join(base, f)
            if is_macho(p):
                run(["install_name_tool", "-add_rpath",
                     "@loader_path/../../../../../Frameworks", p], check=False)

    # --- sign (ad hoc) ---------------------------------------------------
    for name, path in copied.items():
        run(["codesign", "--force", "--sign", "-", path], check=False)
    for base, dirs, files in os.walk(ofx):
        for f in files:
            p = os.path.join(base, f)
            if is_macho(p):
                run(["codesign", "--force", "--sign", "-", p], check=False)
    for bundle in list(os.listdir(ofx)) if os.path.isdir(ofx) else []:
        run(["codesign", "--force", "--sign", "-", os.path.join(ofx, bundle)], check=False)
    # Every Mach-O in Contents/MacOS other than the app's own main executable
    # is nested code for the outer bundle and must carry its own signature:
    # NatronRenderer and libwgpu_native.dylib otherwise fail the outer
    # codesign with "code object is not signed at all".
    macos_dir = os.path.join(contents, "MacOS")
    main_exe = os.path.realpath(os.path.join(macos_dir, "Natron"))
    for name in sorted(os.listdir(macos_dir)):
        p = os.path.join(macos_dir, name)
        if os.path.islink(p) or not os.path.isfile(p):
            continue
        if os.path.realpath(p) == main_exe:
            continue
        if is_macho(p):
            run(["codesign", "--force", "--sign", "-", p])
    # OpenUSD helper binaries keep their own ad-hoc signature inside the
    # sealed Resources tree (build-posix.sh already gave them @loader_path
    # rpaths; install-name edits invalidated the wheel's signatures).
    if usdhelper_dir and os.path.isdir(usdhelper_dir):
        for base, dirs, files in os.walk(usdhelper_dir):
            for f in files:
                p = os.path.join(base, f)
                if is_macho(p):
                    run(["codesign", "--force", "--sign", "-", p], check=False)
    # The outer signature must succeed: a silently unsigned .app was shipped
    # because the old directory layout under PlugIns made this call fail.
    run(["codesign", "--force", "--sign", "-", app])
    run(["codesign", "--verify", "--strict", app])

    # --- report ----------------------------------------------------------
    total = 0
    for base, dirs, files in os.walk(app):
        for f in files:
            p = os.path.join(base, f)
            try:
                total += os.path.getsize(p)
            except OSError:
                pass
    print("bundle: %s (%.0f MB, %d dylibs)" % (app, total / 1e6, len(copied)))


if __name__ == "__main__":
    main()
