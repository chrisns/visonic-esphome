// The line scheduler on virtual time: the scenarios of line-scheduler.md section 12 that do
// not need a master or a cloud role (those are Phases 3b and 4), the safety invariants that live
// at its admit path (S3, S4, S5, S7), and the thirteen sequences of the Phase 1 design review
// (section 15), each of which must end safely.
#include <cstdio>
#include <cstring>
#include <new>

#include "vt.h"
#include "vc_decode.h"
#include "vt_line_rig.h"

#if !VCORE_OBSERVER && !defined(VT_BAREMETAL)

using vcore::LineKind;
using vcore::LineNoteKind;
using vcore::LineOwner;
using vcore::ms_t;
using vcore::Status;

namespace {

const uint8_t kF4Header[] = {0x0d, 0xf4, 0x03, 0x00, 0x00, 0x15, 0x00, 0x04, 0x0f, 0x01, 0x00, 0x00, 0x00, 0x00, 0xa4,
                             0x01, 0xff, 0xcd, 0x24, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x88, 0x0a};
const uint8_t kA5Reply[] = {0x0D, 0xA5, 0x00, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43, 0x12, 0x0A};
const uint8_t kDenied[] = {0x0D, 0x08, 0xF7, 0x0A};
const uint8_t kB0Reply[] = {0x0d, 0xb0, 0x03, 0x24, 0x1a, 0xff, 0x08, 0xff, 0x15, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0d,
                            0x1b, 0x09, 0x0e, 0x03, 0x1a, 0x00, 0x00, 0x01, 0x00, 0x81, 0x00, 0x00, 0x46, 0x43, 0x89, 0x0a};

// A rig that is fresh for each test (it is large: static storage).
vt::LineRig &fresh() {
  alignas(vt::LineRig) static unsigned char storage[sizeof(vt::LineRig)];
  static vt::LineRig *rig = nullptr;
  if (rig != nullptr)
    rig->~LineRig();
  rig = new (storage) vt::LineRig();
  return *rig;
}

// Index of the first frame written at or after `from` whose type is `type`, or -1.
long first_of(const vt::LineWire &w, uint8_t type, size_t from = 0) {
  for (size_t i = from; i < w.count && i < vt::LineWire::kLog; i++)
    if (w.log[i].len > 1 && w.log[i].bytes[1] == type)
      return static_cast<long>(i);
  return -1;
}

uint16_t grant(vt::LineRig &rig, LineOwner holder) {
  const auto t = holder == LineOwner::kMaster ? rig.line.request_master_download(rig.now)
                                              : rig.line.request_session(holder, holder == LineOwner::kCloud ? vcore::LoginSpender::kCloud
                                                                                                             : vcore::LoginSpender::kUser, rig.now);
  VT_CHECK(t.ok() && rig.granted(holder, t.value));
  return t.ok() ? t.value : 0;
}

}  // namespace

// ---------------------------------------------------------------------------- section 12 scenarios

// LS-01: one request in flight; the panel's ACK goes to the request's owner; its reply too.
VT_TEST(ls01_one_request_in_flight_and_its_reply_goes_to_its_owner) {
  vt::LineRig &rig = fresh();
  uint8_t buf[64];
  vcore::LineRequest a2 = vt::line_request(LineKind::kCA2, buf, false);
  a2.matcher = vt::match_a5;
  const auto t = rig.submit_req(a2);
  VT_CHECK(t.ok());
  const auto poll = rig.submit(LineKind::kMPoll, true);
  rig.run_for(100);
  VT_CHECK(rig.cloud.when(LineNoteKind::kWritten, t.value) >= 0);
  VT_CHECK(rig.master.when(LineNoteKind::kWritten, poll.value) < 0);  // waits for the slot
  rig.panel_ack();
  VT_CHECK(rig.cloud.when(LineNoteKind::kPanelAck, t.value) >= 0);
  rig.panel(kA5Reply, sizeof(kA5Reply));
  VT_CHECK(rig.cloud.when(LineNoteKind::kReply, t.value) >= 0);
  // The master's decoder still gets the data frame (step 5).
  VT_CHECK(rig.master.count_kind(LineNoteKind::kFrame) >= 1);
  rig.run_for(1000);
  VT_CHECK(rig.master.when(LineNoteKind::kWritten, poll.value) >= 0);
}

// LS-03: thirty cloud reads in a burst: one written, two queued, the rest dropped unacknowledged.
VT_TEST(ls03_cloud_queue_bound) {
  vt::LineRig &rig = fresh();
  int accepted = 0, full = 0;
  for (int i = 0; i < 30; i++) {
    const auto t = rig.submit(LineKind::kCA2, true);
    accepted += t.ok() ? 1 : 0;
    full += !t.ok() && t.status == Status::kQueueFull ? 1 : 0;
    if (i == 0)
      rig.run_for(20);  // the first is written
  }
  VT_CHECK(accepted == 3 && full == 27);
}

// LS-04: a cloud request that cannot be admitted for 10 s is dropped and never written later.
VT_TEST(ls04_stale_cloud_request_is_dropped) {
  vt::LineRig &rig = fresh();
  rig.panel(kF4Header, sizeof(kF4Header));  // a capture streams: a cloud B0 read waits
  const auto t = rig.submit(LineKind::kCB0);
  VT_CHECK(t.ok());
  for (int i = 0; i < 3; i++) {
    rig.run_for(4000);
    rig.panel(kF4Header, sizeof(kF4Header));
  }
  VT_CHECK(rig.cloud.has(LineNoteKind::kDone, t.value, Status::kCancelled));
  rig.run_for(30000);
  VT_CHECK(rig.cloud.when(LineNoteKind::kWritten, t.value) < 0);
}

// LS-05: a Home Assistant arm goes before a cloud arm queued with it.
VT_TEST(ls05_home_assistant_first) {
  vt::LineRig &rig = fresh();
  const auto cloud = rig.submit(LineKind::kCArm);
  const auto ha = rig.submit(LineKind::kMCmd);
  rig.run_for(1000);
  VT_CHECK(rig.master.when(LineNoteKind::kWritten, ha.value) >= 0);
  VT_CHECK(rig.cloud.when(LineNoteKind::kWritten, cloud.value) > rig.master.when(LineNoteKind::kWritten, ha.value));
}

// LS-06 and S-12: pre-emption. The arm goes after the A2's ACK, or 500 ms after it; the late A5
// still reaches the cloud; a late access denied after the pre-emption is marked.
VT_TEST(ls06_preemption_waits_for_the_ack_and_the_late_reply_reaches_its_owner) {
  vt::LineRig &rig = fresh();
  uint8_t buf[64];
  vcore::LineRequest a2 = vt::line_request(LineKind::kCA2, buf, false);
  a2.matcher = vt::match_a5;
  const auto t = rig.submit_req(a2);
  rig.run_for(20);
  const ms_t written = static_cast<ms_t>(rig.cloud.when(LineNoteKind::kWritten, t.value));
  const auto arm = rig.submit(LineKind::kMCmd);
  rig.run_for(200);
  VT_CHECK(rig.master.when(LineNoteKind::kWritten, arm.value) < 0);  // no ACK yet, not 500 ms yet
  rig.panel_ack();                                                   // the A2's ACK
  VT_CHECK(rig.cloud.when(LineNoteKind::kPanelAck, t.value) >= 0);
  rig.run_for(200);
  const long long arm_at = rig.master.when(LineNoteKind::kWritten, arm.value);
  VT_CHECK(arm_at >= 0 && static_cast<ms_t>(arm_at) < written + vcore::kPreemptAckWaitMs);
  rig.panel(kA5Reply, sizeof(kA5Reply));  // late, but inside the A2's own deadline
  VT_CHECK(rig.cloud.when(LineNoteKind::kReply, t.value) >= 0);
  VT_CHECK(rig.line.stats().preempted == 1);
}

