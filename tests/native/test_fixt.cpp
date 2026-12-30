// Test review 2 (the firmware's test review), package fixt: scripted-panel tests that the
// review found missing. Each one names the finding it closes.
//
//   F4  the denied ladder over three days: one automatic start a day after the third denial
//       (boot-recovery.md section 6, BR-09), always the build's one code, never more than
//       three denials in a row inside a day. The mock panel's R11 follows the same rule.
//   F5  two master rules that only the parity walk caught when broken (mutants m5 and m12):
//       no command inside the master's own download, and a bypass carries the download code.
//   F5  the config engine's hourly share of logins for its own refresh (G-K11), which no test
//       could tell from no share at all (the mutant survived).
//   F5  two decoder rules no test could tell from their absence (the mutants survived): a
//       picture chunk out of sequence refuses the file (the panel sends it again), and a
//       B0 24 partition not marked valid changes no state.
//   Phase 7's failure-mode rows that the integration made testable (tests/failure_modes/
//       table.json): reset inside the master's download session, reset inside a picture,
//       the capture cap, the cloud session down, and a panel at the other baud rate.
//   F3  the paths that the pinned trace gaps leave unjudged, judged here instead where the
//       scripted panel can play them (tests/native/gap_coverage.json lists every gap and
//       what judges it): Home Assistant's state in Standard after a failed start (MO-40,
//       MO-41, MO-44), and a panel already in a download at boot (MO-14, MO-49).
//
// The rig is the one of test_master3b.cpp (the firmware as the adapter builds it, against
// the scripted panel, on virtual time), with a port in front of the panel that keeps every
// frame the master wrote and when.
#include <cstdio>
#include <cstring>
#include <new>

#include "vc_bearer.h"
#include "vc_cloud_side.h"
#include "vc_core.h"
#include "vc_master.h"
#include "vt.h"
#include "vt_cfg_rig.h"
#include "vt_panel_sim.h"
#include "vt_rig.h"
#include "vt_stubs.h"

#if !defined(VT_BAREMETAL) && !VCORE_OBSERVER

namespace {

using vcore::ms_t;

// The master's port: every frame is kept with its time, then handed to the scripted panel.
class KeepingPort final : public vcore::SerialPort {
 public:
  explicit KeepingPort(vt::PanelSim &sim) : sim_(sim) {}
  vcore::Status set_baud(uint32_t b) override {
    baud = b;
    return sim_.set_baud(b);
  }
  uint32_t baud = 0;  // the rate the master last set
  bool tx_idle() override { return sim_.tx_idle(); }
  vcore::Status transmit(vcore::ByteView bytes) override {
    if (bytes.size >= 7 && bytes.data[0] == 0x0D && bytes.data[1] == 0x24 && login_count < kKeep / 64) {
      Kept &k = logins[login_count++];
      k.at = sim_.now();
      k.len = bytes.size < sizeof(k.bytes) ? bytes.size : sizeof(k.bytes);
      std::memcpy(k.bytes, bytes.data, k.len);
    }
    if (count < kKeep) {
      Kept &k = kept[count++];
      k.at = sim_.now();
      k.len = bytes.size < sizeof(k.bytes) ? bytes.size : sizeof(k.bytes);
      std::memcpy(k.bytes, bytes.data, k.len);
    }
    return sim_.transmit(bytes);
  }

  struct Kept {
    int64_t at = 0;
    size_t len = 0;
    uint8_t bytes[48] = {};
  };
  static constexpr size_t kKeep = 4096;
  Kept kept[kKeep];  // the first kKeep frames
  size_t count = 0;
  Kept logins[kKeep / 64];  // every login (24), however late
  size_t login_count = 0;

  // The first frame at or after `from` whose body starts with `head` (after the 0D), or null.
  const Kept *find(const uint8_t *head, size_t n, size_t from = 0) const {
    for (size_t i = from; i < count; i++) {
      const Kept &k = kept[i];
      if (k.len > n && k.bytes[0] == 0x0D && std::memcmp(k.bytes + 1, head, n) == 0)
        return &k;
    }
    return nullptr;
  }

 private:
  vt::PanelSim &sim_;
};

struct FixtRig {
  vt::VirtualClock clock;
  vt::SeqRandom random;
  vt::MemStore store;
  vt::RecordingLog log;
  vt::ScriptedHttps https{clock};
  vt::ScriptedTcp tcp{clock};
  vt::PanelSim sim;
  KeepingPort port{sim};
  alignas(vcore::Core) unsigned char mem[sizeof(vcore::Core)];
  vcore::Core *core = nullptr;
  vcore::MasterConfig cfg;

  FixtRig() {
    (void) vcore::mark_first_boot(store);
    cfg.have_download_code = cfg.have_user_code = true;
    cfg.download_code[0] = 0x56;
    cfg.download_code[1] = 0x78;
    cfg.user_code[0] = 0x12;
    cfg.user_code[1] = 0x34;
    (void) vcore::save(store, vcore::BaudRecord::of(38400));
  }
  ~FixtRig() {
    if (core != nullptr)
      core->~Core();
  }
  void boot() {
    clock.now = static_cast<ms_t>(sim.now());
    core = new (mem) vcore::Core(vcore::Ports{clock, random, store, log, port, https, tcp});
    core->link().attach_master(cfg, clock.now);
  }
  void run_for(int64_t ms) { sim.run(*core, clock, sim.now() + ms); }
  // A reset: the Core gone with no park, the store's unsynced writes lost; then a boot.
  void reset_and_boot() {
    core->~Core();
    core = nullptr;
    store.crash();
    boot();
  }
  template <typename F>
  bool run_until(F done, int64_t limit_ms) {
    const int64_t end = sim.now() + limit_ms;
    while (sim.now() < end) {
      if (done())
        return true;
      sim.run(*core, clock, sim.now() + 5);
    }
    return done();
  }
  vcore::PanelMaster &master() { return core->link().master; }
};

FixtRig *fresh_fixt_rig() {
  alignas(FixtRig) static unsigned char mem[sizeof(FixtRig)];
  static FixtRig *rig = nullptr;
  if (rig != nullptr)
    rig->~FixtRig();
  rig = new (mem) FixtRig();
  return rig;
}

constexpr int64_t kDayMs = 24LL * 3600 * 1000;

}  // namespace

