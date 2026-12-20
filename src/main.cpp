// main.cpp - concurrent producer/consumer workload simulation.
//
//   10 producer threads submit 100,000 tasks with random priorities while
//   8 persistent workers execute them. At the end we PROVE (not assume) that
//   every task ran exactly once and that the scheduler's counters add up.
//
// Usage: task_scheduler_demo [--producers N] [--workers N] [--tasks N]
//                            [--work N] [--seed N]

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "benchmark.hpp"
#include "task_scheduler.hpp"
#include "thread_pool.hpp"

using namespace ts;

namespace {

struct Config {
    std::size_t producers = 10;
    std::size_t workers = 8;
    std::size_t tasks = 100000;
    std::uint64_t work = 200;  // loop iterations of simulated CPU work per task
    std::uint64_t seed = 42;
};

// A small deterministic CPU-bound computation (a linear congruential generator).
std::uint64_t simulatedWork(std::uint64_t seed, std::uint64_t iterations) {
    std::uint64_t x = seed;
    for (std::uint64_t i = 0; i < iterations; ++i) {
        x = x * 6364136223846793005ULL + 1442695040888963407ULL;
    }
    return x;
}

bool parseArgs(int argc, char** argv, Config& cfg) {
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&](std::uint64_t& out) {
            if (i + 1 >= argc) return false;
            out = std::strtoull(argv[++i], nullptr, 10);
            return true;
        };
        std::uint64_t v = 0;
        if (a == "--producers" && next(v)) cfg.producers = v;
        else if (a == "--workers" && next(v)) cfg.workers = v;
        else if (a == "--tasks" && next(v)) cfg.tasks = v;
        else if (a == "--work" && next(v)) cfg.work = v;
        else if (a == "--seed" && next(v)) cfg.seed = v;
        else {
            std::cerr << "usage: " << argv[0]
                      << " [--producers N] [--workers N] [--tasks N] [--work N] [--seed N]\n";
            return false;
        }
    }
    return cfg.producers > 0 && cfg.workers > 0 && cfg.tasks > 0;
}

}  // namespace

int main(int argc, char** argv) {
    Config cfg;
    if (!parseArgs(argc, argv, cfg)) return 2;

    const std::size_t per_producer = cfg.tasks / cfg.producers;
    const std::size_t total = per_producer * cfg.producers;  // exact multiple of producers

    // Per-task bookkeeping. Task ids are 0..total-1, and producer p owns the
    // contiguous block [p*per_producer, (p+1)*per_producer) -> unique across producers.
    std::vector<std::atomic<std::uint32_t>> run_count(total);  // how many times each task ran
    std::vector<std::uint64_t> result(total, 0);                // each task writes only its own slot
    std::atomic<std::uint64_t> accepted{0};

    const auto env = bench::collectEnvironment();
    std::cout << "== High-Performance Task Scheduler: concurrent workload ==\n"
              << "producers=" << cfg.producers << " workers=" << cfg.workers << " tasks=" << total
              << " work/task=" << cfg.work << " seed=" << cfg.seed << "\n"
              << "machine: " << env.cpu_model << ", " << env.logical_cores << " logical core(s)\n\n";

    TaskScheduler scheduler(total);
    ThreadPool pool(scheduler, cfg.workers);

    // Start gate: all producers begin at the same instant.
    std::mutex gate_m;
    std::condition_variable gate_cv;
    bool go = false;

    bench::Stopwatch wall;
    std::vector<std::thread> producers;
    producers.reserve(cfg.producers);
    for (std::size_t p = 0; p < cfg.producers; ++p) {
        producers.emplace_back([&, p] {
            std::mt19937_64 rng(cfg.seed + p);
            std::uniform_int_distribution<int> prio(0, 99999);
            {
                std::unique_lock<std::mutex> lock(gate_m);
                gate_cv.wait(lock, [&] { return go; });
            }
            for (std::size_t i = 0; i < per_producer; ++i) {
                const TaskId id = p * per_producer + i;
                auto r = scheduler.submitWithId(id, prio(rng), [&, id] {
                    result[id] = simulatedWork(id, cfg.work);
                    run_count[id].fetch_add(1, std::memory_order_relaxed);
                });
                if (r) accepted.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    {
        std::lock_guard<std::mutex> lock(gate_m);
        go = true;
    }
    gate_cv.notify_all();

    for (auto& t : producers) t.join();
    const double submit_ms = wall.elapsedMs();

    scheduler.waitUntilIdle();  // sleeps on a condition variable until all tasks are done
    const double total_ms = wall.elapsedMs();
    pool.shutdown(ShutdownPolicy::Drain);  // join all workers

    // ------------------------------------------------------------ verification
    std::size_t never_ran = 0, ran_twice = 0, wrong_result = 0;
    for (std::size_t id = 0; id < total; ++id) {
        const auto n = run_count[id].load();
        if (n == 0) ++never_ran;
        if (n > 1) ++ran_twice;
        if (n == 1 && result[id] != simulatedWork(id, cfg.work)) ++wrong_result;
    }
    const SchedulerStats st = scheduler.stats();

    const bool ok = accepted == total && never_ran == 0 && ran_twice == 0 && wrong_result == 0 &&
                    st.submitted == total && st.completed == total && st.failed == 0 &&
                    st.pending == 0 && st.running == 0 && st.consistent();

    std::cout << "submitted (accepted): " << st.submitted << " / " << total << "\n"
              << "completed:            " << st.completed << "\n"
              << "failed:               " << st.failed << "\n"
              << "pending / running:    " << st.pending << " / " << st.running << "\n"
              << "never executed:       " << never_ran << "\n"
              << "executed twice:       " << ran_twice << "\n"
              << "wrong results:        " << wrong_result << "\n"
              << "accounting identity:  " << (st.consistent() ? "holds" : "VIOLATED") << "\n\n"
              << "producers finished submitting after " << bench::fmt(submit_ms) << " ms\n"
              << "all tasks finished after            " << bench::fmt(total_ms) << " ms\n"
              << "throughput:                         "
              << bench::fmt(static_cast<double>(total) / (total_ms / 1000.0), 0) << " tasks/s\n"
              << "avg queue wait: "
              << bench::fmt(static_cast<double>(st.total_queue_wait_ns) / static_cast<double>(total) / 1e3)
              << " us, avg execution: "
              << bench::fmt(static_cast<double>(st.total_execution_ns) / static_cast<double>(total) / 1e3)
              << " us\n\n"
              << (ok ? "RESULT: PASS - every task executed exactly once, all threads joined cleanly\n"
                     : "RESULT: FAIL\n");
    return ok ? 0 : 1;
}