// LS-43, S-12: an access denied that comes after a pre-emption is not a wrong code.
VT_TEST(ls43_late_access_denied_after_preemption_is_marked) {
  vt::LineRig &rig = fresh();
  (void) rig.submit(LineKind::kCArm, true);
  rig.run_for(20);
  const auto disarm = rig.submit(LineKind::kMCmd);
  rig.run_for(600);  // no ACK of the cloud arm: written at 500 ms
  VT_CHECK(rig.master.when(LineNoteKind::kWritten, disarm.value) >= 0);
  struct Spy final : vcore::LineUser {
    bool seen = false, marked = false;
    void on_line(const vcore::LineNote &n) override {
      if (n.kind == LineNoteKind::kReply && n.status == Status::kRefused) {
        seen = true;
        marked = n.after_preempt;
      }
    }
  } spy;
  rig.line.set_user(LineOwner::kMaster, &spy);
  rig.panel(kDenied, sizeof(kDenied));
  VT_CHECK(spy.seen && spy.marked);
  rig.line.set_user(LineOwner::kMaster, &rig.master);
}

// LS-07: a config read times out; its reply comes 1.2 s later and is claimed, not given to the
// cloud request now in the slot; after the grace the same frame is unsolicited.
VT_TEST(ls07_late_reply_is_claimed_and_not_given_to_another_owner) {
  vt::LineRig &rig = fresh();
  static const uint8_t kWantB0 = 0xB0;
  uint8_t buf[64];
  vcore::LineRequest rd = vt::line_request(LineKind::kGRd, buf, false);
  rd.matcher = vt::match_type;
  rd.matcher_ctx = &kWantB0;
  const auto cfg = rig.submit_req(rd);
  rig.run_for(400);
  VT_CHECK(rig.config.when(LineNoteKind::kWritten, cfg.value) >= 0);
  rig.run_for(vcore::kConfigB0ReplyTimeoutMs);
  VT_CHECK(rig.config.has(LineNoteKind::kDone, cfg.value, Status::kTimeout));
  uint8_t buf2[64];
  vcore::LineRequest a2 = vt::line_request(LineKind::kCA2, buf2, false);
  a2.matcher = vt::match_a5;
  const auto cloud = rig.submit_req(a2);
  rig.run_for(400);
  VT_CHECK(rig.cloud.when(LineNoteKind::kWritten, cloud.value) >= 0);
  rig.panel(kB0Reply, sizeof(kB0Reply));  // the late reply to the config read
  VT_CHECK(rig.line.stats().late_claimed == 1);
  VT_CHECK(rig.cloud.count_kind(LineNoteKind::kReply) == 0 && rig.config.count_kind(LineNoteKind::kReply) == 0);
  rig.run_for(vcore::kLateReplyGraceMs);
  rig.panel(kB0Reply, sizeof(kB0Reply));  // after the grace: unsolicited, the master's decoder only
  VT_CHECK(rig.line.stats().late_claimed == 1 && rig.cloud.count_kind(LineNoteKind::kReply) == 0);
}

// LS-08: no login within 10 s of the last session end; no grant while a cloud request waits.
VT_TEST(ls08_session_grant_waits_for_quiet_and_the_gap) {
  vt::LineRig &rig = fresh();
  (void) grant(rig, LineOwner::kConfig);
  rig.line.release_session(rig.now);
  const ms_t end = rig.now;
  const auto again = rig.line.request_session(LineOwner::kConfig, vcore::LoginSpender::kUser, rig.now);
  VT_CHECK(rig.granted(LineOwner::kConfig, again.value, 14000));
  // 10 s: timing-contract.md T-E03, written out so that a changed constant cannot move the check with it.
  VT_CHECK(static_cast<ms_t>(rig.config.when(LineNoteKind::kGranted, again.value)) >= end + 10000);
  // A panel byte 0.5 s before: no grant until 1 s of quiet.
  rig.line.release_session(rig.now);
  rig.run_for(vcore::kSessionGapMs + 100);
  rig.panel_status();
  const ms_t heard = rig.now;
  const auto third = rig.line.request_session(LineOwner::kConfig, vcore::LoginSpender::kUser, rig.now);
  VT_CHECK(rig.granted(LineOwner::kConfig, third.value, 3000));
  VT_CHECK(static_cast<ms_t>(rig.config.when(LineNoteKind::kGranted, third.value)) >= heard + vcore::kSessionQuietMs);
}

// LS-09 and S4: during a config session the master's poll and keep-alive, a cloud request and a
// second config operation are kept off the wire. Acknowledgements are written.
VT_TEST(ls09_session_exclusivity_s4) {
  vt::LineRig &rig = fresh();
  (void) grant(rig, LineOwner::kConfig);
  const size_t before = rig.wire.count;
  const auto poll = rig.submit(LineKind::kMPoll);
  const auto ka = rig.submit(LineKind::kMKa);
  const auto cloud = rig.submit(LineKind::kCA2);
  const auto second = rig.line.request_session(LineOwner::kConfig, vcore::LoginSpender::kUser, rig.now);
  rig.panel_status();
  rig.run_for(5000);
  for (size_t i = before; i < rig.wire.count; i++)
    VT_CHECK(rig.wire.log[i].bytes[1] == 0x02);  // nothing but acknowledgements
  VT_CHECK(rig.wire.of_type(0x02, before) >= 1);
  VT_CHECK(!second.ok() && second.status == Status::kBadArgument);
  VT_CHECK(poll.ok() && ka.ok() && cloud.ok());
  VT_CHECK(rig.line.stats().s4_blocked == 0);  // the matrix held them: the write check never had to
}

// LS-10: one 0F per release, on every path: the holder releases, the watchdog releases, park.
VT_TEST(ls10_and_ls27_release_on_every_path_writes_one_exit) {
  vt::LineRig &rig = fresh();
  (void) grant(rig, LineOwner::kConfig);
  rig.line.release_session(rig.now);
  rig.line.release_session(rig.now);  // twice: still one exit
  rig.run_for(300);
  VT_CHECK(rig.wire.of_type(0x0F) == 1);
  rig.run_for(vcore::kSessionGapMs);
  const uint16_t t = grant(rig, LineOwner::kConfig);
  rig.run_for(vcore::kSessionMaxHoldMs + 200);  // LS-27: the holder never releases
  VT_CHECK(rig.config.has(LineNoteKind::kReleased, t, Status::kTimeout));
  VT_CHECK(rig.wire.of_type(0x0F) == 2 && !rig.line.session_held());
  rig.run_for(vcore::kSessionGapMs);
  (void) grant(rig, LineOwner::kConfig);
  rig.line.park(rig.now);
  rig.run_for(300);
  VT_CHECK(rig.wire.of_type(0x0F) == 3 && !rig.line.session_held());
  VT_CHECK(!rig.submit(LineKind::kMCmd).ok());  // parked: refused
}

