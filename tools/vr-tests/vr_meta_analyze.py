"""Assert the VR / 360 spherical metadata files produced by vr_meta_check.py.

Usage: python vr_meta_analyze.py <dir>
Needs the OpenImageIO Python module (MSYS2 mingw python) and ffprobe on PATH.
"""
import os
import subprocess
import sys

import OpenImageIO as oiio

W, H = 1024, 512

FAIL = []


def fail(msg):
    FAIL.append(msg)
    print("  FAIL " + msg)


def ok(msg):
    print("  OK   " + msg)


def raw(path):
    with open(path, "rb") as f:
        return f.read()


def spec_attrs(path):
    inp = oiio.ImageInput.open(path)
    if not inp:
        raise RuntimeError("cannot open %s: %s" % (path, oiio.geterror()))
    spec = inp.spec()
    out = {}
    for i in range(len(spec.extra_attribs)):
        a = spec.extra_attribs[i]
        out[a.name] = a.value
    inp.close()
    return out


def as_text(v):
    if isinstance(v, str):
        return v
    if isinstance(v, bool):
        return "True" if v else "False"
    if isinstance(v, (int, float)):
        return str(int(v)) if float(v).is_integer() else str(v)
    return str(v)


def check_gpano(name, attrs, require_stereo):
    expect = {
        "GPano:ProjectionType": "equirectangular",
        "GPano:FullPanoWidthPixels": str(W),
        "GPano:FullPanoHeightPixels": str(H),
        "GPano:CroppedAreaImageWidthPixels": str(W),
        "GPano:CroppedAreaImageHeightPixels": str(H),
        "GPano:CroppedAreaLeftPixels": "0",
        "GPano:CroppedAreaTopPixels": "0",
        "GPano:StitchingSoftware": "NatronTest",
    }
    good = True
    for k, v in expect.items():
        got = as_text(attrs.get(k, ""))
        if got != v:
            fail("%s: %s = %r, expected %r" % (name, k, got, v))
            good = False
    uv = attrs.get("GPano:UsePanoramaViewer")
    if uv is None or as_text(uv).lower() not in ("true", "1"):
        fail("%s: GPano:UsePanoramaViewer missing/not True (%r)" % (name, uv))
        good = False
    sm = attrs.get("GPano:StereoMode")
    if sm is None:
        if require_stereo:
            fail("%s: GPano:StereoMode missing" % name)
            good = False
    elif as_text(sm) != "top-bottom":
        fail("%s: GPano:StereoMode = %r, expected top-bottom" % (name, as_text(sm)))
        good = False
    if good:
        ok("%s: GPano attributes%s" % (name, " (incl. StereoMode)" if sm is not None else " (no StereoMode)"))


def check_off(name, attrs):
    gp = [k for k in attrs if k.startswith("GPano:")]
    if gp:
        fail("%s: negative control carries GPano attrs %r" % (name, gp))
    else:
        ok("%s: no GPano attributes (negative control)" % name)


def ffprobe(path):
    r = subprocess.run(["ffprobe", "-v", "error", "-show_streams", path],
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                       universal_newlines=True)
    if r.returncode != 0:
        raise RuntimeError("ffprobe failed on %s: %s" % (path, r.stderr.strip()))
    return r.stdout


def check_video(name, path, is_mov, on):
    probe = ffprobe(path)
    data = raw(path)
    if on:
        good = True
        if "side_data_type=Spherical Mapping" not in probe or "projection=equirectangular" not in probe:
            fail("%s: ffprobe does not report Spherical Mapping / equirectangular" % name)
            good = False
        if "side_data_type=Stereo 3D" not in probe:
            fail("%s: ffprobe does not report Stereo 3D side data" % name)
            good = False
        if is_mov:
            for needle in (b"vexu", b"GSpherical", b"StitchingSoftware>NatronTest",
                           b"ProjectionType>equirectangular", b"StereoMode>top-bottom"):
                if needle not in data:
                    fail("%s: missing %r in file bytes" % (name, needle))
                    good = False
        else:
            for needle in (b"sv3d", b"st3d"):
                if needle not in data:
                    fail("%s: missing %r in file bytes" % (name, needle))
                    good = False
        if good:
            ok("%s: ffprobe Spherical Mapping + Stereo 3D side data (%s)" %
               (name, "vexu + GSpherical XMP" if is_mov else "sv3d + st3d"))
    else:
        if "Spherical Mapping" in probe or b"sv3d" in data or b"GSpherical" in data:
            fail("%s: negative control carries spherical metadata" % name)
        else:
            ok("%s: no spherical metadata (negative control)" % name)


def main():
    d = sys.argv[1] if len(sys.argv) > 1 else "."
    try:
        for fmt, require_stereo in (("exr", True), ("png", True), ("jpg", True), ("tif", True)):
            p = os.path.join(d, "vr_on." + fmt)
            if not os.path.isfile(p):
                fail("missing " + p)
                continue
            check_gpano("vr_on." + fmt, spec_attrs(p), require_stereo)
        p_off = os.path.join(d, "vr_off.exr")
        if not os.path.isfile(p_off):
            fail("missing " + p_off)
        else:
            check_off("vr_off.exr", spec_attrs(p_off))

        # XMP / raw attribute bytes in the stills
        for fmt in ("jpg", "tif"):
            p = os.path.join(d, "vr_on." + fmt)
            if os.path.isfile(p):
                data = raw(p)
                if b"http://ns.google.com/photos/1.0/panorama/" not in data or \
                   b"GPano:ProjectionType>equirectangular" not in data or \
                   b"GPano:StereoMode>top-bottom" not in data:
                    fail("vr_on.%s: GPano XMP block missing or incomplete (StereoMode)" % fmt)
        p_png = os.path.join(d, "vr_on.png")
        if os.path.isfile(p_png):
            data = raw(p_png)
            if b"GPano:ProjectionType" not in data or b"top-bottom" not in data or \
               b"XML:com.adobe.xmp" not in data:
                fail("vr_on.png: GPano text / XMP chunks missing")

        # Video metadata
        for ext, on in (("mp4", True), ("mov", True), ("mp4", False)):
            nm = ("vr_on." if on else "vr_off.") + ext
            p = os.path.join(d, nm)
            if not os.path.isfile(p):
                fail("missing " + p)
                continue
            check_video(nm, p, ext == "mov", on)
    except Exception as e:
        fail("exception: %s" % e)

    if FAIL:
        print("  %d failure(s)" % len(FAIL))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
