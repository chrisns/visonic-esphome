// The config engine (vc_cfg_engine.h) on virtual time: the scenarios built from the
// reference's tests/panel_config/test_engine.py and test_manager.py (the CE set of
// docs/design/arbiter-manager-triage.md section 10, numbered here), and the config gates of
// docs/design/safety-gates.md. Each scenario names the reference tests it comes from by
// their triage ids (eng-NN, mgr-NN, prod-NN). the Phase 5 report maps every
// SCENARIO row of docs/design/test-triage.md to one of these or says why there is none.
#include <cstring>
#include <new>

#include "vc_panel_msg.h"
#include "vt_cfg_rig.h"
#include "vt_line_rig.h"

using vcore::CfgCode;
using vcore::CfgOutcome;

#if VCORE_OBSERVER
// Gate G-K01b: an observer build has no config path. The engine refuses every operation and
// nothing can be written (the transmit function does not exist in this build).
VT_TEST(gate_k01b_observer_build_has_no_config_path) {
  vt::CfgRig rig;
  VT_CHECK(rig.engine->start(vt::cfg_get("EE_KP_BEEPS_VOL_LEVEL"), vcore::Completion{}).status == vcore::Status::kRefused);
  VT_CHECK(rig.engine->start(vt::cfg_set("EE_KP_BEEPS_VOL_LEVEL", "1"), vcore::Completion{}).status == vcore::Status::kRefused);
  rig.run_for(1000);
  VT_CHECK(rig.sent_count == 0 && rig.panel.frames_from_master == 0);
}
#else
using vcore::ms_t;
using vcore::Status;
using vt::Asked;
using vt::CfgRig;

namespace {

constexpr const char *kByIndex = "EE_KP_BEEPS_VOL_LEVEL";  // B0 index, scalar
constexpr const char *kByTable = "EE_ZONE_CHIME+0";        // B0 table, element 0
constexpr const char *kByMemory = "EE_MIC_AGC_ENABLE";     // no proven index: sessions
constexpr const char *kBits = "EE_FLAGS8_BYPASS_MODE";     // two bits of a shared byte, no index

const CfgOutcome &out(CfgRig &rig) { return rig.engine->outcome(); }
CfgCode code(CfgRig &rig) { return rig.engine->outcome().code; }

// Run an operation to its end.
CfgCode run(CfgRig &rig, const vcore::CfgRequest &request) {
  const vcore::Started s = rig.start(request);
  if (!s.ok())
    return code(rig);
  VT_CHECK(rig.run_until_done());
  return code(rig);
}

// What must hold after every scenario (G-K05, G-K08, S4, the rig at rest).
void at_rest(CfgRig &rig) {
  rig.run_for(12000, 20);
  VT_CHECK(!rig.engine->running());
  VT_CHECK(!rig.line.session_held());
  VT_CHECK(rig.line.queued() == 0);
  VT_CHECK(!rig.panel.asked_code_index && !rig.panel.read_code_address);  // G-K05
  VT_CHECK(rig.panel.violations == 0);
  VT_CHECK(rig.sent_of(0x09) == rig.sent_of(0x0F));  // G-K08: one logout per login
  VT_CHECK(!rig.panel.in_session);
  VT_CHECK(vcore::FramePool::stats().in_use == 0);
  VT_CHECK(rig.engine->stats().sessions == rig.sent_of(0x09));
}

uint64_t known(CfgRig &rig, const char *key) {
  const vcore::Result<vcore::MapSetting> s = rig.options.map.by_key(key);
  uint64_t v = 0xFFFFFFFF;
  if (!s.ok() || !rig.engine->known_value(s.value.id, &v))
    return 0xFFFFFFFF;
  return v;
}

// When the scheduler wrote a frame of this type (and, for B0, this f1), the n-th time (from 0). -1: never.
long long sent_at(CfgRig &rig, uint8_t type, uint8_t sub, size_t nth) {
  for (size_t i = 0; i < rig.sent_count && i < CfgRig::kWritten; i++) {
    if (rig.sent[i].type == type && (type != 0xB0 || rig.sent[i].sub == sub) && nth-- == 0)
      return static_cast<long long>(rig.sent[i].at);
  }
  return -1;
}

void rebuild(CfgRig &rig) {
  rig.engine->~CfgEngine();
  rig.engine = new (rig.engine_storage) vcore::CfgEngine(rig.exec, rig.ops, rig.line, rig.state, rig.options);
  rig.engine->attach();
}

}  // namespace

// ---------------------------------------------------------------------------- identify, get, set

// eng-01, eng-03, eng-05, prod-12, MG-41: the panel type comes from the build and is checked
// once by index 0x24, without a session.
VT_TEST(ce01_identify_by_index_once_and_get_needs_no_session) {
  CfgRig rig;
  rig.panel.poke(rig.panel.addr_of(kByIndex), 0x02);
  VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kOk);
  VT_CHECK(known(rig, kByIndex) == 2);
  VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kOk);
  VT_CHECK(rig.panel.count(Asked::kIndexRead) == 3);  // 0x24 once, the setting twice
  VT_CHECK(rig.panel.count(Asked::kLogin) == 0);
  at_rest(rig);
}

// eng-02: no map fits the panel that answers.
VT_TEST(ce02_identify_unknown_panel) {
  CfgRig rig;
  rig.panel.identity[1] = 0x07;  // another panel type
  VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kNoMap);
  VT_CHECK(rig.panel.count(Asked::kLogin) == 0);
  at_rest(rig);
}

// eng-06, prod-02, prod-14: a read with no index is one session with one command, then the
// logout. The command leaves 200 ms after the 3C, so the panel keeps it (T-E04).
VT_TEST(ce03_read_is_one_session_with_one_command) {
  CfgRig rig;
  rig.panel.poke(rig.panel.addr_of(kByMemory), 0x01);
  VT_CHECK(run(rig, vt::cfg_get(kByMemory)) == CfgCode::kOk);
  VT_CHECK(known(rig, kByMemory) == 1);
  VT_CHECK(rig.panel.count(Asked::kLogin) == 1 && rig.panel.count(Asked::kRead) == 1);
  rig.run_for(500);
  VT_CHECK(rig.sent_of(0x3E) == 1 && rig.sent_of(0x0F) == 1);
  VT_CHECK(rig.panel.count(Asked::kDropped) == 0);
  at_rest(rig);
}