// F4: every login denied, 73 hours of virtual time. Three logins in the first start, none
// for the rest of the day, then three again each day: 3 after 1 h and after 23 h, 6 after
// 25 h, 9 after 49 h, 12 after 73 h. Every one carries the build's download code. And the
// mock panel's rule R11, as it now reads, holds over the whole run: never a fourth denial
// unless a full day has passed since the last one.
VT_TEST(fixt_f4_denied_master_makes_one_start_a_day_with_its_one_code) {
  FixtRig &r = *fresh_fixt_rig();
  r.sim.deny_logins = true;
  r.boot();
  const int limit = static_cast<int>(vcore::kStartLoginFailLimit);
  const struct {
    int hour;
    int logins;
  } ladder[] = {{1, limit}, {23, limit}, {25, 2 * limit}, {47, 2 * limit}, {49, 3 * limit}, {73, 4 * limit}};
  int at = 0;
  for (const auto &step : ladder) {
    r.run_for(static_cast<int64_t>(step.hour - at) * 3600 * 1000);
    at = step.hour;
    if (r.sim.logins != step.logins)
      std::printf("FAIL fixt F4: after %d h %d logins, expected %d\n", step.hour, r.sim.logins, step.logins);
    VT_CHECK(r.sim.logins == step.logins);
  }
  VT_CHECK(r.sim.logins_other_code == 0 && r.sim.logins_wrong_code == 0 && r.sim.logins_in_gap == 0);
  VT_CHECK(r.master().limited_reason() == vcore::LimitedReason::kDenied);
  // R11 of the mock panel, replayed on the logins the master wrote: a fourth denial in a row
  // only after a quiet day, and every login with the same code bytes.
  int in_row = 0;
  int64_t last = -kDayMs;
  int seen = 0;
  for (size_t i = 0; i < r.port.login_count; i++) {
    const KeepingPort::Kept &k = r.port.logins[i];
    seen++;
    if (k.at - last >= kDayMs)
      in_row = 0;
    VT_CHECK(in_row < limit);
    VT_CHECK(k.bytes[4] == 0x56 && k.bytes[5] == 0x78);
    in_row++;
    last = k.at;
  }
  VT_CHECK(seen == 4 * limit);
}

// F5, mutant m5: a command asked for while the master's own download runs is refused with
// "download in progress" and nothing of it reaches the panel, inside the session or after.
VT_TEST(fixt_f5_no_command_inside_the_masters_download) {
  FixtRig &r = *fresh_fixt_rig();
  r.sim.answer_blocks = false;  // the download stalls, so the master stays in it
  r.boot();
  VT_CHECK(r.run_until([&] { return r.master().download_mode(); }, 60000));
  VT_CHECK(r.sim.session);
  VT_CHECK(r.master().command(vcore::Command::kArmAway, vcore::Origin::kHaAction, 0, 0, r.clock.now) ==
           vcore::MasterResult::kDownloadInProgress);
  VT_CHECK(r.master().command(vcore::Command::kDisarm, vcore::Origin::kHaAction, 0, 0, r.clock.now) ==
           vcore::MasterResult::kDownloadInProgress);
  r.run_for(5 * 60000);
  VT_CHECK(r.sim.arms == 0 && r.sim.disarms == 0 && r.sim.frames_in_session_foreign == 0);
  const uint8_t a1[] = {0xA1};
  VT_CHECK(r.port.find(a1, 1) == nullptr);
}

// The partition gate (safety-gates.md S3), lockout guard: a whole start on MO-03's PowerMaster-30
// (its start-up download, then its B0 24) reads one partition by both sources, and a config
// write is allowed. tests/native/test_partitions.cpp has the rest.
VT_TEST(fixt_partition_gate_a_single_partition_start_allows_config) {
  FixtRig &r = *fresh_fixt_rig();
  r.boot();
  VT_CHECK(r.run_until([&] { return r.core->link().state.mode() == vcore::MasterMode::kPowerlink && r.master().download_done(); },
                       90000));
  r.run_for(60000);  // a status poll or two
  const vcore::PanelState &st = r.core->link().state;
  VT_CHECK(st.partitions() == 1);
  VT_CHECK(!st.partitioned());
  VT_CHECK(vcore::cfg_check_safe(st, true, r.clock.now) == vcore::CfgCode::kOk);
}

// F5, mutant m12: a bypass goes with the download code (B0 00 19 ... <download code>, MO-21),
// never with the user code. The panel model has the zone after the start's download.
VT_TEST(fixt_f5_bypass_carries_the_download_code) {
  FixtRig &r = *fresh_fixt_rig();
  r.boot();
  VT_CHECK(r.run_until([&] { return r.core->link().state.mode() == vcore::MasterMode::kPowerlink && r.master().download_done(); },
                       90000));
  const size_t before = r.port.count;
  VT_CHECK(r.master().command(vcore::Command::kBypassOn, vcore::Origin::kHaAction, 1, 0, r.clock.now) ==
           vcore::MasterResult::kSuccess);
  r.run_for(3000);
  const uint8_t head[] = {0xB0, 0x00, 0x19};
  const KeepingPort::Kept *k = r.port.find(head, sizeof(head), before);
  VT_CHECK(k != nullptr);
  if (k != nullptr) {
    // 0D B0 00 19 0F <code lo> <code hi> ...
    VT_CHECK(k->len > 7 && k->bytes[5] == 0x56 && k->bytes[6] == 0x78);
    VT_CHECK(!(k->bytes[5] == 0x12 && k->bytes[6] == 0x34));
  }
}

// F3, MO-40, MO-41 and MO-44: every download stalls, the start ends in Standard with
// download_failed. The panel reads disarmed, so Home Assistant must show disarmed, as
// pyvisonic does, not unknown. The walker shows unknown there because it feeds none of the
// firmware's own logins in that region; this proves which side that was.
VT_TEST(fixt_f3_standard_after_a_failed_start_shows_the_panels_state) {
  FixtRig &r = *fresh_fixt_rig();
  r.sim.answer_blocks = false;
  r.boot();
  VT_CHECK(r.run_until([&] { return r.master().limited_reason() == vcore::LimitedReason::kDownloadFailed; }, 10 * 60000));
  VT_CHECK(r.core->link().state.mode() == vcore::MasterMode::kStandard);
  r.run_for(60000);  // the status that follows the EXIT, and a poll or two
  const vcore::HaState ha = r.core->link().state.ha_state();
  if (ha != vcore::HaState::kDisarmed)
    std::printf("FAIL fixt F3: Standard after a failed start shows %s, the panel reads disarmed\n", vcore::ha_state_name(ha));
  VT_CHECK(ha == vcore::HaState::kDisarmed);
  // Commands still work there with the build's code (BR-29).
  VT_CHECK(r.master().command(vcore::Command::kArmAway, vcore::Origin::kHaAction, 0, 0, r.clock.now) == vcore::MasterResult::kSuccess);
  VT_CHECK(r.run_until([&] { return r.sim.arms == 1; }, 3000));
}