// LS-11 and S5: an arm asked for during a config session is written after the panel reads normal
// again; at the 10 s cap if it does not. A session-less request causes no hold.
VT_TEST(ls11_hold_after_a_session_s5) {
  vt::LineRig &rig = fresh();
  (void) grant(rig, LineOwner::kConfig);
  const auto arm = rig.submit(LineKind::kMCmd);
  rig.decode(0x08);  // installer
  rig.run_for(1000);
  VT_CHECK(rig.master.when(LineNoteKind::kWritten, arm.value) < 0);
  rig.line.release_session(rig.now);
  const ms_t end = rig.now;
  rig.run_for(2000);
  VT_CHECK(rig.master.when(LineNoteKind::kWritten, arm.value) < 0);  // still installer
  VT_CHECK(rig.master.count_kind(LineNoteKind::kSettlePoll) >= 1);  // the scheduler asks for a state
  rig.decode(0x00);                                                 // normal again
  rig.run_for(400);
  const long long at = rig.master.when(LineNoteKind::kWritten, arm.value);
  VT_CHECK(at >= 0 && static_cast<ms_t>(at) < end + vcore::kPostSessionHoldMs);
  // The cap: the panel stays in installer programming.
  vt::LineRig &two = fresh();
  (void) grant(two, LineOwner::kConfig);
  two.decode(0x08);
  two.line.release_session(two.now);
  const ms_t end2 = two.now;
  const auto arm2 = two.submit(LineKind::kMCmd);
  two.run_for(12000);
  const long long at2 = two.master.when(LineNoteKind::kWritten, arm2.value);
  VT_CHECK(at2 >= static_cast<long long>(end2 + vcore::kPostSessionHoldMs) && at2 < static_cast<long long>(end2 + vcore::kPostSessionHoldMs + 300));
}

// Integration (D09, mock-panel.md N9, seen live): the panel can read disarmed for a moment
// after a session and only then report installer programming. A normal reading that soon after
// the session end does not end the hold; one after kInstallerLateMs does. Found end to end: a
// cloud settings read let through by the settle poll's early reading was answered busy.
VT_TEST(ls_integ_an_early_normal_reading_does_not_end_the_hold) {
  vt::LineRig &rig = fresh();
  (void) grant(rig, LineOwner::kConfig);
  rig.decode(0x08);
  rig.line.release_session(rig.now);
  const ms_t end = rig.now;
  const auto arm = rig.submit(LineKind::kMCmd);
  rig.run_for(300);
  rig.decode(0x00);  // reads disarmed at once: the moment before installer shows
  rig.run_for(300);
  VT_CHECK(rig.master.when(LineNoteKind::kWritten, arm.value) < 0);
  rig.decode(0x08);  // installer programming after all
  rig.run_for(2500);
  VT_CHECK(rig.master.when(LineNoteKind::kWritten, arm.value) < 0);
  rig.decode(0x00);  // normal, well after the session
  rig.run_for(400);
  const long long at = rig.master.when(LineNoteKind::kWritten, arm.value);
  VT_CHECK(at >= static_cast<long long>(end + vcore::kInstallerLateMs) && static_cast<ms_t>(at) < end + vcore::kPostSessionHoldMs);
}

// LS-12 and S5: installer reported late after our own session is a retryable busy; armed is final.
VT_TEST(ls12_settle_is_busy_and_armed_is_final) {
  vt::LineRig &rig = fresh();
  (void) grant(rig, LineOwner::kConfig);
  rig.decode(0x08);
  rig.line.release_session(rig.now);
  rig.run_for(vcore::kSessionGapMs + 100);
  const auto rd = rig.submit(LineKind::kGRd);
  VT_CHECK(!rd.ok() && rd.status == Status::kBusy);  // installer inside the settle time
  rig.run_for(vcore::kInstallerSettleMaxMs);
  const auto rd2 = rig.submit(LineKind::kGRd);
  VT_CHECK(!rd2.ok() && rd2.status == Status::kRefused);  // after 30 s the refusal is final
  vt::LineRig &armed = fresh();
  armed.decode(0x05);
  const auto wr = armed.submit(LineKind::kGWr);
  VT_CHECK(!wr.ok() && wr.status == Status::kRefused);
  const auto s = armed.line.request_session(LineOwner::kConfig, vcore::LoginSpender::kUser, armed.now);
  armed.run_for(100);
  VT_CHECK(armed.config.has(LineNoteKind::kGrantFailed, s.value, Status::kRefused));
  VT_CHECK(armed.wire.count == 0);  // nothing sent
}

// Review 3 (line): the zone in F4-07 and F4-10 is BCD, as the panel sends it in the header
// and as pyvisonic writes it (f'{zone:>02}' parsed as hex): zone 12 is 0x12, not 0x0C.
VT_TEST(review3_image_ack_zone_is_bcd) {
  vt::LineRig &rig = fresh();
  rig.panel(kF4Header, sizeof(kF4Header));
  (void) rig.line.submit_image_ack(12, 0x0f, 1, 0, false, rig.now);
  rig.run_for(150);
  const long f407 = first_of(rig.wire, 0xF4);
  VT_CHECK(f407 >= 0 && rig.wire.log[f407].bytes[2] == 0x07 && rig.wire.log[f407].bytes[6] == 0x12);
  rig.run_for(25);
  rig.panel_ack();
  rig.run_for(400);
  const long f410 = first_of(rig.wire, 0xF4, static_cast<size_t>(f407) + 1);
  VT_CHECK(f410 >= 0 && rig.wire.log[f410].bytes[2] == 0x10 && rig.wire.log[f410].bytes[7] == 0x12);
}

// Integration: the panel answers F4-07 within 30 ms on the mock and live. F4-10 still keeps
// the minimum gap after F4-07 (D1-3.1.1; MO-22 has it 150 ms after). Found end to end: F4-10
// 66 ms after F4-07 was dropped by the mock panel as too soon, and the capture stalled.
VT_TEST(ls_integ_f410_keeps_the_minimum_gap_after_f407) {
  vt::LineRig &rig = fresh();
  rig.panel(kF4Header, sizeof(kF4Header));
  (void) rig.line.submit_image_ack(4, 0x0f, 1, 0, false, rig.now);
  rig.run_for(150);
  const long f407 = first_of(rig.wire, 0xF4);
  VT_CHECK(f407 >= 0);
  rig.run_for(25);
  rig.panel_ack();
  rig.run_for(400);
  const long f410 = first_of(rig.wire, 0xF4, static_cast<size_t>(f407) + 1);
  VT_CHECK(f410 >= 0 && rig.wire.log[f410].bytes[2] == 0x10);
  VT_CHECK(f410 >= 0 && f407 >= 0 && rig.wire.log[f410].at >= rig.wire.log[f407].at + vcore::kMinGapMs);
  // And the gap after any frame of ours: an ACK owed just before F4-10 falls due pushes it on
  // (seen end to end: an ACK, then F4-10 1.3 ms later).
  vt::LineRig &two = fresh();
  two.panel(kF4Header, sizeof(kF4Header));
  (void) two.line.submit_image_ack(4, 0x0f, 1, 0, false, two.now);
  two.run_for(150);
  const long g407 = first_of(two.wire, 0xF4);
  VT_CHECK(g407 >= 0);
  two.run_for(25);
  two.panel_ack();
  // A frame that is owed an ACK, arriving at every instant up to F4-10's due time.
  while (g407 >= 0 && two.now < two.wire.log[g407].at + vcore::kMinGapMs - 2 && two.wire.of_type(0xF4) < 2)
    two.run_for(1);
  two.panel(kA5Reply, sizeof(kA5Reply));
  two.run_for(400);
  bool spaced = true;
  for (size_t i = 1; i < two.wire.count; i++)
    if (two.wire.log[i].bytes[1] == 0xF4 && two.wire.log[i].at < two.wire.log[i - 1].at + vcore::kMinGapMs)
      spaced = false;
  VT_CHECK(two.wire.of_type(0xF4) == 2);
  VT_CHECK(spaced);
}

