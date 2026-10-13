# Build the Blender-installable addon zip (M3-4).
#
# The zip contains the natron_livelink/ package at its root, ready for
# Blender's Edit > Preferences > Add-ons > Install from disk.
#
# Usage:  python tools\livelink\blender_addon\make_zip.py [out.zip]

import os
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
PKG = os.path.join(HERE, "natron_livelink")
DEFAULT_OUT = os.path.join(HERE, "dist", "natron_livelink.zip")


def build(out_path):
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    files = []
    for root, dirs, names in os.walk(PKG):
        dirs[:] = [d for d in dirs if d != "__pycache__"]
        for n in sorted(names):
            if n.endswith(".pyc"):
                continue
            files.append(os.path.join(root, n))
    with zipfile.ZipFile(out_path, "w", zipfile.ZIP_DEFLATED) as z:
        for f in files:
            arc = os.path.join("natron_livelink", os.path.relpath(f, PKG))
            z.write(f, arc.replace(os.sep, "/"))
    return files


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_OUT
    files = build(out)
    print("wrote %s (%d files)" % (out, len(files)))
    # structural check: the package folder must be at the zip root
    with zipfile.ZipFile(out) as z:
        roots = {n.split("/")[0] for n in z.namelist()}
    assert roots == {"natron_livelink"}, "bad zip layout: %s" % roots
    print("layout OK: natron_livelink/ at zip root")
    return 0


if __name__ == "__main__":
    sys.exit(main())
