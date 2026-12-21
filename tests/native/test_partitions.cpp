// The partition gate (safety-gates.md S3). S3 reads partition 1 only, so panel config, enrol,
// remove and refresh refuse a panel that reports more than one partition in use. Alarm control
// and status stay. The first test proves a normal single-partition PowerMaster-30 is never
// locked out: its own B0 24 decodes to one partition, and config is allowed.
#include <cstring>
#include <new>

#include "vc_cfg_engine.h"
#include "vc_core.h"
#include "vc_decode.h"
#include "vt.h"
#include "vt_cfg_rig.h"
#include "vt_rig.h"

using vcore::CfgCode;
using vt::Asked;
using vt::CfgRig;

namespace {

// B0 24 frames: a body (from B0 to the 43 before the checksum, with the counter byte before it) framed as the panel sends it.
// The decoder does not check the checksum on this path.
size_t framed(const uint8_t *body, size_t n, uint8_t *out) {
  out[0] = 0x0D;
  std::memcpy(out + 1, body, n);
  out[1 + n] = 0x00;
  out[2 + n] = 0x0A;
  return n + 3;
}

void feed(vt::Rig &rig, const uint8_t *body, size_t n) {
  uint8_t frame[64];
  rig.core.link().decoder.on_panel_frame(vcore::ByteView(frame, framed(body, n, frame)), rig.clock.now_ms());
}

// Recorded PowerMaster-30 B0 24, disarmed and ready, one partition (tests/scenarios/
// mo_02_steady_state_10min.jsonl and nine more): count byte 01, record 00 81 00 00.
const uint8_t kPm30Disarmed[] = {0xB0, 0x03, 0x24, 0x1A, 0xFF, 0x08, 0xFF, 0x15, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                 0x00, 0x0D, 0x1B, 0x09, 0x0E, 0x03, 0x1A, 0x00, 0x00, 0x01, 0x00, 0x81, 0x00, 0x00, 0x46, 0x43};

// pyvisonic's 28 byte example (py_visonic_message_b0_chunk.py:594), three records all valid,
// with flags 81 in place of 85 (disarmed and ready). The example: 0b 00 00 00 00 00 00 00 22 32 14 03 05 19 14 07 00 85 00 00 00 85 00 00 00 85 00 00.
const uint8_t kThreeOf28[] = {0xB0, 0x03, 0x24, 0x21, 0xFF, 0x08, 0xFF, 0x1C, 0x0B, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                              0x00, 0x22, 0x32, 0x14, 0x03, 0x05, 0x19, 0x14, 0x07, 0x00, 0x81, 0x00, 0x00, 0x00, 0x81,
                              0x00, 0x00, 0x00, 0x81, 0x00, 0x00, 0x40, 0x43};

// pyvisonic's 29 byte example (:604), count byte 03, records valid, valid, not valid (flags
// 87 87 07 there, 81 81 01 here): two in use.
const uint8_t kTwoOf29[] = {0xB0, 0x03, 0x24, 0x22, 0xFF, 0x08, 0xFF, 0x1D, 0x07, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00,
                            0x00, 0x10, 0x1D, 0x0A, 0x0A, 0x0B, 0x18, 0x14, 0x01, 0x03, 0x00, 0x81, 0x00, 0x00, 0x00,
                            0x81, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x40, 0x43};

// The same 29 byte form with only the first record valid: a single-partition panel that sends
// the long form. It must not lock config out.
const uint8_t kOneOf29[] = {0xB0, 0x03, 0x24, 0x22, 0xFF, 0x08, 0xFF, 0x1D, 0x07, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00,
                            0x00, 0x10, 0x1D, 0x0A, 0x0A, 0x0B, 0x18, 0x14, 0x01, 0x03, 0x00, 0x81, 0x00, 0x00, 0x00,
                            0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x40, 0x43};

void running(vt::Rig &rig) {
  rig.core.link().state.set_up(true);
  rig.core.link().state.set_mode(vcore::MasterMode::kPowerlink);
}

#if !VCORE_OBSERVER
CfgCode code(CfgRig &rig) { return rig.engine->outcome().code; }

CfgCode run(CfgRig &rig, const vcore::CfgRequest &request) {
  const vcore::Started s = rig.start(request);
  if (!s.ok())
    return code(rig);
  VT_CHECK(rig.run_until_done());
  return code(rig);
}

constexpr const char *kByIndex = "EE_KP_BEEPS_VOL_LEVEL";  // B0 index, scalar
constexpr const char *kByMemory = "EE_MIC_AGC_ENABLE";     // no proven index: sessions
#endif

}  // namespace