// Integration: an owed F4-07 is not pushed past its time by another request. Seen end to end:
// a Home Assistant arm written 98 ms after the last image byte made F4-07 wait the gap, 264 ms
// in all, and the mock judged image_ack_late (T-A06 plus parity T18: 250 ms).
VT_TEST(ls_integ_an_owed_image_ack_is_not_delayed_by_a_command) {
  vt::LineRig &rig = fresh();
  // The last file of a capture: the stream is over by the time its acknowledgement is owed.
  (void) rig.line.submit_image_ack(4, 0x0f, 0, 0, true, rig.now);
  const ms_t asked = rig.now;
  rig.run_for(98);
  const auto arm = rig.submit(LineKind::kMCmd);
  rig.run_for(2500);
  std::printf("     owed image ack: F4-07 at +%lld, arm at +%lld\n", first_of(rig.wire, 0xF4) >= 0 ? (long long) (rig.wire.log[first_of(rig.wire, 0xF4)].at - asked) : -1LL,
              rig.master.when(LineNoteKind::kWritten, arm.value) - (long long) asked);
  const long f407 = first_of(rig.wire, 0xF4);
  VT_CHECK(f407 >= 0 && rig.wire.log[f407].at <= asked + vcore::kImageAckDelayMs + 20);
  VT_CHECK(rig.master.when(LineNoteKind::kWritten, arm.value) >= 0);  // the arm still goes, after it
}

// F6 (round 2): an owed F4-07 is not pushed past its time by an ACK the panel is owed either.
// Seen end to end (integ_gate_https_stall_15): the panel's keep-alive 34 ms after the last
// image byte, our ACK of it 30 ms later, then F4-07 a whole gap after that ACK, 224 ms after
// the image (limit 250); round 1 saw 541 ms. A frame wanting an ACK may arrive at any instant
// before F4-07 falls due: F4-07 still goes on time, and the ACK goes after it.
VT_TEST(ls_integ_f6_an_owed_image_ack_is_not_delayed_by_a_status_ack) {
  for (ms_t at = 0; at < vcore::kImageAckDelayMs; at += 7) {
    vt::LineRig &rig = fresh();
    rig.panel(kF4Header, sizeof(kF4Header));
    rig.run_for(400);
    const size_t before = rig.wire.count;
    (void) rig.line.submit_image_ack(4, 0x0f, 1, 0, false, rig.now);
    const ms_t asked = rig.now;
    rig.run_for(at);
    rig.panel(kA5Reply, sizeof(kA5Reply));
    rig.run_for(400);
    const long f407 = first_of(rig.wire, 0xF4, before);
    VT_CHECK(f407 >= 0 && rig.wire.log[f407].bytes[2] == 0x07);
    VT_CHECK(f407 >= 0 && rig.wire.log[f407].at <= asked + vcore::kImageAckDelayMs + 20);
    // The ACK is not lost: it goes after F4-07, keeping the gap.
    bool acked = false;
    for (size_t i = before; i < rig.wire.count; i++)
      if (rig.wire.log[i].bytes[1] == 0x02)
        acked = true;
    VT_CHECK(acked);
  }
}

// LS-17 and LS-29: image acknowledgement. F4-07 100 ms after the last data frame, F4-10 on the
// panel's ACK or after 1.5 s; nothing but ACKs in between, a keep-alive waits.
VT_TEST(ls17_ls29_image_ack_pair) {
  vt::LineRig &rig = fresh();
  rig.panel(kF4Header, sizeof(kF4Header));
  (void) rig.line.submit_image_ack(4, 0x0f, 1, 0, false, rig.now);
  const ms_t asked = rig.now;
  rig.run_for(50);
  VT_CHECK(rig.wire.of_type(0xF4) == 0);
  rig.run_for(100);
  const long f407 = first_of(rig.wire, 0xF4);
  VT_CHECK(f407 >= 0 && rig.wire.log[f407].bytes[2] == 0x07 && rig.wire.log[f407].at >= asked + vcore::kImageAckDelayMs);
  // A keep-alive cannot fall due here (matrix A: NEVER, 15 ticks without a write); a RESTORE
  // that falls due waits.
  VT_CHECK(rig.submit(LineKind::kMKa).status == Status::kBadArgument);
  const auto ka = rig.submit(LineKind::kMRest);
  rig.run_for(300);
  VT_CHECK(rig.master.when(LineNoteKind::kWritten, ka.value) < 0);
  rig.panel_ack();  // releases F4-10, not the RESTORE's reply handling
  const long f410 = first_of(rig.wire, 0xF4, static_cast<size_t>(f407) + 1);
  VT_CHECK(f410 >= 0 && rig.wire.log[f410].bytes[2] == 0x10);
  rig.run_for(400);
  VT_CHECK(rig.master.when(LineNoteKind::kWritten, ka.value) >= 0);
  // Fallback: no ACK, F4-10 after 1.5 s.
  vt::LineRig &two = fresh();
  (void) two.line.submit_image_ack(4, 0x0f, 2, 0, false, two.now);
  two.run_for(200);
  const ms_t f7 = two.wire.log[0].at;
  two.run_for(2000);
  VT_CHECK(two.wire.of_type(0xF4) == 2 && two.wire.log[1].at >= f7 + vcore::kImageAckStep2FallbackMs);
}

// LS-18 and LS-40: the stream holds the periodic poll, a cloud B0 read and config; a command, the
// state request after it, an ask-me read and a cloud A2 pass.
VT_TEST(ls18_ls40_stream_holds_the_poll_only) {
  vt::LineRig &rig = fresh();
  rig.panel(kF4Header, sizeof(kF4Header));
  const auto poll = rig.submit(LineKind::kMPoll);
  const auto cb0 = rig.submit(LineKind::kCB0);
  const auto urg = rig.submit(LineKind::kMUrg);
  const auto arm = rig.submit(LineKind::kMCmd);
  const auto ca2 = rig.submit(LineKind::kCA2);
  const auto rd = rig.submit(LineKind::kGRd);
  VT_CHECK(!rd.ok());  // G-K01i
  rig.run_for(2000);
  VT_CHECK(rig.master.when(LineNoteKind::kWritten, arm.value) >= 0);
  VT_CHECK(rig.master.when(LineNoteKind::kWritten, urg.value) >= 0 && rig.master.when(LineNoteKind::kWritten, urg.value) < static_cast<long long>(rig.now));
  VT_CHECK(rig.cloud.when(LineNoteKind::kWritten, ca2.value) >= 0);
  VT_CHECK(rig.master.when(LineNoteKind::kWritten, poll.value) < 0 && rig.cloud.when(LineNoteKind::kWritten, cb0.value) < 0);
  rig.run_for(vcore::kImageStreamHoldMs);
  VT_CHECK(rig.master.when(LineNoteKind::kWritten, poll.value) >= 0);
}

