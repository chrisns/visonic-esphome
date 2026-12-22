// CL-04: the cloud's download cache, redesigned (ruling R-34, option B). The
// properties of the reference's cache that are kept, and the case the reference fails: after
// a probe (09, 0F), the next cycle's read reaches the panel and is never dropped
// (mock-cloud.md section 14, item 1).
#include <cstring>

#include "vt.h"
#include "vc_dl_cache.h"
#include "vc_line.h"
#include "vc_panel_frame.h"

using vcore::ByteView;
using vcore::CacheAnswer;
using vcore::DownloadCache;

namespace {

const uint8_t kEnter[] = {0x0D, 0x09, 0xF6, 0x0A};
const uint8_t kExit[] = {0x0D, 0x0F, 0xF0, 0x0A};
const uint8_t kReadA[] = {0x0D, 0x3E, 0xE0, 0x01, 0x01, 0x00, 0xB0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0A};
const uint8_t kReadB[] = {0x0D, 0x3E, 0x00, 0x02, 0x10, 0x00, 0xB0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0A};
const uint8_t k3C[] = {0x0D, 0x3C, 0x01, 0x02, 0x03, 0x0A};
const uint8_t k3FA[] = {0x0D, 0x3F, 0xE0, 0x01, 0x01, 0x2A, 0x00, 0x0A};

ByteView v(const uint8_t *p, size_t n) { return ByteView(p, n); }
#define V(x) v(x, sizeof(x))

void real_cycle(DownloadCache &c, vcore::ms_t now, bool with_read) {
  ByteView reply;
  VT_CHECK(c.decide(V(kEnter), now, &reply) == CacheAnswer::kReal);
  c.real_login_written(now);
  c.real_answer(V(kEnter), V(k3C));
  if (with_read) {
    VT_CHECK(c.decide(V(kReadA), now + 100, &reply) == CacheAnswer::kReal);
    c.real_answer(V(kReadA), V(k3FA));
  }
  VT_CHECK(c.decide(V(kExit), now + 200, &reply) == CacheAnswer::kReal);
  c.real_exit_written(now + 200);
}

}  // namespace

VT_TEST(cl04_served_after_one_real_cycle) {
  static DownloadCache c;
  c = DownloadCache();
  real_cycle(c, 1000, true);
  ByteView reply;
  VT_CHECK(c.decide(V(kEnter), 300000, &reply) == CacheAnswer::kReply);
  VT_CHECK(reply.equals(V(k3C)));
  VT_CHECK(c.decide(V(kReadA), 300100, &reply) == CacheAnswer::kReply);
  VT_CHECK(reply.equals(V(k3FA)));
  VT_CHECK(c.decide(V(kExit), 300200, &reply) == CacheAnswer::kAck);
  VT_CHECK(!c.local());
}

VT_TEST(cl04_a_probe_never_makes_the_next_enter_servable) {
  static DownloadCache c;
  c = DownloadCache();
  real_cycle(c, 1000, false);  // the probe
  ByteView reply;
  VT_CHECK(!c.servable(2000));
  VT_CHECK(c.decide(V(kEnter), 300000, &reply) == CacheAnswer::kReal);
  VT_CHECK(c.decide(V(kReadA), 300100, &reply) == CacheAnswer::kReal);  // reaches the panel
}

VT_TEST(cl04_a_miss_falls_back_on_the_next_cycle) {
  static DownloadCache c;
  c = DownloadCache();
  real_cycle(c, 1000, true);
  ByteView reply;
  VT_CHECK(c.decide(V(kEnter), 300000, &reply) == CacheAnswer::kReply);
  VT_CHECK(c.decide(V(kReadB), 300100, &reply) == CacheAnswer::kDrop);  // G-C20: never to the panel
  VT_CHECK(c.decide(V(kExit), 300200, &reply) == CacheAnswer::kAck);
  VT_CHECK(c.decide(V(kEnter), 600000, &reply) == CacheAnswer::kReal);
  VT_CHECK(c.decide(V(kReadB), 600100, &reply) == CacheAnswer::kReal);
}

// More reads than the cache holds: the cycle was committed without the rest, so the next one was
// answered from memory up to the missing read and then dropped, every second time. Such a cycle
// always goes to the panel.
VT_TEST(cl04_a_cycle_with_more_reads_than_fit_is_never_served) {
  static DownloadCache c;
  c = DownloadCache();
  ByteView reply;
  for (vcore::ms_t now = 1000; now < 1000000; now += 300000) {
    VT_CHECK(c.decide(V(kEnter), now, &reply) == CacheAnswer::kReal);
    c.real_login_written(now);
    c.real_answer(V(kEnter), V(k3C));
    for (uint8_t i = 0; i <= vcore::kDownloadCacheReads; i++) {
      uint8_t read[sizeof(kReadA)];
      std::memcpy(read, kReadA, sizeof(read));
      read[3] = static_cast<uint8_t>(0x10 + i);
      VT_CHECK(c.decide(V(read), now + 100, &reply) == CacheAnswer::kReal);
      c.real_answer(V(read), V(k3FA));
    }
    VT_CHECK(c.decide(V(kExit), now + 200, &reply) == CacheAnswer::kReal);
    c.real_exit_written(now + 200);
  }
}

VT_TEST(cl04_any_panel_change_expires_it_and_the_lifetime_ends_it) {
  static DownloadCache c;
  c = DownloadCache();
  real_cycle(c, 1000, true);
  c.expire();
  ByteView reply;
  VT_CHECK(c.decide(V(kEnter), 300000, &reply) == CacheAnswer::kReal);
  c = DownloadCache();
  real_cycle(c, 1000, true);
  VT_CHECK(c.servable(1000 + vcore::kDownloadCacheTtlMs));
  VT_CHECK(!c.servable(1201 + vcore::kDownloadCacheTtlMs));
  VT_CHECK(c.decide(V(kEnter), 2000 + vcore::kDownloadCacheTtlMs, &reply) == CacheAnswer::kReal);
}

VT_TEST(cl04_a_local_cycle_stays_local_when_expired_in_the_middle) {
  static DownloadCache c;
  c = DownloadCache();
  real_cycle(c, 1000, true);
  ByteView reply;
  VT_CHECK(c.decide(V(kEnter), 300000, &reply) == CacheAnswer::kReply);
  c.expire();
  VT_CHECK(c.decide(V(kReadA), 300100, &reply) == CacheAnswer::kDrop);
  VT_CHECK(c.decide(V(kExit), 300200, &reply) == CacheAnswer::kAck);
  // A local cycle the cloud abandons ends after the session idle time.
  c = DownloadCache();
  real_cycle(c, 1000, true);
  VT_CHECK(c.decide(V(kEnter), 300000, &reply) == CacheAnswer::kReply);
  c.tick(300000 + vcore::kCloudSessionIdleMs);
  VT_CHECK(!c.local());
}
