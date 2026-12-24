#!/usr/bin/env python3
"""Copy only the MINGW64 runtime DLLs a staged Windows install actually needs.

Usage (from MSYS2 MINGW64 bash):
    python3 copy-runtime-dlls.py <mingw-bin> <dest-app> <install-root>

The roots are every staged App/ PE file (exes, Qt plugin DLLs, wgpu_native.dll),
every OFX plugin under <install-root>/Plugins/OFX, and every Python extension
module under <install-root>/lib/python*. Their PE imports are walked
recursively; each imported DLL found in <mingw-bin> is copied into <dest-app>
once. DLLs loaded by name at runtime rather than imported are added explicitly
(OIIO Codec_*.dll, OIDN libOpenImageDenoise_device_*.dll, NSS softokn/freebl/
nssckbi/ssl3).

The old 06-install simply copied every mingw64/bin/*.dll (830+ files, ~1.3 GB):
LLVM, clang, OpenCV, llama, tesseract, ... none of which Natron uses. This
closure is usually ~240 DLLs (~480 MB).
"""
import os
import re
import shutil
import subprocess
import sys

IMPORT_RE = re.compile(r"DLL Name:\s*(\S+)")
# Dynamically loaded by name (not visible in the PE import table).
EXTRA_SOURCE_PATTERNS = (
    re.compile(r"^Codec_.*\.dll$", re.I),
    re.compile(r"^libOpenImageDenoise_device_.*\.dll$", re.I),
    # NSS loads these crypto backends dynamically when poppler initialises it.
    re.compile(r"^(freebl3|softokn3|nssckbi|ssl3)\.dll$", re.I),
)


def pe_imports(path, objdump, env):
    try:
        r = subprocess.run([objdump, "-p", path], capture_output=True,
                           text=True, errors="replace", env=env, timeout=120)
    except Exception:
        return set()
    return {m.group(1).lower() for line in r.stdout.splitlines()
            for m in [IMPORT_RE.search(line)] if m}


def main():
    if len(sys.argv) != 4:
        sys.exit("usage: copy-runtime-dlls.py <mingw-bin> <dest-app> <install-root>")
    source_dir, dest, root = (os.path.abspath(p) for p in sys.argv[1:4])
    if not os.path.isdir(source_dir) or not os.path.isdir(dest):
        sys.exit("source/dest directory missing: %s -> %s" % (source_dir, dest))
    objdump = shutil.which("objdump")
    if not objdump:
        sys.exit("objdump not on PATH (run inside the MSYS2 MINGW64 shell)")
    env = os.environ.copy()

    available = {}
    for f in os.listdir(source_dir):
        if f.lower().endswith(".dll"):
            available[f.lower()] = os.path.join(source_dir, f)

    roots = []
    seen_roots = set()

    def add_root(p):
        if os.path.isfile(p):
            key = os.path.normcase(os.path.abspath(p))
            if key not in seen_roots:
                seen_roots.add(key)
                roots.append(p)

    # Everything already staged in App (exes, Qt plugins, wgpu_native.dll, ...).
    for base, dirs, files in os.walk(dest):
        for f in files:
            if f.lower().endswith((".exe", ".dll", ".pyd")):
                add_root(os.path.join(base, f))

    # OFX plugin binaries.
    ofx_dir = os.path.join(root, "Plugins", "OFX")
    if os.path.isdir(ofx_dir):
        for base, dirs, files in os.walk(ofx_dir):
            for f in files:
                if f.lower().endswith(".ofx"):
                    add_root(os.path.join(base, f))

    # Python extension modules (site-packages, dist-packages, lib-dynload).
    lib_dir = os.path.join(root, "lib")
    if os.path.isdir(lib_dir):
        for entry in os.listdir(lib_dir):
            if not entry.startswith("python"):
                continue
            for base, dirs, files in os.walk(os.path.join(lib_dir, entry)):
                for f in files:
                    if f.lower().endswith((".pyd", ".dll")):
                        add_root(os.path.join(base, f))

    copied = {}
    missing = set()

    # Copy runtime-loaded DLLs from the toolchain even though nothing imports
    # them.  They are root PE files too, so their own imports are walked below.
    for lname, src in sorted(available.items()):
        if any(p.match(os.path.basename(src)) for p in EXTRA_SOURCE_PATTERNS):
            dst = os.path.join(dest, os.path.basename(src))
            if not os.path.exists(dst):
                shutil.copy2(src, dst)
            copied[lname] = dst
            add_root(dst)

    root_count = len(roots)
    queue = list(roots)
    queued = {os.path.normcase(os.path.abspath(p)) for p in queue}
    import_cache = {}

    def get_imports(path):
        if path not in import_cache:
            import_cache[path] = pe_imports(path, objdump, env)
        return import_cache[path]

    while queue:
        path = queue.pop()
        for name in get_imports(path):
            if name in available:
                dst = os.path.join(dest, os.path.basename(available[name]))
                if not os.path.exists(dst):
                    shutil.copy2(available[name], dst)
                copied.setdefault(name, dst)
                key = os.path.normcase(os.path.abspath(dst))
                if key not in queued:
                    queued.add(key)
                    queue.append(dst)
            elif not os.path.exists(os.path.join(dest, name)):
                if not name.startswith(("api-ms-win-", "ext-ms-win-")):
                    missing.add(name)

    print("runtime DLL closure: %d DLL(s) copied from %s "
          "(%d root PE file(s), %d unresolved non-bundle import name(s))"
          % (len(copied), source_dir, root_count, len(missing)))
    if missing:
        print("  non-bundle imports (expected Windows system DLLs): "
              + ", ".join(sorted(missing)))
    if not copied:
        sys.exit("no runtime DLLs copied - staging failed")


if __name__ == "__main__":
    main()
