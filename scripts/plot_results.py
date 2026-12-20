#!/usr/bin/env python3
"""Plot benchmark results. Reads ONLY the CSV/summary files written by benchmark_runner.

Usage: python3 scripts/plot_results.py [results_dir]
Output: <results_dir>/benchmark_comparison.png
Requires: matplotlib  (pip install matplotlib)
"""
import csv
import re
import sys
from pathlib import Path

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.ticker import FuncFormatter

results = Path(sys.argv[1] if len(sys.argv) > 1 else "results")

rows = list(csv.DictReader(open(results / "benchmark_results.csv")))
data = {"linear": {}, "heap": {}}
for r in rows:
    data[r["implementation"]][int(r["tasks"])] = r

sizes = sorted(data["heap"])
def col(impl, name):
    return [float(data[impl][n][name]) for n in sizes]

# Subtitle: pulled from the summary the benchmark wrote (so it is always the real environment).
summary = (results / "benchmark_summary.md").read_text()
def field(name):
    m = re.search(rf"\| {name} \| (.*?) \|", summary)
    return m.group(1).strip("`") if m else "?"
subtitle = (f"{field('CPU')}, {field('Logical cores')} core(s) | {field('Compiler')} | "
            f"{field('Build type')} {field('Compiler flags')} | {data['heap'][sizes[0]]['iterations']} iterations (mean ± std-dev)")

BASE, OPT = "#d1495b", "#00798c"
fig, axes = plt.subplots(1, 3, figsize=(17, 5.4))
fmt_k = FuncFormatter(lambda v, _: f"{int(v/1000)}k" if v >= 1000 else f"{int(v)}")

# 1) execution time
ax = axes[0]
for impl, label, colr in (("linear", "Baseline: vector + O(n) scan", BASE), ("heap", "Optimized: indexed min-heap", OPT)):
    ax.errorbar(sizes, col(impl, "total_ms"), yerr=col(impl, "total_ms_stddev"), marker="o", color=colr, label=label, capsize=3)
ax.set_xscale("log"); ax.set_yscale("log")
ax.set_xticks(sizes); ax.xaxis.set_major_formatter(fmt_k); ax.minorticks_off()
ax.set_xlabel("Number of tasks"); ax.set_ylabel("Total execution time (ms, log scale)")
ax.set_title("Execution time"); ax.grid(True, which="both", alpha=0.3); ax.legend()

# 2) throughput
ax = axes[1]
for impl, label, colr in (("linear", "Baseline", BASE), ("heap", "Optimized", OPT)):
    ax.plot(sizes, col(impl, "tasks_per_sec"), marker="o", color=colr, label=label)
ax.set_xscale("log"); ax.set_yscale("log")
ax.set_xticks(sizes); ax.xaxis.set_major_formatter(fmt_k); ax.minorticks_off()
ax.set_xlabel("Number of tasks"); ax.set_ylabel("Throughput (tasks/second, log scale)")
ax.set_title("Overall throughput"); ax.grid(True, which="both", alpha=0.3); ax.legend()

# 3) speedup
ax = axes[2]
speed = [b / h for b, h in zip(col("linear", "total_ms"), col("heap", "total_ms"))]
bars = ax.bar([str(n) for n in sizes], speed, color=OPT)
for bar, s in zip(bars, speed):
    ax.text(bar.get_x() + bar.get_width() / 2, bar.get_height(), f"{s:.1f}x", ha="center", va="bottom", fontsize=9)
ax.axhline(1.0, color="black", lw=0.8, ls="--")
ax.set_xlabel("Number of tasks"); ax.set_ylabel("Speedup = baseline time / heap time")
ax.set_title("Speedup of the indexed heap"); ax.grid(True, axis="y", alpha=0.3)

fig.suptitle("High-Performance Task Scheduler: indexed min-heap vs. linear-scan baseline", fontsize=14, fontweight="bold")
fig.text(0.5, 0.005, subtitle, ha="center", fontsize=8.5, color="#444")
fig.tight_layout(rect=(0, 0.03, 1, 0.95))
out = results / "benchmark_comparison.png"
fig.savefig(out, dpi=150)
print("wrote", out)
