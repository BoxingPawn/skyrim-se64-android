#!/usr/bin/env python3
"""Summarise fn-census.tsv (exact entry/step census from fn_capture64.h).

Usage: python3 fn_census_report64.py [--top 20] [fn-census.tsv ...]

Prints: functions counted, total attributed steps, top functions by exclusive
step share, entry-count leaders, and the capture-side exclusion counters that
the capture writes as '# <name>  <value>' lines. Census rows are keyed by
guest entry address, which is the identity .pdata uses on the original image.
"""
import argparse, sys

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("files", nargs="+")
    ap.add_argument("--top", type=int, default=20)
    args = ap.parse_args()
    rows, meta = {}, {}
    for path in args.files:
        with open(path) as f:
            for line in f:
                if line.startswith("#"):
                    parts = line[1:].split()
                    if len(parts) == 2:
                        try: meta[parts[0]] = meta.get(parts[0], 0) + int(parts[1])
                        except ValueError: pass
                    continue
                if line.startswith("reason\t"):
                    continue
                parts = line.rstrip("\n").split("\t")
                if len(parts) < 4:
                    continue
                entry = int(parts[1], 16)
                e = rows.setdefault(entry, [0, 0])
                e[0] += int(parts[2])
                e[1] += int(parts[3])
    total = sum(r[1] for r in rows.values())
    print(f"functions\t{len(rows)}")
    print(f"total_exclusive_steps\t{total}")
    if "total_attributed_steps" in meta:
        print(f"census_total_attributed\t{meta['total_attributed_steps']}")
    print(f"{'entry':>12} {'entries':>10} {'excl_steps':>12} {'share':>8}")
    for entry, (entries, excl) in sorted(rows.items(), key=lambda kv: -kv[1][1])[:args.top]:
        print(f"{entry:#x} {entries:>10} {excl:>12} {excl / total * 100 if total else 0:>7.3f}%")
    for key in ("rows", "bytes", "admitted", "dropped_tail", "dropped_unwind",
                "dropped_dispatch", "dropped_depth", "dropped_budget",
                "dropped_cap", "target_full", "steps_observed"):
        if key in meta:
            print(f"excl\t{key}\t{meta[key]}")

if __name__ == "__main__":
    sys.exit(main())
