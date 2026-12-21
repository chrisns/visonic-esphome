// THE STALL TEST, native form (the Phase 1 gate, docs/design/core-contracts.md section 12).
//
// The panel streams at 38400 baud into the 2048 byte ring model while an HTTPS job is
// outstanding for 5 s and for 15 s. The core's stream consumer must acknowledge every chunk.
// Pass: no byte dropped by the ring, every ack within 100 ms plus one tick of its chunk's
// last byte reaching the wire, and no entry point over its work budget.
//
// The negative control runs the job inline, as a blocking call on the loop thread would:
// the clock moves and no loop pass happens. The same checks must then FAIL. If they did
// not, this test could not tell a stalled loop from a healthy one.
#include <cstdio>

#include "vc_core.h"
#include "vt.h"
#include "vt_rig.h"

using namespace vcore;

#if !VCORE_OBSERVER

namespace {

constexpr uint32_t kBaud = 38400;
constexpr uint16_t kChunk = 128;
constexpr uint32_t kImageBytes = 11264;  // about one camera image: 88 chunks, 2.9 s on the wire
constexpr uint32_t kAckDeadlineMs = 100 + vt::Rig::kLoopMs;
constexpr uint32_t kBytesPerPass = kBaud / 10 * vt::Rig::kLoopMs / 1000 + 2;  // what 16 ms of line carries

struct StallResult {
  uint32_t sent = 0;
  uint32_t dropped = 0;
  uint32_t consumed = 0;
  uint32_t chunks = 0;
  uint32_t acks = 0;
  uint32_t late_acks = 0;
  uint32_t max_ack_ms = 0;
  uint32_t out_of_order = 0;
  uint32_t max_bytes_per_pass = 0;
  uint32_t over_budget = 0;
  uint32_t max_steps = 0;
  uint32_t max_timers = 0;
  uint32_t reentered = 0;
  uint32_t job_finished = 0;
  Status job_status = Status::kFailed;
  ms_t job_reported_after = 0;
  bool job_bytes_still_lent = true;
};

struct AckWatch {
  vt::Rig *rig;
  int burst;
  StallResult *result;
};

// Called for every transmit: time each ack against the moment its chunk was complete on the wire.
void watch_ack(void *ctx, ms_t at, ByteView bytes) {
  auto *watch = static_cast<AckWatch *>(ctx);
  StallResult &result = *watch->result;
  if (bytes.size != 2 || bytes[0] != SelfTest::kAck)
    return;
  if (bytes[1] != static_cast<uint8_t>(result.acks))
    result.out_of_order++;
  const uint32_t last_byte = (result.acks + 1) * kChunk - 1;
  const ms_t on_wire = watch->rig->serial.arrival_ms(watch->burst, last_byte);
  const uint32_t waited = at >= on_wire ? static_cast<uint32_t>(at - on_wire) : 0;
  if (waited > result.max_ack_ms)
    result.max_ack_ms = waited;
  if (waited > kAckDeadlineMs)
    result.late_acks++;
  result.acks++;
}

// One run. `stream_bytes` start 100 ms after the job is submitted.
StallResult run_stall(uint32_t job_ms, uint32_t stream_bytes, bool job_inline) {
  StallResult result;
  vt::Rig rig;
  (void) rig.serial.set_baud(kBaud);
  VT_CHECK(rig.core.self_test().begin_stream(kChunk) == Status::kOk);
  rig.https.plan(job_ms, Status::kOk, "HTTP/1.1 200 OK\r\n\r\n");
  if (job_inline)
    rig.https.set_inline(&vt::Rig::block_cb, &rig);

  const ms_t t0 = rig.clock.now;
  const int burst = rig.serial.stream(t0 + 100, stream_bytes, 0x40);
  AckWatch watch{&rig, burst, &result};
  rig.set_on_tx(&watch_ack, &watch);

  const Result<JobId> job = rig.core.self_test().start_job(8443, job_ms + 5000);
  VT_CHECK(job.ok());
  const ms_t stream_ms = static_cast<ms_t>(stream_bytes) * 10000 / kBaud;
  const ms_t until = t0 + (job_ms > stream_ms + 100 ? job_ms : stream_ms + 100) + 500;
  while (rig.clock.now < until) {
    rig.clock.now += vt::Rig::kLoopMs;
    rig.pass();
    if (result.job_reported_after == 0 && rig.core.self_test().job().finished == 1)
      result.job_reported_after = rig.clock.now - t0;
  }

  result.sent = stream_bytes;
  result.dropped = rig.serial.dropped;
  result.consumed = rig.core.self_test().stream().bytes;
  result.chunks = rig.core.self_test().stream().chunks;
  result.max_bytes_per_pass = rig.max_bytes_per_pass;
  result.over_budget = rig.core.stats().over_budget;
  result.max_steps = rig.core.stats().max_steps;
  result.max_timers = rig.core.stats().max_timers;
  result.reentered = rig.core.stats().reentered;
  result.job_finished = rig.core.self_test().job().finished;
  result.job_status = rig.core.self_test().job().last;
  result.job_bytes_still_lent = rig.core.self_test().job().lent;
  rig.core.self_test().end_stream();
  return result;
}

// The pass conditions of the gate, in one place, so the negative control uses the very same ones.
bool passes_gate(const StallResult &r) {
  return r.dropped == 0 && r.consumed == r.sent && r.chunks == r.sent / kChunk && r.acks == r.chunks &&
         r.late_acks == 0 && r.out_of_order == 0 && r.max_ack_ms <= kAckDeadlineMs && r.over_budget == 0 &&
         r.max_steps <= kMaxStepsPerEntry && r.max_timers <= kMaxTimersPerEntry && r.reentered == 0 &&
         r.max_bytes_per_pass <= kBytesPerPass && r.job_finished == 1 && r.job_status == Status::kOk &&
         !r.job_bytes_still_lent;
}

void report(const char *what, const StallResult &r) {
  std::printf("     %-34s sent %5u dropped %5u acks %3u/%-3u worst ack %4u ms, late %3u, %3u bytes/pass at most, "
              "job reported after %5llu ms: %s\n",
              what, static_cast<unsigned>(r.sent), static_cast<unsigned>(r.dropped), static_cast<unsigned>(r.acks),
              static_cast<unsigned>(r.sent / kChunk), static_cast<unsigned>(r.max_ack_ms),
              static_cast<unsigned>(r.late_acks), static_cast<unsigned>(r.max_bytes_per_pass),
              static_cast<unsigned long long>(r.job_reported_after), passes_gate(r) ? "PASS" : "FAIL");
}

}  // namespace