// eng-24, prod-13: index read and write need no session; the write is read back.
VT_TEST(ce04_index_read_and_write_need_no_session) {
  CfgRig rig;
  const uint16_t addr = rig.panel.addr_of(kByIndex);
  rig.panel.poke(addr, 0x01);
  VT_CHECK(run(rig, vt::cfg_set(kByIndex, "3")) == CfgCode::kOk);
  VT_CHECK(rig.panel.mem[addr] == 3);
  VT_CHECK(out(rig).old_value == 1 && out(rig).new_value == 3 && out(rig).changed && out(rig).verified && out(rig).by_index);
  VT_CHECK(rig.panel.count(Asked::kIndexWrite) == 1 && rig.panel.count(Asked::kLogin) == 0);
  VT_CHECK(known(rig, kByIndex) == 3);
  at_rest(rig);
}

// eng-25, eng-35: a table element is read and written by B0 table, no login.
VT_TEST(ce05_set_zone_chime_by_table_performs_no_login) {
  CfgRig rig;
  const uint16_t addr = rig.panel.addr_of(kByTable);
  VT_CHECK(run(rig, vt::cfg_set(kByTable, "2")) == CfgCode::kOk);
  VT_CHECK(rig.panel.mem[addr] == 2 && rig.panel.count(Asked::kTableWrite) == 1);
  VT_CHECK(rig.panel.count(Asked::kLogin) == 0);
  at_rest(rig);
}

// eng-10, eng-36, eng-72: a raw write is read-modify-write in sessions: the read, the write
// with the session ACK, the read-back. Only the setting's own bits change.
VT_TEST(ce06_raw_write_is_read_modify_write_in_sessions) {
  CfgRig rig;
  const uint16_t addr = rig.panel.addr_of(kBits);
  rig.panel.poke(addr, 0xF0);
  VT_CHECK(run(rig, vt::cfg_set(kBits, "1")) == CfgCode::kOk);
  VT_CHECK(out(rig).verified && !out(rig).by_index);
  VT_CHECK(rig.panel.count(Asked::kLogin) == 3 && rig.panel.count(Asked::kWrite) == 1);
  VT_CHECK(rig.panel.mem[addr] != 0xF0);
  at_rest(rig);
}

// eng-12, eng-28, eng-38, gate G-K06: a write the panel does not keep is reported, never hidden.
VT_TEST(gate_k06_write_is_verified) {
  CfgRig rig;
  rig.panel.stuck_addr = rig.panel.addr_of(kByMemory);
  VT_CHECK(run(rig, vt::cfg_set(kByMemory, "1")) == CfgCode::kVerifyFailed);
  VT_CHECK(rig.panel.count(Asked::kWrite) == 1);  // eng-72: the write is not sent again
  at_rest(rig);
  CfgRig b0;
  b0.panel.stuck_addr = b0.panel.addr_of(kByIndex);
  VT_CHECK(run(b0, vt::cfg_set(kByIndex, "2")) == CfgCode::kVerifyFailed);
  VT_CHECK(b0.panel.count(Asked::kIndexWrite) == vcore::kEngineMaxAttempts);  // sent again on a mismatch
  at_rest(b0);
}

// eng-13, eng-16, prod-21: a session that the panel ended after the login is a failed
// attempt; the next attempt gets through.
VT_TEST(ce07_a_stolen_session_is_retried) {
  CfgRig rig;
  rig.panel.end_session_after_login = 1;
  VT_CHECK(run(rig, vt::cfg_get(kByMemory)) == CfgCode::kOk);
  VT_CHECK(rig.panel.count(Asked::kLogin) == 2 && rig.panel.count(Asked::kIgnored) == 1);
  VT_CHECK(rig.engine->stats().retries >= 1);
  at_rest(rig);
}

// eng-14, eng-15: lost login replies are retried after the backoff; four failed attempts end
// as busy.
VT_TEST(ce08_dropped_logins_are_retried_then_busy) {
  CfgRig rig;
  rig.panel.drop_login_replies = 1;
  VT_CHECK(run(rig, vt::cfg_get(kByMemory)) == CfgCode::kOk);
  VT_CHECK(rig.panel.count(Asked::kLogin) == 2);
  at_rest(rig);
  CfgRig all;
  all.panel.drop_login_replies = 4;
  VT_CHECK(run(all, vt::cfg_get(kByMemory)) == CfgCode::kBusy);
  VT_CHECK(all.panel.count(Asked::kLogin) == 4);
  at_rest(all);
}

// eng-17, eng-26: busy answers and lost B0 replies are retried.
VT_TEST(ce09_busy_and_lost_replies_are_retried) {
  CfgRig rig;
  rig.panel.busy_replies = 1;
  VT_CHECK(run(rig, vt::cfg_get(kByMemory)) == CfgCode::kOk);
  at_rest(rig);
  CfgRig b0;
  b0.panel.drop_b0_replies = 1;  // the identity read
  b0.panel.busy_replies = 1;     // then the setting
  VT_CHECK(run(b0, vt::cfg_get(kByIndex)) == CfgCode::kOk);
  VT_CHECK(b0.panel.count(Asked::kLogin) == 0);
  at_rest(b0);
}

// eng-18, prod-20: frames meant for other masters, around every reply, change nothing.
VT_TEST(ce10_noise_around_every_reply_changes_nothing) {
  CfgRig rig;
  rig.panel.noise = true;
  rig.panel.poke(rig.panel.addr_of(kByMemory), 0x01);
  VT_CHECK(run(rig, vt::cfg_get(kByMemory)) == CfgCode::kOk);
  VT_CHECK(known(rig, kByMemory) == 1);
  VT_CHECK(run(rig, vt::cfg_set(kByIndex, "2")) == CfgCode::kOk);
  at_rest(rig);
}

// eng-27: a B0 write whose ACK is lost is sent again; the read-back decides.
VT_TEST(ce11_b0_write_is_sent_again_when_the_ack_is_lost) {
  CfgRig rig;
  VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kOk);
  rig.panel.drop_b0_replies = 2;  // the current-value read and the first write
  VT_CHECK(run(rig, vt::cfg_set(kByIndex, "2")) == CfgCode::kOk);
  VT_CHECK(rig.panel.mem[rig.panel.addr_of(kByIndex)] == 2);
  at_rest(rig);
}

// eng-34: a B0 read that keeps failing falls back to the raw path in a session.
VT_TEST(ce12_b0_read_falls_back_to_a_session) {
  CfgRig rig;
  VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kOk);
  rig.panel.poke(rig.panel.addr_of(kByIndex), 0x03);
  rig.panel.drop_b0_replies = vcore::kEngineMaxAttempts;
  VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kOk);
  VT_CHECK(known(rig, kByIndex) == 3 && rig.panel.count(Asked::kLogin) == 1);
  at_rest(rig);
}