// F3, MO-14 and MO-49: the panel is in a download (status 07, another master's session) when
// the firmware boots. No login while it reads so; once the panel is disarmed again the start
// runs as BR-01, two logins, and reaches PowerLink. The walker cannot judge this region: the
// trace's logins are the oracle's own.
VT_TEST(fixt_f3_no_login_while_the_panel_is_in_a_download_at_boot) {
  FixtRig &r = *fresh_fixt_rig();
  r.sim.status = 0x07;
  r.boot();
  r.run_for(3 * 60000);
  VT_CHECK(r.sim.logins == 0);
  VT_CHECK(r.core->link().state.mode() != vcore::MasterMode::kPowerlink);
  r.sim.status = 0x00;
  r.sim.say_status(r.sim.now() + 10);
  VT_CHECK(r.run_until([&] { return r.core->link().state.mode() == vcore::MasterMode::kPowerlink; }, 5 * 60000));
  VT_CHECK(r.sim.logins == 2 && r.sim.logins_in_gap == 0 && r.sim.logins_other_code == 0);
}

// F5, G-K11: the automatic refresh opens one session pass an hour, a failed one too. A
// setting that needs a session and a panel that never answers the login: in the first hour
// one pass (its attempts), in the second one more. The suite's gate test read both of its
// settings in the first pass, so an engine with no hourly share passed it.
VT_TEST(fixt_f5_automatic_session_passes_keep_to_one_an_hour) {
  vt::CfgRig rig(true);
  static const char *const kKeys[] = {"EE_MIC_AGC_ENABLE"};  // no proven index: sessions
  rig.options.entity_keys = kKeys;
  rig.options.entity_count = 1;
  rig.engine->~CfgEngine();
  rig.engine = new (rig.engine_storage) vcore::CfgEngine(rig.exec, rig.ops, rig.line, rig.state, rig.options);
  rig.engine->attach();
  rig.panel.drop_login_replies = 1000;
  auto run_hours = [&](ms_t from, ms_t to) {
    for (ms_t t = from; t < to; t += 1000) {
      (void) rig.engine->poll(rig.now);
      rig.run_for(1000, 50);
      if (t % 4000 == 0)
        rig.decode(0x00);
    }
  };
  run_hours(0, 3600000 - 60000);
  VT_CHECK(rig.engine->stats().auto_session_passes == 1);
  VT_CHECK(rig.panel.count(vt::Asked::kLogin) <= static_cast<size_t>(vcore::kEngineMaxAttempts));
  run_hours(3600000 - 60000, 2 * 3600000 - 60000);
  VT_CHECK(rig.engine->stats().auto_session_passes == 2);
  VT_CHECK(rig.panel.count(vt::Asked::kLogin) <= static_cast<size_t>(2 * vcore::kEngineMaxAttempts));
}

namespace {

// 0D body <checksum> 0A, and two checksum bytes for F4. The decoder checks no checksum of
// its own (the reader did).
size_t whole(const uint8_t *body, size_t n, uint8_t *out) {
  out[0] = 0x0D;
  std::memcpy(out + 1, body, n);
  size_t at = 1 + n;
  out[at++] = 0x00;
  if (body[0] == 0xF4)
    out[at++] = 0x00;
  out[at++] = 0x0A;
  return at;
}

uint16_t f4_crc(const uint8_t *b, size_t n) {
  uint16_t crc = 0;
  for (size_t i = 0; i < n; i++) {
    crc = static_cast<uint16_t>(crc ^ (b[i] << 8));
    for (int k = 0; k < 8; k++)
      crc = (crc & 0x8000) != 0 ? static_cast<uint16_t>((crc << 1) ^ 0x1021) : static_cast<uint16_t>(crc << 1);
  }
  return crc;
}

// One picture file of 300 bytes in three chunks; `skip` makes the second chunk's sequence
// jump one step. Returns the image acknowledgement the decoder owes: 0 good, 1 send again.
int picture_ack(vt::Rig &rig, bool skip) {
  vcore::PanelLink &link = rig.core.link();
  link.state.set_up(true);
  link.state.set_mode(vcore::MasterMode::kPowerlink);
  link.state.zone_rw(4)->present = true;
  link.decoder.set_reassemble_every_capture(true);
  link.decoder.clear_flags();
  uint8_t file[300];
  for (size_t i = 0; i < sizeof(file); i++)
    file[i] = static_cast<uint8_t>(i * 7);
  file[0] = 0xFF;
  file[1] = 0xD8;  // a JPEG start, so that it is a picture
  const uint16_t crc = f4_crc(file, sizeof(file));
  uint8_t seq = 0x00;
  const uint8_t h[] = {0xF4, 0x03, 0x00, seq, 0x0D, 0x00, 0x04, 0x31, 0x01, 0, 0, 0, 1, 0x2C, 0x01, 1,
                       static_cast<uint8_t>(crc & 0xFF), static_cast<uint8_t>(crc >> 8)};
  uint8_t frame[160];
  const ms_t now = rig.clock.now_ms();
  link.decoder.on_panel_frame(vcore::ByteView(frame, whole(h, sizeof(h), frame)), now);
  for (size_t at = 0; at < sizeof(file); at += 100) {
    seq = static_cast<uint8_t>(seq + ((skip && at == 100) ? 0x20 : 0x10));
    uint8_t d[105] = {0xF4, 0x05, 0x00, seq, 100};
    std::memcpy(d + 5, file + at, 100);
    link.decoder.on_panel_frame(vcore::ByteView(frame, whole(d, sizeof(d), frame)), now);
  }
  const vcore::PanelDecoder::Flags &f = link.decoder.flags();
  return f.image_ack_due ? f.image_ack_status : -1;
}

// B0 03 24 with the given partition status and flags byte, on 14 Mar 2026 at 09:26:53.
void b0_24(vt::Rig &rig, uint8_t status, uint8_t flags) {
  const uint8_t body[] = {0xB0, 0x03, 0x24, 0x1A, 0xFF, 0x08, 0xFF, 0x15, 0, 0, 0, 0, 0, 0, 0, 0,
                          53, 26, 9, 14, 3, 26, 0x00, 0x00, 0x01, status, flags, 0x00, 0x00, 0x42, 0x43};
  uint8_t frame[48];
  rig.core.link().decoder.on_panel_frame(vcore::ByteView(frame, whole(body, sizeof(body), frame)), rig.clock.now_ms());
}

// The same with the panel's control byte (panel_data[4] of pyvisonic's _decode_24) given.
void b0_24_control(vt::Rig &rig, uint8_t status, uint8_t flags, uint8_t control) {
  const uint8_t body[] = {0xB0, 0x03, 0x24, 0x1A, 0xFF, 0x08, 0xFF, 0x15, 0, 0, 0, 0, control, 0, 0, 0,
                          53, 26, 9, 14, 3, 26, 0x00, 0x00, 0x01, status, flags, 0x00, 0x00, 0x42, 0x43};
  uint8_t frame[48];
  rig.core.link().decoder.on_panel_frame(vcore::ByteView(frame, whole(body, sizeof(body), frame)), rig.clock.now_ms());
}

}  // namespace

