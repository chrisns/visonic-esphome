// The self-test operation: straight runs, the cancel sweep, and running out of frames.
// This is the pattern every later operation's tests follow (coroutine rule 13).
#include <cstdio>

#include "vc_selftest.h"
#include "vt.h"
#include "vt_rig.h"
#include "vt_sweep.h"

using namespace vcore;

namespace {

struct Done {
  int calls = 0;
  Status status = Status::kOk;
  ms_t at = 0;
  vt::Rig *rig = nullptr;
};

void done_cb(void *ctx, Ticket, Status status) {
  auto *done = static_cast<Done *>(ctx);
  done->calls++;
  done->status = status;
  done->at = done->rig->clock.now;
}

#if !VCORE_OBSERVER
// ---- how the far end of the line behaves. A tap may script the stub, never call the core.

void echo_after(vt::Rig *rig, ms_t at, ByteView bytes, uint32_t delay_ms, int copies) {
  if (bytes.empty() || bytes[0] != SelfTest::kProbe)
    return;
  const uint8_t echo = SelfTest::kEcho;
  for (int i = 0; i < copies; i++)
    (void) rig->serial.inject(at + delay_ms + static_cast<ms_t>(i) * 5, ByteView(&echo, 1));
}

void tap_echo(void *rig, ms_t at, ByteView bytes) { echo_after(static_cast<vt::Rig *>(rig), at, bytes, 2, 1); }
void tap_echo_photo_finish(void *rig, ms_t at, ByteView bytes) {
  echo_after(static_cast<vt::Rig *>(rig), at, bytes, SelfTest::kAnswerTimeoutMs, 1);
}
void tap_echo_too_late(void *rig, ms_t at, ByteView bytes) {
  echo_after(static_cast<vt::Rig *>(rig), at, bytes, SelfTest::kAnswerTimeoutMs + 1, 1);
}
void tap_echo_twice(void *rig, ms_t at, ByteView bytes) { echo_after(static_cast<vt::Rig *>(rig), at, bytes, 2, 2); }

Started start_line(vt::Rig &rig, Completion done) { return rig.core.self_test().start(done, true); }
#endif  // !VCORE_OBSERVER

Started start_quiet(vt::Rig &rig, Completion done) { return rig.core.self_test().start(done, false); }
void cancel_op(vt::Rig &rig, Ticket ticket) { rig.core.self_test().cancel(ticket); }

void verify_quiet(vt::Rig &rig, const vt::SweepOutcome &outcome) {
  // pause 5, our own answer 10 later, 20 of silence, a child that sleeps 5
  VT_CHECK(outcome.status == Status::kOk && outcome.at == vt::Rig::kStart + 40);
  VT_CHECK(rig.serial.tx_count == 0 && rig.serial.tx_refused == 0);  // quiet means nothing leaves the core
  VT_CHECK(rig.core.self_test().passes() == 1);
}

#if !VCORE_OBSERVER
void arrange_echo(vt::Rig &rig) { rig.set_on_tx(&tap_echo, &rig); }
void arrange_no_echo(vt::Rig &) {}
void arrange_photo_finish(vt::Rig &rig) { rig.set_on_tx(&tap_echo_photo_finish, &rig); }
void arrange_too_late(vt::Rig &rig) { rig.set_on_tx(&tap_echo_too_late, &rig); }
void arrange_echo_twice(vt::Rig &rig) { rig.set_on_tx(&tap_echo_twice, &rig); }
void arrange_link_down(vt::Rig &rig) {
  rig.set_on_tx(&tap_echo, &rig);
  rig.serial.link_up = false;
}
void arrange_tx_busy(vt::Rig &rig) {
  rig.set_on_tx(&tap_echo, &rig);
  rig.serial.refuse_tx = 1;
}

// Every fault off, and a far end that answers.
void recover(vt::Rig &rig) {
  rig.serial.link_up = true;
  rig.serial.refuse_tx = 0;
  rig.set_on_tx(&tap_echo, &rig);
}


void verify_echo(vt::Rig &rig, const vt::SweepOutcome &outcome) {
  // pause 5, echo 2 later, 20 of silence, a child that sleeps 5
  VT_CHECK(outcome.status == Status::kOk && outcome.at == vt::Rig::kStart + 32);
  VT_CHECK(rig.serial.sent.size() == 2);
  VT_CHECK(rig.serial.sent[0].bytes[0] == SelfTest::kProbe && rig.serial.sent[0].at == vt::Rig::kStart + 5);
  VT_CHECK(rig.serial.sent[1].bytes[0] == SelfTest::kRelease && rig.serial.sent[1].at == vt::Rig::kStart + 32);
}

void verify_no_echo(vt::Rig &rig, const vt::SweepOutcome &outcome) {
  VT_CHECK(outcome.status == Status::kTimeout && outcome.at == vt::Rig::kStart + 5 + SelfTest::kAnswerTimeoutMs);
  VT_CHECK(rig.serial.count_sent(SelfTest::kProbe) == 1 && rig.serial.count_sent(SelfTest::kRelease) == 1);
  VT_CHECK(rig.core.self_test().passes() == 0);
}

void verify_photo_finish(vt::Rig &, const vt::SweepOutcome &outcome) {
  // The echo and the timeout are due in the same millisecond: the echo wins.
  VT_CHECK(outcome.status == Status::kOk);
  VT_CHECK(outcome.at == vt::Rig::kStart + 5 + SelfTest::kAnswerTimeoutMs + SelfTest::kSilenceMs + 5);
}

void verify_too_late(vt::Rig &rig, const vt::SweepOutcome &outcome) {
  VT_CHECK(outcome.status == Status::kTimeout);
  VT_CHECK(rig.serial.count_sent(SelfTest::kRelease) == 1);
}

void verify_echo_twice(vt::Rig &rig, const vt::SweepOutcome &outcome) {
  VT_CHECK(outcome.status == Status::kFailed);  // something answered when the line should have been silent
  VT_CHECK(rig.serial.count_sent(SelfTest::kRelease) == 1);
}

void verify_link_down(vt::Rig &rig, const vt::SweepOutcome &outcome) {
  VT_CHECK(outcome.status == Status::kLinkDown && outcome.at == vt::Rig::kStart + 5);
  VT_CHECK(rig.serial.tx_count == 0 && rig.serial.tx_refused == 2);  // the probe, and the release was still tried
}

void verify_tx_busy(vt::Rig &rig, const vt::SweepOutcome &outcome) {
  VT_CHECK(outcome.status == Status::kLinkDown);
  VT_CHECK(rig.serial.count_sent(SelfTest::kProbe) == 0 && rig.serial.count_sent(SelfTest::kRelease) == 1);
}

// On the wire, whatever happened: a probe that went out is followed by a release.
void at_rest_line(vt::Rig &rig) {
  VT_CHECK(rig.serial.count_sent(SelfTest::kProbe) <= rig.serial.count_sent(SelfTest::kRelease));
  VT_CHECK(!rig.core.self_test().running());
}
#endif  // !VCORE_OBSERVER

const vt::SweepCase kCases[] = {
    {"quiet", nullptr, &start_quiet, &cancel_op, &verify_quiet, nullptr, nullptr},
#if !VCORE_OBSERVER
    {"line: echo", &arrange_echo, &start_line, &cancel_op, &verify_echo, &at_rest_line, &recover},
    {"line: no echo", &arrange_no_echo, &start_line, &cancel_op, &verify_no_echo, &at_rest_line, &recover},
    {"line: echo in the same millisecond as the timeout", &arrange_photo_finish, &start_line, &cancel_op,
     &verify_photo_finish, &at_rest_line, &recover},
    {"line: echo one millisecond too late", &arrange_too_late, &start_line, &cancel_op, &verify_too_late, &at_rest_line,
     &recover},
    {"line: a second echo during the silence", &arrange_echo_twice, &start_line, &cancel_op, &verify_echo_twice,
     &at_rest_line, &recover},
    {"line: link down", &arrange_link_down, &start_line, &cancel_op, &verify_link_down, &at_rest_line, &recover},
    {"line: transmit buffer full", &arrange_tx_busy, &start_line, &cancel_op, &verify_tx_busy, &at_rest_line, &recover},
#endif
};

}  // namespace