// eng-08, eng-29: only our own address, table and range count. The noise knob sends
// frames for other masters around every reply.
VT_TEST(ce13_replies_for_others_are_not_ours) {
  CfgRig rig;
  rig.panel.noise = true;
  VT_CHECK(run(rig, vt::cfg_refresh("core")) == CfgCode::kOk);
  VT_CHECK(rig.panel.count(Asked::kTableRead) == 3);
  // A range of the table, with the whole table and another table's range around it.
  VT_CHECK(run(rig, vt::cfg_refresh("zone:3")) == CfgCode::kOk);
  VT_CHECK(run(rig, vt::cfg_set(kByTable, "1")) == CfgCode::kOk);
  // Nothing meant for another master was taken: no known value is the noise byte.
  int checked = 0;
  for (uint16_t id = 0; id < rig.options.map.size(); id++) {
    uint64_t v = 0;
    if (rig.engine->known_value(id, &v)) {
      VT_CHECK(v != 0xEE);
      checked++;
    }
  }
  VT_CHECK(checked > 64);
  at_rest(rig);
}

// ---------------------------------------------------------------------------- refusals before any frame

// eng-09, eng-11, eng-30, eng-31, eng-37, mgr-20, gate G-K02: a secret is never read,
// written or returned. Nothing reaches the panel.
VT_TEST(gate_k02_sensitive_setting_refused_every_way) {
  CfgRig rig;
  const char *secrets[] = {"PP_DOWNLOAD_CODE", "PP_MASTER_INSTALLER_CODE", "PP_USER_CODE_43", "EE_AREA_CODE"};
  for (const char *key : secrets) {
    VT_CHECK(!rig.start(vt::cfg_get(key)).ok() && code(rig) == CfgCode::kSensitive);
    VT_CHECK(!rig.start(vt::cfg_set(key, "1")).ok() && code(rig) == CfgCode::kSensitive);
  }
  VT_CHECK(rig.sent_count == 0);
  // Nor by a listing: the refresh of the panel scope never reads a byte the gate calls secret.
  VT_CHECK(run(rig, vt::cfg_refresh("panel")) == CfgCode::kOk);
  for (size_t i = 0; i < rig.panel.log_count && i < vt::CfgPanel::kLog; i++) {
    const vt::CfgPanel::Entry &e = rig.panel.log[i];
    if (e.what == Asked::kRead)
      VT_CHECK(!rig.options.map.is_secret_address(e.a, e.b));  // G-K03 on the wire
    if (e.what == Asked::kIndexRead || e.what == Asked::kTableRead)
      VT_CHECK(!rig.options.map.is_secret_index(e.a));
  }
  at_rest(rig);
}

// eng-37, gate G-K15: device record fields change only by enrol and remove. mgr-42, gate
// G-K04: a multi-byte value is never written.
VT_TEST(gate_k15_record_fields_are_read_only) {
  CfgRig rig;
  const char *fields[] = {"EE_ZONE_RFID+0", "EE_ZONE_ENROLLED+400", "EE_ZONE_SUBTYPE+330", "EE_KEYFOB_RFID+140"};
  for (const char *key : fields)
    VT_CHECK(!rig.start(vt::cfg_set(key, "1")).ok() && code(rig) == CfgCode::kReadOnly);
  VT_CHECK(rig.sent_count == 0);
}

VT_TEST(gate_k04_multibyte_write_refused) {
  CfgRig rig;
  const vcore::PanelMap &map = rig.options.map;
  int checked = 0;
  for (uint16_t id = 0; id < map.size() && checked < 3; id++) {
    const vcore::Result<vcore::MapSetting> s = map.by_id(id);
    if (!s.ok() || vcore::map_is_secret(s.value) || s.value.nbytes() < 2 || s.value.record_field())
      continue;
    char key[96];
    vcore::map_key_text(s.value, key, sizeof(key));
    if (std::strlen(key) >= sizeof(vcore::CfgRequest{}.key))
      continue;
    VT_CHECK(!rig.start(vt::cfg_set(key, "1")).ok() && code(rig) == CfgCode::kReadOnly);
    checked++;
  }
  VT_CHECK(checked == 3 && rig.sent_count == 0);
}

// eng-37, mgr-10, gate G-K17: a value the map does not allow is refused before any frame.
VT_TEST(gate_k17_bad_value_refused_before_any_frame) {
  CfgRig rig;
  VT_CHECK(!rig.start(vt::cfg_set(kByIndex, "9")).ok() && code(rig) == CfgCode::kInvalid);
  VT_CHECK(!rig.start(vt::cfg_set(kByIndex, "loudest")).ok() && code(rig) == CfgCode::kInvalid);
  VT_CHECK(!rig.start(vt::cfg_set(kByIndex, "")).ok() && code(rig) == CfgCode::kInvalid);
  VT_CHECK(!rig.start(vt::cfg_set("NO_SUCH_KEY", "1")).ok() && code(rig) == CfgCode::kUnknownKey);
  VT_CHECK(rig.sent_count == 0);
#if VISONIC_MAP_HAS_TEXT
  // mgr-10: an option is also given by its text.
  VT_CHECK(run(rig, vt::cfg_set(kByIndex, "MID")) == CfgCode::kOk);
  VT_CHECK(rig.panel.mem[rig.panel.addr_of(kByIndex)] == 2);
#endif
}

// mgr-50, gates G-N21 and G-N22: with its flag off a write, an enrol, a remove is refused.
VT_TEST(gate_n21_config_write_needs_its_flag) {
  CfgRig rig;
  rig.options.allow_write = false;
  rebuild(rig);
  VT_CHECK(!rig.start(vt::cfg_set(kByIndex, "1")).ok() && code(rig) == CfgCode::kGateOff);
  VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kOk);  // reads stay
  VT_CHECK(run(rig, vt::cfg_enrol(5, "104-6329")) == CfgCode::kOk);  // enrol has its own flag
  VT_CHECK(rig.panel.count(Asked::kIndexWrite) == 0);
  at_rest(rig);
}

VT_TEST(gate_n22_enrol_and_remove_need_their_flag) {
  CfgRig rig;
  rig.options.allow_enrol = false;
  rebuild(rig);
  VT_CHECK(!rig.start(vt::cfg_enrol(5, "104-6329")).ok() && code(rig) == CfgCode::kGateOff);
  VT_CHECK(!rig.start(vt::cfg_remove("zone", 5)).ok() && code(rig) == CfgCode::kGateOff);
  VT_CHECK(rig.sent_count == 0);
  VT_CHECK(run(rig, vt::cfg_set(kByIndex, "1")) == CfgCode::kOk);  // writes have their own flag
  VT_CHECK(rig.panel.count(Asked::kEnrol) == 0 && rig.panel.count(Asked::kDelete) == 0);
  at_rest(rig);
}

// ---------------------------------------------------------------------------- S3: check_safe_to_configure

