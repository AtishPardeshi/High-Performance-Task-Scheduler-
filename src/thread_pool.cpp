#include "thread_pool.hpp"

#include <exception>
#include <stdexcept>
#include <string>

namespace ts {

ThreadPool::ThreadPool(TaskScheduler& scheduler, std::size_t worker_count)
    : scheduler_(scheduler), worker_count_(worker_count) {
    if (worker_count == 0) throw std::invalid_argument("ThreadPool needs at least one worker");
    workers_.reserve(worker_count);
    try {
        for (std::size_t i = 0; i < worker_count; ++i) {
            workers_.emplace_back([this] { workerLoop(); });
        }
    } catch (...) {
        // std::thread creation can fail (resource limits). A std::thread that is
        // destroyed while joinable calls std::terminate, so clean up first.
        scheduler_.shutdown(ShutdownPolicy::Discard);
        for (auto& t : workers_) t.join();
        throw;
    }
}

ThreadPool::~ThreadPool() {
    shutdown(ShutdownPolicy::Drain);
}

void ThreadPool::shutdown(ShutdownPolicy policy) {
    scheduler_.shutdown(policy);
    std::lock_guard<std::mutex> lock(join_mutex_);
    for (auto& t : workers_) {
        if (t.joinable()) t.join();
    }
}

void ThreadPool::workerLoop() {
    Task task;
    while (scheduler_.waitAndPop(task)) {
        bool ok = true;
        std::string error;
        const auto start = Clock::now();
        try {
            task.execute();
        } catch (const std::exception& e) {
            ok = false;
            error = e.what();
        } catch (...) {
            ok = false;
            error = "non-standard exception";
        }
        const auto end = Clock::now();
        scheduler_.taskFinished(task, ok, error, start - task.submitted_at, end - start);
        task = Task{};  // release captured resources now, outside the scheduler lock
    }
}

}  // namespace ts