VT_TEST(stall_5s_https_job_while_an_image_streams) {
  const StallResult r = run_stall(5000, kImageBytes, false);
  report("5 s job, image burst", r);
  VT_CHECK(passes_gate(r));
  VT_CHECK(r.dropped == 0 && r.consumed == kImageBytes && r.acks == 88);
  VT_CHECK(r.max_ack_ms <= kAckDeadlineMs);
  VT_CHECK(r.job_reported_after >= 5000 && r.job_reported_after < 5000 + vt::Rig::kLoopMs);
}

VT_TEST(stall_15s_https_job_while_an_image_streams) {
  const StallResult r = run_stall(15000, kImageBytes, false);
  report("15 s job, image burst", r);
  VT_CHECK(passes_gate(r));
  VT_CHECK(r.job_reported_after >= 15000 && r.job_reported_after < 15000 + vt::Rig::kLoopMs);
}

VT_TEST(stall_15s_https_job_with_the_line_busy_throughout) {
  // The whole stall filled with bytes: 16 s of continuous stream, 480 chunks.
  const uint32_t bytes = (kBaud / 10) * 16;
  const StallResult r = run_stall(15000, bytes, false);
  report("15 s job, 16 s of stream", r);
  VT_CHECK(passes_gate(r));
  VT_CHECK(r.consumed == bytes && r.acks == bytes / kChunk);
}

