#include "indexed_min_heap.hpp"

#include <cassert>

namespace ts {

IndexedMinHeap::IndexedMinHeap(std::size_t reserve_capacity) {
    reserve(reserve_capacity);
}

void IndexedMinHeap::reserve(std::size_t capacity) {
    heap_.reserve(capacity);
    index_.reserve(capacity);
}

bool IndexedMinHeap::insert(Task&& task) {
    // Claim the id first: if it is already present we reject without having
    // modified (or moved from) anything.
    auto [it, inserted] = index_.try_emplace(task.id, heap_.size());
    if (!inserted) return false;

    task.sequence = next_sequence_++;
    try {
        heap_.push_back(std::move(task));
    } catch (...) {
        index_.erase(it);  // roll back so the map never points past the array
        throw;
    }
    siftUp(heap_.size() - 1);
    return true;
}

std::optional<Task> IndexedMinHeap::extractMin() {
    if (heap_.empty()) return std::nullopt;
    return removeAt(0);
}

std::optional<Task> IndexedMinHeap::remove(TaskId id) {
    auto it = index_.find(id);
    if (it == index_.end()) return std::nullopt;
    return removeAt(it->second);
}

bool IndexedMinHeap::updatePriority(TaskId id, Priority new_priority) {
    auto it = index_.find(id);
    if (it == index_.end()) return false;

    const std::size_t pos = it->second;
    const Priority old_priority = heap_[pos].priority;
    heap_[pos].priority = new_priority;
    if (new_priority < old_priority) {
        siftUp(pos);
    } else if (new_priority > old_priority) {
        siftDown(pos);
    }
    return true;
}

const Task* IndexedMinHeap::peek() const noexcept {
    return heap_.empty() ? nullptr : &heap_.front();
}

std::size_t IndexedMinHeap::clear() noexcept {
    const std::size_t dropped = heap_.size();
    heap_.clear();
    index_.clear();
    return dropped;
}

// ---------------------------------------------------------------- internals

// Remove the node at `pos`: move the LAST node into its place (so the array
// stays dense), then restore heap order by moving that node up or down.
Task IndexedMinHeap::removeAt(std::size_t pos) {
    assert(pos < heap_.size());
    Task removed = std::move(heap_[pos]);
    index_.erase(removed.id);

    const std::size_t last = heap_.size() - 1;
    if (pos != last) {
        heap_[pos] = std::move(heap_[last]);
        heap_.pop_back();
        index_.find(heap_[pos].id)->second = pos;
        // The moved node may be too small (go up) or too large (go down).
        if (siftUp(pos) == pos) siftDown(pos);
    } else {
        heap_.pop_back();
    }
    return removed;
}

// Swap two nodes AND keep the id->index map in step. Every reordering in the
// heap goes through here, which is what keeps the map consistent.
void IndexedMinHeap::swapNodes(std::size_t i, std::size_t j) {
    if (i == j) return;
    std::swap(heap_[i], heap_[j]);
    index_.find(heap_[i].id)->second = i;
    index_.find(heap_[j].id)->second = j;
}

std::size_t IndexedMinHeap::siftUp(std::size_t i) {
    while (i > 0) {
        const std::size_t parent = (i - 1) / 2;
        if (!higherPriority(heap_[i], heap_[parent])) break;
        swapNodes(i, parent);
        i = parent;
    }
    return i;
}

std::size_t IndexedMinHeap::siftDown(std::size_t i) {
    const std::size_t n = heap_.size();
    for (;;) {
        const std::size_t left = 2 * i + 1;
        if (left >= n) break;
        const std::size_t right = left + 1;
        const std::size_t best =
            (right < n && higherPriority(heap_[right], heap_[left])) ? right : left;
        if (!higherPriority(heap_[best], heap_[i])) break;
        swapNodes(i, best);
        i = best;
    }
    return i;
}

bool IndexedMinHeap::validate() const {
    if (index_.size() != heap_.size()) return false;
    for (std::size_t i = 0; i < heap_.size(); ++i) {
        auto it = index_.find(heap_[i].id);
        if (it == index_.end() || it->second != i) return false;
        if (i > 0 && higherPriority(heap_[i], heap_[(i - 1) / 2])) return false;
    }
    return true;
}

}  // namespace ts
