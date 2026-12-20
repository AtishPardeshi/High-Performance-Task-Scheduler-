// Single-threaded and small-scale tests of TaskScheduler / ThreadPool semantics.
#include <atomic>
#include <chrono>
#include <future>
#include <stdexcept>
#include <string>
#include <vector>

#include "task_scheduler.hpp"
#include "test_framework.hpp"
#include "thread_pool.hpp"

using namespace ts;
using namespace std::chrono_literals;

namespace {
constexpr auto kLongWait = 30s;  // generous: only reached if something deadlocks

// Hand out everything currently pending, on the calling thread, in scheduling order.
std::vector<TaskId> popAll(TaskScheduler& s) {
    std::vector<TaskId> order;
    s.shutdown(ShutdownPolicy::Drain);  // so waitAndPop() returns false when empty
    Task t;
    while (s.waitAndPop(t)) {
        order.push_back(t.id);
        s.taskFinished(t, true, "", 0ns, 0ns);
    }
    return order;
}
}  // namespace

TEST(submit_assigns_unique_ids_and_counts) {
    TaskScheduler s;
    auto a = s.submit(5, [] {});
    auto b = s.submit(5, [] {});
    REQUIRE(a);
    REQUIRE(b);
    CHECK(a.id != b.id);
    auto st = s.stats();
    CHECK_EQ(st.submitted, std::uint64_t(2));
    CHECK_EQ(st.pending, std::uint64_t(2));
    CHECK(st.consistent());
}

TEST(tasks_are_handed_out_by_priority_then_fifo) {
    TaskScheduler s;
    s.submitWithId(10, 5, [] {});
    s.submitWithId(11, 1, [] {});
    s.submitWithId(12, 5, [] {});
    s.submitWithId(13, 0, [] {});
    s.submitWithId(14, 1, [] {});
    CHECK((popAll(s) == std::vector<TaskId>{13, 11, 14, 10, 12}));
}

TEST(duplicate_pending_id_is_rejected_without_losing_the_original) {
    TaskScheduler s;
    CHECK(s.submitWithId(1, 5, [] {}));
    auto dup = s.submitWithId(1, 0, [] {});
    CHECK(dup.status == SubmitStatus::DuplicateId);
    auto st = s.stats();
    CHECK_EQ(st.submitted, std::uint64_t(1));
    CHECK_EQ(st.rejected, std::uint64_t(1));
    CHECK_EQ(st.pending, std::uint64_t(1));
}

TEST(auto_ids_skip_ids_that_are_already_pending) {
    TaskScheduler s;
    CHECK(s.submitWithId(1, 0, [] {}));  // squats on the id auto-numbering would pick first
    auto r = s.submit(0, [] {});
    REQUIRE(r);
    CHECK(r.id != 1);
    CHECK_EQ(s.stats().pending, std::uint64_t(2));
}

TEST(empty_callable_is_rejected) {
    TaskScheduler s;
    auto r = s.submit(0, TaskFunction{});
    CHECK(r.status == SubmitStatus::InvalidTask);
    CHECK_EQ(s.stats().submitted, std::uint64_t(0));
    CHECK_EQ(s.stats().rejected, std::uint64_t(1));
}

TEST(cancel_removes_pending_task) {
    TaskScheduler s;
    s.submitWithId(1, 1, [] {});
    s.submitWithId(2, 2, [] {});
    CHECK(s.cancel(1));
    CHECK(!s.cancel(1));    // already gone
    CHECK(!s.cancel(999));  // never existed
    auto st = s.stats();
    CHECK_EQ(st.cancelled, std::uint64_t(1));
    CHECK_EQ(st.pending, std::uint64_t(1));
    CHECK(st.consistent());
    CHECK((popAll(s) == std::vector<TaskId>{2}));
}

TEST(reprioritize_changes_execution_order) {
    TaskScheduler s;
    s.submitWithId(1, 10, [] {});
    s.submitWithId(2, 20, [] {});
    s.submitWithId(3, 30, [] {});
    CHECK(s.reprioritize(3, 0));
    CHECK(!s.reprioritize(77, 0));
    CHECK((popAll(s) == std::vector<TaskId>{3, 1, 2}));
}

TEST(submit_after_shutdown_is_rejected) {
    TaskScheduler s;
    s.shutdown();
    CHECK(s.isShutdown());
    auto r = s.submit(0, [] {});
    CHECK(r.status == SubmitStatus::ShutDown);
    CHECK_EQ(s.stats().submitted, std::uint64_t(0));
    s.shutdown();  // idempotent
}

TEST(pool_runs_every_task_exactly_once) {
    TaskScheduler s;
    std::vector<std::atomic<int>> runs(500);
    {
        ThreadPool pool(s, 4);
        for (std::size_t i = 0; i < runs.size(); ++i) {
            REQUIRE(s.submitWithId(i, int(i % 7), [&runs, i] { ++runs[i]; }));
        }
        CHECK(s.waitUntilIdleFor(kLongWait));
    }
    for (auto& r : runs) CHECK_EQ(r.load(), 1);
    auto st = s.stats();
    CHECK_EQ(st.completed, std::uint64_t(500));
    CHECK_EQ(st.failed, std::uint64_t(0));
    CHECK(st.consistent());
}

