#include "vt.h"

#include <cstdlib>
#include <cstring>

namespace vt {

int g_checks = 0;
int g_failures = 0;
const char *g_test = "";
const char *g_where = "";

namespace {
Test *g_first = nullptr;
Test *g_last = nullptr;
}  // namespace

Test::Test(const char *test_name, void (*test_fn)()) : name(test_name), fn(test_fn), next(nullptr) {
  if (g_last != nullptr)
    g_last->next = this;
  else
    g_first = this;
  g_last = this;
}

int run_all() {
  int tests = 0;
#if !defined(VT_BAREMETAL)
  // VT_ONLY=part runs only the tests whose name holds it (a developer's aid; make never sets it).
  const char *only = std::getenv("VT_ONLY");
#else
  const char *only = nullptr;
#endif
  for (Test *test = g_first; test != nullptr; test = test->next) {
    if (only != nullptr && std::strstr(test->name, only) == nullptr)
      continue;
    const int failures_before = g_failures;
    g_test = test->name;
    g_where = "";
    test->fn();
    std::printf("%s %s\n", g_failures == failures_before ? "ok  " : "FAIL", test->name);
    std::fflush(stdout);  // a test that crashes later must not take these lines with it
    tests++;
  }
  std::printf("%d tests, %d checks, %d failures\n", tests, g_checks, g_failures);
  return g_failures;
}

}  // namespace vt
