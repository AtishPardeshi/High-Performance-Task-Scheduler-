#include <chrono>
#include <cstring>
#include <exception>

#include "test_framework.hpp"

// Usage: <test-binary> [--list] [name-substring]
int main(int argc, char** argv) {
    const char* filter = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--list") == 0) {
            for (const auto& t : tf::registry()) std::cout << t.name << "\n";
            return 0;
        }
        filter = argv[i];
    }

    int run = 0, failed = 0;
    for (const auto& t : tf::registry()) {
        if (filter && std::string(t.name).find(filter) == std::string::npos) continue;
        ++run;
        const int before = tf::failureCount().load();
        const auto start = std::chrono::steady_clock::now();
        std::cout << "[ RUN  ] " << t.name << std::endl;
        try {
            t.fn();
        } catch (const tf::RequireFailure&) {
            // already reported
        } catch (const std::exception& e) {
            tf::reportFailure(__FILE__, __LINE__, std::string("unexpected exception: ") + e.what());
        } catch (...) {
            tf::reportFailure(__FILE__, __LINE__, "unexpected non-standard exception");
        }
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - start).count();
        const bool ok = tf::failureCount().load() == before;
        if (!ok) ++failed;
        std::cout << (ok ? "[  OK  ] " : "[ FAIL ] ") << t.name << " (" << ms << " ms)" << std::endl;
    }
    std::cout << "\n" << (run - failed) << "/" << run << " tests passed"
              << (failed ? "  <-- FAILURES" : "") << std::endl;
    return failed == 0 ? 0 : 1;
}
