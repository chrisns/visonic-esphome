// THE FAILURE-MODE TABLE (the project plan, Phase 7), the rows that can be tested today.
//
// One test or more per row, named fm_<row>_... The table itself, with the rows that wait for
// Phases 3b, 4 and 5 and what each of them must show, is tests/failure_modes/table.json.
// `make failure-modes` reads this suite's output and the table together: every row marked
// ready must have each of its tests passed, every row still pending is listed by name, and a
// pending row whose test has appeared fails until the table says it is ready.
//
// What every row here must show, whatever went wrong: the loop keeps its cadence, no byte of
// the panel line is lost, nothing is left in hand, and the firmware ends up on a safe value.
#include <cstdio>
#include <cstring>

#include "vc_core.h"
#include "vc_panel_frame.h"
#include "vc_panel_reader.h"
#include "vc_records.h"
#include "vc_store.h"
#include "vt.h"
#include "vt_rig.h"

using namespace vcore;

namespace {

#if !VCORE_OBSERVER
constexpr uint32_t kBaud = 38400;
constexpr uint16_t kChunk = 128;
constexpr uint32_t kStreamBytes = 11264;  // about one camera image
const char kHost[] = "127.0.0.1";

// The panel streams an image while the network does `what`. The loop runs at its cadence
// throughout. Returns false when a byte was lost or the core broke a budget.
struct StreamOutcome {
  uint32_t dropped = 0;
  uint32_t consumed = 0;
  uint32_t over_budget = 0;
  uint32_t reentered = 0;
};

StreamOutcome stream_through(vt::Rig &rig, ms_t until) {
  (void) rig.serial.set_baud(kBaud);
  VT_CHECK(rig.core.self_test().begin_stream(kChunk) == Status::kOk);
  (void) rig.serial.stream(rig.clock.now + 50, kStreamBytes, 0x21);
  while (rig.clock.now < until) {
    rig.clock.now += vt::Rig::kLoopMs;
    rig.pass();
  }
  StreamOutcome out;
  out.dropped = rig.serial.dropped;
  out.consumed = rig.core.self_test().stream().bytes;
  out.over_budget = rig.core.stats().over_budget;
  out.reentered = rig.core.stats().reentered;
  rig.core.self_test().end_stream();
  return out;
}
#endif

}  // namespace

// ---------------------------------------------------------------------------- network down

#if !VCORE_OBSERVER
// Every outbound connection fails at once: the cloud's TCP session cannot connect and the
// HTTPS job ends with the link down. The panel line does not notice.
VT_TEST(fm_network_down_connects_fail_and_the_panel_line_does_not_notice) {
  vt::Rig rig;
  rig.tcp.connect_fails = true;
  rig.tcp.connect_ms = 30;
  rig.https.plan(40, Status::kLinkDown, "");
  VT_CHECK(rig.core.self_test().start_echo(kHost, 5001, 100) == Status::kOk);
  VT_CHECK(rig.core.self_test().start_job(8443, 10000).ok());
  const StreamOutcome out = stream_through(rig, rig.clock.now + 4000);
  VT_CHECK(out.dropped == 0 && out.consumed == kStreamBytes);
  VT_CHECK(out.over_budget == 0 && out.reentered == 0);
  VT_CHECK(rig.core.self_test().echo_state() == SelfTest::EchoState::kFailed);
  VT_CHECK(rig.core.self_test().echo().last == Status::kLinkDown);
  VT_CHECK(rig.core.self_test().job().finished == 1 && rig.core.self_test().job().last == Status::kLinkDown);
  VT_CHECK(!rig.core.self_test().job().lent);
  rig.run();
  vt::check_at_rest(rig);
}

