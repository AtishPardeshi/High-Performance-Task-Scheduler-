// Multi-threaded correctness tests: concurrent submission, concurrent execution,
// exactly-once semantics, shutdown races and a 100,000-task stress test.
#include <atomic>
#include <chrono>
#include <mutex>
#include <condition_variable>
#include <random>
#include <thread>
#include <vector>

#include "task_scheduler.hpp"
#include "test_framework.hpp"
#include "thread_pool.hpp"

using namespace ts;
using namespace std::chrono_literals;

namespace {
constexpr auto kLongWait = 120s;  // only reached if something deadlocks

// Releases all threads at the same moment so submissions genuinely overlap.
class StartGate {
public:
    void open() {
        { std::lock_guard<std::mutex> l(m_); open_ = true; }
        cv_.notify_all();
    }
    void wait() {
        std::unique_lock<std::mutex> l(m_);
        cv_.wait(l, [this] { return open_; });
    }
private:
    std::mutex m_;
    std::condition_variable cv_;
    bool open_ = false;
};

struct Counters {
    explicit Counters(std::size_t n) : runs(n) {}
    std::vector<std::atomic<std::uint8_t>> runs;  // runs[id] = how often task `id` executed
    std::size_t notExactlyOnce() const {
        std::size_t bad = 0;
        for (const auto& r : runs) if (r.load() != 1) ++bad;
        return bad;
    }
};

// Submit `total` tasks from `producers` threads (ids 0..total-1, split by range).
// Returns the number of accepted submissions.
std::size_t runProducers(TaskScheduler& s, Counters& c, std::size_t producers, std::size_t total,
                         unsigned seed) {
    std::atomic<std::size_t> accepted{0};
    StartGate gate;
    std::vector<std::thread> threads;
    const std::size_t per = total / producers;
    for (std::size_t p = 0; p < producers; ++p) {
        threads.emplace_back([&, p] {
            std::mt19937 rng(seed + static_cast<unsigned>(p));
            gate.wait();
            for (std::size_t i = 0; i < per; ++i) {
                const std::size_t id = p * per + i;
                auto r = s.submitWithId(id, int(rng() % 1000), [&c, id] { ++c.runs[id]; });
                if (r) ++accepted;
            }
        });
    }
    gate.open();
    for (auto& t : threads) t.join();
    return accepted.load();
}
}  // namespace

TEST(concurrent_submission_loses_nothing_and_stays_ordered) {
    TaskScheduler s;  // no workers: inspect the queue after producers finish
    Counters c(8 * 5000);
    CHECK_EQ(runProducers(s, c, 8, 8 * 5000, 1), std::size_t(40000));
    auto st = s.stats();
    CHECK_EQ(st.submitted, std::uint64_t(40000));
    CHECK_EQ(st.pending, std::uint64_t(40000));
    CHECK(st.consistent());

    s.shutdown();
    Task t, prev;
    bool first = true;
    std::size_t popped = 0;
    while (s.waitAndPop(t)) {
        if (!first) CHECK(!higherPriority(t, prev));  // globally sorted despite concurrent inserts
        t.execute();
        s.taskFinished(t, true, "", 0ns, 0ns);
        prev = t;
        first = false;
        ++popped;
    }
    CHECK_EQ(popped, std::size_t(40000));
    CHECK_EQ(c.notExactlyOnce(), std::size_t(0));
}

TEST(concurrent_duplicate_ids_are_accepted_exactly_once) {
    TaskScheduler s;  // no workers, so accepted ids stay pending
    constexpr std::size_t kThreads = 8, kIds = 2000;
    std::atomic<std::size_t> accepted{0};
    StartGate gate;
    std::vector<std::thread> threads;
    for (std::size_t t = 0; t < kThreads; ++t) {
        threads.emplace_back([&] {
            gate.wait();
            for (TaskId id = 0; id < kIds; ++id) {  // every thread submits the SAME ids
                if (s.submitWithId(id, 1, [] {})) ++accepted;
            }
        });
    }
    gate.open();
    for (auto& t : threads) t.join();
    CHECK_EQ(accepted.load(), kIds);
    auto st = s.stats();
    CHECK_EQ(st.submitted, std::uint64_t(kIds));
    CHECK_EQ(st.rejected, std::uint64_t(kThreads * kIds - kIds));
    CHECK_EQ(st.pending, std::uint64_t(kIds));
    CHECK(st.consistent());
}