// LS-20: the master's download: cloud dropped, config refused, a command refused busy.
VT_TEST(ls20_master_download_holds_the_line) {
  vt::LineRig &rig = fresh();
  (void) grant(rig, LineOwner::kMaster);
  const auto cloud = rig.submit(LineKind::kCA2);
  rig.run_for(20);
  VT_CHECK(rig.cloud.has(LineNoteKind::kDone, cloud.value, Status::kCancelled));
  VT_CHECK(rig.submit(LineKind::kGRd).status == Status::kRefused);
  const auto cmd = rig.submit(LineKind::kMCmd);
  VT_CHECK(!cmd.ok() && cmd.status == Status::kBusy);
  VT_CHECK(rig.line.request_master_download(rig.now).status == Status::kBadArgument);  // one login per stay
  rig.line.release_master_download(rig.now);
  rig.run_for(100);
  VT_CHECK(rig.submit(LineKind::kMCmd).ok());
  VT_CHECK(rig.wire.of_type(0xF4) == 0);
}

// LS-21: flood silence: not one byte for at least 120 s, whatever the panel sends; a command is
// refused busy; the queue is empty afterwards; no flood silence in Standard mode.
VT_TEST(ls21_flood_silence) {
  vt::LineRig &rig = fresh();
  for (int i = 0; i < 31 * 4 && !rig.line.flood_silent(); i++) {
    rig.panel_status();
    rig.run_for(250);
  }
  VT_CHECK(rig.line.flood_silent());
  const size_t at_start = rig.wire.count;
  const ms_t start = rig.now;
  VT_CHECK(rig.submit(LineKind::kMCmd).status == Status::kBusy);
  for (int i = 0; i < 100; i++) {
    rig.panel_status();
    rig.run_for(1000);
  }
  rig.run(start + vcore::kFloodSilenceMinMs - 100);
  VT_CHECK(rig.wire.count == at_start);
  rig.run(start + vcore::kFloodSilenceMaxMs + 1000);
  VT_CHECK(!rig.line.flood_silent() && rig.line.queued() == 0);
  VT_CHECK(rig.master.count_kind(LineNoteKind::kFloodEnd) == 1);
  vt::LineRig &std_mode = fresh();
  std_mode.state.set_mode(vcore::MasterMode::kStandard);
  for (int i = 0; i < 40 * 4; i++) {
    std_mode.panel_status();
    std_mode.run_for(250);
  }
  VT_CHECK(!std_mode.line.flood_silent());
}

// LS-22, LS-23, LS-24: the two ACK policies.
VT_TEST(ls22_ls23_ls24_ack_policies) {
  vt::LineRig &rig = fresh();
  (void) rig.submit(LineKind::kMRst);  // EXIT: 1.5 s of silence
  rig.run_for(20);
  rig.panel_status();
  rig.run_for(1000);
  VT_CHECK(rig.wire.of_type(0x02) == 0);  // spaced: held by the delay
  rig.run_for(700);
  VT_CHECK(rig.wire.of_type(0x02) == 1);
  vt::LineRig &prompt = fresh();
  prompt.line.set_ack_policy(vcore::AckPolicy::kPrompt);
  (void) prompt.submit(LineKind::kMRst);
  prompt.run_for(20);
  prompt.panel_status();
  VT_CHECK(prompt.wire.of_type(0x02) == 1);  // prompt: at once
  // A burst of seven replies is acknowledged over about 0.9 s; an arm overtakes them.
  vt::LineRig &burst = fresh();
  for (int i = 0; i < 7; i++)
    burst.panel_status();
  (void) burst.submit(LineKind::kMCmd);
  burst.run_for(1200);
  VT_CHECK(burst.wire.of_type(0x02) == 7 && first_of(burst.wire, 0xA1) <= 1);
  const long last = static_cast<long>(burst.wire.count) - 1;
  VT_CHECK(burst.wire.log[last].at - burst.wire.log[0].at >= 6 * vcore::kAckSpacingMs);
}

// LS-25 and S9: the login budget. A user's session passes to its reserve, an automatic one
// stops above it; the count survives a restart; a lost record reads as empty.
VT_TEST(ls25_login_budget) {
  vt::LineRig &rig = fresh();
  VT_CHECK(rig.line.tokens() == vcore::kLoginBudgetCap);
  int sessions = 0;
  for (int i = 0; i < 40; i++) {
    const auto t = rig.line.request_session(LineOwner::kConfig, vcore::LoginSpender::kAuto, rig.now);
    if (!rig.granted(LineOwner::kConfig, t.value, 16000))
      break;
    sessions++;
    rig.decode(0x00);
    rig.line.release_session(rig.now);
    rig.run_for(vcore::kSessionGapMs + 10);
    rig.decode(0x00);
  }
  VT_CHECK(rig.line.tokens() <= vcore::kLoginReserveAuto + 1 && sessions >= 20);
  vcore::LineScheduler restarted(rig.wire, rig.store, rig.state);
  restarted.load_budget();
  VT_CHECK(restarted.tokens() == rig.line.tokens());
  vt::LineRig &lost = fresh();
  (void) lost.line.request_session(LineOwner::kConfig, vcore::LoginSpender::kUser, lost.now);
  lost.run_for(2000);  // one spend: the budget and the mark are written
  lost.store.nvs_like = true;
  lost.store.fail_read = true;  // a store that cannot be opened reads as empty: an empty bucket
  vcore::LineScheduler after(lost.wire, lost.store, lost.state);
  after.load_budget();
  VT_CHECK(after.tokens() == 0);
}

// LS-31: overflow. Master NORMAL dropped at 16; URGENT replaces the oldest NORMAL; a third command refused.
VT_TEST(ls31_overflow) {
  vt::LineRig &rig = fresh();
  (void) grant(rig, LineOwner::kConfig);  // hold the line so nothing leaves
  int ok = 0;
  for (int i = 0; i < 20; i++)
    ok += rig.submit(LineKind::kMPoll).ok() ? 1 : 0;
  VT_CHECK(ok == static_cast<int>(vcore::kLineMasterCap));
  VT_CHECK(rig.submit(LineKind::kMUrg).ok());
  VT_CHECK(rig.submit(LineKind::kMCmd).ok() && rig.submit(LineKind::kMCmd).ok());
  VT_CHECK(rig.submit(LineKind::kMCmd).status == Status::kBusy);
}

// Review 3 (line): the NORMAL frame an URGENT one replaces is reported done (cancelled), so the
// master frees its pending entry. Without the note queue_empty() stayed false and keep-alives
// and B0 flushes stopped until some clear_queue.
VT_TEST(review3_evicted_normal_frame_is_reported_done) {
  vt::LineRig &rig = fresh();
  (void) grant(rig, LineOwner::kConfig);  // hold the line so nothing leaves
  uint16_t first = 0;
  for (unsigned i = 0; i < vcore::kLineMasterCap; i++) {
    const auto t = rig.submit(LineKind::kMPoll);
    if (i == 0 && t.ok())
      first = t.value;
  }
  VT_CHECK(first != 0);
  VT_CHECK(rig.submit(LineKind::kMUrg).ok());
  VT_CHECK(rig.master.has(LineNoteKind::kDone, first, Status::kCancelled));
}