// First: the lockout guard. The recorded single-partition PowerMaster-30 B0 24 decodes as one
// partition, disarmed, and every config operation is allowed.
VT_TEST(partition_gate_single_partition_pm30_stays_safe_and_config_is_allowed) {
  {
    vt::Rig rig;
    running(rig);
    vcore::PanelState &st = rig.core.link().state;
    VT_CHECK(st.partitions() == 0);  // unknown before any 24
    feed(rig, kPm30Disarmed, sizeof(kPm30Disarmed));
    VT_CHECK(st.status() == vcore::PartitionStatus::kDisarmed);
    VT_CHECK(st.partitions() == 1);
    VT_CHECK(!st.partitioned());
    VT_CHECK(vcore::cfg_check_safe(st, true, rig.clock.now_ms()) == CfgCode::kOk);
    VT_CHECK(vcore::cfg_check_safe(st, false, rig.clock.now_ms()) == CfgCode::kOk);
  }
  {
    // The long form with only partition 1 valid is a single-partition panel too.
    vt::Rig rig;
    running(rig);
    vcore::PanelState &st = rig.core.link().state;
    feed(rig, kOneOf29, sizeof(kOneOf29));
    VT_CHECK(st.partitions() == 1 && !st.partitioned());
    VT_CHECK(vcore::cfg_check_safe(st, true, rig.clock.now_ms()) == CfgCode::kOk);
  }
}

// The decoder counts the valid records of a multi-partition B0 24.
VT_TEST(partition_gate_decoder_counts_valid_records) {
  {
    vt::Rig rig;
    running(rig);
    feed(rig, kThreeOf28, sizeof(kThreeOf28));
    VT_CHECK(rig.core.link().state.partitions() == 3);
    VT_CHECK(rig.core.link().state.status() == vcore::PartitionStatus::kDisarmed);  // status stays decoded
  }
  {
    vt::Rig rig;
    running(rig);
    vcore::PanelState &st = rig.core.link().state;
    feed(rig, kTwoOf29, sizeof(kTwoOf29));
    VT_CHECK(st.partitions() == 2 && st.partitioned());
    VT_CHECK(st.status() == vcore::PartitionStatus::kDisarmed);
    VT_CHECK(vcore::cfg_check_safe(st, true, rig.clock.now_ms()) == CfgCode::kPartitions);
    VT_CHECK(vcore::cfg_check_safe(st, false, rig.clock.now_ms()) == CfgCode::kOk);  // a session-less read stays
    // A new connection forgets it until the next 24.
    rig.core.link().decoder.reset_connection(rig.clock.now_ms());
    VT_CHECK(st.partitions() == 0);
  }
}

#if !VCORE_OBSERVER
// And end to end through the engine on a single-partition panel: set, refresh, enrol, remove run.
VT_TEST(partition_gate_single_partition_engine_runs_every_operation) {
  CfgRig rig;
  rig.state.note_partitions_b0(1);
  rig.state.note_partitions_eprom(1);
  VT_CHECK(run(rig, vt::cfg_set(kByIndex, "2")) == CfgCode::kOk);
  VT_CHECK(run(rig, vt::cfg_set(kByMemory, "1")) == CfgCode::kOk);
  VT_CHECK(run(rig, vt::cfg_refresh("core")) == CfgCode::kOk);
  VT_CHECK(run(rig, vt::cfg_enrol(9, "104-6329")) == CfgCode::kOk);
  VT_CHECK(run(rig, vt::cfg_remove("zone", 9)) == CfgCode::kOk);
}

// Each write-class operation refuses on a two-partition panel, before anything is sent, with
// its own reason: partitions.
VT_TEST(partition_gate_two_partitions_refuse_every_write_class_operation) {
  CfgRig rig;
  VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kOk);  // identified first
  rig.state.note_partitions_b0(2);
  const size_t before = rig.sent_count;
  VT_CHECK(run(rig, vt::cfg_set(kByIndex, "2")) == CfgCode::kPartitions);
  VT_CHECK(run(rig, vt::cfg_set(kByMemory, "1")) == CfgCode::kPartitions);
  VT_CHECK(run(rig, vt::cfg_refresh("core")) == CfgCode::kPartitions);
  VT_CHECK(run(rig, vt::cfg_enrol(9, "104-6329")) == CfgCode::kPartitions);
  VT_CHECK(run(rig, vt::cfg_remove("zone", 9)) == CfgCode::kPartitions);
  VT_CHECK(rig.sent_count == before);  // not one frame
  VT_CHECK(rig.panel.count(Asked::kLogin) == 0 && rig.panel.violations == 0);
  VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kOk);  // a read by index stays
  VT_CHECK(std::strcmp(vcore::cfg_code_text(CfgCode::kPartitions), "partitions") == 0);
}

// The start-up download's count alone blocks too (pyvisonic's PartitionEnabled rule).
VT_TEST(partition_gate_eprom_count_blocks) {
  CfgRig rig;
  VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kOk);  // identified first
  rig.state.note_partitions_eprom(2);
  const size_t before = rig.sent_count;
  VT_CHECK(run(rig, vt::cfg_set(kByIndex, "2")) == CfgCode::kPartitions);
  VT_CHECK(rig.sent_count == before);
}

