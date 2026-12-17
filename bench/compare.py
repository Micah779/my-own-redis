#!/usr/bin/env python3
"""Print a markdown table: median of 3 trials, optimized vs baseline."""
import csv, statistics, sys
from collections import defaultdict

def load(path):
    runs = defaultdict(list)          # (clients, depth) -> list of rows
    with open(path) as f:
        for row in csv.DictReader(f):
            runs[(int(row["clients"]), int(row["depth"]))].append(row)
    return {k: {col: statistics.median(float(r[col]) for r in rows)
                for col in ("ops_per_sec", "p50_us", "p99_us", "p999_us")}
            for k, rows in runs.items()}

opt = load(sys.argv[1])
base = load(sys.argv[2])

def pct(new, old):
    return f"{(new - old) / old * 100:+.1f}%"

print("| clients | depth | ops/s base | ops/s opt | Δ ops/s | p50 base (µs) | p50 opt (µs) | p99 base (µs) | p99 opt (µs) | Δ p99 |")
print("|---|---|---|---|---|---|---|---|---|---|")
for key in sorted(opt, key=lambda k: (k[1], k[0])):
    o, b = opt[key], base[key]
    print(f"| {key[0]} | {key[1]} | {b['ops_per_sec']:,.0f} | {o['ops_per_sec']:,.0f} | "
          f"{pct(o['ops_per_sec'], b['ops_per_sec'])} | {b['p50_us']:.1f} | {o['p50_us']:.1f} | "
          f"{b['p99_us']:.1f} | {o['p99_us']:.1f} | {pct(o['p99_us'], b['p99_us'])} |")