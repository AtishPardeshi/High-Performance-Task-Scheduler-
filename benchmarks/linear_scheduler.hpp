// linear_scheduler.hpp - the BASELINE: an unsorted std::vector + O(n) linear search.
//
// It exposes exactly the same operations (and the same tie-breaking rule) as
// IndexedMinHeap so that the benchmark can run the identical workload on both.
// It is deliberately the simplest reasonable design, but it is not crippled:
//   * insert is an O(1) push_back (it skips the duplicate-id check the heap does),
//   * extraction removes the found element with an O(1) swap-with-last,
//   * the vector is reserved up front, exactly like the heap.
#pragma once

#include <optional>
#include <vector>

#include "task.hpp"

namespace ts {

class LinearScheduler {
public:
    explicit LinearScheduler(std::size_t reserve_capacity = 0) { tasks_.reserve(reserve_capacity); }

    /// O(1). (No duplicate check - that would itself be O(n) here.)
    bool insert(Task&& task) {
        task.sequence = next_sequence_++;
        tasks_.push_back(std::move(task));
        return true;
    }

    /// O(n): scan every task to find the one that must run first.
    std::optional<Task> extractMin() {
        if (tasks_.empty()) return std::nullopt;
        std::size_t best = 0;
        for (std::size_t i = 1; i < tasks_.size(); ++i) {
            if (higherPriority(tasks_[i], tasks_[best])) best = i;
        }
        return takeAt(best);
    }

    /// O(n): scan for the id.
    std::optional<Task> remove(TaskId id) {
        const std::size_t i = find(id);
        if (i == npos) return std::nullopt;
        return takeAt(i);
    }

    /// O(n): scan for the id, then change the priority in place.
    bool updatePriority(TaskId id, Priority new_priority) {
        const std::size_t i = find(id);
        if (i == npos) return false;
        tasks_[i].priority = new_priority;
        return true;
    }

    /// O(n).
    const Task* peek() const {
        if (tasks_.empty()) return nullptr;
        std::size_t best = 0;
        for (std::size_t i = 1; i < tasks_.size(); ++i) {
            if (higherPriority(tasks_[i], tasks_[best])) best = i;
        }
        return &tasks_[best];
    }

    std::size_t size() const noexcept { return tasks_.size(); }
    bool empty() const noexcept { return tasks_.empty(); }

private:
    static constexpr std::size_t npos = static_cast<std::size_t>(-1);

    std::size_t find(TaskId id) const {
        for (std::size_t i = 0; i < tasks_.size(); ++i) {
            if (tasks_[i].id == id) return i;
        }
        return npos;
    }

    Task takeAt(std::size_t i) {
        Task t = std::move(tasks_[i]);
        if (i + 1 != tasks_.size()) tasks_[i] = std::move(tasks_.back());
        tasks_.pop_back();
        return t;
    }

    std::vector<Task> tasks_;
    std::uint64_t next_sequence_ = 0;
};

}  // namespace ts