TEST(single_worker_executes_in_priority_order) {
    // Gate the worker so every task is queued before any of them can start.
    TaskScheduler s;
    std::promise<void> gate;
    std::promise<void> started;
    std::vector<TaskId> order;  // only touched by the one worker thread
    ThreadPool pool(s, 1);
    s.submitWithId(0, -1000, [&] { started.set_value(); gate.get_future().wait(); });
    REQUIRE(started.get_future().wait_for(kLongWait) == std::future_status::ready);
    for (TaskId id = 1; id <= 6; ++id) s.submitWithId(id, int(7 - id), [&order, id] { order.push_back(id); });
    gate.set_value();
    CHECK(s.waitUntilIdleFor(kLongWait));
    CHECK((order == std::vector<TaskId>{6, 5, 4, 3, 2, 1}));
}

TEST(exceptions_do_not_kill_workers_and_are_reported) {
    TaskScheduler s;
    std::atomic<int> ok{0};
    {
        ThreadPool pool(s, 2);  // fewer workers than throwing tasks: they must survive
        for (int i = 0; i < 20; ++i) {
            s.submit(i, [] { throw std::runtime_error("boom"); }, TaskMetadata{"thrower"});
            s.submit(i, [] { throw 42; });  // non-std exception
            s.submit(i, [&ok] { ++ok; });
        }
        CHECK(s.waitUntilIdleFor(kLongWait));
    }
    auto st = s.stats();
    CHECK_EQ(st.failed, std::uint64_t(40));
    CHECK_EQ(st.completed, std::uint64_t(20));
    CHECK_EQ(ok.load(), 20);
    CHECK(st.consistent());

    auto failures = s.failures();
    CHECK_EQ(failures.size(), std::size_t(40));
    bool saw_message = false, saw_other = false;
    for (const auto& f : failures) {
        if (f.message == "boom" && f.label == "thrower") saw_message = true;
        if (f.message == "non-standard exception") saw_other = true;
    }
    CHECK(saw_message);
    CHECK(saw_other);
}

TEST(failure_records_are_bounded_but_counts_stay_exact) {
    TaskScheduler s;
    const int n = int(TaskScheduler::kMaxRecordedFailures) + 100;
    {
        ThreadPool pool(s, 2);
        for (int i = 0; i < n; ++i) s.submit(0, [] { throw std::runtime_error("x"); });
        CHECK(s.waitUntilIdleFor(kLongWait));
    }
    CHECK_EQ(s.stats().failed, std::uint64_t(n));
    CHECK_EQ(s.failures().size(), TaskScheduler::kMaxRecordedFailures);
}

TEST(drain_shutdown_runs_all_pending_tasks) {
    TaskScheduler s;
    std::atomic<int> ran{0};
    ThreadPool pool(s, 2);
    for (int i = 0; i < 2000; ++i) s.submit(i % 10, [&ran] { ++ran; });
    pool.shutdown(ShutdownPolicy::Drain);  // returns only after everything ran
    CHECK_EQ(ran.load(), 2000);
    auto st = s.stats();
    CHECK_EQ(st.completed, std::uint64_t(2000));
    CHECK_EQ(st.pending, std::uint64_t(0));
    CHECK_EQ(st.discarded, std::uint64_t(0));
}

TEST(discard_shutdown_drops_pending_but_finishes_running_task) {
    TaskScheduler s;
    std::promise<void> gate, started;
    std::atomic<int> ran{0};
    ThreadPool pool(s, 1);
    s.submit(0, [&] { started.set_value(); gate.get_future().wait(); ++ran; });
    REQUIRE(started.get_future().wait_for(kLongWait) == std::future_status::ready);
    for (int i = 0; i < 100; ++i) s.submit(1, [&ran] { ++ran; });  // stuck behind the gate

    s.shutdown(ShutdownPolicy::Discard);
    gate.set_value();  // let the running task finish
    pool.shutdown();   // joins

    CHECK_EQ(ran.load(), 1);  // running task completed, the 100 queued ones never ran
    auto st = s.stats();
    CHECK_EQ(st.completed, std::uint64_t(1));
    CHECK_EQ(st.discarded, std::uint64_t(100));
    CHECK(st.consistent());
}

TEST(pool_shutdown_is_idempotent_and_destructor_is_safe) {
    TaskScheduler s;
    std::atomic<int> ran{0};
    {
        ThreadPool pool(s, 3);
        for (int i = 0; i < 50; ++i) s.submit(0, [&ran] { ++ran; });
        pool.shutdown();
        pool.shutdown();
    }  // destructor runs a third shutdown
    CHECK_EQ(ran.load(), 50);
}

TEST(destructor_alone_drains_pending_tasks) {
    TaskScheduler s;
    std::atomic<int> ran{0};
    {
        ThreadPool pool(s, 2);
        for (int i = 0; i < 300; ++i) s.submit(0, [&ran] { ++ran; });
    }
    CHECK_EQ(ran.load(), 300);
}

TEST(zero_workers_is_an_error) {
    TaskScheduler s;
    bool threw = false;
    try {
        ThreadPool pool(s, 0);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);
}

TEST(idle_wait_times_out_when_work_is_stuck) {
    TaskScheduler s;  // no workers on purpose
    s.submit(0, [] {});
    CHECK(!s.waitUntilIdleFor(50ms));
    CHECK(popAll(s).size() == 1);
    CHECK(s.waitUntilIdleFor(50ms));
}

TEST(timing_statistics_are_collected) {
    TaskScheduler s;
    {
        ThreadPool pool(s, 1);
        s.submit(0, [] { std::this_thread::sleep_for(5ms); });
        CHECK(s.waitUntilIdleFor(kLongWait));
    }
    CHECK(s.stats().total_execution_ns >= 4'000'000ULL);
}
