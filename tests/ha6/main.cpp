// The Phase 6 native suite: the Home Assistant surface's rules on a virtual clock, against
// the fake panel and recording sinks. Every test_*.cpp here registers its tests.
#include <cstdio>

#include "vt.h"

int main() {
  std::printf("visonic Home Assistant surface suite\n");
  const int failures = vt::run_all();
  return failures == 0 ? 0 : 1;
}
