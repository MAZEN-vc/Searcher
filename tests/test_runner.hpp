#pragma once

#include <cmath>
#include <concepts>
#include <cstdint>
#include <exception>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace searcher::test {

struct TestCaseEntry {
    const char* name;
    std::function<void()> fn;
};

inline std::vector<TestCaseEntry>& registry() {
    static std::vector<TestCaseEntry> entries;
    return entries;
}

inline int& currentFailures() {
    static int failures = 0;
    return failures;
}

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) {
        registry().push_back(TestCaseEntry{name, std::move(fn)});
    }
};

template <typename T>
inline constexpr bool is_numeric_int_v =
    std::is_integral_v<T> &&
    !std::is_same_v<std::remove_cv_t<T>, bool> &&
    !std::is_same_v<std::remove_cv_t<T>, char> &&
    !std::is_same_v<std::remove_cv_t<T>, signed char> &&
    !std::is_same_v<std::remove_cv_t<T>, unsigned char> &&
    !std::is_same_v<std::remove_cv_t<T>, wchar_t> &&
    !std::is_same_v<std::remove_cv_t<T>, char8_t> &&
    !std::is_same_v<std::remove_cv_t<T>, char16_t> &&
    !std::is_same_v<std::remove_cv_t<T>, char32_t>;

template <typename T>
inline std::string formatValue(const T& value) {
    using Decayed = std::decay_t<T>;
    if constexpr (std::is_same_v<Decayed, bool>) {
        return value ? "true" : "false";
    } else if constexpr (std::is_enum_v<Decayed>) {
        return std::to_string(static_cast<std::underlying_type_t<Decayed>>(value));
    } else if constexpr (requires(std::ostringstream& os, const T& v) { os << v; }) {
        std::ostringstream oss;
        oss << value;
        return oss.str();
    } else {
        return "<value>";
    }
}

template <typename A, typename B>
inline bool cmpEqual(const A& a, const B& b) {
    if constexpr (is_numeric_int_v<std::decay_t<A>> && is_numeric_int_v<std::decay_t<B>>) {
        return std::cmp_equal(a, b);
    } else {
        return a == b;
    }
}

template <typename A, typename B>
inline bool cmpLess(const A& a, const B& b) {
    if constexpr (is_numeric_int_v<std::decay_t<A>> && is_numeric_int_v<std::decay_t<B>>) {
        return std::cmp_less(a, b);
    } else {
        return a < b;
    }
}

template <typename A, typename B>
inline bool cmpGreater(const A& a, const B& b) {
    if constexpr (is_numeric_int_v<std::decay_t<A>> && is_numeric_int_v<std::decay_t<B>>) {
        return std::cmp_greater(a, b);
    } else {
        return a > b;
    }
}

template <typename A, typename B>
inline bool cmpLessEqual(const A& a, const B& b) {
    if constexpr (is_numeric_int_v<std::decay_t<A>> && is_numeric_int_v<std::decay_t<B>>) {
        return std::cmp_less_equal(a, b);
    } else {
        return a <= b;
    }
}

template <typename A, typename B>
inline bool cmpGreaterEqual(const A& a, const B& b) {
    if constexpr (is_numeric_int_v<std::decay_t<A>> && is_numeric_int_v<std::decay_t<B>>) {
        return std::cmp_greater_equal(a, b);
    } else {
        return a >= b;
    }
}

inline bool expectTrue(bool cond, const char* expr, const char* file, int line) {
    if (!cond) {
        ++currentFailures();
        std::cerr << "  [FAIL] " << file << ":" << line
                  << ": expected true: " << expr << "\n";
    }
    return cond;
}

inline bool expectFalse(bool cond, const char* expr, const char* file, int line) {
    if (cond) {
        ++currentFailures();
        std::cerr << "  [FAIL] " << file << ":" << line
                  << ": expected false: " << expr << "\n";
    }
    return !cond;
}