// mgr-15, gate G-K01g, and "config write refused while armed": no login and no B0 write
// leaves while the decoded state is armed. A read by index may (G-K01h).
VT_TEST(gate_k01g_write_refused_unless_disarmed) {
  const uint8_t armed_states[] = {0x04, 0x05};
  for (uint8_t armed : armed_states) {
    CfgRig rig;
    VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kOk);  // identified while disarmed
    rig.raw_status = armed;
    rig.decode(armed);
    rig.panel.armed = true;
    const size_t before = rig.sent_count;
    VT_CHECK(run(rig, vt::cfg_set(kByIndex, "2")) == CfgCode::kNotDisarmed);
    VT_CHECK(run(rig, vt::cfg_set(kByMemory, "1")) == CfgCode::kNotDisarmed);
    VT_CHECK(run(rig, vt::cfg_refresh("core")) == CfgCode::kNotDisarmed);
    VT_CHECK(run(rig, vt::cfg_enrol(9, "104-6329")) == CfgCode::kNotDisarmed);
    VT_CHECK(run(rig, vt::cfg_remove("zone", 9)) == CfgCode::kNotDisarmed);
    VT_CHECK(rig.sent_count == before);  // not one frame: no 09, no B0 00
    // A read may run while armed, by index only: a session never does.
    VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kOk);
    VT_CHECK(run(rig, vt::cfg_get(kByMemory)) == CfgCode::kNotDisarmed);
    VT_CHECK(rig.sent_of(0x09) == 0 && rig.panel.count(Asked::kLogin) == 0 && rig.panel.violations == 0);
    at_rest(rig);
  }
}

// mgr-16, mgr-23, gate G-K01j: an unknown state refuses.
VT_TEST(gate_k01j_unknown_state_refuses) {
  vcore::PanelState s;
  s.set_up(true);
  s.set_mode(vcore::MasterMode::kPowerlink);
  VT_CHECK(vcore::cfg_check_safe(s, false, 1000) == CfgCode::kNotReady);  // no state decoded
  (void) s.update_partition(0x30, 0x01, 1000);  // a status byte no table row has
  s.stamp_state(1000);
  VT_CHECK(vcore::cfg_check_safe(s, false, 1000) == CfgCode::kNotDisarmed);
  CfgRig rig;
  VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kOk);
  rig.answer_polls = false;  // the master stops answering: the state grows old
  rig.run_for(vcore::kStateStaleMs + 1000);
  const size_t sent = rig.sent_count;
  VT_CHECK(run(rig, vt::cfg_set(kByIndex, "2")) == CfgCode::kNotReady);
  VT_CHECK(rig.sent_count == sent);  // G-N05: polled, then refused, nothing sent
}

// mgr-24, gate G-K01c: no link, or a master that is not in a running mode: not_ready.
VT_TEST(gate_k01c_refused_when_master_not_running) {
  vcore::PanelState s;
  VT_CHECK(vcore::cfg_check_safe(s, false, 1000) == CfgCode::kNotReady);  // not up
  s.set_up(true);
  s.set_mode(vcore::MasterMode::kStarting);
  (void) s.update_partition(0x00, 0x01, 1000);
  s.stamp_state(1000);
  VT_CHECK(vcore::cfg_check_safe(s, true, 1000) == CfgCode::kNotReady);  // G-K01c
  CfgRig rig;
  rig.state.set_mode(vcore::MasterMode::kStarting);
  VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kNotReady && rig.sent_count == 0);
}

// mgr-21, mgr-22, gates G-K01e and G-K01d: only Powerlink and Standard Plus.
VT_TEST(gate_k01e_refused_outside_powerlink_and_standard_plus) {
  vcore::PanelState s;
  s.set_up(true);
  (void) s.update_partition(0x00, 0x01, 1000);
  s.stamp_state(1000);
  s.set_mode(vcore::MasterMode::kStandard);
  VT_CHECK(vcore::cfg_check_safe(s, true, 1000) == CfgCode::kNotReady);
  s.set_mode(vcore::MasterMode::kDownload);
  VT_CHECK(vcore::cfg_check_safe(s, true, 1000) == CfgCode::kBusy);
  s.set_mode(vcore::MasterMode::kStandardPlus);
  VT_CHECK(vcore::cfg_check_safe(s, true, 1000) == CfgCode::kOk);
  CfgRig rig;
  rig.state.set_mode(vcore::MasterMode::kStandardPlus);
  VT_CHECK(run(rig, vt::cfg_set(kByIndex, "1")) == CfgCode::kOk);
  at_rest(rig);
}

// Gates G-K01f and G-K01h: reads too are refused in alarm, and in a delay, test or installer.
VT_TEST(gate_k01h_read_refused_in_delay_test_installer) {
  const uint8_t states[] = {0x01, 0x02, 0x03, 0x06, 0x08};  // exit delays, entry delay, user test, installer
  for (uint8_t st : states) {
    vcore::PanelState s;
    s.set_up(true);
    s.set_mode(vcore::MasterMode::kPowerlink);
    (void) s.update_partition(st, 0x01, 1000);
    s.stamp_state(1000);
    VT_CHECK(vcore::cfg_check_safe(s, false, 1000) == CfgCode::kNotDisarmed);
  }
  CfgRig rig;
  VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kOk);
  rig.raw_status = 0x03;
  rig.decode(0x03);  // entry delay
  const size_t sent = rig.sent_count;
  VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kNotDisarmed && rig.sent_count == sent);
}

VT_TEST(gate_k01f_refused_in_alarm) {
  vcore::PanelState alarm;
  alarm.set_up(true);
  alarm.set_mode(vcore::MasterMode::kPowerlink);
  (void) alarm.update_partition(0x04, 0x01, 1000);
  alarm.stamp_state(1000);
  VT_CHECK(vcore::cfg_check_safe(alarm, false, 1000) == CfgCode::kOk);  // armed: a read may run
  alarm.partition_rw().alarm = vcore::AlarmType::kPanic;
  VT_CHECK(vcore::cfg_check_safe(alarm, false, 1000) == CfgCode::kNotDisarmed);
  CfgRig rig;
  VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kOk);
  rig.state.partition_rw().siren = true;  // sounding: reads are refused too
  const size_t sent = rig.sent_count;
  VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kNotDisarmed && rig.sent_count == sent);
}

// Gate G-K01d: while the master downloads, nothing: busy.
VT_TEST(gate_k01d_refused_during_master_download) {
  CfgRig rig;
  VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kOk);
  rig.state.set_mode(vcore::MasterMode::kDownload);
  const size_t sent = rig.sent_count;
  VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kBusy);
  VT_CHECK(run(rig, vt::cfg_set(kByMemory, "1")) == CfgCode::kBusy);
  VT_CHECK(rig.sent_count == sent);
}

