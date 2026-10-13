# T-1 — Blender session launcher (no MCP dependency).
#
# Installs/enables the natron_livelink addon for the installed Blender, then
# launches GUI Blender with a generated startup script that sets the agent-mode
# scene properties (auto-connect, bit depth, auto-scrub, auto-quit) so the
# session runs unattended. The process is terminated after --duration.
#
# Usage:
#   python bl_session.py --duration 30 --auto-scrub
#   python bl_session.py --duration 20 --bit-depth RGBA16F

import argparse
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import time

ADDON_SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "blender_addon", "natron_livelink")


def find_blender(explicit=None):
    if explicit:
        return explicit
    env = os.environ.get("NATRON_LIVELINK_BLENDER")
    if env and os.path.isfile(env):
        return env
    pats = [r"C:\Program Files\Blender Foundation\Blender*\blender.exe",
            r"C:\Program Files\Blender Foundation\blender.exe"]
    for pat in pats:
        hits = sorted(glob.glob(pat), reverse=True)
        if hits:
            return hits[0]
    for p in ("blender.exe", "blender"):
        hit = shutil.which(p)
        if hit:
            return hit
    raise SystemExit("blender.exe not found (use --blender-path or "
                     "NATRON_LIVELINK_BLENDER)")


def blender_scripts_addons_dir(blender_exe):
    """User scripts/addons dir for the newest installed Blender version."""
    base = os.path.join(os.environ.get("APPDATA", ""), "Blender Foundation", "Blender")
    if not os.path.isdir(base):
        raise SystemExit("Blender user config dir not found: %s" % base)
    versions = sorted(glob.glob(os.path.join(base, "*")), reverse=True)
    for vdir in versions:
        addons = os.path.join(vdir, "scripts", "addons")
        if os.path.isdir(addons):
            return addons
    raise SystemExit("no scripts/addons dir under %s" % base)


def install_addon(addons_dir):
    dst = os.path.join(addons_dir, "natron_livelink")
    if os.path.isdir(dst):
        shutil.rmtree(dst, ignore_errors=True)
    shutil.copytree(ADDON_SRC, dst)
    return dst


def write_startup_script(path, args):
    lines = [
        "import bpy, addon_utils",
        "addon_utils.enable('natron_livelink', default_set=True, persistent=True)",
        "sc = bpy.context.scene",
        "sc.natron_link_auto_connect = %s" % ("True" if not args.no_auto_connect else "False"),
        "sc.natron_link_auto_quit = %s" % ("True" if args.auto_quit else "False"),
        "sc.natron_link_bit_depth = '%s'" % args.bit_depth,
        "sc.natron_link_scene_name = '%s'" % (args.scene or "blender_addon"),
        "sc.natron_link_min_interval_ms = %d" % args.min_interval,
        "sc.frame_start = %d" % args.frame_start,
        "sc.frame_end = %d" % args.frame_end,
    ]
    if args.gradient:
        lines.append(_GRADIENT_SNIPPET)
    if args.auto_scrub:
        lines.append("sc.natron_link_auto_scrub = True")
    if args.engine:
        lines.append("sc.render.engine = '%s'" % args.engine)
    if args.results_dir:
        lines.append("import os as _os")
        lines.append("_os.makedirs(r'%s', exist_ok=True)" % args.results_dir)
        lines.append("sc.natron_link_results_dir = r'%s'" % args.results_dir)
    # sentinel LAST: the addon's autostart waits for it (the script may
    # yield mid-way, letting the autostart timer fire early)
    lines.append("sc.natron_link_config_ready = True")
    with open(path, "w") as f:
        f.write("\n".join(lines) + "\n")


