# M0 spike helper: introspect the gpu module API surface of the installed Blender.
# blender.exe --factory-startup --python gpu_api_introspect.py -- --out results/gpu_api.json
import bpy
import gpu
import json
import os
import sys
import types as pytypes

HERE = os.path.dirname(os.path.abspath(__file__))


def out_path():
    argv = sys.argv
    a = argv[argv.index("--") + 1:] if "--" in argv else []
    return a[a.index("--out") + 1] if "--out" in a else os.path.join(HERE, "results", "gpu_api.json")


def sig_of(func):
    try:
        return str(func.__doc__ or "").strip()[:2000]
    except Exception as e:
        return f"<no doc: {e}>"


def main():
    info = {"blender": bpy.app.version_string, "gpu_dir": [n for n in dir(gpu) if not n.startswith("_")]}
    info["gpu_types"] = sorted(n for n in dir(gpu.types) if not n.startswith("_"))
    info["gpu_state"] = sorted(n for n in dir(gpu.state) if not n.startswith("_")) if hasattr(gpu, "state") else []
    if hasattr(gpu, "framebuffer"):
        info["gpu_framebuffer_mod"] = sorted(n for n in dir(gpu.framebuffer) if not n.startswith("_"))
    # find a live framebuffer object and its type/methods
    fb = None
    try:
        fb = gpu.state.active_framebuffer_get()
    except Exception as e:
        info["fb_get_error"] = str(e)
    if fb is not None:
        t = type(fb)
        info["fb_type_name"] = f"{t.__module__}.{t.__qualname__}"
        info["fb_methods"] = sorted(n for n in dir(t) if not n.startswith("_"))
        info["fb_docs"] = {n: sig_of(getattr(t, n)) for n in info["fb_methods"]
                           if callable(getattr(t, n))}
    # offscreen type surface
    try:
        off = gpu.types.GPUOffScreen(64, 64)
        t = type(off)
        info["offscreen_type"] = f"{t.__module__}.{t.__qualname__}"
        info["offscreen_methods"] = sorted(n for n in dir(t) if not n.startswith("_"))
        info["offscreen_docs"] = {n: sig_of(getattr(t, n)) for n in info["offscreen_methods"]
                                  if callable(getattr(t, n))}
        info["offscreen_init_doc"] = sig_of(gpu.types.GPUOffScreen.__init__)
        off.free()
    except Exception as e:
        info["offscreen_error"] = f"{type(e).__name__}: {e}"
        info["offscreen_init_doc"] = sig_of(gpu.types.GPUOffScreen.__init__)
    # texture read doc (for offscreen.texture_color.read path)
    if hasattr(gpu.types, "GPUTexture"):
        info["GPUTexture_read_doc"] = sig_of(gpu.types.GPUTexture.read)
    p = out_path()
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "w") as fh:
        json.dump(info, fh, indent=1)
    try:
        bpy.ops.wm.quit_blender()
    except Exception:
        pass


if __name__ == "__main__":
    main()