// Gate G-K01i: while a capture streams, no config request is written.
VT_TEST(gate_k01i_refused_during_image_stream) {
  CfgRig rig;
  VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kOk);
  static const uint8_t kF4Header[] = {0x0d, 0xf4, 0x03, 0x00, 0x00, 0x15, 0x00, 0x04, 0x0f, 0x01, 0x00, 0x00, 0x00, 0x00, 0xa4,
                                      0x01, 0xff, 0xcd, 0x24, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x88, 0x0a};
  rig.line.on_bytes(vcore::ByteView(kF4Header, sizeof(kF4Header)), rig.now);
  VT_CHECK(rig.line.image_stream(rig.now));
  const size_t b0 = rig.sent_of(0xB0), logins = rig.sent_of(0x09);
  VT_CHECK(rig.start(vt::cfg_get(kByIndex)).ok());
  rig.run_for(vcore::kImageStreamHoldMs - 1000);
  VT_CHECK(rig.sent_of(0xB0) == b0 && rig.sent_of(0x09) == logins);
  VT_CHECK(rig.run_until_done());  // after the stream, it may go
}

// eng-19, eng-23, gate G-K13: access denied ends the operation at once. One login, no retry.
VT_TEST(gate_k13_denied_is_final) {
  CfgRig rig;
  VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kOk);
  rig.panel.armed = true;  // the panel refuses, though the decoded state says disarmed
  VT_CHECK(run(rig, vt::cfg_get(kByMemory)) == CfgCode::kDenied);
  VT_CHECK(rig.panel.count(Asked::kLogin) == 1 && rig.engine->stats().retries == 0);
  at_rest(rig);
  CfgRig wrong;
  wrong.panel.dc[1] = 0x79;  // the panel holds another download code
  VT_CHECK(run(wrong, vt::cfg_set(kByIndex, "1")) == CfgCode::kDenied);
  VT_CHECK(wrong.panel.count(Asked::kDenied) == 1);
  at_rest(wrong);
}

// Gate G-K14: a 3C marked not ready is followed by no command; the attempt is retried.
VT_TEST(gate_k14_no_command_after_not_ready) {
  CfgRig rig;
  rig.panel.busy_after_session_ms = 13000;  // installer programming outlasts the 10 s gap
  VT_CHECK(run(rig, vt::cfg_get(kByMemory)) == CfgCode::kOk);
  VT_CHECK(run(rig, vt::cfg_get(kByMemory)) == CfgCode::kOk);
  VT_CHECK(rig.panel.count(Asked::kIgnored) == 0);  // no command reached a not-ready session
  VT_CHECK(rig.sent_of(0x3E) == 2);
  at_rest(rig);
}

// mgr-11 to mgr-14, eng-70, gate G-K10, S5: after our session the next attempt waits out the
// gap, and an installer reading inside the settle time is a retryable busy.
VT_TEST(ce14_settle_runs_before_the_next_attempt_after_the_gap) {
  CfgRig rig;
  VT_CHECK(run(rig, vt::cfg_get(kByMemory)) == CfgCode::kOk);
  rig.raw_status = 0x08;
  rig.decode(0x08);  // the panel reads installer programming after our session
  VT_CHECK(rig.start(vt::cfg_get(kByIndex)).ok());
  rig.run_for(14000);
  VT_CHECK(rig.engine->running());  // waits, holding nothing
  VT_CHECK(rig.line.queued() == 0 && !rig.line.session_held());
  rig.raw_status = 0x00;
  rig.decode(0x00);
  VT_CHECK(rig.run_until_done());
  VT_CHECK(code(rig) == CfgCode::kOk);
  const long long end = sent_at(rig, 0x0F, 0, 0);
  const long long next = sent_at(rig, 0xB0, 0x01, 1);  // the first B0 after the identity read
  VT_CHECK(end > 0 && next - end >= static_cast<long long>(vcore::kSessionGapMs));
  at_rest(rig);
  // mgr-14: the settle wait gives up after kInstallerSettleMaxMs, and the refusal stands.
  CfgRig stuck;
  VT_CHECK(run(stuck, vt::cfg_get(kByMemory)) == CfgCode::kOk);
  stuck.raw_status = 0x08;
  stuck.decode(0x08);
  const ms_t asked = stuck.now;
  VT_CHECK(run(stuck, vt::cfg_get(kByIndex)) == CfgCode::kNotDisarmed);
  VT_CHECK(stuck.now - asked >= vcore::kInstallerSettleMaxMs - 1000);
  VT_CHECK(stuck.sent_count == 7 || stuck.sent_count == 8);  // nothing more after the first session
}

// Gate G-K09 and S5: the waits between attempts hold nothing, so a Home Assistant command
// asked for during attempt 1 is on the wire before attempt 2. An arm is never queued
// behind more than one config attempt.
VT_TEST(gate_k09_waits_between_attempts_hold_nothing) {
  CfgRig rig;
  rig.panel.drop_login_replies = 3;
  VT_CHECK(rig.start(vt::cfg_get(kByMemory)).ok());
  while (rig.panel.count(Asked::kLogin) == 0 && rig.engine->running())
    rig.run_for(10);
  uint8_t arm[vcore::kLineFrameMax];
  const vcore::LineRequest command = vt::line_request(vcore::LineKind::kMCmd, arm, false);
  const vcore::Result<uint16_t> t = rig.line.submit(command, rig.now);
  VT_CHECK(t.ok());
  VT_CHECK(rig.run_until_done());
  const long long arm_at = sent_at(rig, 0xA1, 0, 0);
  const long long second_login = sent_at(rig, 0x09, 0, 1);
  VT_CHECK(arm_at > 0 && second_login > 0 && arm_at < second_login);
  at_rest(rig);
}

// T-N01, T-N02: a spent login budget is said at once, with no ask for a session.
VT_TEST(ce15_spent_login_budget_is_said_at_once) {
  CfgRig rig;
  VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kOk);
  (void) vcore::save_login_budget(rig.store, vcore::LoginBudgetRecord{vcore::kLoginReserveUser});
  rig.line.load_budget();
  VT_CHECK(rig.line.tokens() == vcore::kLoginReserveUser);
  VT_CHECK(run(rig, vt::cfg_get(kByMemory)) == CfgCode::kBudget);
  VT_CHECK(rig.sent_of(0x09) == 0);
  VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kOk);  // no login needed
  at_rest(rig);
}

// ---------------------------------------------------------------------------- one at a time, cancel

