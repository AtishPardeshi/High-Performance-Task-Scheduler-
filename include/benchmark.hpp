// benchmark.hpp - small helpers shared by the demo workload and the benchmark runner.
#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if defined(__unix__) || defined(__APPLE__)
#include <sys/utsname.h>
#endif

namespace ts::bench {

/// Wall-clock stopwatch on std::chrono::steady_clock (monotonic, unaffected by clock changes).
class Stopwatch {
public:
    Stopwatch() : start_(std::chrono::steady_clock::now()) {}
    void restart() { start_ = std::chrono::steady_clock::now(); }
    double elapsedMs() const {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_).count();
    }
    double elapsedSeconds() const { return elapsedMs() / 1000.0; }
private:
    std::chrono::steady_clock::time_point start_;
};

struct Summary {
    double mean = 0, stddev = 0, min = 0, max = 0;
};

inline Summary summarize(const std::vector<double>& v) {
    Summary s;
    if (v.empty()) return s;
    double sum = 0;
    for (double x : v) sum += x;
    s.mean = sum / static_cast<double>(v.size());
    double sq = 0;
    for (double x : v) sq += (x - s.mean) * (x - s.mean);
    s.stddev = v.size() > 1 ? std::sqrt(sq / static_cast<double>(v.size() - 1)) : 0.0;  // sample std-dev
    s.min = *std::min_element(v.begin(), v.end());
    s.max = *std::max_element(v.begin(), v.end());
    return s;
}

/// Description of the machine the numbers were measured on.
struct EnvironmentInfo {
    std::string cpu_model = "unknown";
    unsigned logical_cores = 0;
    unsigned long long memory_mb = 0;
    std::string os = "unknown";
};

inline EnvironmentInfo collectEnvironment() {
    EnvironmentInfo e;
    e.logical_cores = std::thread::hardware_concurrency();
#if defined(__unix__) || defined(__APPLE__)
    utsname u{};
    if (uname(&u) == 0) e.os = std::string(u.sysname) + " " + u.release + " " + u.machine;
#endif
    std::ifstream cpu("/proc/cpuinfo");  // Linux only; other platforms keep "unknown"
    for (std::string line; std::getline(cpu, line);) {
        if (line.rfind("model name", 0) == 0) {
            auto colon = line.find(':');
            if (colon != std::string::npos) e.cpu_model = line.substr(colon + 2);
            break;
        }
    }
    std::ifstream mem("/proc/meminfo");
    for (std::string line; std::getline(mem, line);) {
        if (line.rfind("MemTotal:", 0) == 0) {
            e.memory_mb = std::stoull(line.substr(9)) / 1024;
            break;
        }
    }
    return e;
}

inline std::string fmt(double v, int decimals = 2) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", decimals, v);
    return buf;
}

}  // namespace ts::bench
