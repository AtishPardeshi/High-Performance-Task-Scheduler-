// indexed_min_heap.hpp - binary min-heap with an id -> array-index map.
#pragma once

#include <cstddef>
#include <optional>
#include <unordered_map>
#include <vector>

#include "task.hpp"

namespace ts {

/// A binary min-heap of Tasks that also remembers where every task lives.
///
///   heap_  : std::vector<Task>               (the classic array-backed heap)
///   index_ : unordered_map<TaskId, size_t>   (task id -> position in heap_)
///
/// Knowing a task's position lets us remove or re-prioritise ANY task in
/// O(log n); an ordinary std::priority_queue can only touch its top element.
///
/// This class is NOT thread-safe on its own; TaskScheduler adds the locking.
///
/// Invariants (checked by validate()):
///   1. heap order  : no child is "higher priority" than its parent;
///   2. map exact   : index_[heap_[i].id] == i for every i, and the map has
///                    exactly heap_.size() entries.
class IndexedMinHeap {
public:
    explicit IndexedMinHeap(std::size_t reserve_capacity = 0);

    /// Insert a task - O(log n). Returns false (and leaves `task` untouched)
    /// if a task with the same id is already stored. Stamps task.sequence.
    /// Strong exception guarantee.
    bool insert(Task&& task);

    /// Remove and return the highest-priority task - O(log n). nullopt if empty.
    std::optional<Task> extractMin();

    /// Remove an arbitrary task by id - O(log n). nullopt if the id is unknown.
    std::optional<Task> remove(TaskId id);

    /// Change a task's priority - O(log n). False if the id is unknown.
    /// The task keeps its original sequence number.
    bool updatePriority(TaskId id, Priority new_priority);

    /// The highest-priority task without removing it - O(1). nullptr if empty.
    /// The pointer is invalidated by any modification of the heap.
    const Task* peek() const noexcept;

    bool contains(TaskId id) const { return index_.find(id) != index_.end(); }
    std::size_t size() const noexcept { return heap_.size(); }
    bool empty() const noexcept { return heap_.empty(); }

    /// Remove everything; returns how many tasks were dropped.
    std::size_t clear() noexcept;

    void reserve(std::size_t capacity);

    /// O(n) self-check of both invariants. Intended for tests/debugging.
    bool validate() const;

private:
    void swapNodes(std::size_t i, std::size_t j);
    std::size_t siftUp(std::size_t i);    // returns the final position
    std::size_t siftDown(std::size_t i);  // returns the final position
    Task removeAt(std::size_t pos);

    std::vector<Task> heap_;
    std::unordered_map<TaskId, std::size_t> index_;
    std::uint64_t next_sequence_ = 0;
};

}  // namespace ts
