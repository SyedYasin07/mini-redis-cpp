#pragma once

#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace miniredis::test {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> tests;
    return tests;
}

struct Registrar {
    Registrar(std::string name, std::function<void()> fn) {
        registry().push_back({std::move(name), std::move(fn)});
    }
};

class AssertionFailure : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

template <typename A, typename B>
void checkEqual(const A& actual, const B& expected, const char* file, int line) {
    if (!(actual == expected)) {
        std::ostringstream oss;
        oss << file << ":" << line << ": equality check failed";
        throw AssertionFailure(oss.str());
    }
}

inline void checkTrue(bool cond, const char* expr, const char* file, int line) {
    if (!cond) {
        std::ostringstream oss;
        oss << file << ":" << line << ": assertion failed: " << expr;
        throw AssertionFailure(oss.str());
    }
}

}  // namespace miniredis::test

#define MINIREDIS_CONCAT_IMPL(a, b) a##b
#define MINIREDIS_CONCAT(a, b) MINIREDIS_CONCAT_IMPL(a, b)

#define TEST_CASE(name)                                                       \
    static void MINIREDIS_CONCAT(test_fn_, __LINE__)();                       \
    static ::miniredis::test::Registrar MINIREDIS_CONCAT(test_reg_, __LINE__)( \
        name, MINIREDIS_CONCAT(test_fn_, __LINE__));                          \
    static void MINIREDIS_CONCAT(test_fn_, __LINE__)()

#define CHECK(cond) ::miniredis::test::checkTrue(static_cast<bool>(cond), #cond, __FILE__, __LINE__)
#define CHECK_EQ(actual, expected) ::miniredis::test::checkEqual((actual), (expected), __FILE__, __LINE__)
