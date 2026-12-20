// task.hpp - the unit of work handled by the scheduler.
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

namespace ts {

using TaskId = std::uint64_t;
using Priority = int;  // LOWER number == HIGHER scheduling priority
using Clock = std::chrono::steady_clock;
using TaskFunction = std::function<void()>;

/// Optional, free-form information attached to a task.
struct TaskMetadata {
    std::string label;  // human readable name, shown in failure reports
};

/// A schedulable task.
///
/// `sequence` is NOT set by the caller: the container that stores the task
/// stamps it with a monotonically increasing number on insertion. Together
/// with `priority` it forms a strict total order, which makes tie-breaking
/// deterministic (equal priorities run in first-in-first-out order).
struct Task {
    TaskId id = 0;
    Priority priority = 0;
    std::uint64_t sequence = 0;
    Clock::time_point submitted_at{};
    TaskFunction payload;
    TaskMetadata metadata;

    Task() = default;
    Task(TaskId task_id, Priority prio, TaskFunction fn, TaskMetadata meta = {})
        : id(task_id),
          priority(prio),
          submitted_at(Clock::now()),
          payload(std::move(fn)),
          metadata(std::move(meta)) {}

    /// True if the task has something to run.
    bool runnable() const noexcept { return static_cast<bool>(payload); }

    /// The execution interface used by worker threads. Exceptions thrown by
    /// the payload propagate to the caller (the worker catches them).
    void execute() const {
        if (!payload) {
            throw std::logic_error("task " + std::to_string(id) + " has no payload");
        }
        payload();
    }
};

/// Strict ordering used everywhere: true if `a` must run before `b`.
/// Lower priority value first; ties broken by insertion sequence (FIFO).
inline bool higherPriority(const Task& a, const Task& b) noexcept {
    if (a.priority != b.priority) return a.priority < b.priority;
    return a.sequence < b.sequence;
}

// The heap moves tasks around constantly and relies on these moves never
// throwing (this is what gives insert() its strong exception guarantee).
static_assert(std::is_nothrow_move_constructible<Task>::value, "Task move must not throw");
static_assert(std::is_nothrow_move_assignable<Task>::value, "Task move-assign must not throw");

}  // namespace ts
