#include <algorithm>
#include <limits>
#include <map>
#include <random>
#include <set>
#include <vector>

#include "indexed_min_heap.hpp"
#include "test_framework.hpp"

using namespace ts;

namespace {
Task makeTask(TaskId id, Priority p) { return Task(id, p, [] {}); }
}  // namespace

TEST(insert_increases_size_and_peek_shows_min) {
    IndexedMinHeap h;
    CHECK(h.empty());
    CHECK(h.insert(makeTask(1, 50)));
    CHECK(h.insert(makeTask(2, 10)));
    CHECK(h.insert(makeTask(3, 30)));
    CHECK_EQ(h.size(), std::size_t(3));
    REQUIRE(h.peek() != nullptr);
    CHECK_EQ(h.peek()->id, TaskId(2));
    CHECK_EQ(h.size(), std::size_t(3));  // peek does not remove
    CHECK(h.validate());
}

TEST(extract_returns_tasks_in_priority_order) {
    IndexedMinHeap h;
    const std::vector<Priority> prios = {9, 3, 7, 1, 8, 2, 6, 4, 5, 0};
    for (std::size_t i = 0; i < prios.size(); ++i) h.insert(makeTask(i + 1, prios[i]));
    std::vector<Priority> out;
    while (auto t = h.extractMin()) {
        out.push_back(t->priority);
        CHECK(h.validate());
    }
    CHECK(std::is_sorted(out.begin(), out.end()));
    CHECK_EQ(out.size(), prios.size());
}

TEST(heap_ordering_holds_for_random_input) {
    std::mt19937 rng(12345);
    IndexedMinHeap h;
    for (TaskId id = 1; id <= 5000; ++id) h.insert(makeTask(id, int(rng() % 1000)));
    CHECK(h.validate());
    Task prev;
    bool first = true;
    while (auto t = h.extractMin()) {
        if (!first) CHECK(!higherPriority(*t, prev));  // never goes "backwards"
        prev = std::move(*t);
        first = false;
    }
}

TEST(duplicate_ids_are_rejected_and_original_is_kept) {
    IndexedMinHeap h;
    CHECK(h.insert(makeTask(7, 5)));
    Task dup = makeTask(7, 1);  // better priority, same id
    CHECK(!h.insert(std::move(dup)));
    CHECK_EQ(h.size(), std::size_t(1));
    CHECK_EQ(h.peek()->priority, 5);  // original unchanged
    CHECK(h.validate());
    auto t = h.extractMin();
    REQUIRE(t.has_value());
    CHECK(h.insert(makeTask(7, 2)));  // id is free again once extracted
}

TEST(rejected_duplicate_is_not_moved_from) {
    IndexedMinHeap h;
    h.insert(makeTask(1, 1));
    int ran = 0;
    Task dup(1, 2, [&ran] { ++ran; });
    CHECK(!h.insert(std::move(dup)));
    CHECK(dup.runnable());  // documented: untouched on rejection
    dup.execute();
    CHECK_EQ(ran, 1);
}

TEST(remove_arbitrary_task_by_id) {
    IndexedMinHeap h;
    for (TaskId id = 1; id <= 100; ++id) h.insert(makeTask(id, int((id * 37) % 101)));
    for (TaskId id : {50u, 1u, 100u, 33u, 77u}) {
        auto removed = h.remove(id);
        REQUIRE(removed.has_value());
        CHECK_EQ(removed->id, id);
        CHECK(!h.contains(id));
        CHECK(h.validate());
    }
    CHECK_EQ(h.size(), std::size_t(95));
    std::vector<Priority> out;
    while (auto t = h.extractMin()) out.push_back(t->priority);
    CHECK(std::is_sorted(out.begin(), out.end()));
}