template <typename A, typename B>
inline bool expectEq(const A& a, const B& b, const char* exprA, const char* exprB,
                     const char* file, int line) {
    const bool ok = cmpEqual(a, b);
    if (!ok) {
        ++currentFailures();
        std::cerr << "  [FAIL] " << file << ":" << line
                  << ": expected (" << exprA << ") == (" << exprB << "), got ["
                  << formatValue(a) << "] vs [" << formatValue(b) << "]\n";
    }
    return ok;
}

template <typename A, typename B>
inline bool expectNe(const A& a, const B& b, const char* exprA, const char* exprB,
                     const char* file, int line) {
    const bool ok = !cmpEqual(a, b);
    if (!ok) {
        ++currentFailures();
        std::cerr << "  [FAIL] " << file << ":" << line
                  << ": expected (" << exprA << ") != (" << exprB << "), both ["
                  << formatValue(a) << "]\n";
    }
    return ok;
}

template <typename A, typename B>
inline bool expectLt(const A& a, const B& b, const char* exprA, const char* exprB,
                     const char* file, int line) {
    const bool ok = cmpLess(a, b);
    if (!ok) {
        ++currentFailures();
        std::cerr << "  [FAIL] " << file << ":" << line
                  << ": expected (" << exprA << ") < (" << exprB << "), got ["
                  << formatValue(a) << "] vs [" << formatValue(b) << "]\n";
    }
    return ok;
}

template <typename A, typename B>
inline bool expectLe(const A& a, const B& b, const char* exprA, const char* exprB,
                     const char* file, int line) {
    const bool ok = cmpLessEqual(a, b);
    if (!ok) {
        ++currentFailures();
        std::cerr << "  [FAIL] " << file << ":" << line
                  << ": expected (" << exprA << ") <= (" << exprB << "), got ["
                  << formatValue(a) << "] vs [" << formatValue(b) << "]\n";
    }
    return ok;
}

template <typename A, typename B>
inline bool expectGt(const A& a, const B& b, const char* exprA, const char* exprB,
                     const char* file, int line) {
    const bool ok = cmpGreater(a, b);
    if (!ok) {
        ++currentFailures();
        std::cerr << "  [FAIL] " << file << ":" << line
                  << ": expected (" << exprA << ") > (" << exprB << "), got ["
                  << formatValue(a) << "] vs [" << formatValue(b) << "]\n";
    }
    return ok;
}

template <typename A, typename B>
inline bool expectGe(const A& a, const B& b, const char* exprA, const char* exprB,
                     const char* file, int line) {
    const bool ok = cmpGreaterEqual(a, b);
    if (!ok) {
        ++currentFailures();
        std::cerr << "  [FAIL] " << file << ":" << line
                  << ": expected (" << exprA << ") >= (" << exprB << "), got ["
                  << formatValue(a) << "] vs [" << formatValue(b) << "]\n";
    }
    return ok;
}

inline bool expectNear(double a, double b, double eps, const char* exprA,
                       const char* exprB, const char* file, int line) {
    const bool ok = std::fabs(a - b) <= eps;
    if (!ok) {
        ++currentFailures();
        std::cerr << "  [FAIL] " << file << ":" << line
                  << ": expected |" << exprA << " - " << exprB << "| <= " << eps
                  << ", got [" << a << "] vs [" << b << "]\n";
    }
    return ok;
}

inline int runAll() {
    int totalTests = 0;
    int failedTests = 0;
    for (const auto& tc : registry()) {
        ++totalTests;
        const int before = currentFailures();
        try {
            tc.fn();
        } catch (const std::exception& ex) {
            ++currentFailures();
            std::cerr << "  [EXCEPTION] " << tc.name << ": " << ex.what() << "\n";
        } catch (...) {
            ++currentFailures();
            std::cerr << "  [EXCEPTION] " << tc.name << ": unknown exception\n";
        }
        if (currentFailures() > before) {
            ++failedTests;
            std::cerr << "[FAILED] " << tc.name << "\n";
        } else {
            std::cout << "[PASSED] " << tc.name << "\n";
        }
    }
    std::cout << "Summary: " << (totalTests - failedTests) << "/" << totalTests
              << " test cases passed (" << currentFailures() << " assertion failures).\n";
    return failedTests == 0 && currentFailures() == 0 ? 0 : 1;
}

}  // namespace searcher::test

