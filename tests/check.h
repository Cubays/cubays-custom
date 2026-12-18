#pragma once

#include <cstdio>

// Plain checks shared by every test file of custom-selftest (no framework). hex_test.cpp holds main(): it runs
// every test function, prints the totals and exits 1 when a check failed, which fails the build.

namespace selftest {

inline int g_pass = 0;
inline int g_fail = 0;
inline int g_tests = 0;

inline void check(bool cond, const char* expr, const char* file, int line)
{
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::fprintf(stderr, "FAIL %s:%d: %s\n", file, line, expr);
    }
}

} // namespace selftest

#define CHECK(x) ::selftest::check(static_cast<bool>(x), #x, __FILE__, __LINE__)
#define RUN_TEST(fn) do { fn(); ++::selftest::g_tests; } while (0)