// haent: `Panel trouble` is pyvisonic's determine_trouble() != none
// (py_partition_state.py:293-303), and the view now says which kind and which input set it,
// so that `Trouble detail` and the `status` action can name the bit. The inputs: the
// partition flags' bit 0x04 (py_partition_state.py:446-453), the B0 24 control byte's 0x02
// (battery) and 0x20 (communication) (py_visonic_message_b0_chunk.py:331-334), and the
// trouble events. The precedence is pyvisonic's: an event's kind, then communication, then
// battery, then general.
VT_TEST(haent_panel_trouble_names_its_kind_and_source_as_pyvisonic_does) {
  vt::Rig rig;
  vcore::PanelLink &link = rig.core.link();
  link.state.set_up(true);
  link.state.set_mode(vcore::MasterMode::kPowerlink);
  const vcore::PanelView &view = link.model.view();
  const auto step = [&](uint8_t flags, uint8_t control) {
    b0_24_control(rig, 0x04, flags, control);
    link.model.refresh(rig.clock.now_ms());
  };
  step(0x81, 0x00);  // armed home, ready, nothing else
  VT_CHECK(view.trouble_known && !view.trouble);
  VT_CHECK(view.trouble_kind == vcore::TroubleKind::kNone && view.trouble_sources == 0);
  step(0x85, 0x00);  // the partition's trouble bit, as the panel sets it for a device's trouble
  VT_CHECK(view.trouble && view.trouble_kind == vcore::TroubleKind::kGeneral);
  VT_CHECK(view.trouble_sources == vcore::kTroubleFromStatusFlag);
  step(0x85, 0x02);  // and the control byte's battery bit: battery wins over general
  VT_CHECK(view.trouble && view.trouble_kind == vcore::TroubleKind::kBattery);
  VT_CHECK(view.trouble_sources == (vcore::kTroubleFromStatusFlag | vcore::kTroubleFromPanelBattery));
  step(0x81, 0x22);  // communication wins over battery
  VT_CHECK(view.trouble && view.trouble_kind == vcore::TroubleKind::kCommunication);
  VT_CHECK(view.trouble_sources == (vcore::kTroubleFromPanelBattery | vcore::kTroubleFromPanelComm));
  step(0x81, 0x40);  // the panel's own tamper is not trouble, in pyvisonic or here
  VT_CHECK(!view.trouble && view.trouble_kind == vcore::TroubleKind::kNone && view.trouble_sources == 0);
  // A trouble event latches its kind until its restore, whatever the bits say.
  link.state.update_panel_state(0x2B /* AC fail */, 0, rig.clock.now_ms());
  link.model.refresh(rig.clock.now_ms());
  VT_CHECK(view.trouble && view.trouble_kind == vcore::TroubleKind::kPower);
  VT_CHECK(view.trouble_sources == vcore::kTroubleFromEvent);
  link.state.update_panel_state(0x2C /* AC restore */, 0, rig.clock.now_ms());
  link.model.refresh(rig.clock.now_ms());
  VT_CHECK(!view.trouble && view.trouble_sources == 0);
}

// F5, decoder: a chunk whose sequence is not the next one refuses the file with status 1, so
// the panel sends it again. In sequence, the same bytes are acknowledged good.
VT_TEST(fixt_f5_a_picture_chunk_out_of_sequence_refuses_the_file) {
  {
    vt::Rig rig;
    VT_CHECK(picture_ack(rig, false) == 0);
  }
  {
    vt::Rig rig;
    VT_CHECK(picture_ack(rig, true) == 1);
  }
}

// F5, decoder: B0 24's partition counts only when bit 7 of its flags marks it valid
// (py_visonic_message_base.py:183-218). An invalid one leaves the state as it was.
VT_TEST(fixt_f5_a_b0_24_partition_not_marked_valid_changes_nothing) {
  vt::Rig rig;
  vcore::PanelLink &link = rig.core.link();
  link.state.set_up(true);
  link.state.set_mode(vcore::MasterMode::kPowerlink);
  b0_24(rig, 0x00, 0x81);
  VT_CHECK(link.state.status() == vcore::PartitionStatus::kDisarmed);
  b0_24(rig, 0x05, 0x01);
  VT_CHECK(link.state.status() == vcore::PartitionStatus::kDisarmed);
  b0_24(rig, 0x05, 0x81);
  VT_CHECK(link.state.status() == vcore::PartitionStatus::kArmedAway);
}

// ---------------------------------------------------------------------------- failure modes