// eng-60, EN-01: one operation at a time. A second is refused while the first runs, and
// runs once it has ended.
VT_TEST(ce16_operations_run_one_after_the_other) {
  CfgRig rig;
  VT_CHECK(rig.start(vt::cfg_get(kByMemory)).ok());
  VT_CHECK(rig.start(vt::cfg_get(kByIndex)).status == Status::kBusy);
  VT_CHECK(rig.run_until_done());
  VT_CHECK(rig.start(vt::cfg_get(kByIndex)).ok());
  VT_CHECK(rig.run_until_done() && code(rig) == CfgCode::kOk);
  VT_CHECK(rig.completions == 2);
  at_rest(rig);
}

// eng-63, gate G-K08: a cancelled operation logs out, whatever step it was in.
VT_TEST(gate_k08_one_logout_per_login_on_every_path) {
  for (ms_t cut = 25; cut < 1600; cut += 25) {
    CfgRig rig;
    VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kOk);
    VT_CHECK(rig.start(vt::cfg_get(kByMemory)).ok());
    while (rig.panel.count(Asked::kLogin) == 0 && rig.engine->running())
      rig.run_for(5);
    rig.run_for(cut);
    rig.engine->cancel(rig.engine->ticket());
    rig.run_for(50);
    VT_CHECK(rig.completions == 2);  // cancelled, or done before the cut
    at_rest(rig);
    VT_CHECK(run(rig, vt::cfg_get(kByMemory)) == CfgCode::kOk);  // and it works again
    at_rest(rig);
  }
}

// ---------------------------------------------------------------------------- refresh

// eng-33, mgr-03: the core is three table reads (zone type, location, chime for every zone)
// and no session.
VT_TEST(ce17_core_refresh_groups_table_settings_into_one_range_read) {
  CfgRig rig;
  rig.panel.poke(rig.panel.addr_of("EE_ZONE_TYPE+5"), 0x07);
  VT_CHECK(run(rig, vt::cfg_refresh("core")) == CfgCode::kOk);
  VT_CHECK(rig.panel.count(Asked::kTableRead) == 3 && rig.panel.count(Asked::kLogin) == 0);
  VT_CHECK(known(rig, "EE_ZONE_TYPE+5") == 7 && out(rig).settings_read == 3 * 64);
  at_rest(rig);
}

// mgr-07: a busy B0 read fails the routine refresh, and opens no session in its place.
VT_TEST(ce18_busy_b0_reads_fail_the_routine_refresh) {
  CfgRig rig;
  VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kOk);
  rig.panel.busy_replies = vcore::kEngineMaxAttempts;
  VT_CHECK(run(rig, vt::cfg_refresh("core")) == CfgCode::kBusy);
  VT_CHECK(rig.panel.count(Asked::kLogin) == 0);
  at_rest(rig);
}

// mgr-05, eng-41: a refresh a person asks for may open sessions: zone:<n> reads the zone's
// settings, by index first and the rest in a few sessions.
VT_TEST(ce19_requested_refresh_may_open_sessions) {
  CfgRig rig;
  VT_CHECK(run(rig, vt::cfg_refresh("zone:3")) == CfgCode::kOk);
  VT_CHECK(rig.panel.count(Asked::kLogin) >= 1 && rig.panel.count(Asked::kLogin) <= vcore::kConfigSessionReadsPerJob);
  VT_CHECK(out(rig).settings_read > 3);
  at_rest(rig);
}

// mgr-03, mgr-04, gate G-K11: the engine's own refresh starts kConfigFirstRefreshMs after the
// panel reads disarmed and idle; it reads what has an index without a session and opens at
// most kConfigAutoSessionReads sessions, at most once an hour.
VT_TEST(gate_k11_automatic_sessions_keep_to_the_budget) {
  CfgRig rig(true);
  static const char *const kKeys[] = {kByIndex, kByMemory, kBits};
  rig.options.entity_keys = kKeys;
  rig.options.entity_count = 3;
  rebuild(rig);
  for (ms_t t = 0; t < 2 * 3600000; t += 1000) {
    (void) rig.engine->poll(rig.now);
    rig.run_for(1000, 20);
    if (t % 4000 == 0)
      rig.decode(0x00);
  }
  VT_CHECK(rig.engine->stats().auto_refreshes >= 2);
  VT_CHECK(rig.engine->stats().auto_session_passes == 1);  // both settings were read the first time
  VT_CHECK(rig.panel.count(Asked::kLogin) <= vcore::kConfigAutoSessionReads);
  VT_CHECK(known(rig, kByIndex) != 0xFFFFFFFF && known(rig, kByMemory) != 0xFFFFFFFF);
  at_rest(rig);
}

// mgr-08, mgr-34, mgr-35: a failed automatic session pass uses up the hour; three failed
// passes give a setting up.
VT_TEST(ce20_failed_session_passes_use_the_budget_and_give_up) {
  CfgRig rig(true);
  static const char *const kKeys[] = {kByMemory};
  rig.options.entity_keys = kKeys;
  rig.options.entity_count = 1;
  rebuild(rig);
  rig.panel.drop_login_replies = 1000;
  for (ms_t t = 0; t < 5 * 3600000; t += 1000) {
    (void) rig.engine->poll(rig.now);
    rig.run_for(1000, 50);
    if (t % 4000 == 0)
      rig.decode(0x00);
  }
  VT_CHECK(rig.engine->stats().auto_session_passes == vcore::kSessionFailureLimit);
  VT_CHECK(rig.panel.count(Asked::kLogin) == vcore::kSessionFailureLimit * vcore::kEngineMaxAttempts);
}

// ---------------------------------------------------------------------------- enrol and remove

// eng-43, eng-55, prod-15: enrol on an empty zone, the record holds the id, then partitions,
// zone type, location and chime.
VT_TEST(ce21_enrol_then_restore_the_zone) {
  CfgRig rig;
  VT_CHECK(run(rig, vt::cfg_enrol(5, "104-6329", "1,2", "5", "4", "1")) == CfgCode::kOk);
  VT_CHECK(out(rig).complete && out(rig).step_failed == 0);
  VT_CHECK(std::strcmp(out(rig).enrol_text, "104-6329") == 0);
  const uint16_t record = rig.panel.record_addr(vcore::MapKind::kZone, 5);
  VT_CHECK(((rig.panel.mem[record] | rig.panel.mem[record + 1] << 8) & 0x1FFF) == (6329 & 0x1FFF));
  VT_CHECK(rig.panel.mem[rig.panel.addr_of("EE_ZONE_TYPE+4")] == 5);
  VT_CHECK(rig.panel.count(Asked::kEnrol) == 1);
  at_rest(rig);
}

