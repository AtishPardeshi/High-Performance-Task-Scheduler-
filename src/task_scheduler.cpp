#include "task_scheduler.hpp"

#include <utility>

namespace ts {

TaskScheduler::TaskScheduler(std::size_t reserve_capacity) : heap_(reserve_capacity) {}

SubmitResult TaskScheduler::submit(Priority priority, TaskFunction fn, TaskMetadata meta) {
    return submitImpl(true, Task(0, priority, std::move(fn), std::move(meta)));
}

SubmitResult TaskScheduler::submitWithId(TaskId id, Priority priority, TaskFunction fn,
                                         TaskMetadata meta) {
    return submitImpl(false, Task(id, priority, std::move(fn), std::move(meta)));
}

SubmitResult TaskScheduler::submitImpl(bool auto_id, Task&& task) {
    if (!task.runnable()) {
        std::lock_guard<std::mutex> lock(mutex_);
        ++rejected_;
        return {SubmitStatus::InvalidTask, task.id};
    }

    TaskId id = task.id;
    {
        std::unique_lock<std::mutex> lock(mutex_);
        if (shutdown_) {
            ++rejected_;
            return {SubmitStatus::ShutDown, id};
        }
        if (auto_id) {
            // Skip ids that a caller already used explicitly and that are still pending.
            do {
                task.id = next_auto_id_++;
            } while (heap_.contains(task.id));
        }
        id = task.id;
        if (!heap_.insert(std::move(task))) {  // may throw bad_alloc: nothing was changed then
            ++rejected_;
            return {SubmitStatus::DuplicateId, id};
        }
        ++submitted_;
    }  // unlock BEFORE notifying so the woken worker does not immediately block on the mutex
    work_cv_.notify_one();
    return {SubmitStatus::Accepted, id};
}

bool TaskScheduler::cancel(TaskId id) {
    bool now_idle = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!heap_.remove(id).has_value()) return false;
        ++cancelled_;
        now_idle = idleLocked();
    }
    if (now_idle) idle_cv_.notify_all();
    return true;
}

bool TaskScheduler::reprioritize(TaskId id, Priority new_priority) {
    std::lock_guard<std::mutex> lock(mutex_);
    return heap_.updatePriority(id, new_priority);
}

bool TaskScheduler::waitAndPop(Task& out) {
    std::unique_lock<std::mutex> lock(mutex_);
    // Sleep (no spinning) until there is work or we are told to stop. The
    // predicate form of wait() also protects against spurious wake-ups.
    work_cv_.wait(lock, [this] { return !heap_.empty() || shutdown_; });
    std::optional<Task> task = heap_.extractMin();
    if (!task) return false;  // shut down and nothing left (Drain finished, or Discard)
    ++running_;
    out = std::move(*task);
    return true;
}

void TaskScheduler::taskFinished(const Task& task, bool succeeded, std::string_view error_message,
                                 std::chrono::nanoseconds queue_wait,
                                 std::chrono::nanoseconds execution) noexcept {
    bool now_idle = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        --running_;
        if (succeeded) {
            ++completed_;
        } else {
            ++failed_;
            if (failures_.size() < kMaxRecordedFailures) {
                try {
                    failures_.push_back({task.id, task.metadata.label, std::string(error_message)});
                } catch (...) {
                    // Out of memory while recording details: the failure is still
                    // counted exactly in failed_; only the text is lost.
                }
            }
        }
        total_wait_ns_ += static_cast<std::uint64_t>(queue_wait.count() < 0 ? 0 : queue_wait.count());
        total_exec_ns_ += static_cast<std::uint64_t>(execution.count() < 0 ? 0 : execution.count());
        now_idle = idleLocked();
    }
    if (now_idle) idle_cv_.notify_all();
}

void TaskScheduler::shutdown(ShutdownPolicy policy) {
    bool now_idle = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        shutdown_ = true;
        if (policy == ShutdownPolicy::Discard) {
            discarded_ += heap_.clear();
            now_idle = idleLocked();
        }
    }
    work_cv_.notify_all();  // wake every sleeping worker so it can observe shutdown_
    if (now_idle) idle_cv_.notify_all();
}

bool TaskScheduler::isShutdown() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return shutdown_;
}

void TaskScheduler::waitUntilIdle() {
    std::unique_lock<std::mutex> lock(mutex_);
    idle_cv_.wait(lock, [this] { return idleLocked(); });
}

bool TaskScheduler::waitUntilIdleFor(std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(mutex_);
    return idle_cv_.wait_for(lock, timeout, [this] { return idleLocked(); });
}

SchedulerStats TaskScheduler::stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    SchedulerStats s;
    s.submitted = submitted_;
    s.completed = completed_;
    s.failed = failed_;
    s.cancelled = cancelled_;
    s.discarded = discarded_;
    s.rejected = rejected_;
    s.pending = heap_.size();
    s.running = running_;
    s.total_queue_wait_ns = total_wait_ns_;
    s.total_execution_ns = total_exec_ns_;
    return s;
}

std::vector<TaskFailure> TaskScheduler::failures() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return failures_;
}

}  // namespace ts