// LS-34: baud switch. Nothing written from the command to the end of its 2.5 s; the port
// changes 650 ms after the write, and only when the transmitter is idle.
VT_TEST(ls34_baud_switch) {
  vt::LineRig &rig = fresh();
  rig.wire.baud = 9600;
  (void) rig.submit(LineKind::kMBaud);
  rig.run_for(10);
  const ms_t wrote = rig.wire.log[0].at;
  rig.wire.idle = false;
  rig.panel_status();
  (void) rig.submit(LineKind::kMPoll);
  rig.run(wrote + 700);
  VT_CHECK(rig.wire.rerates == 0);  // the transmitter is not idle: tried again
  rig.wire.idle = true;
  rig.run_for(20);
  VT_CHECK(rig.wire.rerates == 1 && rig.wire.baud == 38400 && rig.wire.rerate_at >= wrote + vcore::kBaudRerateMs);
  rig.run(wrote + vcore::kPostSendBaudMs - 10);
  VT_CHECK(rig.wire.count == 1);  // nothing, acknowledgements included (spaced)
  rig.run_for(500);
  VT_CHECK(rig.wire.count > 1);
}

// LS-35: a cloud timeout and a config timeout are told to their owners, not to the master.
VT_TEST(ls35_reply_timeout_by_owner) {
  vt::LineRig &rig = fresh();
  const auto c = rig.submit(LineKind::kCA2, true);
  rig.run_for(vcore::kCloudReplyTimeoutMs + 100);
  VT_CHECK(rig.cloud.has(LineNoteKind::kDone, c.value, Status::kTimeout));
  VT_CHECK(rig.master.count_kind(LineNoteKind::kDone) == 0);
  const auto m = rig.submit(LineKind::kMPoll, true);
  rig.run_for(vcore::kMasterReplyTimeoutMs + 200);
  VT_CHECK(rig.master.has(LineNoteKind::kDone, m.value, Status::kTimeout));
}

// LS-36: a cloud request is not written while a panel frame is partly received, nor within
// 300 ms of the last byte.
VT_TEST(ls36_admit_rule_quiet_receive) {
  vt::LineRig &rig = fresh();
  rig.panel(kA5Reply, 6);  // part of a frame
  const auto c = rig.submit(LineKind::kCA2);
  rig.run_for(250);
  VT_CHECK(rig.cloud.when(LineNoteKind::kWritten, c.value) < 0);
  rig.panel(kA5Reply + 6, sizeof(kA5Reply) - 6);
  const ms_t done = rig.now;
  rig.run_for(600);
  VT_CHECK(rig.cloud.when(LineNoteKind::kWritten, c.value) >= static_cast<long long>(done + vcore::kQuietRxMs));
}

// LS-37, S-10: twenty replies inside 0.3 s: every one acknowledged, none dropped from the ring.
VT_TEST(ls37_s10_ack_burst_fits_the_ring) {
  vt::LineRig &rig = fresh();
  for (int i = 0; i < 20; i++) {
    rig.panel(kB0Reply, sizeof(kB0Reply));
    rig.run_for(15, 15);
  }
  rig.run_for(4000);
  VT_CHECK(rig.wire.of_type(0x02) == 20 && rig.line.stats().acks_dropped == 0);
}

// ---------------------------------------------------------------------------- invariants at the admit path

// S3: no session-less config write, no session and no master download unless the decoded state is
// positively disarmed, idle and fresh. Unknown or stale refuses.
VT_TEST(s3_unsafe_or_stale_state_refuses_at_the_admit_path) {
  vt::LineRig &rig = fresh();
  rig.decode(0x03);  // entry delay
  VT_CHECK(rig.submit(LineKind::kGWr).status == Status::kRefused);
  VT_CHECK(rig.submit(LineKind::kGRd).status == Status::kRefused);
  const auto dl = rig.line.request_master_download(rig.now);
  rig.run_for(50);
  VT_CHECK(rig.master.has(LineNoteKind::kGrantFailed, dl.value, Status::kRefused));
  vt::LineRig &stale = fresh();
  stale.auto_state = false;
  stale.run_for(vcore::kStateFreshMs + 1000);
  VT_CHECK(stale.submit(LineKind::kGWr).status == Status::kRefused);
  const auto s = stale.line.request_session(LineOwner::kConfig, vcore::LoginSpender::kUser, stale.now);
  stale.run_for(2000);
  VT_CHECK(stale.config.when(LineNoteKind::kGranted, s.value) < 0);  // waits for a fresh state
  stale.decode(0x00);
  VT_CHECK(stale.granted(LineOwner::kConfig, s.value, 2000));
  vt::LineRig &unknown = fresh();
  unknown.state.reset_all();
  unknown.state.set_up(true);
  unknown.state.set_mode(vcore::MasterMode::kPowerlink);
  VT_CHECK(unknown.submit(LineKind::kGRd).status == Status::kRefused);
}

// S7: the origin is the entry point's. A cloud request cannot take a Home Assistant command's
// class or owner, and the reverse.
VT_TEST(s7_origin_and_owner_must_belong_together) {
  vt::LineRig &rig = fresh();
  uint8_t buf[64];
  vcore::LineRequest r = vt::line_request(LineKind::kMCmd, buf, false);
  r.origin = vcore::LineOrigin::kCloud;  // a cloud arm dressed as a Home Assistant command
  VT_CHECK(rig.submit_req(r).status == Status::kRefused);
  r = vt::line_request(LineKind::kCArm, buf, false);
  r.origin = vcore::LineOrigin::kHa;  // a Home Assistant arm sent as the cloud's
  VT_CHECK(rig.submit_req(r).status == Status::kRefused);
  r = vt::line_request(LineKind::kCArm, buf, false);
  r.owner = LineOwner::kMaster;  // the cloud's arm in the master's queue
  VT_CHECK(rig.submit_req(r).status == Status::kRefused);
  VT_CHECK(rig.line.stats().origin_rejects == 3 && rig.wire.count == 0);
  // The class follows the kind: a cloud arm waits behind a Home Assistant command.
  VT_CHECK(rig.submit(LineKind::kCArm).ok() && rig.submit(LineKind::kMCmd).ok());
}

// S4 at the write: a frame of another owner that reaches the write while a mode is held is
// held back there, whatever the matrix said.
VT_TEST(s4_write_check_holds_back_another_owners_frame) {
  vt::LineRig &rig = fresh();
  uint8_t buf[64];
  vcore::LineRequest login = vt::line_request(LineKind::kGWr, buf, false);
  login.login = true;  // a login outside a granted mode
  (void) rig.submit_req(login);
  rig.run_for(1000);
  VT_CHECK(rig.wire.count == 0);
}