# M3-2 float round-trip test scene: a Nishita sky (smooth HDR gradient with
# values > 1.0) filling the whole view. An 8-bit display path clamps at 1.0
# and quantizes to <=256 values per channel — the float round-trip must
# preserve both the HDR range and sub-8-bit precision.
_GRADIENT_SNIPPET = '''

def _gradient_scene():
    import bpy
    sc = bpy.context.scene
    # emission gradient plane: raw scene-linear values 0..5, fully controlled
    # (the Nishita sky's raw radiance is physically dim and nearly flat)
    me = bpy.data.meshes.new("GradPlane")
    import bmesh
    bm = bmesh.new()
    bmesh.ops.create_grid(bm, x_segments=1, y_segments=1, size=50)
    bm.to_mesh(me)
    bm.free()
    ob = bpy.data.objects.new("GradPlane", me)
    sc.collection.objects.link(ob)
    mat = bpy.data.materials.new("GradMat")
    mat.use_nodes = True
    nt = mat.node_tree
    nt.nodes.clear()
    mapn = nt.nodes.new("ShaderNodeTexCoord")
    tex = nt.nodes.new("ShaderNodeTexGradient")
    emis = nt.nodes.new("ShaderNodeEmission")
    emis.inputs["Strength"].default_value = 5.0
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    nt.links.new(mapn.outputs["Generated"], tex.inputs["Vector"])
    nt.links.new(tex.outputs["Fac"], emis.inputs["Color"])
    nt.links.new(emis.outputs[0], out.inputs["Surface"])
    me.materials.append(mat)
    for o in list(bpy.data.objects):
        if o != ob:
            try:
                for c in list(o.users_collection):
                    c.objects.unlink(o)
            except Exception:
                pass
    for a in bpy.context.screen.areas:
        if a.type == "VIEW_3D":
            for sp in a.spaces:
                if sp.type == "VIEW_3D":
                    sp.shading.type = "MATERIAL"
                    sp.overlay.show_overlays = False


try:
    _gradient_scene()
except Exception:
    import os, traceback, tempfile
    with open(os.path.join(tempfile.gettempdir(),
                           "natron_livelink_startup_err.txt"), "w") as _f:
        _f.write(traceback.format_exc())
'''


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--blender-path", default="")
    ap.add_argument("--duration", type=float, default=30.0)
    ap.add_argument("--auto-scrub", action="store_true")
    ap.add_argument("--no-auto-connect", action="store_true")
    ap.add_argument("--auto-quit", action="store_true")
    ap.add_argument("--bit-depth", default="RGBA8",
                    choices=["RGBA8", "RGBA16F", "RGBA32F"])
    ap.add_argument("--gradient", action="store_true",
                    help="build the HDR sky-gradient test scene (M3-2)")
    ap.add_argument("--engine", default="")
    ap.add_argument("--scene", default="")
    ap.add_argument("--frame-start", type=int, default=1)
    ap.add_argument("--frame-end", type=int, default=60)
    ap.add_argument("--min-interval", type=int, default=8)
    ap.add_argument("--results-dir", default="")
    ap.add_argument("--no-install", action="store_true",
                    help="skip copying the addon (already installed)")
    args = ap.parse_args()

    blender = find_blender(args.blender_path)
    print("[bl-session] blender: %s" % blender)
    addons_dir = blender_scripts_addons_dir(blender)
    print("[bl-session] addons dir: %s" % addons_dir)
    if not args.no_install:
        dst = install_addon(addons_dir)
        print("[bl-session] addon installed: %s" % dst)

    script = os.path.join(tempfile.gettempdir(), "natron_livelink_startup.py")
    write_startup_script(script, args)
    print("[bl-session] startup script: %s" % script)

    log_path = os.path.join(tempfile.gettempdir(), "natron_livelink_blender.log")
    bl_log = open(log_path, "wb")
    proc = subprocess.Popen([blender, "--python", script],
                            stdout=bl_log, stderr=subprocess.STDOUT)
    print("[bl-session] blender pid %d — running for %.0fs (console: %s)"
          % (proc.pid, args.duration, log_path))
    # the harness kills Blender by PID (killing this wrapper would orphan it)
    if args.results_dir:
        try:
            with open(os.path.join(args.results_dir, "blender.pid"), "w") as f:
                f.write(str(proc.pid))
        except OSError:
            pass
    t0 = time.time()
    try:
        while time.time() - t0 < args.duration:
            if proc.poll() is not None:
                print("[bl-session] blender exited early (rc=%s)" % proc.returncode)
                break
            time.sleep(0.5)
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                proc.kill()
    print("[bl-session] done")


if __name__ == "__main__":
    main()
