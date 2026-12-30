#!/usr/bin/env python3
"""Collect a machine-readable parity manifest from a staged Natron install.

The manifest is what tools/parity/compare-manifests.py compares across the
Windows zip, the Linux AppImage and the macOS DMG.  It is deliberately
stdlib-only and runs on Python 3.8+ (Windows, Linux and macOS).

Usage:
    python3 collect-manifest.py --root <install-tree> --platform windows \
        --probe --refs parity-refs-windows.json --out parity-windows.json

`--root` may be:
  * Windows: the staged install dir (bin/, lib/, Plugins/, Resources/)
  * Linux:   the AppImage AppDir / extracted squashfs-root (usr/...), or the
             package.sh dist/Natron tree (bin/, lib/, Plugins/, Resources/)
  * macOS:   Natron.app, or a directory containing Natron.app (e.g. a mounted
             DMG volume)

`--probe` runs the bundled natron-python and NatronRenderer to record versions
and the Natron commit/branch.  Without it, only filesystem facts are collected.
`--refs` merges a JSON written by collect-refs.sh into `source_refs`.
"""
import argparse
import json
import os
import re
import subprocess
import sys

SCHEMA = 1

VERSION_RE = re.compile(
    r"Natron(?:\s+3D/OpenUSD)?\s+(?:version|v\.)\s*(\S+)\s+at commit\s+([0-9a-fA-F]+)\s+on branch\s+(\S+)"
)

PROBE_CODE = r"""
import json, sys
out = {"python": sys.version.split()[0]}
def probe(name, attrs):
    try:
        m = __import__(name)
    except Exception:
        return "absent"
    for a in attrs:
        v = getattr(m, a, None)
        if isinstance(v, str) and v:
            return v
    return "present"
out["pyside6"] = probe("PySide6", ("__version__",))
out["shiboken6"] = probe("shiboken6", ("__version__",))
out["qtpy"] = probe("qtpy", ("__version__",))
out["packaging"] = probe("packaging", ("__version__",))
out["OpenImageIO"] = probe("OpenImageIO", ("VERSION_STRING", "__version__"))
out["PyOpenColorIO"] = probe("PyOpenColorIO", ("__version__",))
out["imath"] = probe("imath", ("__version__",))
out["openvdb"] = probe("openvdb", ("__version__",))
print("PARITY_JSON:" + json.dumps(out, sort_keys=True))
"""


def norm_rel(path, base):
    return os.path.relpath(path, base).replace(os.sep, "/")


def first_existing(base, rels):
    for rel in rels:
        p = os.path.join(base, rel)
        if os.path.exists(p):
            return p
    return None


def resolve_layout(root, platform):
    root = os.path.abspath(root)
    if platform == "macos":
        app = root
        if os.path.basename(root.rstrip("/\\")).lower() != "natron.app":
            cand = os.path.join(root, "Natron.app")
            if os.path.isdir(cand):
                app = cand
        return {
            "root": app,
            "launchers": {
                "natron": "Contents/MacOS/Natron",
                "renderer": "Contents/MacOS/NatronRenderer",
                "natron-python": "Contents/MacOS/natron-python",
                "natron-mcp": "Contents/MacOS/natron-mcp",
            },
            "ofx": "Contents/PlugIns/OFX",
            "pyplugs": first_existing(app, ["Contents/Resources/PyPlugs", "Contents/PlugIns/PyPlugs"]),
            "ocio": "Contents/Resources/OpenColorIO-Configs",
            "python_lib": "Contents/Resources/python/lib",
            "usd_helper": "Contents/Resources/usdhelper/usdhelper_native",
        }
    if platform == "windows":
        # Convention: executables live in bin/ (macOS keeps Contents/MacOS).
        # Accept the former App/ layout for manifests collected from older builds.
        wbin = "bin" if os.path.exists(os.path.join(root, "bin", "Natron.exe")) else "App"
        return {
            "root": root,
            "launchers": {
                "natron": wbin + "/Natron.exe",
                "renderer": wbin + "/NatronRenderer.exe",
                "natron-python": wbin + "/natron-python.exe",
                "natron-mcp": wbin + "/natron-mcp.exe",
            },
            "ofx": "Plugins/OFX/Natron",
            "pyplugs": "Plugins/PyPlugs",
            "ocio": "Resources/OpenColorIO-Configs",
            "python_lib": "lib",
            "usd_helper": "bin/usdhelper/usdhelper_native.exe",
        }
    # linux: AppImage AppDir (usr/bin/...) or package tree (bin/...)
    prefix = "usr/" if os.path.isdir(os.path.join(root, "usr", "bin")) else ""
    return {
        "root": root,
        "launchers": {
            "natron": prefix + "bin/Natron",
            "renderer": prefix + "bin/NatronRenderer",
            "natron-python": prefix + "bin/natron-python",
            "natron-mcp": prefix + "bin/natron-mcp",
        },
        "ofx": prefix + "Plugins/OFX/Natron",
        "pyplugs": prefix + "Plugins/PyPlugs",
        "ocio": prefix + "Resources/OpenColorIO-Configs",
        "python_lib": prefix + "lib",
        "usd_helper": prefix + "bin/usdhelper/usdhelper_native",
    }


