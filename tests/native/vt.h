#pragma once
// The test framework of the native suite: a CHECK macro and a list of tests.
//
// It uses printf and nothing else from the library: no heap, no files, no exceptions. So
// the same suite also builds with the embedded GCC and runs bare-metal under QEMU.

#include <cstdio>

namespace vt {

extern int g_checks;
extern int g_failures;
extern const char *g_test;   // the running test, for failure lines
extern const char *g_where;  // set by drivers that loop (the cancel sweep), or ""

struct Test {
  Test(const char *test_name, void (*test_fn)());
  const char *name;
  void (*fn)();
  Test *next;
};

// Run every registered test. Returns the number of failed checks.
int run_all();

}  // namespace vt

#define VT_CHECK(cond) \
  do { \
    vt::g_checks++; \
    if (!(cond)) { \
      vt::g_failures++; \
      std::printf("FAIL [%s%s%s] %s:%d: %s\n", vt::g_test, vt::g_where[0] != '\0' ? " | " : "", vt::g_where, __FILE__, \
                  __LINE__, #cond); \
      std::fflush(stdout); /* so that the line survives a crash that follows it */ \
    } \
  } while (0)

#define VT_TEST(name) \
  static void vt_test_##name(); \
  static vt::Test vt_reg_##name(#name, &vt_test_##name); \
  static void vt_test_##name()