TEST(remove_root_last_and_only_element) {
    IndexedMinHeap h;
    h.insert(makeTask(1, 1));
    CHECK(h.remove(1).has_value());  // only element
    CHECK(h.empty());
    for (TaskId id = 1; id <= 7; ++id) h.insert(makeTask(id, int(id)));
    CHECK(h.remove(1).has_value());  // root
    CHECK(h.validate());
    CHECK(h.remove(7).has_value());  // a leaf at the end of the array
    CHECK(h.validate());
    CHECK_EQ(h.size(), std::size_t(5));
}

TEST(remove_can_sift_up_or_down) {
    // Removing a node can pull a *smaller* value into a different branch.
    IndexedMinHeap h;
    // Build: 1, then two subtrees with very different values.
    const std::vector<std::pair<TaskId, Priority>> items = {
        {1, 1}, {2, 100}, {3, 2}, {4, 101}, {5, 102}, {6, 3}, {7, 4}};
    for (auto [id, p] : items) h.insert(makeTask(id, p));
    CHECK(h.remove(4).has_value());
    CHECK(h.validate());
    CHECK(h.remove(2).has_value());
    CHECK(h.validate());
}

TEST(remove_unknown_id_is_safe) {
    IndexedMinHeap h;
    CHECK(!h.remove(42).has_value());
    h.insert(makeTask(1, 1));
    CHECK(!h.remove(42).has_value());
    CHECK_EQ(h.size(), std::size_t(1));
    CHECK(h.validate());
}

TEST(update_priority_moves_task_both_directions) {
    IndexedMinHeap h;
    for (TaskId id = 1; id <= 10; ++id) h.insert(makeTask(id, int(id * 10)));  // 10..100
    CHECK(h.updatePriority(10, 1));  // worst -> best (sift up)
    CHECK_EQ(h.peek()->id, TaskId(10));
    CHECK(h.validate());
    CHECK(h.updatePriority(10, 1000));  // best -> worst (sift down)
    CHECK_EQ(h.peek()->id, TaskId(1));
    CHECK(h.validate());
    CHECK(h.updatePriority(5, 50));  // unchanged value is fine
    CHECK(h.validate());
    std::vector<TaskId> order;
    while (auto t = h.extractMin()) order.push_back(t->id);
    CHECK_EQ(order.back(), TaskId(10));
    CHECK_EQ(order.size(), std::size_t(10));
}

TEST(update_priority_unknown_id_returns_false) {
    IndexedMinHeap h;
    CHECK(!h.updatePriority(1, 5));
    h.insert(makeTask(1, 5));
    CHECK(!h.updatePriority(2, 5));
    CHECK_EQ(h.peek()->priority, 5);
}

TEST(equal_priorities_are_served_in_insertion_order) {
    IndexedMinHeap h;
    const std::vector<TaskId> ids = {42, 7, 1000, 3, 99, 12, 5};  // deliberately not sorted
    for (TaskId id : ids) h.insert(makeTask(id, 10));
    std::vector<TaskId> out;
    while (auto t = h.extractMin()) out.push_back(t->id);
    CHECK(out == ids);  // FIFO, independent of id values
}

TEST(tie_break_is_deterministic_across_runs) {
    auto run = [] {
        IndexedMinHeap h;
        std::mt19937 rng(99);
        for (TaskId id = 1; id <= 500; ++id) h.insert(makeTask(id, int(rng() % 5)));  // many ties
        std::vector<TaskId> out;
        while (auto t = h.extractMin()) out.push_back(t->id);
        return out;
    };
    CHECK(run() == run());
}

TEST(updated_task_keeps_its_original_sequence_for_ties) {
    IndexedMinHeap h;
    h.insert(makeTask(1, 5));  // seq 0
    h.insert(makeTask(2, 5));  // seq 1
    h.insert(makeTask(3, 9));  // seq 2
    h.updatePriority(3, 5);    // now ties with 1 and 2 but is the youngest
    std::vector<TaskId> out;
    while (auto t = h.extractMin()) out.push_back(t->id);
    CHECK((out == std::vector<TaskId>{1, 2, 3}));
}