def absolute(root, rel):
    if rel is None:
        return None
    return os.path.join(root, rel)


def collect_launchers(root, layout):
    out = {}
    for name, rel in layout["launchers"].items():
        p = os.path.join(root, rel)
        present = os.path.isfile(p)
        out[name] = {
            "present": present,
            "path": rel if present else None,
            "size": os.path.getsize(p) if present else None,
        }
    return out


def collect_ofx(root, layout):
    ofx_root = absolute(root, layout["ofx"])
    bundles = {}
    if not ofx_root or not os.path.isdir(ofx_root):
        return bundles
    for entry in sorted(os.listdir(ofx_root)):
        bdir = os.path.join(ofx_root, entry)
        if not os.path.isdir(bdir) or not entry.endswith(".ofx.bundle"):
            continue
        name = entry[: -len(".ofx.bundle")]
        files = []
        for base, dirs, names in os.walk(bdir):
            for n in names:
                if n.lower().endswith(".ofx"):
                    files.append(norm_rel(os.path.join(base, n), bdir))
        # Normalise the platform-specific Contents/<arch>/ prefix away: the
        # parity contract is bundle name -> .ofx binary names.
        files = sorted(set(os.path.basename(f) for f in files))
        bundles[name] = files
    return bundles


SKIP_PYPLUG_DIRS = {"__pycache__", ".git", ".github", ".DS_Store"}


def collect_pyplugs(root, layout):
    pdir = absolute(root, layout["pyplugs"])
    files = []
    if not pdir or not os.path.isdir(pdir):
        return files
    for base, dirs, names in os.walk(pdir):
        dirs[:] = sorted(d for d in dirs if d not in SKIP_PYPLUG_DIRS)
        for n in names:
            if n in (".DS_Store",) or n.endswith((".pyc", ".pyo")):
                continue
            files.append(norm_rel(os.path.join(base, n), pdir))
    return sorted(files)


def collect_ocio(root, layout):
    cdir = absolute(root, layout["ocio"])
    if not cdir or not os.path.isdir(cdir):
        return []
    return sorted(
        n for n in os.listdir(cdir)
        if os.path.isdir(os.path.join(cdir, n)) and not n.startswith(".")
    )


def list_top_entries(path, exclude=()):
    if not path or not os.path.isdir(path):
        return []
    out = []
    for n in os.listdir(path):
        if n in exclude or n.startswith("."):
            continue
        p = os.path.join(path, n)
        if n.endswith((".dist-info", ".egg-info")):
            continue
        out.append(n)
    return sorted(out)