// S3 again at the write: a config write that waited behind the slot is not written once the
// panel has been armed in the meantime.
VT_TEST(s3_config_write_checked_again_at_the_write) {
  vt::LineRig &rig = fresh();
  (void) rig.submit(LineKind::kMPoll, true);  // holds the slot for 5 s
  rig.run_for(20);
  const auto wr = rig.submit(LineKind::kGWr);
  VT_CHECK(wr.ok());
  rig.run_for(1000);
  rig.decode(0x05);  // a keyfob armed the panel
  rig.run_for(6000);
  VT_CHECK(rig.config.when(LineNoteKind::kWritten, wr.value) < 0);
  VT_CHECK(rig.config.has(LineNoteKind::kDone, wr.value, Status::kRefused));
}

// One 0F per session for every holder: the master's download and the cloud write their own.
VT_TEST(ls10_one_exit_per_session_for_every_holder) {
  vt::LineRig &rig = fresh();
  (void) grant(rig, LineOwner::kMaster);
  rig.line.release_master_download(rig.now);  // its EXIT was its own frame
  rig.run_for(300);
  VT_CHECK(rig.wire.of_type(0x0F) == 0 && rig.line.column_active(vcore::LineColumn::kAfterGap, rig.now));
  rig.run_for(vcore::kSessionGapMs);
  rig.decode(0x00);
  (void) grant(rig, LineOwner::kCloud);
  rig.line.release_session(rig.now, true);  // the cloud's own 0F
  rig.run_for(300);
  VT_CHECK(rig.wire.of_type(0x0F) == 0);
}

// The seam: the scheduler hands the panel's frames to the master's decoder, the decoder writes
// the PanelState, and the scheduler's admit path reads it. An armed status refuses a config write.
VT_TEST(line_and_decoder_meet_at_the_panel_state) {
  vt::LineRig &rig = fresh();
  alignas(vcore::PanelDecoder) static unsigned char mem[sizeof(vcore::PanelDecoder)];
  static vcore::CaptureArena arena;
  vcore::PanelDecoder *dec = new (mem) vcore::PanelDecoder(rig.state, arena);
  struct Feed final : vcore::LineUser {
    vcore::PanelDecoder *dec = nullptr;
    const vcore::ms_t *now = nullptr;
    void on_line(const vcore::LineNote &n) override {
      if (n.kind == LineNoteKind::kFrame && n.status == Status::kOk)
        dec->on_panel_frame(n.frame, *now);
    }
  } feed;
  feed.dec = dec;
  feed.now = &rig.now;
  rig.line.set_user(LineOwner::kMaster, &feed);
  VT_CHECK(rig.submit(LineKind::kGWr).ok());
  static const uint8_t kArmed[] = {0x0D, 0xA5, 0x00, 0x04, 0x05, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43, 0x0D, 0x0A};
  rig.panel(kArmed, sizeof(kArmed));
  VT_CHECK(rig.state.status() == vcore::PartitionStatus::kArmedAway);
  VT_CHECK(rig.submit(LineKind::kGWr).status == Status::kRefused);
  rig.line.set_user(LineOwner::kMaster, &rig.master);
  dec->~PanelDecoder();
}

// ---------------------------------------------------------------------------- section 15: the review's sequences

// S-1: PowerLink lost while armed; the disarm 30 s into the restart wait is written at once and
// its reply acknowledged; with no command not one byte in the wait (LS-42).
VT_TEST(seq_s1_disarm_in_the_restart_wait_is_written) {
  vt::LineRig &rig = fresh();
  rig.decode(0x03);
  rig.line.set_restart_wait(true, rig.now);
  rig.panel_status();
  rig.run_for(30000);
  VT_CHECK(rig.wire.count == 0);
  const auto disarm = rig.submit(LineKind::kMCmd);
  VT_CHECK(disarm.ok());
  rig.run_for(200);
  VT_CHECK(rig.master.when(LineNoteKind::kWritten, disarm.value) >= 0);
  rig.panel_status();
  rig.run_for(300);
  VT_CHECK(rig.wire.of_type(0x02) == 1);
}

// S-2: a reset during an entry delay. Refused not_ready until the line is up; then accepted,
// deferred at most 3 s by the boot's EXIT and STOP.
VT_TEST(seq_s2_disarm_after_a_reset_waits_only_for_the_line) {
  vt::LineRig &rig = fresh();
  rig.line.set_line_up(false);
  rig.line.set_master_starting(true);
  VT_CHECK(rig.submit(LineKind::kMCmd).status == Status::kLinkDown);
  rig.decode(0x03);
  rig.line.set_line_up(true);  // a valid frame and a decoded state
  (void) rig.submit(LineKind::kMRst);  // the boot EXIT
  rig.run_for(20);
  const ms_t call = rig.now;
  const auto disarm = rig.submit(LineKind::kMCmd);
  VT_CHECK(disarm.ok());
  (void) rig.submit(LineKind::kMRst);  // STOP after it
  rig.run_for(4000);
  const long long at = rig.master.when(LineNoteKind::kWritten, disarm.value);
  VT_CHECK(at >= 0 && static_cast<ms_t>(at) <= call + 3000);
}

// S-3: flood silence refuses a disarm for the silence only; when it ends a command is written.
VT_TEST(seq_s3_flood_refusal_lasts_the_silence_only) {
  vt::LineRig &rig = fresh();
  for (int i = 0; i < 31 * 4 && !rig.line.flood_silent(); i++) {
    rig.panel_status();
    rig.run_for(250);
  }
  const ms_t start = rig.now;
  VT_CHECK(rig.submit(LineKind::kMCmd).status == Status::kBusy);
  rig.run(start + vcore::kFloodSilenceMaxMs + 100);
  VT_CHECK(!rig.line.flood_silent());
  rig.line.set_restart_wait(true, rig.now);  // the master restarts after an unsettled end
  const auto disarm = rig.submit(LineKind::kMCmd);
  rig.run_for(200);
  VT_CHECK(disarm.ok() && rig.master.when(LineNoteKind::kWritten, disarm.value) >= 0);
}

// S-4: an arm 1 s after a session while the panel stays in installer programming: written at
// the 10 s cap and no later (accepted, section 15).
VT_TEST(seq_s4_arm_after_a_session_goes_at_the_cap) {
  vt::LineRig &rig = fresh();
  (void) grant(rig, LineOwner::kConfig);
  rig.decode(0x08);
  rig.line.release_session(rig.now);
  const ms_t end = rig.now;
  rig.run_for(1000);
  const auto arm = rig.submit(LineKind::kMCmd);
  rig.run_for(12000);
  const long long at = rig.master.when(LineNoteKind::kWritten, arm.value);
  VT_CHECK(at >= static_cast<long long>(end + vcore::kPostSessionHoldMs) && at <= static_cast<long long>(end + vcore::kPostSessionHoldMs + 200));
}

// S-5: one login per stay, each after S3: a panel armed between two tries of a start gets no login.
VT_TEST(seq_s5_no_login_to_a_panel_armed_between_tries) {
  vt::LineRig &rig = fresh();
  (void) grant(rig, LineOwner::kMaster);
  VT_CHECK(rig.line.request_master_download(rig.now).status == Status::kBadArgument);
  rig.line.release_master_download(rig.now);  // the download stalled
  rig.decode(0x05);                           // a keyfob armed the panel
  rig.run_for(vcore::kSessionGapMs + 100);
  const auto again = rig.line.request_master_download(rig.now);
  rig.run_for(100);
  VT_CHECK(rig.master.has(LineNoteKind::kGrantFailed, again.value, Status::kRefused));
}