// The automatic refresh never opens a session on a two-partition panel.
VT_TEST(partition_gate_automatic_refresh_holds_off) {
  CfgRig rig(true);
  static const char *const kKeys[] = {kByIndex, kByMemory};
  rig.options.entity_keys = kKeys;
  rig.options.entity_count = 2;
  rig.engine->~CfgEngine();
  rig.engine = new (rig.engine_storage) vcore::CfgEngine(rig.exec, rig.ops, rig.line, rig.state, rig.options);
  rig.engine->attach();
  rig.state.note_partitions_b0(3);
  for (vcore::ms_t t = 0; t < 3600000; t += 1000) {
    VT_CHECK(!rig.engine->poll(rig.now));
    rig.run_for(1000, 50);
    if (t % 4000 == 0)
      rig.decode(0x00);
  }
  VT_CHECK(rig.engine->stats().auto_refreshes == 0);
  VT_CHECK(rig.panel.count(Asked::kLogin) == 0 && rig.sent_count == 0);
}

// Inside a session the check is made again before the command (session_unsafe, fixh F11): a
// count that turns up between the login and the command stops the write, with its reason.
VT_TEST(partition_gate_count_between_login_and_command_stops_the_write) {
  CfgRig rig;
  VT_CHECK(run(rig, vt::cfg_get(kByIndex)) == CfgCode::kOk);  // identified first
  VT_CHECK(rig.start(vt::cfg_set(kByMemory, "1")).ok());
  // The set reads the value in one session and writes it in the next: wait for the second.
  for (int i = 0; i < 40000 && !(rig.panel.in_session && rig.panel.count(Asked::kLogin) >= 2) && rig.engine->running(); i++)
    rig.run_for(5, 5);
  VT_CHECK(rig.panel.in_session && rig.panel.count(Asked::kLogin) == 2);
  rig.state.note_partitions_b0(2);
  VT_CHECK(rig.run_until_done());
  VT_CHECK(code(rig) == CfgCode::kPartitions);
  VT_CHECK(rig.panel.count(Asked::kWrite) == 0);
  rig.run_for(12000, 20);
  VT_CHECK(rig.sent_of(0x09) == rig.sent_of(0x0F));  // one logout per login
  VT_CHECK(rig.panel.violations == 0);
}
#endif  // !VCORE_OBSERVER

// The check itself on a bare state, and a new start forgets the count.
VT_TEST(partition_gate_check_on_a_bare_state) {
  vcore::PanelState s;
  s.set_up(true);
  s.set_mode(vcore::MasterMode::kPowerlink);
  (void) s.update_partition(0x00, 0x01, 1000);
  s.stamp_state(1000);
  VT_CHECK(vcore::cfg_check_safe(s, true, 1000) == CfgCode::kOk);
  s.note_partitions_b0(2);
  VT_CHECK(vcore::cfg_check_safe(s, true, 1000) == CfgCode::kPartitions);
  s.reset_all();
  VT_CHECK(s.partitions() == 0);
}

// pyvisonic's PartitionEnabled rule on the start-up download's block 768 (81 bytes: byte 768,
// then the per-zone partition masks from 785).
VT_TEST(partition_gate_eprom_rule) {
  uint8_t block[81];
  std::memset(block, 0, sizeof(block));
  // Not enabled: one partition, whatever the masks say.
  block[17] = 0x01;
  block[18] = 0x02;
  VT_CHECK(vcore::eprom_partitions(vcore::ByteView(block, sizeof(block)), 64) == 1);
  block[0] = 0xFF;  // unprogrammed: not enabled
  VT_CHECK(vcore::eprom_partitions(vcore::ByteView(block, sizeof(block)), 64) == 1);
  block[0] = 0x01;
  // Enabled, every zone in the same partitions: disabled by pyvisonic's rule.
  std::memset(block + 17, 0x01, 64);
  VT_CHECK(vcore::eprom_partitions(vcore::ByteView(block, sizeof(block)), 64) == 1);
  // Enabled, zones in partition 1 and partition 2: two.
  block[18] = 0x02;
  VT_CHECK(vcore::eprom_partitions(vcore::ByteView(block, sizeof(block)), 64) == 2);
  // Enabled, masks differ but only partition 1 in use (empty zones at 0): one.
  std::memset(block + 17, 0x00, 64);
  block[17] = 0x01;
  VT_CHECK(vcore::eprom_partitions(vcore::ByteView(block, sizeof(block)), 64) == 1);
  // Only zones within the capacity count.
  block[17 + 40] = 0x04;
  VT_CHECK(vcore::eprom_partitions(vcore::ByteView(block, sizeof(block)), 30) == 1);
  VT_CHECK(vcore::eprom_partitions(vcore::ByteView(block, sizeof(block)), 64) == 2);
}