VT_TEST(self_test_operation_survives_the_cancel_sweep) {
  vt::SweepTotals totals;
  for (const vt::SweepCase &sweep_case : kCases)
    vt::run_sweep(sweep_case, &totals);
  std::printf("     cancel sweep: %d cases, %d cancelled runs; pool high water %u of %u blocks; largest frame %u of %u bytes\n",
              totals.cases, totals.cancel_runs, static_cast<unsigned>(totals.pool_high_water),
              static_cast<unsigned>(FramePool::kBlocks), static_cast<unsigned>(totals.largest_frame),
              static_cast<unsigned>(FramePool::kBlockBytes));
  VT_CHECK(totals.cancel_runs > (kObserver ? 5 : 50));
  // The operation and its one child. An optimising compiler may fold the child's frame into the parent's.
  VT_CHECK(totals.pool_high_water >= 1 && totals.pool_high_water <= 2);
  VT_CHECK(totals.largest_frame > 0 && totals.largest_frame <= FramePool::kBlockBytes);
}

VT_TEST(self_test_runs_one_at_a_time) {
  vt::Rig rig;
  Done first{0, Status::kOk, 0, &rig}, second{0, Status::kOk, 0, &rig};
  VT_CHECK(rig.core.self_test().start(Completion{&done_cb, &first}, false).ok());
  VT_CHECK(rig.core.self_test().running());
  const Started refused = rig.core.self_test().start(Completion{&done_cb, &second}, false);
  VT_CHECK(refused.status == Status::kBusy && refused.ticket == 0);
  rig.run();
  VT_CHECK(first.calls == 1 && first.status == Status::kOk && second.calls == 0);
  VT_CHECK(!rig.core.self_test().running());
  VT_CHECK(rig.core.self_test().start(Completion{&done_cb, &second}, false).ok());  // and again afterwards
  rig.run();
  VT_CHECK(second.calls == 1 && rig.core.self_test().passes() == 2);
  VT_CHECK(rig.core.self_test().start(Completion{}, false).ok());  // nobody has to listen
  rig.run();
  VT_CHECK(rig.core.self_test().passes() == 3);
  vt::check_at_rest(rig);
}

