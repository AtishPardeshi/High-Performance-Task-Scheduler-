# High-Performance Task Scheduler (Concurrent Resource Allocator)

A thread-safe, priority-based task scheduler in modern C++17. Its core is a **hand-written index-mapped
min-heap** (binary heap + `task id → array index` hash map) that supports insert, extract-min,
**remove-by-id** and **update-priority** in O(log n), wrapped by a mutex/condition-variable scheduler and a
persistent worker pool. A benchmark compares it against an O(n) linear-scan baseline using real measurements.

* **No external dependencies**: C++17 standard library, CMake, and a tiny built-in test framework.
* **48 tests** (heap, scheduler, concurrency, a 100,000-task stress test), clean under **AddressSanitizer, UBSan and ThreadSanitizer**, on **GCC 13.3 and Clang 18.1**.
* **Measured speedup of 187.7×** over the linear-scan baseline at 100,000 tasks (see [results](#11-actual-benchmark-results); every number in this README comes from the files in `results/`).

![benchmark](results/benchmark_comparison.png)

---

## Table of contents
1. [Project overview](#1-project-overview) · 2. [Problem statement](#2-problem-statement) · 3. [Why `std::priority_queue` is not enough](#3-why-a-normal-priority-queue-is-insufficient)
4. [System architecture](#4-system-architecture) · 5. [Index-mapped min-heap](#5-index-mapped-min-heap) · 6. [Complexity](#6-heap-operation-complexity)
7. [Multithreading architecture](#7-multithreading-architecture) · 8. [Synchronization strategy](#8-synchronization-strategy) · 9. [Build & run](#9-build-and-execution-instructions)
10. [Benchmark methodology](#10-benchmark-methodology) · 11. [Results](#11-actual-benchmark-results) · 12. [Limitations & future work](#12-limitations-and-future-improvements)

---

## 1. Project overview

| Component | File | Responsibility |
|---|---|---|
| `Task` | `include/task.hpp` | id, integer priority (**lower number = runs first**), payload (`std::function<void()>`), submission timestamp, metadata |
| `IndexedMinHeap` | `include/indexed_min_heap.hpp`, `src/indexed_min_heap.cpp` | The data structure. Single-threaded, fully tested on its own |
| `TaskScheduler` | `include/task_scheduler.hpp`, `src/task_scheduler.cpp` | Wraps the heap with a mutex + condition variables; submission, cancel, reprioritize, shutdown policies, counters |
| `ThreadPool` | `include/thread_pool.hpp`, `src/thread_pool.cpp` | Persistent worker threads (RAII, no detached threads, exceptions contained) |
| `LinearScheduler` | `benchmarks/linear_scheduler.hpp` | The O(n) baseline used only by the benchmark |
| `benchmark.hpp` | `include/benchmark.hpp` | Stopwatch, statistics, environment detection |

## 2. Problem statement

A system receives a large stream of work items from many producer threads. Each item has a priority, and a pool of
workers must always take the **most urgent** pending item next. In realistic systems the queue is not write-once:
tasks get **cancelled** (the user closed the tab), and tasks get **re-prioritised** (a background job becomes urgent).
The scheduler must therefore support, at scale and under concurrency:

* fast insert / take-the-best,
* fast cancel of an arbitrary task,
* fast priority change of an arbitrary task,
* deterministic behaviour for equal priorities,
* no lost, duplicated or hung tasks, and clean shutdown.

## 3. Why a normal priority queue is insufficient

`std::priority_queue` exposes only `push`, `top` and `pop`. Elements are anonymous: there is **no way to find, remove or
modify an element that is not at the top**. Workarounds are all unattractive:

| Workaround | Cost / problem |
|---|---|
| Scan the underlying container to find the task, then rebuild the heap | O(n) per operation, which is the baseline this project beats |
| "Lazy deletion": mark cancelled tasks and skip them when popped | Cancelled tasks keep occupying memory; the queue size is wrong; re-prioritising means inserting a duplicate and tracking which copy is live |
| Keep a `std::set` instead | O(log n) but heavier (node allocation, poor cache behaviour) and still needs an id→iterator map |

The index-mapped heap keeps the compact array layout of a binary heap **and** a map from task id to array position,
so any task can be located in O(1) and repaired in O(log n). `std::priority_queue` is not used anywhere in the scheduler.

## 4. System architecture

```mermaid
flowchart LR
    subgraph Producers
        P1[Producer 1]
        P2[Producer 2]
        PN[Producer N]
    end

    subgraph TaskScheduler["TaskScheduler (one mutex guards everything inside)"]
        direction TB
        SUB["submit() / cancel() / reprioritize()"]
        HEAP["IndexedMinHeap<br/>array of Tasks + id→index map"]
        CNT["Counters: submitted, completed,<br/>failed, cancelled, discarded, pending, running"]
        CV1(["work_cv_ - workers sleep here"])
        CV2(["idle_cv_ - waitUntilIdle() sleeps here"])
        SUB --> HEAP
        SUB --> CNT
        HEAP --- CV1
        CNT --- CV2
    end

    subgraph ThreadPool["ThreadPool (persistent workers)"]
        W1[Worker 1]
        W2[Worker 2]
        WM[Worker M]
    end

    P1 & P2 & PN -->|"submit(priority, fn)"| SUB
    CV1 -->|"waitAndPop()"| W1 & W2 & WM
    W1 & W2 & WM -->|"taskFinished(ok / error)"| CNT
```

**Execution flow of a single task**

```mermaid
sequenceDiagram
    participant P as Producer
    participant S as TaskScheduler
    participant H as IndexedMinHeap
    participant W as Worker

    W->>S: waitAndPop()
    Note over W,S: queue empty → worker sleeps on work_cv_ (no spinning)
    P->>P: build Task (outside the lock)
    P->>S: submitWithId(id, priority, fn)
    S->>S: lock mutex
    S->>H: insert(task)  [O(log n)]
    S->>S: ++submitted, unlock
    S-->>W: work_cv_.notify_one()
    W->>S: wake up, lock mutex
    S->>H: extractMin()  [O(log n)]
    S->>S: ++running, unlock → return Task
    W->>W: task.execute() (try/catch, no lock held)
    W->>S: taskFinished(ok or error)
    S->>S: lock, --running, ++completed/failed, notify idle_cv_ if drained
```

## 5. Index-mapped min-heap

A **binary min-heap** stores items in an array so that every item is "better" than its two children
(`children of i` are at `2i+1` and `2i+2`; the parent is at `(i-1)/2`). The best item is always at index 0.

Our heap adds one more structure, **`index_`: `unordered_map<TaskId, size_t>`**, recording where each task currently is:

```
heap_  (array):   [ A:p1 ][ C:p3 ][ B:p2 ][ E:p9 ][ D:p4 ]
                     0       1       2       3       4
index_ (map):     A→0   C→1   B→2   E→3   D→4
```

Every reordering goes through **one function, `swapNodes(i, j)`**, which swaps the two tasks *and* fixes both map
entries, so the map can never fall out of sync. The core operations:

* **`siftUp(i)`**: while the node is better than its parent, swap with the parent.
* **`siftDown(i)`**: while a child is better than the node, swap with the *better* child.
* **`insert`**: reject duplicate ids, append at the end, `siftUp`.
* **`extractMin` / `remove(id)`**: both use the same trick, `removeAt(pos)`: take the node out, move the **last** node into the hole (keeps the array dense), then `siftUp` *or* `siftDown` as needed (a node taken from the end of the array may be smaller *or* larger than its new neighbours; we try up first, and only go down if it did not move).
* **`updatePriority(id, p)`**: look up the position, change the priority, `siftUp` if it improved, `siftDown` if it got worse.
* **`peek()`**: return `&heap_[0]`.

**Deterministic tie-breaking.** The heap stamps every task with a monotonically increasing `sequence` on insertion and
orders by `(priority, sequence)`. This is a strict total order, so equal-priority tasks run first-in-first-out and two
runs on the same input give the same output. (An updated task keeps its original sequence.)

**Safety.** Duplicate ids are rejected (and the rejected task is left untouched); empty-heap and unknown-id operations
return `nullopt` / `false` / `nullptr` instead of misbehaving; `insert` has the strong exception guarantee (the id is
claimed in the map first and rolled back if growing the array throws; `Task`'s move operations are `static_assert`-ed `noexcept`);
`validate()` checks the heap property and the map's exact consistency, and the tests call it after operations.

## 6. Heap operation complexity

| Operation | `IndexedMinHeap` | Linear-scan baseline | Notes |
|---|---|---|---|
| `insert` | O(log n) | O(1) | Heap also does an O(1) hash lookup and duplicate check |
| `extractMin` | O(log n) | O(n) | |
| `remove(id)` | O(log n) | O(n) | Heap: O(1) lookup + O(log n) repair |
| `updatePriority(id, p)` | O(log n) | O(n) | |
| `peek` | **O(1)** | O(n) | |
| `contains(id)` | O(1) average | O(n) | |

Space: O(n) for both the array and the map. (Hash-map operations are O(1) on average; the worst case with an adversarial hash is O(n).)

## 7. Multithreading architecture

* **Producers** (any number of threads) call `submit()` / `submitWithId()`. Task objects are built *before* taking the lock.
* **Workers** are persistent threads owned by `ThreadPool`. Each runs `waitAndPop → execute → taskFinished` in a loop,
  so one thread processes many tasks (no thread-per-task cost).
* **Exception containment.** `task.execute()` is wrapped in `try/catch (std::exception&)` and `catch (...)`. A throwing task is
  recorded as *failed* (count + message + label, first 256 kept) and the worker carries on. Failures are never silent.
* **Shutdown policies** (documented in `task_scheduler.hpp`; tasks that are already running are never interrupted):

  | Policy | Behaviour |
  |---|---|
  | `Drain` (default) | New submissions are rejected (`SubmitStatus::ShutDown`); workers keep going until **every pending task has run**, then exit |
  | `Discard` | New submissions are rejected; pending tasks are dropped and counted as `discarded`; workers finish the task they are running and exit |

* **RAII.** `~ThreadPool()` performs `shutdown(Drain)` and joins every thread. No detached threads exist. If creating a thread
  throws part-way through the constructor, the threads already started are stopped and joined before the exception propagates
  (destroying a joinable `std::thread` would otherwise call `std::terminate`).
* **Accounting.** `stats()` returns a snapshot taken under the lock for which this identity always holds
  (tested continuously by an observer thread while the system runs):
  `submitted == completed + failed + cancelled + discarded + pending + running`.

## 8. Synchronization strategy

*(Beginner-friendly glossary: a **mutex** lets only one thread at a time into a critical section; a **condition variable**
lets a thread sleep until another thread says "something changed" - so it uses no CPU while waiting.)*

* **One `std::mutex`** protects the heap and all counters. A single lock keeps the invariants easy to reason about: it is
  impossible to observe a task that has left the heap but is not yet counted as running. There is never a second lock held
  at the same time, so lock-ordering deadlocks cannot occur.
* **`work_cv_`**: workers wait with a predicate (`!heap.empty() || shutdown`). The predicate form handles spurious wake-ups and lost
  wake-ups (the condition is re-checked under the lock). `submit` calls `notify_one`; `shutdown` calls `notify_all`.
* **`idle_cv_`**: `waitUntilIdle()` sleeps until `heap.empty() && running == 0`; notified whenever that may have become true.
* **Narrow critical sections**: tasks are constructed before locking and executed after unlocking; notifications are sent after
  unlocking so a woken worker does not immediately block on the mutex.
* **No busy waiting** anywhere in the library. (The tests use `sleep_for` only to create timing situations, e.g. letting workers fall asleep, or to poll from an observer thread.)
* **Verification**: ThreadSanitizer (GCC and Clang) reports no data races across all 48 tests including the 100k-task stress test, and GCC's TSan build also ran the demo cleanly; TSan was
  also confirmed to detect a deliberate race on this machine, so a clean run is meaningful.

## 9. Build and execution instructions

Requirements: CMake ≥ 3.16, a C++17 compiler (tested with GCC 13.3 and Clang 18.1), Python 3 + matplotlib only for the graph.

```bash
# Build (Release is the default build type)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j

# Run all tests (heap_tests, scheduler_tests, concurrency_tests)
ctest --test-dir build --output-on-failure

# Concurrent workload: 10 producers, 8 workers, 100,000 tasks (verifies exactly-once execution)
./build/task_scheduler_demo                       # options: --producers N --workers N --tasks N --work N --seed N

# Benchmark (about 70 s on the reference machine); writes CSVs + summary into results/
./build/benchmark_runner --iterations 5 --out-dir results
python3 scripts/plot_results.py results           # -> results/benchmark_comparison.png

# Or everything in one go:
scripts/run_all.sh
```

**Debug and sanitizer builds**

```bash
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug
cmake -S . -B build-asan  -DCMAKE_BUILD_TYPE=Debug -DTS_ENABLE_ASAN=ON -DTS_ENABLE_UBSAN=ON
cmake -S . -B build-tsan  -DCMAKE_BUILD_TYPE=Debug -DTS_ENABLE_TSAN=ON      # TSan cannot be combined with ASan
cmake --build build-tsan -j && ctest --test-dir build-tsan --output-on-failure

# Use Clang instead of GCC:
cmake -S . -B build-clang -DCMAKE_CXX_COMPILER=clang++ -DTS_WARNINGS_AS_ERRORS=ON
```

| CMake option | Default | Meaning |
|---|---|---|
| `CMAKE_BUILD_TYPE` | `Release` | `Release` (`-O3 -DNDEBUG`) or `Debug` |
| `TS_ENABLE_ASAN` / `TS_ENABLE_UBSAN` / `TS_ENABLE_TSAN` | `OFF` | Sanitizers (configure fails with a clear message if unsupported) |
| `TS_BUILD_TESTS` / `TS_BUILD_BENCHMARKS` | `ON` | Skip building tests / benchmark |
| `TS_WARNINGS_AS_ERRORS` | `OFF` | `-Werror` (the project builds warning-free with `-Wall -Wextra -Wpedantic -Wshadow -Wconversion`) |

**Test suite (48 tests)**

| Binary | Tests | Covers |
|---|---|---|
| `heap_tests` | 19 | insertion, extraction, ordering, duplicate ids, arbitrary removal (root/leaf/middle/unknown), priority updates (up/down/equal/unknown), equal-priority tie-breaking and determinism, empty heap, clear/reuse, extreme priorities, payload integrity, and a 20,000-step randomized differential test against a reference model with `validate()` |
| `scheduler_tests` | 19 | priority/FIFO hand-out order, duplicate-pending ids, auto-id collisions, cancel, reprioritize, rejection after shutdown, exactly-once execution, exception handling (std and non-std), bounded failure records, Drain vs. Discard shutdown, idempotent shutdown, RAII destructor, zero-worker error, idle timeout, timing counters |
| `concurrency_tests` | 10 | 8 concurrent producers, racing duplicate ids (exactly one winner), concurrent execution exactly-once, always-consistent stats snapshots, worker sleep/wake cycles, shutdown during active submission, Discard under load, mixed failures, concurrent cancel/reprioritize, and the **100,000-task / 10-producer / 8-worker stress test** |

## 10. Benchmark methodology

`benchmarks/benchmark.cpp` runs, for each N ∈ {1k, 5k, 10k, 20k, 50k, 100k}, the **same workload** on both implementations:

1. **Insert** N tasks (ids 1..N; random priorities in [0, 9999], shared by both implementations).
2. **Update** the priority of N/10 randomly chosen tasks.
3. **Remove** N/10 randomly chosen tasks by id.
4. **Extract** the remaining 9N/10 tasks in priority order.

Fairness controls:

* **Same `Task` type, same inputs, same thread, same compiler flags**; separate container instances; capacity reserved before timing for both.
* Timing with `std::chrono::steady_clock`, one stopwatch per phase. **No I/O, task construction or verification inside timed regions.**
* An untimed warm-up run first; then **5 iterations** per size, **alternating execution order** (A,B then B,A…) to cancel order/thermal effects; means and sample standard deviations are reported (the raw per-iteration data is in `results/benchmark_raw.csv`).
* **Correctness cross-check:** both implementations produce an order-sensitive checksum of their extraction sequence; the runner aborts if they ever differ. They matched on every iteration, proving identical work and identical tie-breaking.
* The baseline is not strawman-ed: its insert is an O(1) `push_back` (it skips the duplicate check the heap performs), and its removal uses O(1) swap-with-last after the O(n) search.
* "Throughput (tasks/s)" = N ÷ total time of the whole insert → update → remove → extract lifecycle.

**Environment of the reported run:** Intel Xeon @ 2.10 GHz (VM), **1 logical core**, 3.9 GB RAM, Linux 6.18 x86_64 ·
**GCC 13.3.0**, `-O3 -DNDEBUG` (Release), C++17, no sanitizers · `sizeof(Task) = 96 bytes`.
The full machine/compiler description is in `results/benchmark_summary.md`.

## 11. Actual benchmark results

All numbers below were produced by `benchmark_runner` on the environment above (mean of 5 iterations; `±` is sample std-dev).
Files: `results/benchmark_results.csv`, `benchmark_speedup.csv`, `benchmark_raw.csv`, `benchmark_summary.md`, `benchmark_comparison.png`.

**Total execution time and speedup** (Speedup = baseline time ÷ optimized time)

| Tasks | Baseline: vector + linear scan (ms) | Optimized: indexed heap (ms) | Speedup |
|---:|---:|---:|---:|
| 1,000 | 0.46 ± 0.03 | 0.24 ± 0.01 | **1.9×** |
| 5,000 | 8.49 ± 0.36 | 1.57 ± 0.16 | **5.4×** |
| 10,000 | 37.73 ± 1.22 | 3.60 ± 0.60 | **10.5×** |
| 20,000 | 135.22 ± 1.88 | 8.70 ± 0.33 | **15.5×** |
| 50,000 | 2,107.15 ± 56.75 | 27.28 ± 1.42 | **77.2×** |
| 100,000 | 11,802.70 ± 211.57 | 62.90 ± 5.25 | **187.7×** |

**Overall throughput (tasks/second)**

| Tasks | Baseline | Optimized |
|---:|---:|---:|
| 1,000 | 2,177,079 | 4,216,925 |
| 10,000 | 265,070 | 2,776,792 |
| 100,000 | 8,473 | 1,589,898 |

**Per-operation speedup (baseline time ÷ heap time) and heap throughput at 100,000 tasks**

| Operation | Operations timed | Heap ops/s | Baseline ops/s | Speedup |
|---|---:|---:|---:|---:|
| Insert | 100,000 | 13,605,630 | 44,518,313 | **0.31× (baseline is faster)** |
| Extract-min | 90,000 | 1,734,496 | 9,440 | 183.7× |
| Remove by id | 10,000 | 4,851,849 | 9,121 | 531.9× |
| Update priority | 10,000 | 6,258,215 | 8,543 | 732.6× |

Per-operation tables for every size are in `results/benchmark_summary.md`.

**How to read these results honestly**

* The heap's advantage **grows with N** as expected from O(log n) vs. O(n): 1.9× at 1k tasks and 187.7× at 100k.
* **Insert is slower in the heap** (about 0.15–0.35× the baseline's speed across sizes): it does O(log n) sifting plus a hash-map insertion, whereas `push_back` does neither. This is the price of being able to remove/update by id, and it is repaid many times over in the other operations.
* The jump in speedup between 20k (15.5×) and 50k (77.2×) is steeper than a clean n/log n curve. At 96 bytes per task, 20k tasks (≈1.9 MB) roughly fit in this VM's 2 MB L2 cache whereas 50k tasks (≈4.8 MB) do not, which is consistent with the baseline's full scans becoming cache-bound. I did not run a cache profiler to prove this, so treat it as a plausible explanation rather than a verified one.
* Results are from a single virtualized machine; absolute numbers will differ elsewhere. The *shape* (a growing gap) is what the algorithms predict.

**Concurrent workload** (`task_scheduler_demo`, 10 producers, 8 workers, 100,000 tasks, ~200-iteration CPU loop per task): all runs passed verification
(every task executed exactly once, 0 failures, `pending = running = 0`, accounting identity holds). Three consecutive runs finished in 150.8 ms, 138.5 ms and
138.9 ms (≈ 663k–722k tasks/s). **Important caveat:** the reference machine has a *single* logical core, so these figures measure the scheduler's
locking/queueing overhead, not parallel speed-up; on a multi-core machine the single mutex would become the contention point (see below). I did not measure multi-core scaling.

## 12. Limitations and future improvements

* **Single global lock.** Simple and provably consistent, but under many cores and very short tasks it serialises submit/pop. Options: shard the queue per worker with work stealing (loses strict global priority order), batch submissions, or a lock-free/concurrent skip-list.
* **Multi-core scaling is unmeasured** (benchmarking was done on a 1-core VM).
* **`std::unordered_map` is node-based.** Replacing it with a flat open-addressing map would cut allocation and cache misses (it is the main reason heap inserts are slower than `push_back`); likewise storing small keys in the heap array and the heavy payload out of line would make `swapNodes` cheaper than moving 96-byte tasks.
* **Cache-friendlier baseline.** A struct-of-arrays linear scan would run faster than this baseline (constant factor) but would remain O(n); the speedups reported are against the straightforward `vector<Task>` design.
* **Task IDs are unique among pending tasks only** (a finished task's id may be reused); a global uniqueness guarantee would need an additional set.
* **No task dependencies, deadlines, retries, or priority aging** (starvation of low-priority tasks is possible by design).
* **Failure details are bounded** (first 256 kept; the count is always exact).
* Sanitizer-instrumented and Debug builds are far slower; benchmark numbers are only meaningful for the Release build.

## Project layout

```
task-scheduler/
├── CMakeLists.txt
├── README.md
├── cmake/build_info.hpp.in        # generates compiler/flags info embedded in benchmark reports
├── include/  task.hpp  indexed_min_heap.hpp  task_scheduler.hpp  thread_pool.hpp  benchmark.hpp
├── src/      indexed_min_heap.cpp  task_scheduler.cpp  thread_pool.cpp  main.cpp
├── benchmarks/ linear_scheduler.hpp  benchmark.cpp
├── tests/    test_framework.hpp  test_main.cpp  heap_tests.cpp  scheduler_tests.cpp  concurrency_tests.cpp
├── scripts/  run_all.sh  plot_results.py
└── results/  benchmark_results.csv  benchmark_speedup.csv  benchmark_raw.csv
              benchmark_summary.md  benchmark_comparison.png
```

Structure changes vs. the original brief (all additive): `tests/test_framework.hpp` + `test_main.cpp` (a dependency-free test harness
instead of GoogleTest), `scripts/` (graph + one-shot runner), `cmake/` (build-info header), extra result files.