// reset_mid_session: the ESP32 resets inside the master's download session (the 3E reads
// running, the panel's session open). After the reset the master does not resume it: it ends
// the panel's session with its boot EXIT, waits the gap, logs in again and downloads the
// whole image; nothing is written into the old session. The panel model after the reboot is
// the one a clean start gives.
VT_TEST(fm_reset_mid_session_nothing_is_half_written_and_the_session_restarts_clean) {
  size_t clean_zones = 0;
  {
    FixtRig &clean = *fresh_fixt_rig();
    clean.boot();
    VT_CHECK(clean.run_until([&] { return clean.core->link().state.mode() == vcore::MasterMode::kPowerlink; }, 90000));
    clean_zones = clean.core->link().state.zone_count();
  }
  FixtRig &r = *fresh_fixt_rig();
  r.boot();
  VT_CHECK(r.run_until([&] { return r.master().download_mode() && r.sim.session; }, 60000));
  r.run_for(1500);  // some blocks read
  const int logins_before = r.sim.logins;
  r.reset_and_boot();
  const size_t frames_before = r.port.count;
  VT_CHECK(r.run_until([&] { return r.core->link().state.mode() == vcore::MasterMode::kPowerlink && r.master().download_done(); }, 120000));
  // The first frame of the new boot is not a block read into the old session.
  const uint8_t block[] = {0x3E};
  const KeepingPort::Kept *first_read = r.port.find(block, 1, frames_before);
  const uint8_t login[] = {0x24};
  const KeepingPort::Kept *first_login = r.port.find(login, 1, frames_before);
  VT_CHECK(first_read != nullptr && first_login != nullptr && first_login->at <= first_read->at);
  // The first frame of the new boot lands in the panel's open session, which the master cannot
  // know of (the mock panel's R09: a session somebody else left open ends with no breach). It
  // must be no session frame: no block read, no memory write, no login.
  VT_CHECK(r.port.count > frames_before);
  if (r.port.count > frames_before) {
    const uint8_t type = r.port.kept[frames_before].bytes[1];
    std::printf("     reset mid session: the first frame after the boot is %02x\n", type);
    VT_CHECK(type != 0x3E && type != 0x3D && type != 0x24 && type != 0x09);
  }
  VT_CHECK(r.sim.logins == logins_before + 2 && r.sim.logins_in_gap == 0 && r.sim.frames_in_session_foreign <= 1);
  VT_CHECK(!r.sim.session && r.sim.time_writes == 0);
  VT_CHECK(r.core->link().state.zone_count() == clean_zones && clean_zones > 0);
}

namespace {

// The integration's arena with the decoder, as test_cloud_side.cpp drives it: one picture
// file (header, then three chunks of 100 bytes), or only its first `chunks` chunks.
struct ArenaRig {
  vt::Rig rig;
  vcore::CloudSide side{rig.core};
  uint8_t seq = 0;

  ArenaRig() {
    vcore::PanelLink &link = rig.core.link();
    link.state.set_up(true);
    link.state.set_mode(vcore::MasterMode::kPowerlink);
    link.state.zone_rw(4)->present = true;
    link.decoder.set_reassemble_every_capture(true);
    (void) side.start(vcore::CloudUplinkConfig(), false, rig.clock.now_ms());
  }
  void send(uint8_t uid, uint8_t id, bool last, uint8_t fill, int chunks = 3) {
    vcore::PanelLink &link = rig.core.link();
    uint8_t file[300];
    std::memset(file, fill, sizeof(file));
    std::memcpy(file, "RIFF\0\0\0\0WAVE", 12);  // kept as a clip whatever its id, as test_cloud_side.cpp does
    const uint16_t crc = f4_crc(file, sizeof(file));
    const uint8_t h[] = {0xF4, 0x03, 0x00, seq, 0x0D, 0x00, 0x04, uid, id, 0, 0, 0, static_cast<uint8_t>(last ? 1 : 0), 0x2C, 0x01, 2,
                         static_cast<uint8_t>(crc & 0xFF), static_cast<uint8_t>(crc >> 8)};
    uint8_t frame[160];
    const ms_t now = rig.clock.now_ms();
    link.decoder.on_panel_frame(vcore::ByteView(frame, whole(h, sizeof(h), frame)), now);
    for (int c = 0; c < chunks; c++) {
      seq = static_cast<uint8_t>(seq + 0x10);
      uint8_t d[105] = {0xF4, 0x05, 0x00, seq, 100};
      std::memcpy(d + 5, file + 100 * c, 100);
      link.decoder.on_panel_frame(vcore::ByteView(frame, whole(d, sizeof(d), frame)), now);
    }
    seq = static_cast<uint8_t>(seq + 0x10);
  }
  int ack() {
    const vcore::PanelDecoder::Flags &f = rig.core.link().decoder.flags();
    return f.image_ack_due ? f.image_ack_status : -1;
  }
};

ArenaRig *fresh_arena(ArenaRig *&slot) {
  if (slot != nullptr)
    slot->~ArenaRig();
  alignas(ArenaRig) static unsigned char mem[2][sizeof(ArenaRig)];
  static int turn = 0;
  slot = new (mem[turn ^= 1]) ArenaRig();
  return slot;
}

}  // namespace

// reset_mid_image: the ESP32 resets with a picture half received. The half file is gone with
// the RAM and is neither offered nor posted; the rest of it, arriving after the boot with no
// header, is taken for nothing and earns no acknowledgement, so the panel's resend regime
// sends the file again; that resend, and the next file, are kept, acknowledged good and
// offered once each.
VT_TEST(fm_reset_mid_image_the_half_capture_is_dropped_and_the_next_one_posts) {
  ArenaRig *before = nullptr;
  ArenaRig *r = fresh_arena(before);
  r->send(0x41, 1, false, 0xA1, 1);  // the header and one chunk of three
  VT_CHECK(r->side.stats().files == 0 && r->side.stats().offered == 0);
  // The reset: a new Core, a new arena, nothing kept.
  ArenaRig *after = nullptr;
  r->~ArenaRig();
  r = fresh_arena(after);
  r->rig.core.link().decoder.clear_flags();
  // The rest of the interrupted file, with no header: ignored, no acknowledgement owed.
  {
    vcore::PanelLink &link = r->rig.core.link();
    uint8_t frame[160];
    for (uint8_t s = 0x20; s <= 0x30; s = static_cast<uint8_t>(s + 0x10)) {
      uint8_t d[105] = {0xF4, 0x05, 0x00, s, 100};
      link.decoder.on_panel_frame(vcore::ByteView(frame, whole(d, sizeof(d), frame)), r->rig.clock.now_ms());
    }
  }
  VT_CHECK(r->ack() == -1);
  VT_CHECK(r->side.stats().files == 0);
  // The panel sends it again, whole, then the last file of the capture.
  r->send(0x41, 1, false, 0xA1);
  VT_CHECK(r->ack() == 0);
  r->rig.core.link().decoder.clear_flags();
  r->send(0x41, 2, true, 0xA2);
  VT_CHECK(r->ack() == 0);
  VT_CHECK(r->side.stats().files == 2 && r->side.stats().offered == 2 && r->side.stats().duplicates == 0);
}

