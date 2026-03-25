#pragma once

#include <cstdint>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

static int testsPassed = 0;
static int testsFailed = 0;

#define TEST(name)                                                   \
    do {                                                             \
        std::cout << "  " << #name << "... " << std::flush;         \
        try {                                                        \
            test_##name();                                           \
            std::cout << "PASS" << std::endl;                        \
            ++testsPassed;                                           \
        } catch (const std::exception& e) {                          \
            std::cout << "FAIL: " << e.what() << std::endl;          \
            ++testsFailed;                                           \
        }                                                            \
    } while (0)

#define ASSERT_EQ(a, b)                                                                        \
    do {                                                                                       \
        auto _a = (a);                                                                         \
        auto _b = (b);                                                                         \
        if (_a != _b) {                                                                        \
            std::ostringstream oss;                                                             \
            oss << "Expected " << #a << " == " << #b << ", got " << (uint64_t)_a << " vs "     \
                << (uint64_t)_b << " at line " << __LINE__;                                    \
            throw std::runtime_error(oss.str());                                               \
        }                                                                                      \
    } while (0)

#define ASSERT_TRUE(cond)                                                                      \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            std::ostringstream oss;                                                             \
            oss << "Expected true: " << #cond << " at line " << __LINE__;                      \
            throw std::runtime_error(oss.str());                                               \
        }                                                                                      \
    } while (0)

#define ASSERT_FALSE(cond) ASSERT_TRUE(!(cond))

#define ASSERT_THROWS(expr)                                                                    \
    do {                                                                                       \
        bool threw = false;                                                                    \
        try {                                                                                  \
            expr;                                                                              \
        } catch (...) {                                                                        \
            threw = true;                                                                      \
        }                                                                                      \
        if (!threw) {                                                                          \
            std::ostringstream oss;                                                             \
            oss << "Expected exception from: " << #expr << " at line " << __LINE__;            \
            throw std::runtime_error(oss.str());                                               \
        }                                                                                      \
    } while (0)

inline int testResult() {
    std::cout << std::endl;
    std::cout << "Results: " << testsPassed << " passed, " << testsFailed << " failed"
              << std::endl;
    return testsFailed > 0 ? 1 : 0;
}
