#!/usr/bin/env python3
"""Compare smoke-render.py logs across the three platforms (P3-C).

    python3 tools/parity/compare-smoke.py --out smoke-report.md \
        smoke-windows.log smoke-linux.log smoke-macos.log

Every log must contain `SMOKE RESULT DONE_OK` and matching `SMOKE STATS ...`
lines (from smoke-render.py): image dimensions must match exactly and sampled
RGB stats must agree within tolerance. Exit 0 = parity, 1 = diff.
"""
import argparse
import os
import sys

MEAN_TOL = 5.0
MAX_TOL = 10.0


def platform_of(path):
    low = os.path.basename(path).lower()
    for p in ("windows", "linux", "macos"):
        if p in low:
            return p
    return os.path.basename(path)


def parse(path):
    done = False
    stats = {}
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            line = line.strip()
            if "SMOKE RESULT DONE_OK" in line:
                done = True
            idx = line.find("SMOKE STATS ")
            if idx < 0:
                continue
            parts = line[idx:].split()
            if len(parts) < 4:
                continue
            name = parts[2]
            kv = {}
            for tok in parts[3:]:
                if "=" in tok:
                    k, v = tok.split("=", 1)
                    kv[k] = v
            stats[name] = kv
    return done, stats


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("logs", nargs="+")
    ap.add_argument("--out", default=None)
    ap.add_argument("--mean-tol", type=float, default=MEAN_TOL)
    ap.add_argument("--max-tol", type=float, default=MAX_TOL)
    args = ap.parse_args()

    platforms = {}
    parsed = {}
    for path in args.logs:
        p = platform_of(path)
        platforms[p] = path
        parsed[p] = parse(path)
    ordered = [p for p in ("windows", "linux", "macos") if p in platforms]
    ordered += sorted(p for p in platforms if p not in ordered)

    lines = ["# Cross-platform smoke render comparison", ""]
    # (summary line inserted after the header once counts are known)
    diffs = 0
    for p in ordered:
        done, stats = parsed[p]
        if not done:
            diffs += 1
            lines.append("- `%s`: missing `SMOKE RESULT DONE_OK` (%s)" % (p, platforms[p]))
        if not stats:
            diffs += 1
            lines.append("- `%s`: no `SMOKE STATS` lines found (%s)" % (p, platforms[p]))
    lines.append("")

    names = []
    for p in ordered:
        for n in parsed[p][1]:
            if n not in names:
                names.append(n)

    for name in names:
        keys = []
        for p in ordered:
            for k in parsed[p][1].get(name, {}):
                if k not in keys:
                    keys.append(k)
        lines.append("## %s" % name)
        lines.append("")
        lines.append("| Stat | " + " | ".join(ordered) + " | Result |")
        lines.append("|---|" + "---|" * len(ordered) + "---|")
        for k in keys:
            vals = {p: parsed[p][1].get(name, {}).get(k) for p in ordered}
            if any(v is None for v in vals.values()):
                ok = False
                lines.append("| %s | %s | **MISSING** |" % (k, " | ".join(str(vals[p]) for p in ordered)))
                diffs += 1
                continue
            if k == "dims":
                ok = len(set(vals.values())) == 1
                reason = "PASS" if ok else "**DIFF**"
            else:
                try:
                    nums = [float(v) for v in vals.values()]
                    spread = max(nums) - min(nums)
                    tol = args.mean_tol if "mean" in k else args.max_tol
                    ok = spread <= tol
                    reason = ("PASS" if ok else "**DIFF**") + (" (spread %.2f, tol %.2f)" % (spread, tol))
                except ValueError:
                    ok = len(set(vals.values())) == 1
                    reason = "PASS" if ok else "**DIFF**"
            if not ok:
                diffs += 1
            lines.append("| %s | %s | %s |" % (k, " | ".join(vals[p] for p in ordered), reason))
        lines.append("")

    lines.insert(2, "**Result: %s** (%d diff%s)" % ("PASS" if diffs == 0 else "DIFF", diffs, "" if diffs == 1 else "s"))
    lines.insert(3, "")
    report = "\n".join(lines).rstrip() + "\n"
    if args.out:
        out_dir = os.path.dirname(os.path.abspath(args.out))
        if out_dir and not os.path.isdir(out_dir):
            os.makedirs(out_dir)
        with open(args.out, "w", encoding="utf-8", newline="\n") as f:
            f.write(report)
    sys.stdout.write(report)
    return 1 if diffs else 0


if __name__ == "__main__":
    sys.exit(main())
