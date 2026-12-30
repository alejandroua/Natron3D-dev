#!/usr/bin/env python3
"""Compare parity manifests collected from the Windows, Linux and macOS builds.

Usage:
    python3 compare-manifests.py --allowlist allowlist.json \
        --out parity-report.md parity-windows.json parity-linux.json parity-macos.json

Exit status: 0 = at parity (only allow-listed differences), 1 = unexplained
differences, 2 = usage / input error.  Manifests are produced by
collect-manifest.py.
"""
import argparse
import datetime
import fnmatch
import json
import os
import re
import sys

SCHEMA = 1

IGNORED_DEFAULT = {"root", "counts", "schema"}

SCALAR_CHECKS = [
    ("natron.version", "Natron version"),
    ("natron.commit", "Natron commit"),
    ("natron.branch", "Natron branch"),
    ("python.minor", "Python minor"),
    ("python.version", "Python version"),
    ("python.stdlib_dir", "Python stdlib dir"),
    ("cycles.cuda_kernels", "Cycles GPU kernels"),
]

SET_CHECKS = [
    ("pyplugs", "PyPlugs files"),
    ("ocio_configs", "OCIO configs"),
    ("python.stdlib_dirs", "Python stdlib dirs"),
    ("python.site_packages", "site-packages"),
    ("python.dist_packages", "dist-packages"),
    ("python.pyside6_modules", "PySide6 modules"),
]

DICT_CHECKS = [
    ("ofx_bundles", "OFX bundles"),
]

MUST_BE_TRUE = [
    ("launchers.natron", "launcher Natron", lambda m: (m.get("launchers") or {}).get("natron", {}).get("present")),
    ("launchers.renderer", "launcher NatronRenderer", lambda m: (m.get("launchers") or {}).get("renderer", {}).get("present")),
    ("launchers.natron-python", "launcher natron-python", lambda m: (m.get("launchers") or {}).get("natron-python", {}).get("present")),
    ("launchers.natron-mcp", "launcher natron-mcp (MCP stdio shim)", lambda m: (m.get("launchers") or {}).get("natron-mcp", {}).get("present")),
    ("cycles.oidn_device_cpu", "Cycles OIDN CPU device", lambda m: (m.get("cycles") or {}).get("oidn_device_cpu")),
    ("cycles.openpgl", "Cycles OpenPGL", lambda m: (m.get("cycles") or {}).get("openpgl")),
    ("cycles.wgpu", "wgpu GPU support", lambda m: (m.get("cycles") or {}).get("wgpu")),
    ("cycles.fastvolume", "FastVolumeRender GPU node", lambda m: (m.get("cycles") or {}).get("fastvolume")),
]

PACKAGE_KEYS = ["pyside6", "shiboken6", "qtpy", "packaging", "OpenImageIO", "PyOpenColorIO", "imath", "openvdb"]


def dig(obj, path):
    cur = obj
    for part in path.split("."):
        if not isinstance(cur, dict) or part not in cur:
            return None
        cur = cur[part]
    return cur


def flatten(obj, prefix=""):
    out = {}
    if isinstance(obj, dict):
        for k in sorted(obj):
            p = prefix + "." + k if prefix else k
            v = obj[k]
            if isinstance(v, dict):
                out.update(flatten(v, p))
            else:
                out[p] = v
    elif prefix:
        out[prefix] = obj
    return out


def canon(v):
    if isinstance(v, dict):
        return {k: canon(v[k]) for k in sorted(v)}
    if isinstance(v, list):
        return [canon(x) for x in v]
    return v


def norm_set(v):
    if v is None:
        return None
    if isinstance(v, list):
        return sorted(canon(v), key=lambda x: json.dumps(x, sort_keys=True))
    return v


def summarize(v):
    if v is None:
        return "—"
    if isinstance(v, bool):
        return "yes" if v else "NO"
    if isinstance(v, list):
        return "%d item(s)" % len(v)
    if isinstance(v, dict):
        return "%d entry(ies)" % len(v)
    s = str(v)
    if len(s) > 60:
        s = s[:57] + "..."
    return "`%s`" % s.replace("|", "\\|").replace("`", "'")