TEST(concurrent_execution_runs_each_task_exactly_once) {
    constexpr std::size_t kTotal = 40000;
    TaskScheduler s(kTotal);
    Counters c(kTotal);
    {
        ThreadPool pool(s, 8);  // workers are already waiting when producers start
        CHECK_EQ(runProducers(s, c, 4, kTotal, 7), kTotal);
        CHECK(s.waitUntilIdleFor(kLongWait));
    }
    CHECK_EQ(c.notExactlyOnce(), std::size_t(0));
    auto st = s.stats();
    CHECK_EQ(st.submitted, std::uint64_t(kTotal));
    CHECK_EQ(st.completed, std::uint64_t(kTotal));
    CHECK_EQ(st.failed, std::uint64_t(0));
    CHECK_EQ(st.pending, std::uint64_t(0));
    CHECK_EQ(st.running, std::uint64_t(0));
}

TEST(stats_snapshots_are_always_consistent_while_running) {
    constexpr std::size_t kTotal = 20000;
    TaskScheduler s;
    Counters c(kTotal);
    std::atomic<bool> done{false};
    std::atomic<int> violations{0};
    std::atomic<int> snapshots{0};
    std::thread observer([&] {
        while (!done.load()) {
            if (!s.stats().consistent()) ++violations;
            ++snapshots;
            std::this_thread::sleep_for(50us);
        }
    });
    {
        ThreadPool pool(s, 4);
        runProducers(s, c, 4, kTotal, 11);
        CHECK(s.waitUntilIdleFor(kLongWait));
    }
    done = true;
    observer.join();
    CHECK_EQ(violations.load(), 0);
    CHECK(snapshots.load() > 0);
    CHECK_EQ(c.notExactlyOnce(), std::size_t(0));
}

TEST(workers_sleep_when_idle_and_wake_for_new_work) {
    TaskScheduler s;
    std::atomic<int> ran{0};
    ThreadPool pool(s, 4);
    for (int round = 0; round < 20; ++round) {
        std::this_thread::sleep_for(2ms);  // workers go to sleep on the condition variable
        for (int i = 0; i < 10; ++i) s.submit(0, [&ran] { ++ran; });
        CHECK(s.waitUntilIdleFor(kLongWait));
        CHECK_EQ(ran.load(), (round + 1) * 10);
    }
}

TEST(shutdown_while_producers_are_submitting) {
    // Producers keep submitting while shutdown(Drain) happens. Every ACCEPTED task
    // must run; everything else must have been cleanly REJECTED.
    TaskScheduler s;
    std::atomic<std::uint64_t> accepted{0}, attempted{0}, executed{0};
    std::atomic<bool> stop{false};
    ThreadPool pool(s, 4);
    std::vector<std::thread> producers;
    for (int p = 0; p < 4; ++p) {
        producers.emplace_back([&] {
            while (!stop.load()) {
                ++attempted;
                if (s.submit(0, [&executed] { ++executed; })) ++accepted;
                else stop = true;  // rejected => shutdown has begun
            }
        });
    }
    std::this_thread::sleep_for(30ms);
    pool.shutdown(ShutdownPolicy::Drain);
    stop = true;
    for (auto& t : producers) t.join();

    CHECK(accepted.load() > 0);
    CHECK_EQ(executed.load(), accepted.load());
    auto st = s.stats();
    CHECK_EQ(st.submitted, accepted.load());
    CHECK_EQ(st.completed, accepted.load());
    CHECK_EQ(st.submitted + st.rejected, attempted.load());
    CHECK(st.consistent());
}

TEST(discard_shutdown_under_load_accounts_for_every_task) {
    TaskScheduler s;
    constexpr std::size_t kTotal = 30000;
    Counters c(kTotal);
    std::uint64_t submitted_before_stop = 0;
    {
        ThreadPool pool(s, 4);
        submitted_before_stop = runProducers(s, c, 3, kTotal, 3);
        pool.shutdown(ShutdownPolicy::Discard);  // some tasks ran, the rest were discarded
    }
    auto st = s.stats();
    CHECK_EQ(st.submitted, submitted_before_stop);
    CHECK_EQ(st.completed + st.discarded, st.submitted);
    CHECK_EQ(st.pending, std::uint64_t(0));
    CHECK_EQ(st.running, std::uint64_t(0));
    for (const auto& r : c.runs) CHECK(r.load() <= 1);  // never twice
    std::uint64_t executed = 0;
    for (const auto& r : c.runs) executed += r.load();
    CHECK_EQ(executed, st.completed);
}