// eng-44: the arguments are checked first.
VT_TEST(ce22_enrol_checks_its_arguments) {
  CfgRig rig;
  const vcore::CfgRequest bad[] = {vt::cfg_enrol(5, "10-46329"), vt::cfg_enrol(5, "104-632"), vt::cfg_enrol(0, "104-6329"),
                                   vt::cfg_enrol(5, "000-6329"), vt::cfg_enrol(5, "104-6329", "4"),
                                   vt::cfg_enrol(5, "104-6329", "", "99")};
  for (const vcore::CfgRequest &r : bad)
    VT_CHECK(!rig.start(r).ok() && code(rig) == CfgCode::kInvalid);
  VT_CHECK(rig.sent_count == 0);
  VT_CHECK(run(rig, vt::cfg_enrol(6, "1046329")) == CfgCode::kOk);  // seven digits
  at_rest(rig);
}

// eng-45, gate G-K16: an occupied zone is refused, and nothing is sent to it.
VT_TEST(gate_k16_enrol_on_occupied_zone_refused) {
  CfgRig rig;
  rig.panel.poke(rig.panel.record_addr(vcore::MapKind::kZone, 7), 0x11);
  rig.panel.poke(static_cast<uint16_t>(rig.panel.record_addr(vcore::MapKind::kZone, 7) + 6), 0x97);
  VT_CHECK(run(rig, vt::cfg_enrol(7, "104-6329")) == CfgCode::kZoneOccupied);
  VT_CHECK(rig.panel.count(Asked::kEnrol) == 0);
  at_rest(rig);
}

// eng-46, eng-47: an enrol the panel ignored is sent again; it is judged by the record, not
// by the form of the ACK.
VT_TEST(ce23_an_ignored_enrol_is_sent_again) {
  CfgRig rig;
  rig.panel.ignore_devices = true;
  VT_CHECK(rig.start(vt::cfg_enrol(5, "104-6329")).ok());
  while (rig.panel.count(Asked::kIgnored) == 0 && rig.engine->running())
    rig.run_for(10);
  rig.panel.ignore_devices = false;
  VT_CHECK(rig.run_until_done() && code(rig) == CfgCode::kOk);
  VT_CHECK(rig.panel.count(Asked::kEnrol) == 1 && rig.panel.count(Asked::kIgnored) == 1);
  at_rest(rig);
}

// eng-48, eng-71, gate G-K07: an enrol whose ACK was lost is not sent again blind: the next
// attempt looks first, finds the device, and ends.
VT_TEST(gate_k07_enrol_never_sent_twice_blind) {
  CfgRig rig;
  rig.panel.hang_up = 1;
  VT_CHECK(run(rig, vt::cfg_enrol(5, "104-6329")) == CfgCode::kOk);
  VT_CHECK(rig.panel.count(Asked::kEnrol) == 1);
  at_rest(rig);
  // The read-back of the unsure attempt does not get through either: still never twice.
  CfgRig busy;
  busy.panel.hang_up = 1;
  VT_CHECK(busy.start(vt::cfg_enrol(5, "104-6329")).ok());
  while (busy.panel.count(Asked::kEnrol) == 0 && busy.engine->running())
    busy.run_for(10);
  busy.panel.drop_login_replies = 1;
  VT_CHECK(busy.run_until_done() && code(busy) == CfgCode::kOk);
  VT_CHECK(busy.panel.count(Asked::kEnrol) == 1);
  at_rest(busy);
}

// eng-49, eng-54: a command the panel never carries out ends without effect.
VT_TEST(ce24_a_device_command_without_effect) {
  CfgRig rig;
  rig.panel.ignore_devices = true;
  VT_CHECK(run(rig, vt::cfg_enrol(5, "104-6329")) == CfgCode::kBusy);
  VT_CHECK(rig.panel.count(Asked::kEnrol) == 0);
  at_rest(rig);
}

// eng-50, mgr-17: once the enrol is through, a later step that fails does not fail the
// operation. Armed between two steps: nothing further is sent.
VT_TEST(ce25_enrol_reports_incomplete_when_a_later_step_is_refused) {
  CfgRig rig;
  VT_CHECK(rig.start(vt::cfg_enrol(5, "104-6329", "1", "5")).ok());
  // The enrol, then its read-back (the second raw read): the device is on the panel.
  while (rig.panel.count(Asked::kRead) < 2 && rig.engine->running())
    rig.run_for(10);
  rig.run_for(1000);
  rig.raw_status = 0x04;
  rig.decode(0x04);  // armed between the enrol and its partitions
  VT_CHECK(rig.run_until_done());
  VT_CHECK(code(rig) == CfgCode::kOk && !out(rig).complete && (out(rig).step_failed & 0x01) != 0);
  VT_CHECK(out(rig).step_code[0] == CfgCode::kNotDisarmed);
  VT_CHECK(rig.panel.count(Asked::kTableWrite) == 0);
  rig.raw_status = 0x00;
  rig.decode(0x00);
  at_rest(rig);
}

// eng-51, eng-52, eng-53, prod-15: remove says what was there; another kind; an empty slot.
VT_TEST(ce26_remove_returns_what_was_removed) {
  CfgRig rig;
  VT_CHECK(run(rig, vt::cfg_enrol(5, "104-6329", "", "5")) == CfgCode::kOk);
  VT_CHECK(run(rig, vt::cfg_remove("zone", 5)) == CfgCode::kOk);
  VT_CHECK(out(rig).removed_any && out(rig).removed.has_enrol_id);
  VT_CHECK(std::strcmp(out(rig).removed.enrol_id, "104-6329") == 0);
  VT_CHECK(out(rig).basics_known[0] && out(rig).basics[0] == 5 && out(rig).partitions_known);
  const uint16_t record = rig.panel.record_addr(vcore::MapKind::kZone, 5);
  for (int i = 0; i < 10; i++)
    VT_CHECK(i == 5 || rig.panel.mem[record + i] == 0);
  const size_t deletes = rig.panel.count(Asked::kDelete);
  VT_CHECK(run(rig, vt::cfg_remove("zone", 5)) == CfgCode::kOk && !out(rig).removed_any);
  VT_CHECK(rig.panel.count(Asked::kDelete) == deletes);  // nothing was sent
  rig.panel.poke(rig.panel.record_addr(vcore::MapKind::kKeyfob, 2), 0x21);
  VT_CHECK(run(rig, vt::cfg_remove("keyfob", 2)) == CfgCode::kOk && out(rig).removed_any);
  VT_CHECK(!rig.start(vt::cfg_remove("doorbell", 2)).ok() && code(rig) == CfgCode::kInvalid);
  at_rest(rig);
}

