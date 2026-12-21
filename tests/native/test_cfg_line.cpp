// The four changes Phase 5 made to the line scheduler (vc_line.*), each with the test that
// failed before it:
//   1. the holder's own session frames are not judged by S3 again inside the session: S3
//      was made at the grant, and inside the session the panel reads installer programming;
//   2. cancel() withdraws a mode ask that is not granted yet;
//   3. a session frame still queued when its session ends is never written (a login with no
//      session around it would open one that nobody holds);
//   4. request_state() asks the master for a state, at most once every kSettlePollMs.
#include <new>

#include "vt.h"
#include "vt_line_rig.h"

#if !VCORE_OBSERVER  // nothing is written in an observer build: gate_k01b covers it

using vcore::LineKind;
using vcore::LineNoteKind;
using vcore::LineOwner;
using vcore::ms_t;
using vcore::Status;

namespace {

vt::LineRig &fresh_rig() {
  alignas(vt::LineRig) static unsigned char storage[sizeof(vt::LineRig)];
  static vt::LineRig *rig = nullptr;
  if (rig != nullptr)
    rig->~LineRig();
  rig = new (storage) vt::LineRig();
  return *rig;
}

uint16_t config_grant(vt::LineRig &rig) {
  const auto t = rig.line.request_session(LineOwner::kConfig, vcore::LoginSpender::kUser, rig.now);
  VT_CHECK(t.ok() && rig.granted(LineOwner::kConfig, t.value));
  return t.ok() ? t.value : 0;
}

vcore::LineRequest session_frame(LineKind kind, const uint8_t *frame, size_t len, bool login) {
  vcore::LineRequest r;
  r.owner = LineOwner::kConfig;
  r.origin = vcore::LineOrigin::kInternal;
  r.kind = kind;
  r.frame = vcore::ByteView(frame, len);
  r.session = true;
  r.login = login;
  return r;
}

const uint8_t kLoginFrame[] = {0x0D, 0x09, 0xF6, 0x0A};
const uint8_t kReadFrame[] = {0x0D, 0x3E, 0x84, 0x01, 0x01, 0x00, 0xB0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0B, 0x0A};

}  // namespace

VT_TEST(ls_p5_session_command_is_not_judged_by_s3_inside_its_session) {
  vt::LineRig &rig = fresh_rig();
  (void) config_grant(rig);
  VT_CHECK(rig.line.submit(session_frame(LineKind::kGRd, kLoginFrame, sizeof(kLoginFrame), true), rig.now).ok());
  rig.run_for(300);
  // The panel reads installer programming once the login is in, and the state ages.
  rig.auto_state = false;
  rig.decode(0x08);
  rig.run_for(vcore::kStateFreshMs + 200);
  const size_t before = rig.wire.of_type(0x3E);
  const auto command = rig.line.submit(session_frame(LineKind::kGRd, kReadFrame, sizeof(kReadFrame), false), rig.now);
  VT_CHECK(command.ok());
  rig.run_for(300);
  VT_CHECK(rig.wire.of_type(0x3E) == before + 1);
  // Outside a session the same request is still judged: a write with a stale state is refused.
  rig.line.release_session(rig.now);
  rig.run_for(vcore::kInstallerSettleMaxMs + 500);
  uint8_t buf[vcore::kLineFrameMax];
  VT_CHECK(rig.submit_req(vt::line_request(LineKind::kGWr, buf, true)).status == Status::kRefused);
}

VT_TEST(ls_p5_cancel_withdraws_a_pending_ask) {
  vt::LineRig &rig = fresh_rig();
  (void) config_grant(rig);
  rig.line.release_session(rig.now);
  rig.run_for(500);
  const uint8_t tokens = rig.line.tokens();
  const size_t exits = rig.wire.of_type(0x0F);
  const auto ask = rig.line.request_session(LineOwner::kConfig, vcore::LoginSpender::kUser, rig.now);
  VT_CHECK(ask.ok());
  rig.run_for(1000);  // inside the gap: not granted yet
  rig.line.cancel(ask.value, rig.now);
  rig.run_for(vcore::kSessionGapMs + vcore::kSessionGrantWaitMs);
  VT_CHECK(rig.config.when(LineNoteKind::kGranted, ask.value) < 0);
  VT_CHECK(!rig.line.session_held() && rig.line.tokens() >= tokens && rig.wire.of_type(0x0F) == exits);
}