// capture_cap_hit: more pictures than the store holds while Home Assistant reads both slots.
// The third file finds no slot: it is counted, nothing is written into the two files being
// read, and the acknowledgement is held only while no slot could take it (the pacer) and
// goes as soon as one is free, so the panel is answered.
VT_TEST(fm_capture_cap_hit_overflow_is_counted_and_the_panel_is_still_acknowledged) {
  ArenaRig *slot = nullptr;
  ArenaRig *r = fresh_arena(slot);
  r->send(0x42, 1, false, 0xB1);
  r->send(0x42, 2, false, 0xB2);
  vcore::CaptureFile list[8];
  VT_CHECK(r->side.shelf().list(list, 8) == 2);
  const ms_t now = r->rig.clock.now_ms();
  vcore::CaptureFile a, b;
  VT_CHECK(r->side.shelf().pin(list[0].capture_id, list[0].index, now + 4000, &a));
  VT_CHECK(r->side.shelf().pin(list[1].capture_id, list[1].index, now + 4000, &b));
  uint8_t keep0[300], keep1[300];
  std::memcpy(keep0, r->side.slot_bytes(0).data, sizeof(keep0));
  std::memcpy(keep1, r->side.slot_bytes(1).data, sizeof(keep1));
  VT_CHECK(!r->side.may_ack(now));  // the pacer holds the acknowledgement of the second
  r->send(0x42, 3, true, 0xB3);
  VT_CHECK(r->side.stats().no_slot >= 1);
  VT_CHECK(std::memcmp(keep0, r->side.slot_bytes(0).data, sizeof(keep0)) == 0);
  VT_CHECK(std::memcmp(keep1, r->side.slot_bytes(1).data, sizeof(keep1)) == 0);
  VT_CHECK(r->side.stats().files == 2);
  // A read ends: the acknowledgement may go at once.
  r->side.shelf().unpin(a.capture_id, a.index, true);
  VT_CHECK(r->side.may_ack(now));
}

// cloud_down_session: the cloud refuses every session connection and every HTTPS job. The
// uplink says the panel is offline after three failed keep-alives (T-K04, about 30 s at the
// 10 s retry, well inside the 4 minutes after which the app shows it), redials with a
// growing backoff up to 5 minutes, and the panel side does not notice: the master reaches
// PowerLink and an arm and a disarm go through.
VT_TEST(fm_cloud_down_the_session_goes_offline_on_time_and_redials) {
  FixtRig &r = *fresh_fixt_rig();
  r.boot();
  alignas(vcore::CloudSide) static unsigned char side_mem[sizeof(vcore::CloudSide)];
  vcore::CloudSide *side = new (side_mem) vcore::CloudSide(*r.core);
  vcore::CloudUplinkConfig up;
  up.host = "127.0.0.1";
  up.port = 5001;
  up.https_port = 8443;
  up.panel_id = "1a2b3c";
  VT_CHECK(side->start(up, true, r.clock.now) == vcore::Status::kOk);
  uint32_t dial_at[64];
  uint32_t dials_seen = 0;
  bool offline_said = false;
  int64_t offline_at = -1;
  const int64_t start = r.sim.now();
  const int64_t end = start + 3600LL * 1000;
  while (r.sim.now() < end) {
    r.tcp.connect_fails = true;  // every dial refused
    r.https.plan(3600000, vcore::Status::kLinkDown, "");  // each keep-alive ends at its own limit
    (void) r.tcp.deliver_due(*r.core, static_cast<ms_t>(r.sim.now()));
    (void) r.https.deliver_due(*r.core, static_cast<ms_t>(r.sim.now()));
    const uint32_t dials = side->uplink().link().stats().dials;
    while (dials_seen < dials && dials_seen < 64)
      dial_at[dials_seen++] = static_cast<uint32_t>(r.sim.now() - start);
    if (!offline_said && side->uplink().jobs().stats().poll_failures_in_a_row >= vcore::kKeepAliveWarnAfter) {
      offline_said = true;
      offline_at = r.sim.now() - start;
    }
    r.run_for(100);
  }
  VT_CHECK(offline_said && offline_at <= 240000);
  VT_CHECK(side->uplink().jobs().stats().polls_ok == 0);
  // The backoff: from 5 s, never shorter than the gap before it (a little slack for the
  // 100 ms steps), at most 5 minutes; in an hour about twenty dials, not hundreds.
  VT_CHECK(dials_seen >= 8 && dials_seen <= 30);
  for (uint32_t i = 2; i < dials_seen; i++) {
    const uint32_t gap = dial_at[i] - dial_at[i - 1];
    const uint32_t before = dial_at[i - 1] - dial_at[i - 2];
    VT_CHECK(gap + 200 >= before && gap <= vcore::kCloudBackoffMaxMs + 1000);
  }
  // The panel side: PowerLink, and an arm and a disarm through the master.
  VT_CHECK(r.core->link().state.mode() == vcore::MasterMode::kPowerlink);
  VT_CHECK(r.master().command(vcore::Command::kArmAway, vcore::Origin::kHaAction, 0, 0, r.clock.now) == vcore::MasterResult::kSuccess);
  VT_CHECK(r.run_until([&] { return r.sim.arms == 1; }, 3000));
  VT_CHECK(r.master().command(vcore::Command::kDisarm, vcore::Origin::kHaAction, 0, 0, r.clock.now) == vcore::MasterResult::kSuccess);
  VT_CHECK(r.run_until([&] { return r.sim.disarms == 1; }, 3000));
  side->~CloudSide();
}

