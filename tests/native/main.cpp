// The native test binary. Every test_*.cpp registers its tests; this runs them all.
#include <cstdio>

#include "vc_config.h"
#include "vc_coro.h"
#include "vt.h"
#include "vt_vectors.h"

int main() {
  std::printf("vcore native suite: %u-bit, frame pool %u x %u bytes, observer=%d\n",
              static_cast<unsigned>(sizeof(void *) * 8), static_cast<unsigned>(vcore::FramePool::kBlocks),
              static_cast<unsigned>(vcore::FramePool::kBlockBytes), vcore::kObserver ? 1 : 0);
  int failures = vt::run_all();
#if !defined(VT_BAREMETAL)
  // After every test: each vector family was read by a test, or is listed as not ported.
  failures += vt::vector_inventory();
#endif
  return failures == 0 ? 0 : 1;
}