VT_TEST(ls_p5_session_frame_is_never_written_after_its_session) {
  vt::LineRig &rig = fresh_rig();
  (void) config_grant(rig);
  const size_t logins = rig.wire.of_type(0x09);
  const auto login = rig.line.submit(session_frame(LineKind::kGRd, kLoginFrame, sizeof(kLoginFrame), true), rig.now);
  VT_CHECK(login.ok());
  rig.line.release_session(rig.now, true);  // the holder went before its login left
  rig.run_for(vcore::kSessionGapMs + 1000);
  VT_CHECK(rig.wire.of_type(0x09) == logins);
  VT_CHECK(rig.config.has(LineNoteKind::kDone, login.value, Status::kCancelled));
  VT_CHECK(rig.line.queued() == 0);
}

// Integration fix: the drop above must never take an EXIT. The master queues the EXIT that
// ends its download just before it releases its session (3b), and the cloud's cycle ends the
// same way. An EXIT left unwritten leaves the panel in its download mode (boot-recovery.md
// B5): it is written after the release, once (ls_p5_session_frame_is_never_written_after_its_session
// keeps the login dropped).
VT_TEST(ls_integ_a_queued_exit_is_written_after_its_session) {
  vt::LineRig &rig = fresh_rig();
  (void) config_grant(rig);
  const uint8_t kExitFrame[] = {0x0D, 0x0F, 0xF0, 0x0A};
  const size_t exits = rig.wire.of_type(0x0F);
  const auto exit = rig.line.submit(session_frame(LineKind::kGRd, kExitFrame, sizeof(kExitFrame), false), rig.now);
  VT_CHECK(exit.ok());
  rig.line.release_session(rig.now, true);  // the holder says its EXIT is on its way
  rig.run_for(vcore::kSessionGapMs + 1000);
  VT_CHECK(rig.wire.of_type(0x0F) == exits + 1);
  VT_CHECK(!rig.config.has(LineNoteKind::kDone, exit.value, Status::kCancelled));
  VT_CHECK(rig.line.queued() == 0);
}

// Integration (CL-04, MG-18): the end of a session, and a write, tell the cloud's download
// cache that the panel may have changed. A read does not.
VT_TEST(ls_integ_panel_changes_after_a_session_and_a_write) {
  vt::LineRig &rig = fresh_rig();
  const uint32_t at_start = rig.line.panel_changes();
  VT_CHECK(rig.submit(LineKind::kGWr).ok());
  rig.run_for(6000);
  VT_CHECK(rig.line.panel_changes() == at_start + 1);
  VT_CHECK(rig.submit(LineKind::kGRd).ok());
  rig.run_for(6000);
  VT_CHECK(rig.line.panel_changes() == at_start + 1);
  (void) config_grant(rig);
  rig.line.release_session(rig.now);
  VT_CHECK(rig.line.panel_changes() == at_start + 2);
}

VT_TEST(ls_p5_request_state_asks_the_master_once_per_period) {
  vt::LineRig &rig = fresh_rig();
  const size_t before = rig.master.count_kind(LineNoteKind::kSettlePoll);
  rig.line.request_state(rig.now);
  rig.line.request_state(rig.now);
  VT_CHECK(rig.master.count_kind(LineNoteKind::kSettlePoll) == before + 1);
  rig.run_for(vcore::kSettlePollMs + 10);
  rig.line.request_state(rig.now);
  VT_CHECK(rig.master.count_kind(LineNoteKind::kSettlePoll) == before + 2);
}

#endif  // !VCORE_OBSERVER