def collect_python(root, layout, probe, python_override):
    libdir = absolute(root, layout["python_lib"])
    stdlib_dirs = []
    if libdir and os.path.isdir(libdir):
        stdlib_dirs = sorted(
            d for d in os.listdir(libdir)
            if d.startswith("python3.") and os.path.isdir(os.path.join(libdir, d))
        )
    info = {
        "stdlib_dir": stdlib_dirs[0] if stdlib_dirs else None,
        "minor": None,
        "version": None,
        "stdlib_dirs": [],
        "site_packages": [],
        "dist_packages": [],
        "pyside6_modules": [],
        "packages": {},
    }
    if stdlib_dirs:
        stdlib = os.path.join(libdir, stdlib_dirs[0])
        m = re.match(r"^python(\d+\.\d+)$", stdlib_dirs[0])
        info["minor"] = m.group(1) if m else None
        info["stdlib_dirs"] = list_top_entries(
            stdlib,
            exclude={"site-packages", "dist-packages", "lib-dynload", "__pycache__", "config"},
        )
        sp = os.path.join(stdlib, "site-packages")
        info["site_packages"] = list_top_entries(sp)
        dp = os.path.join(stdlib, "dist-packages")
        info["dist_packages"] = list_top_entries(dp)
        pyside = os.path.join(sp, "PySide6")
        if os.path.isdir(pyside):
            mods = set()
            for n in os.listdir(pyside):
                m2 = re.match(r"^(Qt[A-Za-z0-9_]+)", n)
                if m2:
                    mods.add(m2.group(1))
            info["pyside6_modules"] = sorted(mods)

    if probe:
        runner = python_override or absolute(root, layout["launchers"]["natron-python"])
        if runner and os.path.isfile(runner):
            res = run_capture([runner, "-c", PROBE_CODE], cwd=os.path.dirname(runner), timeout=60)
            for line in res["stdout"].splitlines():
                if line.startswith("PARITY_JSON:"):
                    try:
                        info["packages"] = json.loads(line[len("PARITY_JSON:"):])
                    except Exception:
                        pass
                    break
        versions = info["packages"]
        info["version"] = versions.get("python")
    return info


def collect_natron(root, layout, probe, renderer_override):
    info = {"version": None, "commit": None, "branch": None, "raw": None}
    if not probe:
        return info
    renderer = renderer_override or absolute(root, layout["launchers"]["renderer"])
    if not renderer or not os.path.isfile(renderer):
        return info
    res = run_capture([renderer, "--version"], cwd=os.path.dirname(renderer), timeout=90)
    text = (res["stdout"] + "\n" + res["stderr"]).strip()
    info["raw"] = "\n".join(text.splitlines()[:6])[:2000]
    m = VERSION_RE.search(text)
    if m:
        info["version"] = m.group(1)
        info["commit"] = m.group(2).lower()
        info["branch"] = m.group(3)
    return info


def collect_plugin_ids(root, layout, probe):
    """Run probe-plugins.py next to this script under the bundled renderer."""
    if not probe:
        return None
    renderer = absolute(root, layout["launchers"]["renderer"])
    script = os.path.join(os.path.dirname(os.path.abspath(__file__)), "probe-plugins.py")
    if not renderer or not os.path.isfile(renderer) or not os.path.isfile(script):
        return None
    res = run_capture([renderer, "-t", script], cwd=os.path.dirname(renderer), timeout=180)
    marker = "PARITY_PLUGIN_IDS_JSON:"
    for line in res["stdout"].splitlines():
        idx = line.find(marker)
        if idx >= 0:
            try:
                ids = json.loads(line[idx + len(marker):].strip())
                if isinstance(ids, list):
                    return sorted(set(str(x) for x in ids))
            except Exception:
                pass
    return None


def run_capture(cmd, cwd=None, timeout=60, env_extra=None):
    env = os.environ.copy()
    if env_extra:
        env.update(env_extra)
    try:
        p = subprocess.run(
            cmd, cwd=cwd, env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE, timeout=timeout, text=True, errors="replace",
        )
        return {"returncode": p.returncode, "stdout": p.stdout or "", "stderr": p.stderr or ""}
    except Exception as e:  # noqa: BLE001 - probe failures are recorded, never fatal
        return {"returncode": -1, "stdout": "", "stderr": str(e)}