#define SEARCHER_TEST_CONCAT_INNER(a, b) a##b
#define SEARCHER_TEST_CONCAT(a, b) SEARCHER_TEST_CONCAT_INNER(a, b)

#define TEST_CASE(name)                                                               \
    static void SEARCHER_TEST_CONCAT(searcher_test_fn_, __LINE__)();              \
    static ::searcher::test::Registrar SEARCHER_TEST_CONCAT(searcher_test_reg_, \
                                                                __LINE__)(            \
        name, &SEARCHER_TEST_CONCAT(searcher_test_fn_, __LINE__));                \
    static void SEARCHER_TEST_CONCAT(searcher_test_fn_, __LINE__)()

#define EXPECT_TRUE(cond) \
    ::searcher::test::expectTrue(static_cast<bool>(cond), #cond, __FILE__, __LINE__)
#define EXPECT_FALSE(cond) \
    ::searcher::test::expectFalse(static_cast<bool>(cond), #cond, __FILE__, __LINE__)
#define EXPECT_EQ(a, b) \
    ::searcher::test::expectEq((a), (b), #a, #b, __FILE__, __LINE__)
#define EXPECT_NE(a, b) \
    ::searcher::test::expectNe((a), (b), #a, #b, __FILE__, __LINE__)
#define EXPECT_LT(a, b) \
    ::searcher::test::expectLt((a), (b), #a, #b, __FILE__, __LINE__)
#define EXPECT_LE(a, b) \
    ::searcher::test::expectLe((a), (b), #a, #b, __FILE__, __LINE__)
#define EXPECT_GT(a, b) \
    ::searcher::test::expectGt((a), (b), #a, #b, __FILE__, __LINE__)
#define EXPECT_GE(a, b) \
    ::searcher::test::expectGe((a), (b), #a, #b, __FILE__, __LINE__)
#define EXPECT_NEAR(a, b, eps) \
    ::searcher::test::expectNear((a), (b), (eps), #a, #b, __FILE__, __LINE__)

#define ASSERT_TRUE(cond)                                                               \
    if (!::searcher::test::expectTrue(static_cast<bool>(cond), #cond, __FILE__,       \
                                        __LINE__))                                      \
    return
#define ASSERT_FALSE(cond)                                                              \
    if (!::searcher::test::expectFalse(static_cast<bool>(cond), #cond, __FILE__,      \
                                         __LINE__))                                     \
    return
#define ASSERT_EQ(a, b)                                                                 \
    if (!::searcher::test::expectEq((a), (b), #a, #b, __FILE__, __LINE__))            \
    return
#define ASSERT_NE(a, b)                                                                 \
    if (!::searcher::test::expectNe((a), (b), #a, #b, __FILE__, __LINE__))            \
    return
#define ASSERT_LT(a, b)                                                                 \
    if (!::searcher::test::expectLt((a), (b), #a, #b, __FILE__, __LINE__))            \
    return
#define ASSERT_LE(a, b)                                                                 \
    if (!::searcher::test::expectLe((a), (b), #a, #b, __FILE__, __LINE__))            \
    return
#define ASSERT_GT(a, b)                                                                 \
    if (!::searcher::test::expectGt((a), (b), #a, #b, __FILE__, __LINE__))            \
    return
#define ASSERT_GE(a, b)                                                                 \
    if (!::searcher::test::expectGe((a), (b), #a, #b, __FILE__, __LINE__))            \
    return

#define TEST_MAIN()                                                                     \
    int main() {                                                                        \
        return ::searcher::test::runAll();                                            \
    }
