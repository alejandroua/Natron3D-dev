# Verify the addon zip installs + enables in Blender (headless).
import os
import sys
import zipfile

import addon_utils

zip_path = sys.argv[-1]
scripts = os.environ["BLENDER_USER_SCRIPTS"]
addons = os.path.join(scripts, "scripts", "addons")
os.makedirs(addons, exist_ok=True)
with zipfile.ZipFile(zip_path) as z:
    z.extractall(addons)
print("[ziptest] extracted to %s" % addons)
print("[ziptest] listdir:", os.listdir(addons))
print("[ziptest] addons on sys.path:",
      [p for p in sys.path if "addons" in p.lower()])

import importlib  # noqa: E402

importlib.invalidate_caches()   # the dir listing was cached at startup
if not any(a.lower().endswith("scripts\\addons") or
           a.lower().endswith("scripts/addons") for a in sys.path):
    # headless Blender with a redirected user-scripts dir does not put the
    # addons dir on sys.path (a GUI install does — this is test-only)
    sys.path.insert(0, addons)
try:
    addon_utils.enable("natron_livelink", default_set=True, persistent=True)
except Exception as e:
    print("[ziptest] enable raised: %r" % e)
import bpy  # noqa: E402

import natron_livelink  # noqa: E402

ok = True
for prop in ("natron_link_auto_connect", "natron_link_bit_depth",
             "natron_link_config_ready"):
    if not hasattr(bpy.types.Scene, prop):
        print("[ziptest] MISSING prop %s" % prop)
        ok = False
print("[ziptest] enable: %s; props %s" % (
    "OK" if ok else "FAIL", all(hasattr(bpy.types.Scene, p) for p in (
        "natron_link_auto_connect", "natron_link_bit_depth"))))
print("[ziptest] RESULT: %s" % ("OK" if ok else "FAIL"))