TEST(mixed_failures_under_concurrency_are_all_counted) {
    constexpr std::size_t kTotal = 20000;
    TaskScheduler s;
    std::atomic<std::uint64_t> ok{0};
    {
        ThreadPool pool(s, 6);
        std::vector<std::thread> producers;
        for (int p = 0; p < 4; ++p) {
            producers.emplace_back([&, p] {
                for (std::size_t i = 0; i < kTotal / 4; ++i) {
                    if ((i + std::size_t(p)) % 3 == 0) s.submit(1, [] { throw std::runtime_error("fail"); });
                    else s.submit(1, [&ok] { ++ok; });
                }
            });
        }
        for (auto& t : producers) t.join();
        CHECK(s.waitUntilIdleFor(kLongWait));
    }
    auto st = s.stats();
    CHECK_EQ(st.completed + st.failed, std::uint64_t(kTotal));
    CHECK_EQ(st.completed, ok.load());
    CHECK(st.failed > 0);
    CHECK(st.consistent());
}

TEST(concurrent_cancel_and_reprioritize_keep_accounting_exact) {
    constexpr std::size_t kTotal = 20000;
    TaskScheduler s;
    Counters c(kTotal);
    std::atomic<std::uint64_t> cancelled_ok{0};
    {
        ThreadPool pool(s, 4);
        std::thread canceller([&] {
            std::mt19937 rng(77);
            for (int i = 0; i < 20000; ++i) {
                const TaskId id = rng() % kTotal;
                if (i % 2 == 0) { if (s.cancel(id)) ++cancelled_ok; }
                else s.reprioritize(id, -1);
            }
        });
        runProducers(s, c, 4, kTotal, 5);
        canceller.join();
        CHECK(s.waitUntilIdleFor(kLongWait));
    }
    auto st = s.stats();
    CHECK_EQ(st.cancelled, cancelled_ok.load());
    CHECK_EQ(st.completed + st.cancelled, st.submitted);
    std::uint64_t executed = 0;
    for (const auto& r : c.runs) { CHECK(r.load() <= 1); executed += r.load(); }
    CHECK_EQ(executed, st.completed);
}

// ---------------------------------------------------------------- stress
// 100,000 tasks, 10 producers, 8 workers, random priorities, a few failing tasks.
TEST(stress_100k_tasks_10_producers_8_workers) {
    constexpr std::size_t kProducers = 10, kPer = 10000, kTotal = kProducers * kPer;
    TaskScheduler s(kTotal);
    Counters c(kTotal);
    std::atomic<std::uint64_t> checksum{0};
    {
        ThreadPool pool(s, 8);
        StartGate gate;
        std::vector<std::thread> producers;
        for (std::size_t p = 0; p < kProducers; ++p) {
            producers.emplace_back([&, p] {
                std::mt19937 rng(1000 + unsigned(p));
                gate.wait();
                for (std::size_t i = 0; i < kPer; ++i) {
                    const std::size_t id = p * kPer + i;
                    const bool bad = (id % 5000) == 4999;  // 20 tasks throw
                    auto r = s.submitWithId(id, int(rng() % 100000), [&c, &checksum, id, bad] {
                        ++c.runs[id];
                        checksum += id;
                        if (bad) throw std::runtime_error("planned failure");
                    });
                    if (!r) { ++c.runs[id]; ++c.runs[id]; }  // would be flagged as "not exactly once"
                }
            });
        }
        gate.open();
        for (auto& t : producers) t.join();
        CHECK(s.waitUntilIdleFor(kLongWait));
    }
    CHECK_EQ(c.notExactlyOnce(), std::size_t(0));
    auto st = s.stats();
    CHECK_EQ(st.submitted, std::uint64_t(kTotal));
    CHECK_EQ(st.completed + st.failed, std::uint64_t(kTotal));
    CHECK_EQ(st.failed, std::uint64_t(20));
    CHECK_EQ(st.pending, std::uint64_t(0));
    CHECK_EQ(st.running, std::uint64_t(0));
    CHECK_EQ(checksum.load(), std::uint64_t(kTotal) * (kTotal - 1) / 2);  // every id contributed once
    CHECK(st.consistent());
}
