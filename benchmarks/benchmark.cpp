// benchmark.cpp - IndexedMinHeap (A) vs. unsorted-vector linear scan (B).
//
// For every task count N the SAME workload is run on both implementations:
//   1. insert    N tasks (ids 1..N, shared pre-generated random priorities)
//   2. update    K = N/10 randomly chosen tasks to new random priorities
//   3. remove    K = N/10 randomly chosen tasks by id
//   4. extract   all remaining N-K tasks in priority order
// Each phase is timed separately with std::chrono::steady_clock; nothing is
// printed or allocated for the benchmark's own sake inside a timed region.
// Both implementations return a checksum of the extraction order; the runner
// aborts if they ever disagree, which proves they did identical work.
//
// Usage: benchmark_runner [--sizes 1000,5000,...] [--iterations N] [--seed N] [--out-dir DIR]

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <numeric>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "benchmark.hpp"
#include "build_info.hpp"
#include "indexed_min_heap.hpp"
#include "linear_scheduler.hpp"

using namespace ts;
using ts::bench::fmt;

namespace {

// ------------------------------------------------------------------ workload
struct Workload {
    std::vector<Priority> priorities;       // priorities[i] belongs to task id i+1
    std::vector<TaskId> update_ids;         // K distinct ids
    std::vector<Priority> update_priorities;
    std::vector<TaskId> remove_ids;         // K distinct ids
};

Workload makeWorkload(std::size_t n, std::uint64_t seed) {
    std::mt19937_64 rng(seed + n);
    // A range of 10,000 values means large N produces many equal priorities,
    // which exercises the deterministic tie-breaking rule in both implementations.
    std::uniform_int_distribution<Priority> prio(0, 9999);

    Workload w;
    w.priorities.resize(n);
    for (auto& p : w.priorities) p = prio(rng);

    std::vector<TaskId> ids(n);
    std::iota(ids.begin(), ids.end(), TaskId(1));
    const std::size_t k = n / 10;

    std::shuffle(ids.begin(), ids.end(), rng);
    w.update_ids.assign(ids.begin(), ids.begin() + static_cast<std::ptrdiff_t>(k));
    w.update_priorities.resize(k);
    for (auto& p : w.update_priorities) p = prio(rng);

    std::shuffle(ids.begin(), ids.end(), rng);
    w.remove_ids.assign(ids.begin(), ids.begin() + static_cast<std::ptrdiff_t>(k));
    return w;
}

struct RunResult {
    double insert_ms = 0, update_ms = 0, remove_ms = 0, extract_ms = 0;
    std::uint64_t checksum = 0;
    double total_ms() const { return insert_ms + update_ms + remove_ms + extract_ms; }
};

template <class Impl>
RunResult runOnce(const Workload& w) {
    const std::size_t n = w.priorities.size();
    const std::size_t k = w.update_ids.size();

    // Setup (NOT timed): build the tasks and the container with reserved capacity.
    std::vector<Task> tasks;
    tasks.reserve(n);
    for (std::size_t i = 0; i < n; ++i) tasks.emplace_back(TaskId(i + 1), w.priorities[i], TaskFunction{});
    Impl impl(n);

    std::size_t inserted = 0, updated = 0, removed = 0, extracted = 0;
    std::uint64_t checksum = 14695981039346656037ULL;  // FNV-1a style, order sensitive
    RunResult r;
    bench::Stopwatch sw;

    for (Task& t : tasks) inserted += impl.insert(std::move(t)) ? 1u : 0u;
    r.insert_ms = sw.elapsedMs();

    sw.restart();
    for (std::size_t i = 0; i < k; ++i) updated += impl.updatePriority(w.update_ids[i], w.update_priorities[i]) ? 1u : 0u;
    r.update_ms = sw.elapsedMs();

    sw.restart();
    for (std::size_t i = 0; i < k; ++i) removed += impl.remove(w.remove_ids[i]).has_value() ? 1u : 0u;
    r.remove_ms = sw.elapsedMs();

    sw.restart();
    while (auto t = impl.extractMin()) {
        checksum = (checksum ^ t->id) * 1099511628211ULL;
        ++extracted;
    }
    r.extract_ms = sw.elapsedMs();

    // Verification (NOT timed).
    if (inserted != n || updated != k || removed != k || extracted != n - k || !impl.empty()) {
        throw std::runtime_error("benchmark workload did not complete correctly");
    }
    r.checksum = checksum;
    return r;
}

// ----------------------------------------------------------------- aggregation
struct Aggregate {
    std::string implementation;
    std::size_t n = 0, k = 0, iterations = 0;
    double insert_ms = 0, update_ms = 0, remove_ms = 0, extract_ms = 0;  // means
    bench::Summary total;                                                 // mean/stddev/min/max
    double insertOps() const { return perSec(n, insert_ms); }
    double updateOps() const { return perSec(k, update_ms); }
    double removeOps() const { return perSec(k, remove_ms); }
    double extractOps() const { return perSec(n - k, extract_ms); }
    double tasksPerSec() const { return perSec(n, total.mean); }
    static double perSec(std::size_t ops, double ms) { return ms > 0 ? static_cast<double>(ops) / (ms / 1000.0) : 0.0; }
};

Aggregate aggregate(const std::string& name, std::size_t n, const std::vector<RunResult>& runs) {
    Aggregate a;
    a.implementation = name;
    a.n = n;
    a.k = n / 10;
    a.iterations = runs.size();
    std::vector<double> ins, upd, rem, ext, tot;
    for (const auto& r : runs) {
        ins.push_back(r.insert_ms); upd.push_back(r.update_ms); rem.push_back(r.remove_ms);
        ext.push_back(r.extract_ms); tot.push_back(r.total_ms());
    }
    a.insert_ms = bench::summarize(ins).mean;
    a.update_ms = bench::summarize(upd).mean;
    a.remove_ms = bench::summarize(rem).mean;
    a.extract_ms = bench::summarize(ext).mean;
    a.total = bench::summarize(tot);
    return a;
}

// ---------------------------------------------------------------------- output
std::ofstream openOut(const std::string& path) {
    std::ofstream f(path);
    if (!f) throw std::runtime_error("cannot write " + path);
    f.setf(std::ios::fixed);
    f.precision(4);
    return f;
}

void writeResultsCsv(const std::string& path, const std::vector<Aggregate>& rows) {
    auto f = openOut(path);
    f << "implementation,tasks,update_remove_ops,iterations,insert_ms,update_ms,remove_ms,extract_ms,"
         "total_ms,total_ms_stddev,total_ms_min,total_ms_max,insert_ops_per_sec,update_ops_per_sec,"
         "remove_ops_per_sec,extract_ops_per_sec,tasks_per_sec\n";
    for (const auto& a : rows) {
        f << a.implementation << ',' << a.n << ',' << a.k << ',' << a.iterations << ',' << a.insert_ms << ','
          << a.update_ms << ',' << a.remove_ms << ',' << a.extract_ms << ',' << a.total.mean << ','
          << a.total.stddev << ',' << a.total.min << ',' << a.total.max << ',' << a.insertOps() << ','
          << a.updateOps() << ',' << a.removeOps() << ',' << a.extractOps() << ',' << a.tasksPerSec() << '\n';
    }
}

struct RawRow { std::string impl; std::size_t n; std::size_t iter; RunResult r; };

void writeRawCsv(const std::string& path, const std::vector<RawRow>& rows) {
    auto f = openOut(path);
    f << "implementation,tasks,iteration,insert_ms,update_ms,remove_ms,extract_ms,total_ms,checksum\n";
    for (const auto& x : rows) {
        f << x.impl << ',' << x.n << ',' << x.iter << ',' << x.r.insert_ms << ',' << x.r.update_ms << ','
          << x.r.remove_ms << ',' << x.r.extract_ms << ',' << x.r.total_ms() << ',' << x.r.checksum << '\n';
    }
}

double ratio(double baseline, double optimized) { return optimized > 0 ? baseline / optimized : 0.0; }

void writeSpeedupCsv(const std::string& path, const std::vector<Aggregate>& heap, const std::vector<Aggregate>& base) {
    auto f = openOut(path);
    f << "tasks,baseline_total_ms,optimized_total_ms,speedup_total,speedup_insert,speedup_update,"
         "speedup_remove,speedup_extract\n";
    for (std::size_t i = 0; i < heap.size(); ++i) {
        f << heap[i].n << ',' << base[i].total.mean << ',' << heap[i].total.mean << ','
          << ratio(base[i].total.mean, heap[i].total.mean) << ','
          << ratio(base[i].insert_ms, heap[i].insert_ms) << ',' << ratio(base[i].update_ms, heap[i].update_ms) << ','
          << ratio(base[i].remove_ms, heap[i].remove_ms) << ',' << ratio(base[i].extract_ms, heap[i].extract_ms) << '\n';
    }
}

std::string withCommas(double v) {
    std::string s = fmt(v, 0);
    for (int i = static_cast<int>(s.size()) - 3; i > 0; i -= 3) s.insert(static_cast<std::size_t>(i), ",");
    return s;
}

void writeSummary(const std::string& path, const std::vector<Aggregate>& heap, const std::vector<Aggregate>& base,
                  std::size_t iterations, std::uint64_t seed) {
    const auto env = bench::collectEnvironment();
    std::ofstream f(path);
    if (!f) throw std::runtime_error("cannot write " + path);

    f << "# Benchmark summary\n\n"
      << "_Generated by `benchmark_runner`; every number below was measured by this executable._\n\n"
      << "## Environment\n\n"
      << "| Item | Value |\n|---|---|\n"
      << "| CPU | " << env.cpu_model << " |\n"
      << "| Logical cores | " << env.logical_cores << " |\n"
      << "| Memory | " << env.memory_mb << " MB |\n"
      << "| OS | " << env.os << " |\n"
      << "| Compiler | " << TS_COMPILER_ID << " " << TS_COMPILER_VERSION << " |\n"
      << "| Build type | " << TS_BUILD_TYPE << " |\n"
      << "| Compiler flags | `" << TS_CXX_FLAGS << "` |\n"
      << "| Sanitizers | " << TS_SANITIZERS << " |\n"
      << "| C++ standard | C++17 |\n"
      << "| sizeof(Task) | " << sizeof(Task) << " bytes |\n\n"
      << "## Configuration\n\n"
      << "* Iterations per task count: **" << iterations << "** (averages reported; std-dev in the CSV), RNG seed " << seed << ".\n"
      << "* Per task count N: insert N tasks, update the priority of N/10 random tasks, remove N/10 random tasks by id, "
         "then extract the remaining 9N/10 tasks in priority order.\n"
      << "* Priorities are uniform random integers in [0, 9999], identical for both implementations "
         "(plenty of ties, resolved FIFO by insertion sequence in both).\n"
      << "* Implementation A: `IndexedMinHeap` (binary heap + id->index hash map). "
         "Implementation B: unsorted `std::vector` with O(n) linear search (`LinearScheduler`).\n"
      << "* Both use the same `Task` type, reserve capacity before timing, run on the same thread, and are built with the same flags. "
         "Runs alternate order (A,B / B,A) to cancel ordering effects.\n"
      << "* Timing: `std::chrono::steady_clock`, one stopwatch per phase, no I/O inside timed regions. "
         "Task construction and result verification are outside the timed regions.\n"
      << "* Correctness cross-check: an order-sensitive checksum of the extraction sequence was compared between A and B on every iteration; "
         "they were identical in all runs.\n\n";

    f << "## Total execution time (ms, mean of " << iterations << " runs)\n\n"
      << "| Tasks | Baseline (linear) | Optimized (heap) | Speedup |\n|---:|---:|---:|---:|\n";
    for (std::size_t i = 0; i < heap.size(); ++i) {
        f << "| " << withCommas(static_cast<double>(heap[i].n)) << " | " << fmt(base[i].total.mean) << " ± " << fmt(base[i].total.stddev)
          << " | " << fmt(heap[i].total.mean) << " ± " << fmt(heap[i].total.stddev) << " | **"
          << fmt(ratio(base[i].total.mean, heap[i].total.mean), 1) << "x** |\n";
    }

    f << "\n## Overall throughput (tasks/second through the full insert-update-remove-extract lifecycle)\n\n"
      << "| Tasks | Baseline | Optimized | Ratio |\n|---:|---:|---:|---:|\n";
    for (std::size_t i = 0; i < heap.size(); ++i) {
        f << "| " << withCommas(static_cast<double>(heap[i].n)) << " | " << withCommas(base[i].tasksPerSec()) << " | "
          << withCommas(heap[i].tasksPerSec()) << " | " << fmt(ratio(heap[i].tasksPerSec(), base[i].tasksPerSec()), 1) << "x |\n";
    }

    auto opTable = [&](const char* title, auto getOps, auto getMs) {
        f << "\n## " << title << "\n\n| Tasks | Baseline ops/s | Heap ops/s | Baseline ms | Heap ms | Speedup |\n|---:|---:|---:|---:|---:|---:|\n";
        for (std::size_t i = 0; i < heap.size(); ++i) {
            f << "| " << withCommas(static_cast<double>(heap[i].n)) << " | " << withCommas(getOps(base[i])) << " | "
              << withCommas(getOps(heap[i])) << " | " << fmt(getMs(base[i])) << " | " << fmt(getMs(heap[i])) << " | "
              << fmt(ratio(getMs(base[i]), getMs(heap[i])), 2) << "x |\n";
        }
    };
    opTable("Insert (N operations)", [](const Aggregate& a) { return a.insertOps(); }, [](const Aggregate& a) { return a.insert_ms; });
    opTable("Extraction (9N/10 operations)", [](const Aggregate& a) { return a.extractOps(); }, [](const Aggregate& a) { return a.extract_ms; });
    opTable("Arbitrary removal by id (N/10 operations)", [](const Aggregate& a) { return a.removeOps(); }, [](const Aggregate& a) { return a.remove_ms; });
    opTable("Priority update (N/10 operations)", [](const Aggregate& a) { return a.updateOps(); }, [](const Aggregate& a) { return a.update_ms; });

    f << "\n_Speedup = baseline time / optimized time. Values below 1.0x mean the baseline is faster for that operation._\n";
}

std::vector<std::size_t> parseSizes(const std::string& s) {
    std::vector<std::size_t> out;
    std::stringstream ss(s);
    for (std::string tok; std::getline(ss, tok, ',');) out.push_back(static_cast<std::size_t>(std::stoull(tok)));
    return out;
}

}  // namespace