TEST(empty_heap_behaviour) {
    IndexedMinHeap h;
    CHECK(h.empty());
    CHECK_EQ(h.size(), std::size_t(0));
    CHECK(h.peek() == nullptr);
    CHECK(!h.extractMin().has_value());
    CHECK(!h.remove(1).has_value());
    CHECK(!h.updatePriority(1, 1));
    CHECK(!h.contains(1));
    CHECK(h.validate());
    CHECK_EQ(h.clear(), std::size_t(0));
}

TEST(clear_and_reuse) {
    IndexedMinHeap h(16);
    for (TaskId id = 1; id <= 10; ++id) h.insert(makeTask(id, int(id)));
    CHECK_EQ(h.clear(), std::size_t(10));
    CHECK(h.empty());
    CHECK(!h.contains(3));
    CHECK(h.insert(makeTask(3, 1)));
    CHECK(h.validate());
}

TEST(negative_and_extreme_priorities) {
    IndexedMinHeap h;
    h.insert(makeTask(1, 0));
    h.insert(makeTask(2, -5));
    h.insert(makeTask(3, std::numeric_limits<Priority>::max()));
    h.insert(makeTask(4, std::numeric_limits<Priority>::min()));
    CHECK_EQ(h.extractMin()->id, TaskId(4));
    CHECK_EQ(h.extractMin()->id, TaskId(2));
    CHECK_EQ(h.extractMin()->id, TaskId(1));
    CHECK_EQ(h.extractMin()->id, TaskId(3));
}

TEST(payload_survives_heap_reordering) {
    IndexedMinHeap h;
    std::vector<int> hits(200, 0);
    std::mt19937 rng(5);
    for (TaskId id = 0; id < 200; ++id) {
        h.insert(Task(id, int(rng() % 50), [&hits, id] { ++hits[id]; }));
    }
    for (TaskId id = 0; id < 200; id += 3) h.updatePriority(id, int(rng() % 50));
    while (auto t = h.extractMin()) t->execute();
    for (int v : hits) CHECK_EQ(v, 1);
}

// Differential test: random mixed operations compared against a trivially
// correct (but slow) reference model, validating invariants as we go.
TEST(randomised_operations_match_reference_model) {
    struct Ref { Priority prio; std::uint64_t seq; };
    std::map<TaskId, Ref> ref;
    std::uint64_t seq = 0;
    IndexedMinHeap h;
    std::mt19937 rng(2024);

    auto refMin = [&] {
        auto best = ref.begin();
        for (auto it = ref.begin(); it != ref.end(); ++it) {
            if (it->second.prio < best->second.prio ||
                (it->second.prio == best->second.prio && it->second.seq < best->second.seq)) best = it;
        }
        return best;
    };

    for (int step = 0; step < 20000; ++step) {
        const TaskId id = rng() % 300;
        const Priority p = int(rng() % 40);
        switch (rng() % 5) {
            case 0: case 1: {  // insert
                const bool expect = ref.count(id) == 0;
                CHECK_EQ(h.insert(makeTask(id, p)), expect);
                if (expect) ref[id] = {p, seq++};
                break;
            }
            case 2: {  // extractMin
                if (ref.empty()) { CHECK(!h.extractMin().has_value()); break; }
                auto it = refMin();
                auto t = h.extractMin();
                REQUIRE(t.has_value());
                CHECK_EQ(t->id, it->first);
                ref.erase(it);
                break;
            }
            case 3: {  // remove
                auto r = h.remove(id);
                CHECK_EQ(r.has_value(), ref.count(id) == 1);
                ref.erase(id);
                break;
            }
            case 4: {  // update
                const bool expect = ref.count(id) == 1;
                CHECK_EQ(h.updatePriority(id, p), expect);
                if (expect) ref[id].prio = p;
                break;
            }
        }
        CHECK_EQ(h.size(), ref.size());
        if (step % 50 == 0) REQUIRE(h.validate());
    }
    REQUIRE(h.validate());
}
