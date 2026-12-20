#!/usr/bin/env bash
# Build (Release), run all tests, run the 100k-task workload, run the benchmark, plot the graph.
# Usage: scripts/run_all.sh [results_dir]     (default: results)
set -euo pipefail
cd "$(dirname "$0")/.."
RESULTS="${1:-results}"
mkdir -p "$RESULTS"

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j "$(nproc 2>/dev/null || echo 2)"
ctest --test-dir build --output-on-failure
./build/task_scheduler_demo
./build/benchmark_runner --iterations 5 --out-dir "$RESULTS"
python3 scripts/plot_results.py "$RESULTS" || echo "(skipping graph: pip install matplotlib)"
