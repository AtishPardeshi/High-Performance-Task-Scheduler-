// thread_pool.hpp - persistent worker threads that pull tasks from a TaskScheduler.
#pragma once

#include <cstddef>
#include <mutex>
#include <thread>
#include <vector>

#include "task_scheduler.hpp"

namespace ts {

/// A fixed set of long-lived worker threads.
///
/// Each worker loops: wait for a task -> run it (catching every exception) ->
/// report the result -> repeat. Workers sleep on a condition variable while
/// the queue is empty and exit only when the scheduler is shut down.
///
/// RAII: the destructor performs shutdown(Drain) and joins all threads, so a
/// ThreadPool can never leak a running thread. No thread is ever detached.
class ThreadPool {
public:
    /// Starts `worker_count` threads immediately. Throws std::invalid_argument
    /// for 0 workers. If starting a thread fails, the already started ones are
    /// stopped and joined before the exception propagates.
    ThreadPool(TaskScheduler& scheduler, std::size_t worker_count);
    ~ThreadPool();

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    /// Shut the scheduler down with `policy`, wait for the workers to finish
    /// their current task, and join them. Safe to call repeatedly / concurrently.
    void shutdown(ShutdownPolicy policy = ShutdownPolicy::Drain);

    std::size_t workerCount() const noexcept { return worker_count_; }
    SchedulerStats stats() const { return scheduler_.stats(); }

private:
    void workerLoop();

    TaskScheduler& scheduler_;
    const std::size_t worker_count_;
    std::vector<std::thread> workers_;
    std::mutex join_mutex_;  // serialises shutdown()/join
};

}  // namespace ts