// haent: `Cloud link` is the truth of the cloud as the cloud sees it. The session port refuses
// every dial (the panel's short sessions are down between talks anyway) while the keep-alive
// on the HTTPS port works: the cloud shows the panel online, so the model's cloud link is on.
// Then the keep-alive fails too: the link stays on until the cloud's own offline timer
// (kCloudHealthyMs, 240 s after the last good keep-alive) has run out, then goes off. Before
// haent nothing fed the model's cloud fields and the entity read off all night.
VT_TEST(haent_cloud_link_follows_the_keepalive_and_the_cloud_offline_timer) {
  FixtRig &r = *fresh_fixt_rig();
  r.boot();
  alignas(vcore::CloudSide) static unsigned char side_mem[sizeof(vcore::CloudSide)];
  vcore::CloudSide *side = new (side_mem) vcore::CloudSide(*r.core);
  vcore::CloudUplinkConfig up;
  up.host = "127.0.0.1";
  up.port = 5001;
  up.https_port = 8443;
  up.panel_id = "1a2b3c";
  VT_CHECK(side->start(up, true, r.clock.now) == vcore::Status::kOk);
  static const char kKaOk[] = "HTTP/1.1 200 OK\r\nContent-Length: 14\r\nConnection: close\r\n\r\n{\"ka_time\":60}";
  bool fail_https = false;
  const auto drive = [&](int64_t ms) {
    const int64_t end = r.sim.now() + ms;
    while (r.sim.now() < end) {
      r.tcp.connect_fails = true;
      if (fail_https)
        r.https.plan(50, vcore::Status::kLinkDown, "");
      else
        r.https.plan(50, vcore::Status::kOk, kKaOk);
      (void) r.tcp.deliver_due(*r.core, static_cast<ms_t>(r.sim.now()));
      (void) r.https.deliver_due(*r.core, static_cast<ms_t>(r.sim.now()));
      r.run_for(100);
    }
  };
  const vcore::PanelView &view = r.core->link().model.view();
  VT_CHECK(r.run_until([&] { return r.core->link().state.mode() == vcore::MasterMode::kPowerlink; }, 120000));
  drive(90000);
  VT_CHECK(side->uplink().jobs().stats().polls_ok >= 1);
  VT_CHECK(!side->uplink().link().up());
  VT_CHECK(view.cloud_link);
  VT_CHECK(view.cloud == vcore::CloudStage::kKeepAliveOk);
  // The keep-alive fails from now on. Three failures say so in the stage at once; the link
  // holds until 240 s after the last good keep-alive, as the cloud's own timer does.
  ms_t last_ok = 0;
  VT_CHECK(side->uplink().jobs().stats().have_poll_ok);
  fail_https = true;
  last_ok = side->uplink().jobs().stats().last_poll_ok_ms;
  drive(60000);
  VT_CHECK(side->uplink().jobs().stats().poll_failures_in_a_row >= vcore::kKeepAliveWarnAfter);
  VT_CHECK(view.cloud == vcore::CloudStage::kErrorKeepAlive);
  VT_CHECK(r.clock.now - last_ok < vcore::kCloudHealthyMs && view.cloud_link);
  drive(static_cast<int64_t>(vcore::kCloudHealthyMs));
  VT_CHECK(!view.cloud_link);
  VT_CHECK(view.cloud == vcore::CloudStage::kErrorKeepAlive);
  side->~CloudSide();
}

// haent (verifier): `Cloud state` follows the session itself while no keep-alive has worked.
// Every keep-alive goes unanswered until its own limit, and the words are judged only while fewer than kKeepAliveWarnAfter
// have failed in a row, so neither keep-alive word can show. The far
// end takes the dial and never answers: the session is up (in_session, link on), our frame
// goes unacknowledged, the session ends (error_no_ack, link off: nothing ever worked), and
// the next dial follows (connecting). It fails if CloudSide::feed stops passing the link's
// state or its last close reason to cloud_health().
VT_TEST(haent_cloud_state_follows_the_session_when_no_keepalive_has_worked) {
  FixtRig &r = *fresh_fixt_rig();
  r.boot();
  alignas(vcore::CloudSide) static unsigned char side_mem[sizeof(vcore::CloudSide)];
  vcore::CloudSide *side = new (side_mem) vcore::CloudSide(*r.core);
  vcore::CloudUplinkConfig up;
  up.host = "127.0.0.1";
  up.port = 5001;
  up.https_port = 8443;
  up.panel_id = "1a2b3c";
  VT_CHECK(side->start(up, true, r.clock.now) == vcore::Status::kOk);
  r.tcp.echo = false;
  const vcore::PanelView &view = r.core->link().model.view();
  VT_CHECK(r.run_until([&] { return r.core->link().state.mode() == vcore::MasterMode::kPowerlink; }, 120000));
  bool saw_session = false;
  bool saw_no_ack = false;
  bool saw_redial = false;
  bool wrong = false;
  // The view is written once per loop pass, before the link moves in that pass, so a word is
  // judged only once the link has held its state for a whole 100 ms step.
  vcore::CloudLinkState was = vcore::CloudLinkState::kOff;
  const int64_t end = r.sim.now() + 60000;
  while (r.sim.now() < end && !saw_redial) {
    r.https.plan(3600000, vcore::Status::kLinkDown, "");  // each keep-alive ends at its own limit
    (void) r.tcp.deliver_due(*r.core, static_cast<ms_t>(r.sim.now()));
    (void) r.https.deliver_due(*r.core, static_cast<ms_t>(r.sim.now()));
    r.run_for(100);
    const vcore::CloudLink &l = side->uplink().link();
    if (side->uplink().jobs().stats().poll_failures_in_a_row >= vcore::kKeepAliveWarnAfter)
      break;  // the keep-alive's error word outranks the session's from here on
    const bool held = l.state() == was;
    was = l.state();
    if (!held)
      continue;
    if (l.up()) {
      if (saw_no_ack)
        saw_redial = true;
      saw_session = true;
      wrong = wrong || view.cloud != vcore::CloudStage::kInSession || !view.cloud_link;
    } else if (saw_session && l.state() == vcore::CloudLinkState::kWaiting && l.last_close() == vcore::CloudClose::kNoAck) {
      saw_no_ack = true;
      wrong = wrong || view.cloud != vcore::CloudStage::kErrorNoAck || view.cloud_link;
    } else if (saw_no_ack && l.state() == vcore::CloudLinkState::kConnecting) {
      wrong = wrong || view.cloud != vcore::CloudStage::kConnecting;
    }
  }
  VT_CHECK(side->uplink().jobs().stats().polls_ok == 0);
  VT_CHECK(saw_session && saw_no_ack && saw_redial);
  VT_CHECK(!wrong);
  side->~CloudSide();
}