// review 3 (cfg, high): a deleted PowerMaster zone keeps its class byte
// (00 00 00 00 00 1E 00 00 00 00). The remove is judged done at the first read-back, a second
// remove sends nothing, and the slot can be enrolled again.
VT_TEST(ce26b_a_deleted_zone_keeps_its_class_byte_and_is_free) {
  CfgRig rig;
  VT_CHECK(run(rig, vt::cfg_enrol(5, "104-6329")) == CfgCode::kOk);
  const uint16_t record = rig.panel.record_addr(vcore::MapKind::kZone, 5);
  VT_CHECK(rig.panel.mem[record + 5] != 0);
  VT_CHECK(run(rig, vt::cfg_remove("zone", 5)) == CfgCode::kOk && out(rig).removed_any);
  VT_CHECK(rig.panel.mem[record + 5] != 0);  // the residue the rig keeps
  VT_CHECK(rig.panel.count(Asked::kDelete) == 1);
  VT_CHECK(run(rig, vt::cfg_remove("zone", 5)) == CfgCode::kOk && !out(rig).removed_any);
  VT_CHECK(rig.panel.count(Asked::kDelete) == 1);
  VT_CHECK(run(rig, vt::cfg_enrol(5, "104-6329")) == CfgCode::kOk);
  VT_CHECK(rig.panel.count(Asked::kEnrol) == 2);
  at_rest(rig);
}

// ---------------------------------------------------------------------------- custody

// eng-73, prod-10, gate G-K05: the engine never reads the download code: not index 0x0F,
// not 0x20E in a session. Every scenario's at-rest check asks the same; this one runs every
// kind of operation on one panel and asks once more.
VT_TEST(gate_k05_download_code_never_read) {
  CfgRig rig;
  VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kOk);
  VT_CHECK(run(rig, vt::cfg_get(kByMemory)) == CfgCode::kOk);
  VT_CHECK(run(rig, vt::cfg_set(kBits, "1")) == CfgCode::kOk);
  VT_CHECK(run(rig, vt::cfg_refresh("panel")) == CfgCode::kOk);
  VT_CHECK(run(rig, vt::cfg_enrol(7, "104-6329")) == CfgCode::kOk);
  VT_CHECK(run(rig, vt::cfg_remove("zone", 7)) == CfgCode::kOk);
  VT_CHECK(!rig.panel.asked_code_index && !rig.panel.read_code_address);
  for (size_t i = 0; i < rig.panel.log_count && i < vt::CfgPanel::kLog; i++)
    VT_CHECK(!(rig.panel.log[i].what == Asked::kIndexRead && rig.panel.log[i].a == 0x0F));
  at_rest(rig);
}

// Gate G-K10 and S5: an arm asked for while the panel still reads installer after our
// session is held until it reads normal; and at most kPostSessionHoldMs.
VT_TEST(gate_k10_arm_after_session_is_not_lost) {
  for (int capped = 0; capped < 2; capped++) {
    CfgRig rig;
    VT_CHECK(run(rig, vt::cfg_get(kByMemory)) == CfgCode::kOk);
    rig.run_for(100);
    rig.raw_status = 0x08;
    rig.decode(0x08);
    uint8_t arm[vcore::kLineFrameMax];
    const ms_t asked = rig.now;
    VT_CHECK(rig.line.submit(vt::line_request(vcore::LineKind::kMCmd, arm, false), rig.now).ok());
    if (capped == 0) {
      rig.run_for(3000);
      VT_CHECK(rig.sent_of(0xA1) == 0);  // held: the panel reads installer
      rig.raw_status = 0x00;
      rig.decode(0x00);
    }
    rig.run_for(vcore::kPostSessionHoldMs + 500);
    const long long at = sent_at(rig, 0xA1, 0, 0);
    VT_CHECK(at > 0 && at - static_cast<long long>(asked) <= static_cast<long long>(vcore::kPostSessionHoldMs) + 200);
  }
}

// eng-58, eng-59, mgr-20, gate G-K18: nothing the engine hands out holds the download code.
VT_TEST(gate_k18_no_code_in_log_or_result) {
  CfgRig rig;
  VT_CHECK(run(rig, vt::cfg_enrol(5, "104-6329", "1", "5")) == CfgCode::kOk);
  const CfgOutcome copy = out(rig);
  const uint8_t *bytes = reinterpret_cast<const uint8_t *>(&copy);
  bool found = false;
  for (size_t i = 0; i + 1 < sizeof(copy); i++)
    found = found || (bytes[i] == 0x56 && bytes[i + 1] == 0x78);
  VT_CHECK(!found);
  at_rest(rig);
}

// mgr-32, gate G-K01a: a parked line (shutdown, OTA) ends the engine's wait at once, and
// nothing more is sent.
VT_TEST(gate_k01a_refused_while_parked) {
  CfgRig rig;
  VT_CHECK(run(rig, vt::cfg_get(kByMemory)) == CfgCode::kOk);
  rig.raw_status = 0x08;
  rig.decode(0x08);  // installer after our session: the next operation waits
  VT_CHECK(rig.start(vt::cfg_get(kByIndex)).ok());
  rig.run_for(2000);
  VT_CHECK(rig.engine->running());
  const size_t sent = rig.sent_count;
  rig.line.park(rig.now);
  rig.run_for(1000);
  VT_CHECK(!rig.engine->running() && code(rig) == CfgCode::kBusy);
  VT_CHECK(rig.sent_count <= sent + 1);  // at most the 0F the park owes
  VT_CHECK(!rig.start(vt::cfg_get(kByIndex)).ok() || (rig.run_until_done() && code(rig) == CfgCode::kBusy));
}

// ---------------------------------------------------------------------------- the frame pool

VT_TEST(ce27_frame_pool_high_water) {
  vcore::FramePool::reset_stats();
  CfgRig rig;
  VT_CHECK(run(rig, vt::cfg_enrol(5, "104-6329", "1", "5", "4", "1")) == CfgCode::kOk);
  VT_CHECK(run(rig, vt::cfg_set(kBits, "1")) == CfgCode::kOk);
  VT_CHECK(run(rig, vt::cfg_refresh("zone:5")) == CfgCode::kOk);
  VT_CHECK(run(rig, vt::cfg_remove("zone", 5)) == CfgCode::kOk);
  const vcore::FramePool::Stats &s = vcore::FramePool::stats();
  VT_CHECK(s.refused == 0 && s.largest_request <= vcore::FramePool::kBlockBytes);
  std::printf("config engine frame pool: high water %u blocks of %u bytes (%u bytes), largest frame %u bytes\n",
              static_cast<unsigned>(s.high_water), static_cast<unsigned>(vcore::FramePool::kBlockBytes),
              static_cast<unsigned>(s.high_water * vcore::FramePool::kBlockBytes), static_cast<unsigned>(s.largest_request));
}

#endif  // !VCORE_OBSERVER