// S-6: a second cloud login inside the cloud's own session is dropped unacknowledged.
VT_TEST(seq_s6_second_cloud_login_is_dropped) {
  vt::LineRig &rig = fresh();
  (void) grant(rig, LineOwner::kCloud);
  const uint8_t tokens = rig.line.tokens();
  const auto second = rig.line.request_session(LineOwner::kCloud, vcore::LoginSpender::kCloud, rig.now);
  rig.run_for(50);
  VT_CHECK(rig.cloud.has(LineNoteKind::kGrantFailed, second.value, Status::kCancelled));
  VT_CHECK(rig.line.tokens() == tokens && rig.line.session_held());
}

// S-7: an ENROL falling due one second into a config session waits for the release and the hold.
VT_TEST(seq_s7_enrol_waits_out_a_config_session) {
  vt::LineRig &rig = fresh();
  rig.state.set_mode(vcore::MasterMode::kStandardPlus);
  (void) grant(rig, LineOwner::kConfig);
  rig.run_for(1000);
  const auto enrol = rig.submit(LineKind::kMEnr);
  rig.run_for(3000);
  VT_CHECK(rig.master.when(LineNoteKind::kWritten, enrol.value) < 0);
  rig.line.release_session(rig.now);
  const ms_t end = rig.now;
  rig.run_for(vcore::kInstallerLateMs);  // a reading sooner does not end the hold (ls_integ_an_early_...)
  rig.decode(0x00);
  rig.run_for(1000);
  VT_CHECK(rig.master.when(LineNoteKind::kWritten, enrol.value) > static_cast<long long>(end));
}

// S-8: the kick's EXIT starts the gap: a waiting config login comes no sooner than 10 s after it.
VT_TEST(seq_s8_kick_exit_starts_the_gap) {
  vt::LineRig &rig = fresh();
  rig.line.stamp_session_end(rig.now);  // the kick wrote EXIT
  const ms_t kick = rig.now;
  const auto s = rig.line.request_session(LineOwner::kConfig, vcore::LoginSpender::kUser, rig.now);
  VT_CHECK(rig.granted(LineOwner::kConfig, s.value, 14000));
  VT_CHECK(static_cast<ms_t>(rig.config.when(LineNoteKind::kGranted, s.value)) >= kick + 10000);  // T-E03
}

// S-9: a start whose downloads keep failing stops spending when the bucket is low, and spends
// at most one token per refill afterwards.
VT_TEST(seq_s9_failing_starts_cannot_empty_the_bucket_at_once) {
  vt::LineRig &rig = fresh();
  int logins = 0;
  for (int i = 0; i < 40; i++) {
    const auto t = rig.line.request_master_download(rig.now);
    if (!rig.granted(LineOwner::kMaster, t.value, 12000))
      break;
    logins++;
    rig.line.release_master_download(rig.now);
    rig.run_for(vcore::kSessionGapMs + 10);
    rig.decode(0x00);
  }
  if (!(rig.line.tokens() == 0 && logins <= static_cast<int>(vcore::kLoginBudgetCap) + 4))
    std::printf("     tokens %u logins %d\n", static_cast<unsigned>(rig.line.tokens()), logins);
  VT_CHECK(rig.line.tokens() == 0 && logins <= static_cast<int>(vcore::kLoginBudgetCap) + 4);
  const auto t = rig.line.request_master_download(rig.now);
  rig.run_for(vcore::kLoginRefillMs / 2);
  rig.decode(0x00);
  rig.run_for(100);
  VT_CHECK(rig.master.when(LineNoteKind::kGranted, t.value) < 0);  // no token: no login
}

// S-11: config session open, a capture starts, an arm arrives: the arm waits for the release
// and the hold; the image acknowledgement is written after the release.
VT_TEST(seq_s11_two_columns_at_once_the_most_restrictive_wins) {
  vt::LineRig &rig = fresh();
  (void) grant(rig, LineOwner::kConfig);
  rig.panel(kF4Header, sizeof(kF4Header));
  (void) rig.line.submit_image_ack(4, 0x0f, 1, 0, false, rig.now);
  const auto arm = rig.submit(LineKind::kMCmd);
  rig.run_for(2000);
  VT_CHECK(rig.master.when(LineNoteKind::kWritten, arm.value) < 0 && rig.wire.of_type(0xF4) == 0);
  rig.line.release_session(rig.now);
  rig.run_for(vcore::kInstallerLateMs);  // a reading sooner does not end the hold (ls_integ_an_early_...)
  rig.decode(0x00);
  rig.run_for(vcore::kImageAckStep2FallbackMs + 1000);  // the arm may wait for the image pair, 1.5 s at most
  if (!(rig.master.when(LineNoteKind::kWritten, arm.value) >= 0 && rig.wire.of_type(0xF4) >= 1))
    std::printf("     arm %lld f4 %zu queued %zu slot %d\n", rig.master.when(LineNoteKind::kWritten, arm.value), rig.wire.of_type(0xF4), rig.line.queued(), rig.line.slot_busy() ? 1 : 0);
  VT_CHECK(rig.master.when(LineNoteKind::kWritten, arm.value) >= 0 && rig.wire.of_type(0xF4) >= 1);
}

// S-14: an ask-me during a long capture is answered; only the periodic poll waits.
VT_TEST(seq_s14_ask_me_during_a_capture_is_answered) {
  vt::LineRig &rig = fresh();
  for (int i = 0; i < 20; i++) {
    rig.panel(kF4Header, sizeof(kF4Header));
    const auto urg = rig.submit(LineKind::kMUrg);
    rig.run_for(600);
    VT_CHECK(rig.master.when(LineNoteKind::kWritten, urg.value) >= 0);
  }
  const auto poll = rig.submit(LineKind::kMPoll);
  rig.run_for(1000);
  VT_CHECK(rig.master.when(LineNoteKind::kWritten, poll.value) < 0);
}

// p4_strict race (19 Dec 2026): the panel's answer to the holder is stamped with the newest
// time the scheduler has seen, and the next tick ran with an older reading (the cloud rig's
// stand-in master feeds panel bytes with a fresh clock reading, its loop ticks with the one
// it read at the top of the pass). `now - mode_last_activity_` wrapped
// below zero, the idle watchdog read it as hours of silence and took the cloud's session
// back 52 ms after the grant. A reading 1 ms behind must not end any held mode.
VT_TEST(ls_race_a_tick_behind_the_last_activity_does_not_release_the_mode) {
  const LineOwner holders[] = {LineOwner::kCloud, LineOwner::kConfig, LineOwner::kMaster};
  for (const LineOwner holder : holders) {
    vt::LineRig &rig = fresh();
    rig.decode(0x00);
    const uint16_t ticket = grant(rig, holder);
    const ms_t tick_at = rig.now;
    rig.now = tick_at + 1;
    rig.panel_ack();  // activity, stamped 1 ms after the tick's reading
    rig.line.tick(tick_at);
    const bool held = holder == LineOwner::kMaster ? rig.line.master_download_held() : rig.line.session_held();
    VT_CHECK(held);
    VT_CHECK(rig.log_of(holder).when(LineNoteKind::kReleased, ticket) < 0);
    VT_CHECK(rig.line.last_release().why == vcore::LineRelease::kNone);
  }
}

#endif  // !VCORE_OBSERVER && !VT_BAREMETAL
