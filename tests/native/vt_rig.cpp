#include "vt_rig.h"

namespace vt {

Rig::Rig() : serial(clock), https(clock), tcp(clock), core(Ports{clock, random, store, log, serial, https, tcp}) {
  clock.now = kStart;
  serial.set_tap(&Rig::tapped, this);
  // The core learns the time from its entry points. Give it the start time, as the first
  // loop pass of real firmware would, so that requests made before the first pass of a
  // test count their deadlines from kStart.
  core.tick(clock.now);
}

void Rig::tapped(void *self, ms_t at, ByteView bytes) {
  auto *rig = static_cast<Rig *>(self);
  // Bytes of the stream consumer are a long-lived role's, not an operation's.
  if (rig->core.ops().idle() && !rig->core.self_test().streaming())
    rig->sent_while_idle++;
  if (rig->on_tx_ != nullptr)
    rig->on_tx_(rig->on_tx_ctx_, at, bytes);
}

void Rig::pass() {
  const ms_t now = clock.now_ms();  // read once: every call of this pass sees the same time
  passes++;
  serial.advance(now);
  uint8_t chunk[kReadChunk];
  uint32_t bytes_this_pass = 0;
  for (;;) {
    const size_t count = serial.read(chunk, sizeof(chunk));
    if (count == 0)
      break;
    bytes_this_pass += static_cast<uint32_t>(count);
    core.on_bytes(Dir::kFromPanel, ByteView(chunk, count), now);
  }
  if (bytes_this_pass > max_bytes_per_pass)
    max_bytes_per_pass = bytes_this_pass;
  (void) tcp.deliver_due(core, now);
  (void) https.deliver_due(core, now);
  core.tick(now);
}

bool Rig::next_time(ms_t *out) const {
  bool any = false;
  ms_t first = 0;
  ms_t at = 0;
  if (serial.next_arrival(&at)) {
    first = at;
    any = true;
  }
  if (tcp.next_due(&at) && (!any || at < first)) {
    first = at;
    any = true;
  }
  if (https.next_due(&at) && (!any || at < first)) {
    first = at;
    any = true;
  }
  if (core.next_wake(&at) && (!any || at < first)) {
    first = at;
    any = true;
  }
  if (any)
    *out = first > clock.now ? first : clock.now;
  return any;
}

bool Rig::step() {
  ms_t at = 0;
  if (!next_time(&at))
    return false;
  clock.now = at;
  pass();
  return true;
}

void Rig::run() {
  int guard = 0;
  while (step() && ++guard < 200000) {
  }
  VT_CHECK(guard < 200000);
}

void Rig::run_cadence(ms_t until) {
  while (clock.now < until) {
    clock.now += kLoopMs;
    pass();
  }
}

void check_at_rest(Rig &rig) {
  ms_t ignored = 0;
  VT_CHECK(rig.core.idle());
  VT_CHECK(!rig.core.self_test().holds_line());
  VT_CHECK(rig.core.timers().armed_count() == 0);
  VT_CHECK(!rig.core.next_wake(&ignored));
  VT_CHECK(rig.serial.quiet());
  VT_CHECK(rig.serial.dropped == 0);
  VT_CHECK(!rig.https.busy());
  VT_CHECK(rig.tcp.idle());
  VT_CHECK(!rig.core.https().waiting());
  VT_CHECK(FramePool::stats().in_use == 0);
  VT_CHECK(rig.sent_while_idle == 0);  // nothing is sent when no operation is in hand
  VT_CHECK(rig.core.stats().reentered == 0);
  VT_CHECK(rig.core.stats().over_budget == 0);
}

}  // namespace vt