VT_TEST(stall_negative_control_an_inline_job_must_be_detected) {
  // The same 5 s job, run on the loop thread. The stream starts 100 ms into the blocked
  // time, so 4.9 s of it (18,816 bytes) arrive with nobody reading, against a 2048 byte ring.
  const StallResult r = run_stall(5000, kImageBytes, true);
  report("NEGATIVE CONTROL: job run inline", r);
  VT_CHECK(!passes_gate(r));
  VT_CHECK(r.dropped > 9000);              // the ring overflowed for most of the image
  VT_CHECK(r.consumed + r.dropped == r.sent);
  VT_CHECK(r.late_acks > 0 && r.max_ack_ms > 1000);  // and what was kept was acknowledged far too late
  VT_CHECK(r.max_bytes_per_pass == vt::ScriptedSerial::kRingBytes);  // one pass found the ring full
}

VT_TEST(stall_ack_that_the_port_refuses_is_sent_on_the_next_tick) {
  vt::Rig rig;
  (void) rig.serial.set_baud(kBaud);
  VT_CHECK(rig.core.self_test().begin_stream(kChunk) == Status::kOk);
  (void) rig.serial.stream(rig.clock.now, 2 * kChunk, 0);
  rig.serial.refuse_tx = 3;  // the transmit buffer is full for a while
  rig.run_cadence(rig.clock.now + 400);
  const SelfTest::StreamStats &stream = rig.core.self_test().stream();
  VT_CHECK(stream.chunks == 2 && stream.acks == 2 && stream.ack_retries == 3);
  VT_CHECK(rig.serial.tx_count == 2 && rig.serial.sent[0].bytes[1] == 0 && rig.serial.sent[1].bytes[1] == 1);
  rig.core.self_test().end_stream();
  VT_CHECK(!rig.core.self_test().streaming());
  VT_CHECK(rig.core.self_test().begin_stream(0) == Status::kBadArgument);
}

#endif  // !VCORE_OBSERVER

VT_TEST(stream_consumer_ignores_bytes_that_travel_to_the_panel) {
  vt::Rig rig;
  VT_CHECK(rig.core.self_test().begin_stream(4) == Status::kOk);
  const uint8_t bytes[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  rig.core.on_bytes(Dir::kToPanel, ByteView(bytes, 8), rig.clock.now);  // what an observer sees of the master
  VT_CHECK(rig.core.self_test().stream().bytes == 0);
  rig.core.on_bytes(Dir::kFromPanel, ByteView(bytes, 8), rig.clock.now);
  VT_CHECK(rig.core.self_test().stream().bytes == 8 && rig.core.self_test().stream().chunks == 2);
  rig.core.self_test().end_stream();
}

#if !VCORE_OBSERVER
VT_TEST(stream_consumer_can_count_without_sending_anything) {
  // Against a real peer the ack tokens of the self-test would be noise on the line. The
  // consumer then only counts.
  vt::Rig rig;
  VT_CHECK(rig.core.self_test().begin_stream(64, false) == Status::kOk);
  (void) rig.serial.set_baud(38400);
  VT_CHECK(rig.serial.stream(vt::Rig::kStart + 10, 1000, 3) >= 0);
  rig.run_cadence(vt::Rig::kStart + 600);
  VT_CHECK(rig.core.self_test().stream().bytes == 1000 && rig.core.self_test().stream().chunks == 15);
  VT_CHECK(rig.core.self_test().stream().acks == 0 && rig.serial.tx_count == 0 && rig.serial.dropped == 0);
  rig.core.self_test().end_stream();
}
#endif

VT_TEST(a_job_can_carry_request_bytes_of_the_callers) {
  vt::Rig rig;
  static const uint8_t kRequest[] = "POST /scripts/update.php HTTP/1.1\r\n\r\n{}";
  rig.https.plan(40, Status::kOk, "HTTP/1.1 200 OK\r\n\r\n");
  VT_CHECK(rig.core.self_test().start_job(ByteView(), 8443, 1000).status == Status::kBadArgument);
  const Result<JobId> job = rig.core.self_test().start_job(ByteView(kRequest, sizeof(kRequest) - 1), 8443, 1000);
  VT_CHECK(job.ok() && rig.core.self_test().job().lent);
  VT_CHECK(rig.https.last_head.view().equals(ByteView(kRequest, sizeof(kRequest) - 1)));
  rig.run();
  VT_CHECK(rig.core.self_test().job().finished == 1 && rig.core.self_test().job().last == Status::kOk);
  VT_CHECK(!rig.core.self_test().job().lent);
  vt::check_at_rest(rig);
}
