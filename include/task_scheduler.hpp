// task_scheduler.hpp - thread-safe priority scheduler built on IndexedMinHeap.
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "indexed_min_heap.hpp"
#include "task.hpp"

namespace ts {

/// What happens to tasks that are still waiting when shutdown() is called.
/// (Tasks that are already RUNNING are never interrupted under either policy.)
enum class ShutdownPolicy {
    Drain,    ///< Stop accepting new tasks; workers keep going until every pending task has run.
    Discard,  ///< Stop accepting new tasks; pending tasks are dropped and counted as "discarded".
};

enum class SubmitStatus {
    Accepted,
    DuplicateId,  ///< a task with this id is already pending
    ShutDown,     ///< scheduler no longer accepts work
    InvalidTask,  ///< empty callable
};

struct SubmitResult {
    SubmitStatus status;
    TaskId id;  // meaningful when status == Accepted
    explicit operator bool() const noexcept { return status == SubmitStatus::Accepted; }
};

struct TaskFailure {
    TaskId id;
    std::string label;
    std::string message;
};

/// A consistent snapshot of the scheduler's counters, taken under the lock.
///
/// Accounting identity (always true for a snapshot):
///   submitted == completed + failed + cancelled + discarded + pending + running
struct SchedulerStats {
    std::uint64_t submitted = 0;   ///< accepted by submit()
    std::uint64_t completed = 0;   ///< ran to completion
    std::uint64_t failed = 0;      ///< threw an exception
    std::uint64_t cancelled = 0;   ///< removed with cancel() before running
    std::uint64_t discarded = 0;   ///< dropped by shutdown(Discard)
    std::uint64_t rejected = 0;    ///< submit() calls that were refused (not in `submitted`)
    std::uint64_t pending = 0;     ///< waiting in the heap
    std::uint64_t running = 0;     ///< currently executing on a worker
    std::uint64_t total_queue_wait_ns = 0;  ///< sum over finished tasks: submit -> start
    std::uint64_t total_execution_ns = 0;   ///< sum over finished tasks: start -> end

    bool consistent() const noexcept {
        return submitted == completed + failed + cancelled + discarded + pending + running;
    }
};

/// Thread-safe wrapper around IndexedMinHeap.
///
/// Locking: ONE mutex protects the heap and every counter. Two condition
/// variables avoid busy-waiting:
///   work_cv_  - workers sleep on it while the heap is empty
///   idle_cv_  - waitUntilIdle() callers sleep on it until nothing is pending/running
/// Tasks are always built before the lock is taken and run after it is
/// released, so the critical sections only contain heap operations.
class TaskScheduler {
public:
    explicit TaskScheduler(std::size_t reserve_capacity = 0);
    TaskScheduler(const TaskScheduler&) = delete;
    TaskScheduler& operator=(const TaskScheduler&) = delete;

    // ---- producer side ---------------------------------------------------
    /// Submit with an automatically chosen unique id.
    SubmitResult submit(Priority priority, TaskFunction fn, TaskMetadata meta = {});
    /// Submit with a caller-chosen id. Ids only need to be unique among PENDING
    /// tasks: DuplicateId is returned if the id is currently queued.
    SubmitResult submitWithId(TaskId id, Priority priority, TaskFunction fn, TaskMetadata meta = {});

    /// Remove a pending task. False if it is unknown, already running or finished.
    bool cancel(TaskId id);
    /// Change a pending task's priority. False if it is not pending.
    bool reprioritize(TaskId id, Priority new_priority);

    // ---- consumer side (used by ThreadPool, public so tests can drive it) --
    /// Block until a task is available and move it into `out` (it then counts as
    /// "running"). Returns false once the scheduler is shut down AND there is
    /// nothing left to hand out - the worker should then exit.
    bool waitAndPop(Task& out);
    /// Must be called exactly once for every task returned by waitAndPop().
    /// Never throws.
    void taskFinished(const Task& task, bool succeeded, std::string_view error_message,
                      std::chrono::nanoseconds queue_wait, std::chrono::nanoseconds execution) noexcept;

    // ---- lifecycle ---------------------------------------------------------
    /// Idempotent. After the first call submit() is refused. Calling it again
    /// with Discard drops anything still pending.
    void shutdown(ShutdownPolicy policy = ShutdownPolicy::Drain);
    bool isShutdown() const;

    /// Block until no task is pending or running. Requires that workers exist
    /// (otherwise pending tasks never finish). New submissions racing with this
    /// call may or may not be waited for.
    void waitUntilIdle();
    /// Same, with a timeout. Returns true if the scheduler became idle.
    bool waitUntilIdleFor(std::chrono::milliseconds timeout);

    // ---- observation -------------------------------------------------------
    SchedulerStats stats() const;
    /// Details of the first failures (bounded to kMaxRecordedFailures; the
    /// exact number of failures is always in stats().failed).
    std::vector<TaskFailure> failures() const;
    static constexpr std::size_t kMaxRecordedFailures = 256;

private:
    SubmitResult submitImpl(bool auto_id, Task&& task);
    bool idleLocked() const noexcept { return heap_.empty() && running_ == 0; }

    mutable std::mutex mutex_;
    std::condition_variable work_cv_;
    std::condition_variable idle_cv_;

    IndexedMinHeap heap_;  // guarded by mutex_
    bool shutdown_ = false;
    TaskId next_auto_id_ = 1;

    std::uint64_t submitted_ = 0, completed_ = 0, failed_ = 0, cancelled_ = 0;
    std::uint64_t discarded_ = 0, rejected_ = 0, running_ = 0;
    std::uint64_t total_wait_ns_ = 0, total_exec_ns_ = 0;
    std::vector<TaskFailure> failures_;
};

}  // namespace ts