def set_diff_details(values_by_platform, ordered):
    base_platform = ordered[0]
    base = values_by_platform[base_platform]
    if not isinstance(base, list):
        base = []
    lines = []
    for p in ordered[1:]:
        cur = values_by_platform[p]
        if not isinstance(cur, list):
            lines.append("- `%s`: missing (%r)" % (p, cur))
            continue
        missing = [x for x in base if x not in cur]
        extra = [x for x in cur if x not in base]
        if missing:
            lines.append("- `%s` missing %d: %s" % (p, len(missing), ", ".join("`%s`" % x for x in missing[:20]) + (" …" if len(missing) > 20 else "")))
        if extra:
            lines.append("- `%s` extra %d: %s" % (p, len(extra), ", ".join("`%s`" % x for x in extra[:20]) + (" …" if len(extra) > 20 else "")))
    return lines


def dict_diff_details(values_by_platform, ordered):
    keys = set()
    for p in ordered:
        v = values_by_platform[p]
        if isinstance(v, dict):
            keys.update(v.keys())
    lines = []
    for k in sorted(keys):
        per = {p: (values_by_platform[p] or {}).get(k) if isinstance(values_by_platform[p], dict) else None for p in ordered}
        if len({json.dumps(canon(x), sort_keys=True) for x in per.values()}) > 1:
            lines.append("- `%s`: %s" % (k, "; ".join("%s=%s" % (p, ", ".join(per[p]) if isinstance(per[p], list) else repr(per[p])) for p in ordered)))
    return lines


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("manifests", nargs="+", help="manifest JSON files (one per platform)")
    ap.add_argument("--allowlist", default=None, help="allowlist JSON (see README.md)")
    ap.add_argument("--matrix", default=None, help="version matrix JSON (default: matrix.json next to the allowlist, if present)")
    ap.add_argument("--out", default=None, help="write the Markdown report here")
    ap.add_argument("--json-out", default=None, help="write machine-readable results here")
    args = ap.parse_args()

    if len(args.manifests) < 2:
        sys.exit("need at least two manifests")
    manifests = {}
    for path in args.manifests:
        try:
            with open(path, "r", encoding="utf-8") as f:
                m = json.load(f)
        except Exception as e:  # noqa: BLE001
            sys.exit("cannot read manifest %s: %s" % (path, e))
        if m.get("schema") != SCHEMA:
            sys.exit("unsupported manifest schema in %s: %r" % (path, m.get("schema")))
        p = m.get("platform")
        if not p:
            sys.exit("manifest %s has no platform field" % path)
        if p in manifests:
            sys.exit("duplicate platform %s" % p)
        manifests[p] = m

    ordered = [p for p in ("windows", "linux", "macos") if p in manifests]
    ordered += sorted(p for p in manifests if p not in ordered)

    allow = {"ignore_keys": [], "allowed_differences": {}}
    if args.allowlist:
        try:
            with open(args.allowlist, "r", encoding="utf-8") as f:
                raw = json.load(f)
            allow["ignore_keys"] = list(raw.get("ignore_keys", []))
            allow["allowed_differences"] = dict(raw.get("allowed_differences", {}))
        except Exception as e:  # noqa: BLE001
            sys.exit("cannot read allowlist %s: %s" % (args.allowlist, e))

    # Matrix-driven contract assertions (P2-B): matrix.json carries
    # platform-specific regex patterns for the pinned manifest values. It is
    # picked up automatically when it sits next to the allow-list.
    assertions = {}
    matrix_path = args.matrix
    if not matrix_path and args.allowlist:
        candidate = os.path.join(os.path.dirname(os.path.abspath(args.allowlist)), "matrix.json")
        if os.path.isfile(candidate):
            matrix_path = candidate
    if matrix_path:
        try:
            with open(matrix_path, "r", encoding="utf-8") as f:
                raw_matrix = json.load(f)
            assertions = dict(raw_matrix.get("contract_assertions", {}))
        except Exception as e:  # noqa: BLE001
            sys.exit("cannot read matrix %s: %s" % (matrix_path, e))

    # Build the list of checks: (key, label, kind, getter).
    checks = []
    for key, label in SCALAR_CHECKS:
        checks.append((key, label, "equal", lambda m, k=key: dig(m, k)))
    for key, label in SET_CHECKS:
        checks.append((key, label, "set", lambda m, k=key: dig(m, k)))
    for key, label in DICT_CHECKS:
        checks.append((key, label, "dict", lambda m, k=key: dig(m, k)))
    for key, label, getter in MUST_BE_TRUE:
        checks.append((key, label, "true", getter))
    # Plugin ID list: only asserted when at least one manifest carries it
    # (older pre-P3-D baseline manifests have no plugin_ids field).
    if any(m.get("plugin_ids") is not None for m in manifests.values()):
        checks.append(("plugin_ids", "Plugin IDs", "set", lambda m: m.get("plugin_ids")))
    # OpenUSD helper: only asserted when at least one manifest carries it
    # (older baseline manifests predate the USD merge).
    if any(m.get("usd_helper") is not None for m in manifests.values()):
        checks.append(("usd_helper.version", "OpenUSD helper version", "equal",
                       lambda m: (m.get("usd_helper") or {}).get("version")))
        checks.append(("usd_helper.present", "OpenUSD helper present", "true",
                       lambda m: (m.get("usd_helper") or {}).get("present")))
        checks.append(("usd_helper.pluginfo", "OpenUSD helper plugInfo", "true",
                       lambda m: (m.get("usd_helper") or {}).get("pluginfo")))

    pkg_keys = list(PACKAGE_KEYS)
    for m in manifests.values():
        pk = (m.get("python") or {}).get("packages") or {}
        for k in pk:
            if k != "python" and k not in pkg_keys:
                pkg_keys.append(k)
    for k in pkg_keys:
        checks.append(("python.packages." + k, "Python package " + k, "equal",
                       lambda m, k=k: ((m.get("python") or {}).get("packages") or {}).get(k)))

    # source_refs: compare every leaf observed on any platform.
    ref_leaves = set()
    flat_refs = {}
    for p, m in manifests.items():
        flat = flatten(m.get("source_refs") or {})
        flat_refs[p] = flat
        ref_leaves.update(flat.keys())
    for leaf in sorted(ref_leaves):
        checks.append(("source_refs." + leaf, "Source ref " + leaf, "equal",
                       lambda m, leaf=leaf: flat_refs.get(m.get("platform"), {}).get(leaf)))

    results = []
    for key, label, kind, getter in checks:
        if any(fnmatch.fnmatchcase(key, pat) for pat in allow["ignore_keys"]):
            continue
        vals = {}
        for p in ordered:
            v = getter(manifests[p])
            if kind == "set":
                v = norm_set(v)
            elif kind == "true":
                v = bool(v) if v is not None else None
            elif kind in ("equal", "dict"):
                v = canon(v)
            vals[p] = v

        status = "PASS"
        details = []
        allowed_entry = allow["allowed_differences"].get(key)
        if allowed_entry is not None:
            if allowed_entry.get("ignore"):
                status = "ALLOWED"
                if allowed_entry.get("reason"):
                    details.append("- allowed: %s" % allowed_entry["reason"])
            elif allowed_entry.get("patterns"):
                expected = allowed_entry.get("patterns") or {}

                def as_text(v):
                    if v is None:
                        return ""
                    if isinstance(v, bool):
                        return "true" if v else "false"
                    if isinstance(v, (list, dict)):
                        return json.dumps(v, sort_keys=True)
                    return str(v)

                ok = all(p in expected and re.fullmatch(str(expected[p]), as_text(vals[p])) for p in ordered)
                if ok:
                    status = "ALLOWED"
                else:
                    status = "DIFF"
                    details.append("- does not match allowlisted patterns (expected %s)" % json.dumps(expected, sort_keys=True))
            else:
                expected = allowed_entry.get("values") or {}
                ok = all(p in expected and canon(norm_set(vals[p]) if kind == "set" else vals[p]) == canon(expected[p]) for p in ordered)
                if ok:
                    status = "ALLOWED"
                else:
                    status = "DIFF"
                    details.append("- allowlisted values do not match (expected %s)" % json.dumps(expected, sort_keys=True))
        elif kind == "true":
            if all(vals[p] is True for p in ordered):
                status = "PASS"
            else:
                status = "DIFF"
                details.append("- required on all platforms: " + ", ".join("%s=%s" % (p, vals[p]) for p in ordered))
        else:
            unique = {json.dumps(vals[p], sort_keys=True) for p in ordered}
            if len(unique) == 1 and all(vals[p] is not None for p in ordered):
                status = "PASS"
            else:
                status = "DIFF"
                if kind == "set":
                    details.extend(set_diff_details(vals, ordered))
                elif kind == "dict":
                    details.extend(dict_diff_details(vals, ordered))
                else:
                    details.append("- " + "; ".join("%s=%s" % (p, "—" if vals[p] is None else "`%s`" % vals[p]) for p in ordered))
        results.append({"key": key, "label": label, "kind": kind, "status": status,
                        "values": {p: vals[p] for p in ordered}, "details": details})

    # Matrix contract assertions: validate each platform's value against the
    # matrix pattern ({"<platform>": regex} or {"any": regex}).
    for key in sorted(assertions):
        spec = assertions[key] or {}
        vals = {p: canon(dig(manifests[p], key)) for p in ordered}
        if "any" in spec:
            pats = {p: spec["any"] for p in ordered}
        else:
            pats = {p: spec.get(p) for p in ordered}
        ok = True
        for p in ordered:
            v = vals[p]
            pat = pats.get(p)
            if isinstance(v, bool):
                text = "true" if v else "false"
            elif isinstance(v, (list, dict)):
                text = json.dumps(v, sort_keys=True)
            elif v is None:
                text = ""
            else:
                text = str(v)
            if pat is None or v is None or not re.fullmatch(str(pat), text):
                ok = False
        details = []
        if not ok:
            details.append("- does not match matrix contract patterns (expected %s)" % json.dumps(pats, sort_keys=True))
        results.append({"key": "matrix." + key, "label": "Matrix " + key, "kind": "assert",
                        "status": "PASS" if ok else "DIFF", "values": vals, "details": details})

    n_pass = sum(1 for r in results if r["status"] == "PASS")
    n_allowed = sum(1 for r in results if r["status"] == "ALLOWED")
    n_diff = sum(1 for r in results if r["status"] == "DIFF")

    lines = []
    lines.append("# Cross-platform parity report")
    lines.append("")
    lines.append("Generated: %s" % datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"))
    lines.append("")
    lines.append("Platforms: " + ", ".join("`%s` (%s)" % (p, manifests[p].get("root", "?")) for p in ordered))
    lines.append("")
    lines.append("**Summary:** %d check(s) — %d pass, %d allowed, %d **DIFF**"
                 % (len(results), n_pass, n_allowed, n_diff))
    lines.append("")
    if args.allowlist and allow["allowed_differences"]:
        lines.append("Allow-listed differences: " + ", ".join("`%s`" % k for k in sorted(allow["allowed_differences"])))
        lines.append("")
    lines.append("| Check | " + " | ".join(ordered) + " | Result |")
    lines.append("|---|" + "---|" * len(ordered) + "---|")
    for r in results:
        cells = [r["label"]]
        for p in ordered:
            v = r["values"][p]
            if r["kind"] == "set":
                cells.append("—" if v is None else "%d item(s)" % len(v))
            elif r["kind"] == "dict":
                cells.append("—" if v is None else "%d bundle(s)" % len(v))
            else:
                cells.append(summarize(v))
        cells.append(r["status"] if r["status"] != "DIFF" else "**DIFF**")
        lines.append("| " + " | ".join(cells) + " |")
    lines.append("")
    lines.append("## Differences")
    lines.append("")
    if n_diff == 0:
        lines.append("No unexplained differences: all three platforms are at parity (or only allow-listed differences remain).")
    else:
        for r in results:
            if r["status"] != "DIFF":
                continue
            lines.append("### `%s` — %s" % (r["key"], r["label"]))
            lines.append("")
            for d in r["details"]:
                lines.append(d)
            lines.append("")
    report = "\n".join(lines).rstrip() + "\n"

    if args.out:
        out_dir = os.path.dirname(os.path.abspath(args.out))
        if out_dir and not os.path.isdir(out_dir):
            os.makedirs(out_dir)
        with open(args.out, "w", encoding="utf-8", newline="\n") as f:
            f.write(report)
    if args.json_out:
        with open(args.json_out, "w", encoding="utf-8", newline="\n") as f:
            json.dump({"schema": SCHEMA, "generated": datetime.datetime.now(datetime.timezone.utc).isoformat(),
                       "platforms": ordered, "summary": {"checks": len(results), "pass": n_pass,
                                                          "allowed": n_allowed, "diff": n_diff},
                       "results": results}, f, indent=2, sort_keys=True)
            f.write("\n")
    sys.stdout.write(report)
    return 1 if n_diff else 0


if __name__ == "__main__":
    sys.exit(main())