// The network comes back: the next connection and the next job work, with nothing left
// over from the failures.
VT_TEST(fm_network_down_then_back_the_next_attempts_work) {
  vt::Rig rig;
  rig.tcp.connect_fails = true;
  VT_CHECK(rig.core.self_test().start_echo(kHost, 5001, 100) == Status::kOk);
  rig.run();
  VT_CHECK(rig.core.self_test().echo_state() == SelfTest::EchoState::kFailed);
  rig.tcp.connect_fails = false;
  VT_CHECK(rig.core.self_test().start_echo(kHost, 5001, 300) == Status::kOk);
  rig.https.plan(200, Status::kOk, "HTTP/1.1 200 OK\r\n\r\n");
  VT_CHECK(rig.core.self_test().start_job(8443, 10000).ok());
  rig.run();
  VT_CHECK(rig.core.self_test().echo_state() == SelfTest::EchoState::kDone && rig.core.self_test().echo().received == 300);
  VT_CHECK(rig.core.self_test().job().last == Status::kOk && !rig.core.self_test().job().lent);
  vt::check_at_rest(rig);
}

// ---------------------------------------------------------------------------- cloud down

// The cloud's HTTPS end accepts and never answers. The job ends at its own limit, the
// worker is free at that moment, and the panel line streams on meanwhile. (The session
// layer's view of a dead cloud, offline after about 4 minutes, is Phase 4: table.json.)
VT_TEST(fm_cloud_down_a_job_that_is_never_answered_ends_at_its_limit) {
  vt::Rig rig;
  rig.https.plan(3600000, Status::kOk, "");
  const ms_t t0 = rig.clock.now;
  VT_CHECK(rig.core.self_test().start_job(8443, 8000).ok());
  const StreamOutcome out = stream_through(rig, t0 + 9000);
  VT_CHECK(out.dropped == 0 && out.consumed == kStreamBytes && out.over_budget == 0);
  VT_CHECK(rig.core.self_test().job().finished == 1 && rig.core.self_test().job().last == Status::kTimeout);
  VT_CHECK(!rig.core.self_test().job().lent && !rig.https.busy());
  VT_CHECK(rig.https.limited == 1);
  // The worker takes the next job at once.
  rig.https.plan(100, Status::kOk, "HTTP/1.1 200 OK\r\n\r\n");
  VT_CHECK(rig.core.self_test().start_job(8443, 8000).ok());
  rig.run();
  VT_CHECK(rig.core.self_test().job().finished == 2 && rig.core.self_test().job().last == Status::kOk);
  vt::check_at_rest(rig);
}
#endif

// ---------------------------------------------------------------------------- UART noise

