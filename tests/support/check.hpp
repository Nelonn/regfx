#pragma once

// Check macros of the CPU tests (tests/unit). A failed check is reported and counted, the test
// goes on; main() returns regfx_test::finish().

#include <cmath>
#include <cstdio>

namespace regfx_test {

inline int g_checks = 0;
inline int g_failures = 0;

/// Prints the totals and returns the exit code of the test.
inline auto finish() -> int {
  std::printf("%d/%d checks passed\n", g_checks - g_failures, g_checks);
  return g_failures == 0 ? 0 : 1;
}

} // namespace regfx_test

#define CHECK(cond)                                                     \
  do {                                                                  \
    ++regfx_test::g_checks;                                             \
    if (!(cond)) {                                                      \
      ++regfx_test::g_failures;                                         \
      std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
    }                                                                   \
  } while (0)

/// CHECK with a printf-style description of what went wrong.
#define CHECK_MSG(cond, ...)                                 \
  do {                                                       \
    ++regfx_test::g_checks;                                  \
    if (!(cond)) {                                           \
      ++regfx_test::g_failures;                              \
      std::printf("FAILED %s:%d: ", __FILE__, __LINE__);     \
      std::printf(__VA_ARGS__);                              \
      std::printf("\n");                                     \
    }                                                        \
  } while (0)

#define CHECK_NEAR(a, b, eps)                                                                    \
  do {                                                                                           \
    ++regfx_test::g_checks;                                                                      \
    const double va_ = (a), vb_ = (b);                                                           \
    if (!(std::abs(va_ - vb_) <= (eps))) {                                                       \
      ++regfx_test::g_failures;                                                                  \
      std::printf("FAILED %s:%d: %s = %.9g, expected %.9g (eps %g)\n", __FILE__, __LINE__, #a,   \
                  va_, vb_, (double) (eps));                                                     \
    }                                                                                            \
  } while (0)
