// test_framework.hpp - a tiny header-only test framework (no dependencies).
//
//   TEST(name) { CHECK(x == 1); CHECK_EQ(a, b); REQUIRE(ptr != nullptr); }
//
// CHECK* record a failure and keep going; REQUIRE* abort the current test.
// tests/test_main.cpp supplies main() and runs every registered test.
#pragma once

#include <atomic>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace tf {

struct TestCase {
    const char* name;
    void (*fn)();
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> tests;
    return tests;
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) { registry().push_back({name, fn}); }
};

struct RequireFailure {};  // thrown by REQUIRE to abort the current test

inline std::atomic<int>& failureCount() {
    static std::atomic<int> count{0};
    return count;
}

inline void reportFailure(const char* file, int line, const std::string& message) {
    static std::mutex m;  // checks may be reported from several threads
    std::lock_guard<std::mutex> lock(m);
    ++failureCount();
    std::cerr << "    FAILED " << file << ":" << line << ": " << message << "\n";
}

template <typename T, typename = void>
struct Printable : std::false_type {};
template <typename T>
struct Printable<T, std::void_t<decltype(std::declval<std::ostream&>() << std::declval<const T&>())>>
    : std::true_type {};

template <typename T>
std::string show(const T& value) {
    if constexpr (Printable<T>::value) {
        std::ostringstream os;
        os << value;
        return os.str();
    } else {
        return "<unprintable>";
    }
}

template <typename A, typename B>
bool checkEq(const char* file, int line, const char* ea, const char* eb, const A& a, const B& b) {
    if (a == b) return true;
    reportFailure(file, line, std::string(ea) + " == " + eb + "  (" + show(a) + " vs " + show(b) + ")");
    return false;
}

}  // namespace tf

#define TEST(name)                                          \
    static void name();                                     \
    static ::tf::Registrar tf_registrar_##name(#name, &name); \
    static void name()

#define CHECK(cond) \
    do { if (!(cond)) ::tf::reportFailure(__FILE__, __LINE__, #cond); } while (0)
#define CHECK_EQ(a, b) ((void)::tf::checkEq(__FILE__, __LINE__, #a, #b, (a), (b)))
#define REQUIRE(cond)                                                   \
    do { if (!(cond)) { ::tf::reportFailure(__FILE__, __LINE__, #cond); throw ::tf::RequireFailure{}; } } while (0)
#define REQUIRE_EQ(a, b)                                                           \
    do { if (!::tf::checkEq(__FILE__, __LINE__, #a, #b, (a), (b))) throw ::tf::RequireFailure{}; } while (0)