int main(int argc, char** argv) {
    std::vector<std::size_t> sizes = {1000, 5000, 10000, 20000, 50000, 100000};
    std::size_t iterations = 5;
    std::uint64_t seed = 12345;
    std::string out_dir = "results";

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (i + 1 >= argc) { std::cerr << "missing value for " << a << "\n"; return 2; }
        const std::string v = argv[++i];
        if (a == "--sizes") sizes = parseSizes(v);
        else if (a == "--iterations") iterations = static_cast<std::size_t>(std::stoull(v));
        else if (a == "--seed") seed = std::stoull(v);
        else if (a == "--out-dir") out_dir = v;
        else { std::cerr << "unknown option " << a << "\n"; return 2; }
    }
    if (sizes.empty() || iterations == 0) return 2;

    std::cout << "benchmark_runner: build=" << TS_BUILD_TYPE << " compiler=" << TS_COMPILER_ID << " "
              << TS_COMPILER_VERSION << " iterations=" << iterations << "\n";

    // Warm-up (discarded): touches code paths, page-faults the allocator, settles CPU frequency.
    {
        const Workload w = makeWorkload(2000, seed);
        (void)runOnce<IndexedMinHeap>(w);
        (void)runOnce<LinearScheduler>(w);
    }

    std::vector<Aggregate> heap_rows, base_rows;
    std::vector<RawRow> raw;
    for (std::size_t n : sizes) {
        const Workload w = makeWorkload(n, seed);
        std::vector<RunResult> heap_runs, base_runs;
        for (std::size_t it = 0; it < iterations; ++it) {
            RunResult h, b;
            if (it % 2 == 0) { h = runOnce<IndexedMinHeap>(w); b = runOnce<LinearScheduler>(w); }
            else             { b = runOnce<LinearScheduler>(w); h = runOnce<IndexedMinHeap>(w); }
            if (h.checksum != b.checksum) {
                std::cerr << "FATAL: implementations disagree on extraction order for n=" << n << "\n";
                return 1;
            }
            heap_runs.push_back(h);
            base_runs.push_back(b);
            raw.push_back({"heap", n, it, h});
            raw.push_back({"linear", n, it, b});
        }
        heap_rows.push_back(aggregate("heap", n, heap_runs));
        base_rows.push_back(aggregate("linear", n, base_runs));
        std::cout << "N=" << n << "  linear " << fmt(base_rows.back().total.mean) << " ms  heap "
                  << fmt(heap_rows.back().total.mean) << " ms  speedup "
                  << fmt(ratio(base_rows.back().total.mean, heap_rows.back().total.mean), 1) << "x" << std::endl;
    }

    // CSV: baseline rows first, then optimized, grouped by implementation.
    std::vector<Aggregate> all = base_rows;
    all.insert(all.end(), heap_rows.begin(), heap_rows.end());
    writeResultsCsv(out_dir + "/benchmark_results.csv", all);
    writeRawCsv(out_dir + "/benchmark_raw.csv", raw);
    writeSpeedupCsv(out_dir + "/benchmark_speedup.csv", heap_rows, base_rows);
    writeSummary(out_dir + "/benchmark_summary.md", heap_rows, base_rows, iterations, seed);
    std::cout << "wrote results to " << out_dir << "/\n";
    return 0;
}