def binary_has_markers(paths, markers):
    """Return True if any existing binary contains every marker string."""
    for p in paths:
        if not p or not os.path.isfile(p):
            continue
        try:
            with open(p, "rb") as f:
                data = f.read()
        except OSError:
            continue
        if all(m in data for m in markers):
            return True
    return False


def collect_usd_helper(root, layout, probe):
    """Bundled OpenUSD neutral-archive helper (same binary/version on all 3)."""
    rel = layout.get("usd_helper")
    path = absolute(root, rel) if rel else None
    present = bool(path and os.path.isfile(path))
    info = {"present": present, "pluginfo": False, "version": None}
    if not present:
        return info
    helper_dir = os.path.dirname(path)
    plug = os.path.join(helper_dir, "pluginfo")
    if not os.path.isfile(os.path.join(plug, "plugInfo.json")):
        plug = os.path.join(helper_dir, "python", "Lib", "site-packages", "pxr", "pluginfo")
    info["pluginfo"] = os.path.isfile(os.path.join(plug, "plugInfo.json"))
    if not probe:
        return info
    res = run_capture(
        [path, "--version"], cwd=helper_dir, timeout=60,
        env_extra={"ARCH_AVOID_JIT": "1", "PXR_PLUGINPATH_NAME": plug},
    )
    if res["returncode"] == 0:
        lines = [ln.strip() for ln in (res["stdout"] + "\n" + res["stderr"]).splitlines() if ln.strip()]
        if lines and lines[0].startswith("usdhelper_native"):
            info["version"] = lines[0]
    return info


def collect_cycles(root, layout):
    found = {"oidn_device_cpu": [], "openpgl": [], "wgpu": [], "cuda_kernels": []}
    oidn_libs = []
    for base, dirs, names in os.walk(root):
        for n in names:
            low = n.lower()
            if "openimagedenoise_device_cpu" in low:
                found["oidn_device_cpu"].append(norm_rel(os.path.join(base, n), root))
            elif "openimagedenoise" in low:
                oidn_libs.append(os.path.join(base, n))
            if "openpgl" in low:
                found["openpgl"].append(norm_rel(os.path.join(base, n), root))
            elif low == "wgpu_native.dll" or low.startswith("libwgpu_native"):
                found["wgpu"].append(norm_rel(os.path.join(base, n), root))
            elif re.match(r"^kernel_.*\.zst$", low):
                found["cuda_kernels"].append(norm_rel(os.path.join(base, n), root))
    # Linux links wgpu-native statically (wgpu_native.a), so no separate
    # libwgpu_native.so exists in the AppImage.  Detect the compiled-in wgpu /
    # FastVolumeRender code by its symbols/strings in the launcher binaries.
    bins = [
        absolute(root, layout["launchers"]["renderer"]),
        absolute(root, layout["launchers"]["natron"]),
    ]
    fastvolume = binary_has_markers(bins, [b"FastVolumeRender"])
    wgpu_compiled = binary_has_markers(bins, [b"FastVolumeRender", b"wgpuCreateInstance"])
    # Some OIDN builds (macOS conda-forge) compile the CPU device into
    # libOpenImageDenoise itself instead of shipping a separate
    # OpenImageDenoise_device_cpu module (Windows MSYS2 / Linux do ship it).
    oidn_embedded = binary_has_markers(oidn_libs, [b"OIDN_DEVICE_CPU"])
    return {
        "oidn_device_cpu": bool(found["oidn_device_cpu"]) or oidn_embedded,
        "openpgl": bool(found["openpgl"]),
        "wgpu": bool(found["wgpu"]) or wgpu_compiled,
        "fastvolume": fastvolume,
        "cuda_kernels": bool(found["cuda_kernels"]),
    }