// The whole of the failover through CloudSide, with a panel in PowerLink: the network in use
// decides whether the session port and the keep-alive work. It fails if CloudSide stops feeding
// the policy, stops telling the adapter, or stops the link's redial at the move.
namespace {
struct FakeBearers final : public vcore::BearerPort {
  bool up[2] = {true, true};
  bool cloud[2] = {true, true};  // the control centre is there behind this network
  vcore::Bearer active = vcore::Bearer::kBackup;  // wrong on purpose: start must select
  uint32_t selects = 0, probes = 0;
  bool probing = false;
  bool works() const {
    const size_t i = active == vcore::Bearer::kBackup ? 1 : 0;
    return up[i] && cloud[i];
  }
  bool link_up(vcore::Bearer b) override { return up[b == vcore::Bearer::kBackup ? 1 : 0]; }
  void select(vcore::Bearer b) override {
    active = b;
    selects++;
  }
  bool probe_start() override {
    probes++;
    probing = up[0];
    return probing;
  }
  bool probe_take(bool *reached) override {
    if (!probing)
      return false;
    probing = false;
    *reached = cloud[0];
    return true;
  }
};
}  // namespace

VT_TEST(lte_cloud_side_moves_redials_and_returns) {
  FixtRig &r = *fresh_fixt_rig();
  r.boot();
  alignas(vcore::CloudSide) static unsigned char side_mem[sizeof(vcore::CloudSide)];
  vcore::CloudSide *side = new (side_mem) vcore::CloudSide(*r.core);
  static FakeBearers net;
  net = FakeBearers();
  vcore::CloudUplinkConfig up;
  up.host = "127.0.0.1";
  up.port = 5001;
  up.https_port = 8443;
  up.panel_id = "1a2b3c";
  VT_CHECK(side->start(up, true, r.clock.now) == vcore::Status::kOk);
  vcore::BearerConfig cfg;
  side->set_bearers(&net, cfg, r.clock.now);
  VT_CHECK(net.active == vcore::Bearer::kPrimary && net.selects == 1);
  static const char kKaOk[] = "HTTP/1.1 200 OK\r\nContent-Length: 14\r\nConnection: close\r\n\r\n{\"ka_time\":60}";
  ms_t selected_at = 0, dialled_at = 0;
  const auto drive = [&](int64_t ms) {
    const int64_t end = r.sim.now() + ms;
    while (r.sim.now() < end) {
      r.tcp.connect_fails = !net.works();
      if (net.works())
        r.https.plan(50, vcore::Status::kOk, kKaOk);
      else
        r.https.plan(50, vcore::Status::kLinkDown, "");
      (void) r.tcp.deliver_due(*r.core, static_cast<ms_t>(r.sim.now()));
      (void) r.https.deliver_due(*r.core, static_cast<ms_t>(r.sim.now()));
      const uint32_t selects = net.selects, dials = r.tcp.connects;
      r.run_for(100);
      if (net.selects != selects)
        selected_at = r.clock.now;
      if (r.tcp.connects != dials && selected_at != 0 && dialled_at < selected_at)
        dialled_at = r.clock.now;
    }
  };
  VT_CHECK(r.run_until([&] { return r.core->link().state.mode() == vcore::MasterMode::kPowerlink; }, 120000));
  drive(120000);
  VT_CHECK(side->uplink().jobs().stats().polls_ok >= 1);
  VT_CHECK(net.selects == 1 && net.probes == 0);  // a healthy Wi-Fi is left alone

  // Wi-Fi stays associated, the way out is gone.
  net.cloud[0] = false;
  const ms_t lost = r.clock.now;
  const uint32_t polls = side->uplink().jobs().stats().polls_ok;
  drive(150000);
  VT_CHECK(net.active == vcore::Bearer::kBackup && net.selects == 2);
  VT_CHECK(selected_at - lost < 140000);
  VT_CHECK(dialled_at >= selected_at && dialled_at - selected_at <= 500);  // no backoff carried over
  VT_CHECK(side->uplink().jobs().stats().polls_ok > polls);
  VT_CHECK(r.core->link().model.view().cloud_link);  // the cloud never saw the panel go

  // Not before Wi-Fi is proven, and then back.
  drive(static_cast<int64_t>(cfg.stay_ms) + 60000);
  VT_CHECK(net.active == vcore::Bearer::kBackup && net.probes > 3);
  net.cloud[0] = true;
  drive(static_cast<int64_t>(cfg.stay_ms));
  VT_CHECK(net.active == vcore::Bearer::kPrimary && net.selects == 3);
  VT_CHECK(r.core->link().model.view().cloud_link);

  VT_CHECK(side->bearer().active() == vcore::Bearer::kPrimary);
  side->~CloudSide();
}

// baud_mismatch: the store says 38400, the panel talks at 9600. What the master reads at the
// wrong rate is noise; it acts on none of it (no acknowledgement, no state, no event), finds
// the rate by the rule (the other rate after its probe went unanswered) and reaches PowerLink.
VT_TEST(fm_baud_mismatch_the_master_finds_the_rate_and_acts_on_nothing_garbled) {
  FixtRig &r = *fresh_fixt_rig();
  r.sim.baud = 9600;
  r.boot();
  vt::SeqRandom noise{0x9600};
  int64_t switched = -1;
  const int64_t start = r.sim.now();
  while (r.sim.now() < start + 60000 && switched < 0) {
    // What a 38400 baud reader makes of a 9600 baud line: bytes, never a whole good frame.
    uint8_t junk[16];
    for (uint8_t &b : junk)
      b = static_cast<uint8_t>(noise.next_u32() & 0xFF);
    r.core->on_bytes(vcore::Dir::kFromPanel, vcore::ByteView(junk, sizeof(junk)), static_cast<ms_t>(r.sim.now()));
    r.run_for(200);
    if (r.port.baud == 9600)
      switched = r.sim.now() - start;
    else
      VT_CHECK(!r.core->link().state.state_known());  // nothing decoded from the noise
  }
  VT_CHECK(switched > 0);
  // Nothing was acted on before the switch: no acknowledgement written, no state known.
  for (size_t i = 0; i < r.port.count; i++) {
    const KeepingPort::Kept &k = r.port.kept[i];
    if (k.at - start >= switched)
      break;
    VT_CHECK(!(k.len > 1 && k.bytes[1] == 0x02));
  }
  VT_CHECK(r.run_until([&] { return r.core->link().state.mode() == vcore::MasterMode::kPowerlink; }, 120000));
  VT_CHECK(r.sim.logins_wrong_code == 0 && r.sim.logins_other_code == 0);
}

#endif  // !VT_BAREMETAL && !VCORE_OBSERVER