VT_TEST(self_test_without_frames_fails_cleanly) {
  FramePool::reset_stats();
  {
    vt::Rig rig;  // no frame for the operation itself: refused, nothing sent, nobody called
    Done done{0, Status::kOk, 0, &rig};
    FramePool::set_limit(0);
    const Started refused = rig.core.self_test().start(Completion{&done_cb, &done}, !kObserver);
    FramePool::set_limit(FramePool::kBlocks);
    VT_CHECK(refused.status == Status::kNoMemory && !rig.core.self_test().running());
    rig.run();
    VT_CHECK(done.calls == 0 && rig.serial.tx_count == 0);
    vt::check_at_rest(rig);
  }
  {
    vt::Rig rig;  // a frame for the operation, none for its child: kNoMemory, and the line is released
#if !VCORE_OBSERVER
    rig.set_on_tx(&tap_echo, &rig);
#endif
    Done done{0, Status::kOk, 0, &rig};
    FramePool::set_limit(1);
    VT_CHECK(rig.core.self_test().start(Completion{&done_cb, &done}, !kObserver).ok());
    rig.run();
    FramePool::set_limit(FramePool::kBlocks);
    VT_CHECK(done.calls == 1 && done.status == Status::kNoMemory);
    if (!kObserver)
      VT_CHECK(rig.serial.count_sent(SelfTest::kProbe) == 1 && rig.serial.count_sent(SelfTest::kRelease) == 1);
    vt::check_at_rest(rig);
  }
  FramePool::reset_stats();
}

#if VCORE_OBSERVER
VT_TEST(observer_build_refuses_everything_that_would_send) {
  vt::Rig rig;
  Done done{0, Status::kOk, 0, &rig};
  const Started refused = rig.core.self_test().start(Completion{&done_cb, &done}, true);
  VT_CHECK(refused.status == Status::kRefused);
  VT_CHECK(rig.core.self_test().begin_stream(16) == Status::kOk);
  (void) rig.serial.set_baud(38400);
  (void) rig.serial.stream(vt::Rig::kStart, 64, 0);
  rig.run();
  VT_CHECK(rig.core.self_test().stream().bytes == 64 && rig.core.self_test().stream().chunks == 4);
  VT_CHECK(rig.core.self_test().stream().acks == 0);  // an observer counts and never answers
  VT_CHECK(rig.serial.tx_count == 0);
}
#endif