def detect_platform(root):
    root = os.path.abspath(root)
    if os.path.exists(os.path.join(root, "bin", "Natron.exe")) or os.path.exists(os.path.join(root, "App", "Natron.exe")):
        return "windows"
    if os.path.exists(os.path.join(root, "Natron.app", "Contents")) or os.path.basename(root).lower() == "natron.app":
        return "macos"
    if os.path.exists(os.path.join(root, "usr", "bin", "Natron")) or os.path.exists(os.path.join(root, "bin", "Natron")):
        return "linux"
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--root", required=True, help="staged install / AppDir / Natron.app")
    ap.add_argument("--platform", choices=["windows", "linux", "macos"], default=None)
    ap.add_argument("--out", required=True, help="manifest JSON output path")
    ap.add_argument("--refs", default=None, help="JSON from collect-refs.sh to merge into source_refs")
    ap.add_argument("--probe", action="store_true", help="run bundled natron-python/NatronRenderer probes")
    ap.add_argument("--python", dest="python_exe", default=None, help="override natron-python path")
    ap.add_argument("--renderer", dest="renderer_exe", default=None, help="override NatronRenderer path")
    args = ap.parse_args()

    if not os.path.isdir(args.root):
        sys.exit("root directory not found: %s" % args.root)
    platform = args.platform or detect_platform(args.root)
    if not platform:
        sys.exit("cannot detect platform layout under %s; pass --platform" % args.root)

    layout = resolve_layout(args.root, platform)
    root = layout["root"]
    if not os.path.isdir(root):
        sys.exit("layout root not found: %s" % root)

    manifest = {
        "schema": SCHEMA,
        "platform": platform,
        "root": os.path.abspath(args.root),
        "launchers": collect_launchers(root, layout),
        "natron": collect_natron(root, layout, args.probe, args.renderer_exe),
        "ofx_bundles": collect_ofx(root, layout),
        "pyplugs": collect_pyplugs(root, layout),
        "ocio_configs": collect_ocio(root, layout),
        "python": collect_python(root, layout, args.probe, args.python_exe),
        "cycles": collect_cycles(root, layout),
        "usd_helper": collect_usd_helper(root, layout, args.probe),
        "plugin_ids": collect_plugin_ids(root, layout, args.probe),
        "source_refs": {},
        "counts": {},
    }

    if args.refs:
        try:
            with open(args.refs, "r", encoding="utf-8") as f:
                refs = json.load(f)
            if isinstance(refs, dict):
                manifest["source_refs"] = refs
        except Exception as e:  # noqa: BLE001
            print("warning: could not read refs %s: %s" % (args.refs, e), file=sys.stderr)

    files = 0
    total = 0
    for base, dirs, names in os.walk(root):
        for n in names:
            p = os.path.join(base, n)
            try:
                total += os.path.getsize(p)
                files += 1
            except OSError:
                pass
    manifest["counts"] = {"files": files, "bytes": total}

    out_dir = os.path.dirname(os.path.abspath(args.out))
    if out_dir and not os.path.isdir(out_dir):
        os.makedirs(out_dir)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        json.dump(manifest, f, indent=2, sort_keys=True)
        f.write("\n")

    natron = manifest["natron"]
    py = manifest["python"]
    print(
        "parity manifest: %s | %d OFX bundle(s) | %d PyPlug file(s) | %d OCIO config(s) | "
        "python %s | Natron %s @ %s"
        % (
            platform,
            len(manifest["ofx_bundles"]),
            len(manifest["pyplugs"]),
            len(manifest["ocio_configs"]),
            py.get("version") or py.get("stdlib_dir"),
            natron.get("version"),
            (natron.get("commit") or "")[:7],
        )
    )
    missing = [k for k, v in manifest["launchers"].items() if not v["present"]]
    if missing:
        print("  launchers missing: " + ", ".join(missing))
    return 0


if __name__ == "__main__":
    sys.exit(main())