namespace {

struct Count final : public PanelReadSink {
  void on_read(const PanelReadEvent &e) override {
    if (e.what == PanelRead::kFrame) {
      frames++;
      if (e.frame.equals(want))
        wanted++;
    }
    if (e.frame.size > largest)
      largest = e.frame.size;
  }
  ByteView want;
  uint32_t frames = 0;
  uint32_t wanted = 0;
  size_t largest = 0;
};

// A status frame with its checksum and ends (the shape of test_reader.cpp's kStatus).
size_t status_frame(uint8_t *out) {
  static const uint8_t body[] = {0xA5, 0x00, 0x04, 0x00, 0x0A, 0x0D, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
  out[0] = kPanelStart;
  std::memcpy(out + 1, body, sizeof(body));
  out[sizeof(body) + 1] = panel_checksum(ByteView(body, sizeof(body)));
  out[sizeof(body) + 2] = kPanelEnd;
  return sizeof(body) + 3;
}

}  // namespace

// Bursts of noise on the line (a loose wire, a motor nearby), each followed by quiet and a
// good frame. Whatever the noise held, the reader never keeps more than it may, and the good
// frame after each quiet spell is read whole: the noise cannot take a later frame with it.
VT_TEST(fm_uart_noise_every_good_frame_after_the_quiet_is_read) {
  PanelReader reader;
  uint8_t good[32];
  const size_t good_len = status_frame(good);
  Count sink;
  sink.want = ByteView(good, good_len);
  uint32_t seed = 0x1234567u;
  ms_t now = 1000;
  constexpr uint32_t kBursts = 400;
  for (uint32_t burst = 0; burst < kBursts; burst++) {
    uint8_t noise[300];
    const size_t n = 1 + (seed >> 8) % sizeof(noise);
    for (size_t i = 0; i < n; i++) {
      seed = seed * 1664525u + 1013904223u;
      // Noise rich in the bytes that matter: frame starts and ends, and the classes.
      const uint8_t pick = static_cast<uint8_t>(seed >> 24);
      noise[i] = pick < 40 ? kPanelStart : pick < 80 ? kPanelEnd : pick < 100 ? 0xA5 : static_cast<uint8_t>(seed >> 16);
    }
    reader.feed(ByteView(noise, n), now, sink);
    VT_CHECK(reader.pending() <= kPanelReaderBytes);
    now += kPartialFrameMs + 100;  // quiet: a partial frame of noise is given up
    reader.feed(ByteView(good, good_len), now, sink);
    now += 50;
  }
  VT_CHECK(sink.wanted == kBursts);
  VT_CHECK(sink.largest <= kPanelReaderBytes);
  VT_CHECK(reader.dropped() > 0);  // the noise was seen and thrown away, not taken as frames
  std::printf("     %u bursts of noise: %u good frames read after them, %llu bytes dropped, %u other frames framed\n",
              static_cast<unsigned>(kBursts), static_cast<unsigned>(sink.wanted),
              static_cast<unsigned long long>(reader.dropped()), static_cast<unsigned>(sink.frames - sink.wanted));
}

// ---------------------------------------------------------------------------- blank or corrupt store

namespace {

void save_every_record(vt::MemStore &store) {
  ZoneTableRecord zones{};
  zones.set(1, ZoneShape::kNotEnrolled);
  VT_CHECK(save(store, zones) == Status::kOk);
  VT_CHECK(save(store, MsgIdRecord{4321}) == Status::kOk);
  VT_CHECK(save(store, BaudRecord{2}) == Status::kOk);
  VT_CHECK(save(store, LoginBudgetRecord{7}) == Status::kOk);
  VT_CHECK(save(store, StoreMarkRecord{StoreMarkRecord::kWritten}) == Status::kOk);
}

// What the firmware runs on when it has no usable records: every zone shown (none hidden by
// a lost table), the cloud's message id from its start, the line at 9600 first, and an empty
// login budget (a lost store never reads as a new device with a full bucket).
void check_safe_fallbacks(vt::MemStore &store, Status want) {
  const Loaded<ZoneTableRecord> zones = load<ZoneTableRecord>(store);
  VT_CHECK(zones.state == want);
  for (unsigned zone = 1; zone <= kZoneSlots; zone++)
    VT_CHECK(zones.value.shown(zone));
  const Loaded<MsgIdRecord> msgid = load<MsgIdRecord>(store);
  VT_CHECK(msgid.state == want);
  VT_CHECK(msgid.value.mark == MsgIdRecord::fallback(want).mark);
  const Loaded<BaudRecord> baud = load<BaudRecord>(store);
  VT_CHECK(baud.state == want && baud.value.code == 0);
  const Loaded<LoginBudgetRecord> budget = load_login_budget(store);
  VT_CHECK(!budget.stored() && budget.value.left(30) == 0);
}

}  // namespace

VT_TEST(fm_blank_store_every_record_falls_back_to_a_safe_value) {
  vt::MemStore store;
  check_safe_fallbacks(store, Status::kBlank);
}

VT_TEST(fm_corrupt_store_every_record_falls_back_to_a_safe_value) {
  const RecordId ids[] = {RecordId::kZoneTable, RecordId::kMsgId, RecordId::kBaud, RecordId::kLoginBudget, RecordId::kStoreMark};
  // Each kind of damage, to every record at once.
  for (int damage = 0; damage < 3; damage++) {
    vt::MemStore store;
    save_every_record(store);
    for (RecordId id : ids) {
      const uint32_t key = store_key(id);
      if (damage == 0)
        VT_CHECK(store.flip_bit(key, 3, 0x01));  // a payload bit
      else if (damage == 1)
        VT_CHECK(store.flip_bit(key, 0, 0x80));  // a header bit
      else
        VT_CHECK(store.set_byte(key, 1, 0xEE));  // a version from the future
    }
    check_safe_fallbacks(store, Status::kCorrupt);
  }
}
