// Phase 3a: receive decode in observer mode (docs/design/parity.md section 10, row "Phase 3a").
//
// The parity gate: the trace walker drives vcore::TapObserver over every committed scenario in
// observer mode. Both directions of the line are fed, the observer writes nothing, and its
// decoded state and its events are judged at the levels of parity.md. Wrong observers must fail.
// Then the decoder's own rules, one at a time, from D2 section 3.7 and the receive handlers.
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <new>

#include "vc_decode.h"
#include "vc_panel_reader.h"
#include "vc_panel_state.h"
#include "vc_sha256.h"
#include "vt.h"

#if !defined(VT_BAREMETAL)

#include <dirent.h>

#include "vt_observer.h"
#include "vt_jsonl.h"
#include "vt_trace.h"

namespace {

vt::TraceWalker g_walker3a;
vt::TraceSerial g_serial3a;
vt::TraceReport g_report3a;
alignas(vt::ObserverSubject) unsigned char g_subject_mem[sizeof(vt::ObserverSubject)];
vt::ObserverSubject *g_subject = nullptr;

bool walk_observer(const char *path, vt::ObserverFault fault) {
  g_serial3a.reset();
  if (g_subject != nullptr)
    g_subject->~ObserverSubject();
  g_subject = new (g_subject_mem) vt::ObserverSubject(g_serial3a);
  g_subject->fault = fault;
  g_report3a = vt::TraceReport();
  vt::TraceOptions options;
  options.observer = true;
  return g_walker3a.walk(path, *g_subject, g_serial3a, options, &g_report3a);
}

int scenario_files(char (*names)[96], int cap) {
  int count = 0;
  DIR *dir = opendir("tests/scenarios");
  if (dir == nullptr)
    return 0;
  while (const dirent *entry = readdir(dir)) {
    const size_t len = std::strlen(entry->d_name);
    if (len < 10 || len >= 96 || std::strncmp(entry->d_name, "mo_", 3) != 0 || std::strcmp(entry->d_name + len - 6, ".jsonl") != 0 ||
        count >= cap)
      continue;
    std::snprintf(names[count++], 96, "tests/scenarios/%s", entry->d_name);
  }
  closedir(dir);
  // A fixed order, so that a report names the same trace first every time.
  for (int i = 1; i < count; i++)
    for (int j = i; j > 0 && std::strcmp(names[j - 1], names[j]) > 0; j--) {
      char t[96];
      std::memcpy(t, names[j], 96);
      std::memcpy(names[j], names[j - 1], 96);
      std::memcpy(names[j - 1], t, 96);
    }
  return count;
}

}  // namespace

VT_TEST(phase3a_observer_decodes_every_scenario_as_the_oracle_did) {
  static char names[64][96];
  const int files = scenario_files(names, 64);
  int passed = 0, states = 0, events = 0, fed = 0;
  for (int i = 0; i < files; i++) {
    const bool ok = walk_observer(names[i], vt::ObserverFault::kNone);
    if (!ok)
      std::printf("FAIL observer %s: %s\n", names[i], g_report3a.text);
    VT_CHECK(ok && g_report3a.parity && g_report3a.frames_sent == 0);
    passed += ok ? 1 : 0;
    states += g_report3a.states_compared;
    events += g_report3a.events_matched;
    fed += g_report3a.frames_fed;
  }
  std::printf("     phase 3a parity: %d of %d traces, %d panel frames fed, %d state values and %d events compared\n", passed, files, fed,
              states, events);
  VT_CHECK(files == 50 && passed == files);
}

// Wrong observers fail, each with the right diagnosis.
VT_TEST(phase3a_wrong_observers_fail) {
  VT_CHECK(!walk_observer("tests/scenarios/mo_22_image_requested.jsonl", vt::ObserverFault::kStaleImage));
  VT_CHECK(g_report3a.kind == vt::Divergence::kState);
  VT_CHECK(!walk_observer("tests/scenarios/mo_03_zone_open_close.jsonl", vt::ObserverFault::kNoEvents));
  VT_CHECK(g_report3a.kind == vt::Divergence::kEvent);
#if !VCORE_OBSERVER
  VT_CHECK(!walk_observer("tests/scenarios/mo_04_arm_away_exit_delay_disarm.jsonl", vt::ObserverFault::kWrites));
  VT_CHECK(g_report3a.kind == vt::Divergence::kObserver);
#endif
}


// Every receive frame of the committed vectors (tests/vectors, all through the scrubber)
// goes through the reader into the decoder, in a running mode, in Standard mode and inside
// the master's download. Nothing may crash or leave the state out of range. No committed family
// carries the July genuine-module frames with decode expectations: those frames reach the
// decoder only as the 50 traces above carry them.
VT_TEST(phase3a_decoder_takes_every_committed_receive_vector) {
  struct Sink final : vcore::PanelReadSink {
    vcore::PanelDecoder *dec = nullptr;
    vcore::ms_t now = 0;
    size_t frames = 0;
    void on_read(const vcore::PanelReadEvent &event) override {
      if (event.what == vcore::PanelRead::kFrame) {
        dec->on_panel_frame(event.frame, now);
        frames++;
      } else if (event.what == vcore::PanelRead::kDamaged) {
        dec->on_damaged(event.frame, now);
      }
    }
  };
  alignas(vcore::PanelState) static unsigned char state_mem[sizeof(vcore::PanelState)];
  alignas(vcore::PanelDecoder) static unsigned char dec_mem[sizeof(vcore::PanelDecoder)];
  vcore::PanelState *state = new (state_mem) vcore::PanelState();
  static vcore::CaptureArena arena;
  vcore::PanelDecoder *dec = new (dec_mem) vcore::PanelDecoder(*state, arena);
  Sink sink;
  sink.dec = dec;
  vcore::PanelReader reader;
  static vt::JsonLine line;
  static uint8_t bytes[4096];
  size_t inputs = 0;
  DIR *dir = opendir("tests/vectors");
  VT_CHECK(dir != nullptr);
  if (dir == nullptr)
    return;
  static const vcore::MasterMode kModes[] = {vcore::MasterMode::kPowerlink, vcore::MasterMode::kStandard, vcore::MasterMode::kDownload};
  while (const dirent *entry = readdir(dir)) {
    const size_t len = std::strlen(entry->d_name);
    if (len < 7 || std::strcmp(entry->d_name + len - 6, ".jsonl") != 0 || std::strncmp(entry->d_name, "MANIFEST", 8) == 0 ||
        std::strncmp(entry->d_name, "SCRUB", 5) == 0)
      continue;
    char path[256];
    std::snprintf(path, sizeof(path), "tests/vectors/%s", entry->d_name);
    alignas(vt::JsonFile) static unsigned char file_mem[sizeof(vt::JsonFile)];
    vt::JsonFile *file = new (file_mem) vt::JsonFile(path);
    while (file->next(&line)) {
      for (size_t i = 0; i < line.field_count(); i++) {
        char key[48];
        size_t n = 0;
        if (!line.key_at(i, key, sizeof(key)) || !line.is_hex(key) || !line.get_hex(key, bytes, sizeof(bytes), &n) || n < 4 ||
            bytes[0] != 0x0D)
          continue;
        for (vcore::MasterMode mode : kModes) {
          state->set_up(true);
          state->set_mode(mode);
          dec->set_download_mode(mode == vcore::MasterMode::kDownload);
          sink.now += 10;
          reader.reset();
          reader.feed(vcore::ByteView(bytes, n), sink.now, sink);
          dec->tick(sink.now);
          vcore::DecodeEvent ev;
          while (state->next_event(&ev)) {
          }
        }
        inputs++;
      }
    }
    file->~JsonFile();
  }
  closedir(dir);
  VT_CHECK(state->zone_count() <= vcore::kPanelZones && static_cast<unsigned>(state->status()) <= 12u);
  std::printf("     receive vectors: %zu inputs, %zu frames decoded in three modes\n", inputs, sink.frames);
  VT_CHECK(inputs > 1000 && sink.frames > 1000);
  dec->~PanelDecoder();
  state->~PanelState();
}

// Every type byte: the ones pyvisonic's pmZoneMaster lists, and no guess for the rest.
VT_TEST(phase3a_sensor_kinds_are_the_references) {
  int known = 0;
  for (unsigned t = 0; t < 256; t++)
    known += vcore::sensor_kind_of(static_cast<uint8_t>(t)) != vcore::SensorKind::kUnknown ? 1 : 0;
  VT_CHECK(known == 25);
  VT_CHECK(vcore::sensor_kind_of(0) == vcore::SensorKind::kUnknown && vcore::sensor_kind_of(0x14) == vcore::SensorKind::kUnknown);
  VT_CHECK(vcore::sensor_kind_of(0x0A) == vcore::SensorKind::kCamera && vcore::sensor_kind_of(0xFE) == vcore::SensorKind::kWired);
}

// The Phase 6 interface (vc_panel_model.h) served from the 3a decode, read after two walks.
VT_TEST(phase3a_panel_model_serves_the_decode) {
  VT_CHECK(walk_observer("tests/scenarios/mo_22_image_requested.jsonl", vt::ObserverFault::kNone));
  vcore::DecodedPanelModel &m = g_subject->model();
  int files = 0, ends = 0, lists = 0, audio = 0;
  vcore::PanelEvent ev;
  while (m.next_event(ev)) {
    files += ev.kind == vcore::PanelEventKind::kCaptureFile ? 1 : 0;
    audio += ev.kind == vcore::PanelEventKind::kCaptureFile && ev.type == vcore::CaptureFileType::kAudio ? 1 : 0;
    ends += ev.kind == vcore::PanelEventKind::kCaptureEnd ? 1 : 0;
    lists += ev.kind == vcore::PanelEventKind::kZoneList ? 1 : 0;
  }
  VT_CHECK(files == 4 && audio == 1 && ends == 1 && lists == 1);
  VT_CHECK(m.view().mode == vcore::PanelMode::kObserver && m.view().zone_list_read);
  VT_CHECK(m.zone_list().shape(4) == vcore::ZoneShape::kUnknown && m.zone_list().shape(7) == vcore::ZoneShape::kNotEnrolled);
  // The walk's panel: two doors, a motion sensor, a camera, a shock sensor, smoke.
  static const vcore::SensorKind kKinds[] = {vcore::SensorKind::kMagnet, vcore::SensorKind::kMagnet, vcore::SensorKind::kMotion,
                                             vcore::SensorKind::kCamera, vcore::SensorKind::kShockContact, vcore::SensorKind::kSmoke};
  for (unsigned z = 1; z <= 6; z++)
    VT_CHECK(m.zone(z).sensor == kKinds[z - 1]);
  VT_CHECK(m.zone(7).sensor == vcore::SensorKind::kUnknown);
  vcore::Outcome why = vcore::Outcome::kOk;
  VT_CHECK(m.submit(vcore::CommandRequest{}, vcore::CommandDone{}, &why) == 0 && why == vcore::Outcome::kNotReady);
  VT_CHECK(walk_observer("tests/scenarios/mo_07_entry_delay_expiry_alarm.jsonl", vt::ObserverFault::kNone));
  bool triggered = false;
  vcore::DecodedPanelModel &m7 = g_subject->model();
  while (m7.next_event(ev)) {
  }
  triggered = m7.view().word == vcore::PanelWord::kTriggered || g_subject->panel().partition().siren;
  VT_CHECK(triggered || m7.view().word != vcore::PanelWord::kUnknown);
}

#endif  // !VT_BAREMETAL

// ---------------------------------------------------------------------------- the decoder's rules

#if !defined(VT_BAREMETAL)  // the decoder holds the capture arena: too large for the bare-metal stack

namespace {

using vcore::ms_t;
using vcore::PanelState;
using vcore::PartitionStatus;

struct DecodeRig {
  DecodeRig() {
    state.set_up(true);
    state.set_mode(vcore::MasterMode::kPowerlink);
  }
  PanelState state;
  vcore::CaptureArena arena;
  vcore::PanelDecoder decoder{state, arena};
  ms_t now = 1000;
  // A panel frame: 0D type body checksum 0A, as the reader hands it over.
  void frame(std::initializer_list<uint8_t> body) {
    uint8_t buf[64];
    size_t n = 0;
    buf[n++] = 0x0D;
    for (uint8_t b : body)
      buf[n++] = b;
    buf[n++] = 0x00;  // the decoder does not look at the checksum: the reader has
    buf[n++] = 0x0A;
    decoder.on_panel_frame(vcore::ByteView(buf, n), now);
  }
  void status(uint8_t s, uint8_t flags = 0x01) { frame({0xA5, 0x00, 0x04, s, flags, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43}); }
  void event(uint8_t zone, uint8_t code) { frame({0xA7, 0x01, 0x00, zone, code, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43}); }
  int panel_updates() {
    int n = 0;
    vcore::DecodeEvent ev;
    while (state.next_event(&ev))
      n += ev.kind == vcore::DecodeEventKind::kPanelUpdate ? 1 : 0;
    return n;
  }
};

DecodeRig &fresh_decode() {
  alignas(DecodeRig) static unsigned char mem[sizeof(DecodeRig)];
  static DecodeRig *rig = nullptr;
  if (rig != nullptr)
    rig->~DecodeRig();
  rig = new (mem) DecodeRig();
  return *rig;
}

}  // namespace

// D2 3.7 scenarios 2, 4, 5: arm away; exit delay ends with ALARM_DELAY and no entry delay: not
// triggered, the alarm reads intruder (H3, H4); an unrelated event after it changes nothing.
VT_TEST(decode_h3_alarm_delay_alone_does_not_trigger) {
  DecodeRig &r = fresh_decode();
  r.status(0x02);
  VT_CHECK(r.state.status() == PartitionStatus::kArmingAway && r.state.ha_state() == vcore::HaState::kArming);
  r.status(0x05);
  VT_CHECK(r.state.ha_state() == vcore::HaState::kArmedAway);
  VT_CHECK(r.panel_updates() == 1);
  r.event(0x00, 0x52);  // A7 ARMED_AWAY: not raised twice (H13)
  VT_CHECK(r.panel_updates() == 0);
  r.event(0x03, 0x03);  // ALARM_DELAY
  VT_CHECK(!r.state.partition().siren && r.state.partition().intruder);
  r.event(0x00, 0x29);  // an unrelated low-battery event
  VT_CHECK(!r.state.partition().siren);
}

// Scenario 7: entry delay, then armed, then ALARM_DELAY: triggered; no enrolled zone named: zone 0.
VT_TEST(decode_h3_entry_delay_seen_makes_alarm_delay_trigger) {
  DecodeRig &r = fresh_decode();
  r.status(0x05);
  r.status(0x03);
  VT_CHECK(r.state.ha_state() == vcore::HaState::kPending);
  r.status(0x05);
  r.event(0x09, 0x03);
  VT_CHECK(r.state.partition().siren && r.state.partition().siren_zone == 0 && r.state.ha_state() == vcore::HaState::kTriggered);
}

// MO-08, a deliberate divergence from pyvisonic (parity.md D21): the entry delay runs out and
// the alarm event leaves before the status. pyvisonic tests the siren at the event, still in
// entry delay, and never again; the firmware tests it once more when the status leaves the
// entry delay for armed, so the state ends triggered in either order.
VT_TEST(decode_mo08_event_before_the_status_still_triggers) {
  DecodeRig &r = fresh_decode();
  r.status(0x05);
  r.status(0x03);
  r.event(0x09, 0x03);  // Delay Alarm while the status still reads entry delay
  VT_CHECK(!r.state.partition().siren && r.state.partition().intruder && r.state.ha_state() == vcore::HaState::kPending);
  r.status(0x05);
  VT_CHECK(r.state.partition().siren && r.state.partition().siren_zone == 0 && r.state.ha_state() == vcore::HaState::kTriggered);
  // The bell time ends it, as for an alarm the event raised.
  r.decoder.tick(r.now + vcore::kDefaultBellTimeMs);
  VT_CHECK(!r.state.partition().siren && r.state.ha_state() == vcore::HaState::kArmedAway);
}

// The same for a stay arm and the instant entry delay (rows 0x13 and 0x14).
VT_TEST(decode_mo08_event_first_triggers_from_the_instant_entry_delay) {
  DecodeRig &r = fresh_decode();
  r.status(0x14);
  r.status(0x13);
  r.event(0x00, 0x01);  // Interior Alarm in the entry delay
  VT_CHECK(!r.state.partition().siren);
  r.status(0x14);
  VT_CHECK(r.state.ha_state() == vcore::HaState::kTriggered);
}

// A disarm during the entry delay is never an alarm, in either frame order, even with an
// intruder flag left over from the exit delay's own Delay Alarm (MO-10). Checked after
// every frame.
VT_TEST(decode_mo08_disarm_in_the_entry_delay_never_triggers) {
  for (int order = 0; order < 2; order++) {
    DecodeRig &r = fresh_decode();
    bool ever = false;
    auto look = [&] { ever = ever || r.state.partition().siren || r.state.ha_state() == vcore::HaState::kTriggered; };
    r.status(0x02);
    look();
    r.status(0x05);
    look();
    r.event(0x00, 0x03);  // the exit delay's own Delay Alarm: intruder set, no siren
    look();
    VT_CHECK(r.state.partition().intruder);
    r.status(0x03);
    look();
    if (order == 0) {
      r.event(0x00, 0x55);  // Disarm, then the status
      look();
      r.status(0x00);
      look();
    } else {
      r.status(0x00);  // the status, then Disarm
      look();
      r.event(0x00, 0x55);
      look();
    }
    VT_CHECK(!ever);
    VT_CHECK(r.state.ha_state() == vcore::HaState::kDisarmed);
  }
}

// Entry delay straight to an exit delay: the panel was disarmed and armed again and the status
// between was lost (or never sent). Someone is at the keypad: not an alarm. D21 is for the
// entry delay that ran out, which reads armed.
VT_TEST(decode_mo08_entry_delay_to_arming_never_triggers) {
  for (const uint8_t arming : {uint8_t{0x01}, uint8_t{0x02}, uint8_t{0x11}, uint8_t{0x12}}) {
    DecodeRig &r = fresh_decode();
    r.status(0x05);
    r.status(0x03);
    r.event(0x00, 0x01);  // an interior zone passed on the way to the keypad
    r.status(arming);
    VT_CHECK(!r.state.partition().siren && r.state.ha_state() == vcore::HaState::kArming);
    r.status(0x05);
    VT_CHECK(!r.state.partition().siren && r.state.ha_state() == vcore::HaState::kArmedAway);
  }
}

// Only an alarm event that came during the entry delay is tested again at the status. A stale
// intruder flag from the exit delay does not trigger when the status returns to armed without
// one; the alarm event, when it comes, does (the existing siren test).
VT_TEST(decode_mo08_stale_intruder_alone_does_not_trigger_at_the_status) {
  DecodeRig &r = fresh_decode();
  r.status(0x02);
  r.status(0x05);
  r.event(0x00, 0x03);  // exit delay's own Delay Alarm
  r.status(0x03);
  r.status(0x05);
  VT_CHECK(!r.state.partition().siren && r.state.ha_state() == vcore::HaState::kArmedAway);
  r.event(0x00, 0x03);
  VT_CHECK(r.state.ha_state() == vcore::HaState::kTriggered);
}

// Scenario 8 and H10: instant alarm triggers; ALARM_CANCEL clears it; the bell time ends it too.
VT_TEST(decode_instant_alarm_cancel_and_bell_time) {
  DecodeRig &r = fresh_decode();
  r.status(0x05);
  r.event(0x00, 0x01);  // ALARM_INTERIOR
  VT_CHECK(r.state.partition().siren);
  r.event(0x00, 0x1C);  // ALARM_CANCEL
  VT_CHECK(!r.state.partition().siren);
  r.event(0x00, 0x02);
  VT_CHECK(r.state.partition().siren);
  r.decoder.tick(r.now + vcore::kDefaultBellTimeMs - 1);
  VT_CHECK(r.state.partition().siren);
  r.decoder.tick(r.now + vcore::kDefaultBellTimeMs);
  VT_CHECK(!r.state.partition().siren);
}

// A7 FF is a periodic replay of an old report: it raises no panel event and changes no state,
// even straight after a status frame has reset the repeat filter ("Zone 32: Bypass" at every arm
// and disarm on a live PowerMaster-30), and even when the replayed code is an alarm.
VT_TEST(decode_a7_ff_replay_is_ignored) {
  DecodeRig &r = fresh_decode();
  r.status(0x05);
  (void) r.panel_updates();
  r.frame({0xA7, 0xFF, 0x2F, 0x20, 0x5C, 0x00, 0x00, 0x41, 0x03, 0x00, 0x00, 0x43});
  VT_CHECK(r.panel_updates() == 0);
  r.status(0x00);
  (void) r.panel_updates();
  r.frame({0xA7, 0xFF, 0x2F, 0x20, 0x5C, 0x00, 0x00, 0x41, 0x03, 0x00, 0x00, 0x43});
  VT_CHECK(r.panel_updates() == 0);
  r.status(0x05);
  (void) r.panel_updates();
  r.frame({0xA7, 0xFF, 0x2F, 0x03, 0x01, 0x00, 0x00, 0x41, 0x03, 0x00, 0x00, 0x43});  // ALARM_INTERIOR
  VT_CHECK(r.panel_updates() == 0);
  VT_CHECK(!r.state.partition().siren && !r.state.partition().intruder);
  VT_CHECK(r.state.partition().alarm == vcore::AlarmType::kNone);
  r.event(0x20, 0x5C);  // the same entry in a count-1 frame is still a live event
  VT_CHECK(r.panel_updates() == 1);
}

// Scenario 15 and H12: fire never makes triggered; the alarm reads FIRE and clears with the bell time.
VT_TEST(decode_h12_fire_is_not_triggered) {
  DecodeRig &r = fresh_decode();
  r.status(0x05);
  r.event(0x06, 0x20);
  VT_CHECK(!r.state.partition().siren && r.state.partition().alarm == vcore::AlarmType::kFire);
  r.decoder.tick(r.now + vcore::kDefaultBellTimeMs);
  VT_CHECK(r.state.partition().alarm == vcore::AlarmType::kNone);
}

// Scenario 18 and H16: installer reads unknown; downloading keeps what was shown before.
VT_TEST(decode_h16_downloading_keeps_the_previous_state) {
  DecodeRig &r = fresh_decode();
  r.status(0x00);
  VT_CHECK(r.state.ha_state() == vcore::HaState::kDisarmed);
  r.status(0x07);
  VT_CHECK(r.state.status() == PartitionStatus::kDownloading && r.state.ha_state() == vcore::HaState::kDisarmed);
  r.status(0x08);
  VT_CHECK(r.state.ha_state() == vcore::HaState::kUnknown);
}

// Status flag bit 7 outside PowerLink sets the siren with no zone; in PowerLink it does not.
VT_TEST(decode_flag_bit7_only_outside_powerlink) {
  DecodeRig &r = fresh_decode();
  r.status(0x05, 0x81);
  VT_CHECK(!r.state.partition().siren);
  r.state.set_mode(vcore::MasterMode::kStandard);
  r.status(0x05, 0x81);
  VT_CHECK(r.state.partition().siren && r.state.partition().siren_zone == 0);
}

// A status frame is decoded only in a running mode, and never in the master's download.
VT_TEST(decode_gates_follow_the_master_mode) {
  DecodeRig &r = fresh_decode();
  r.state.set_mode(vcore::MasterMode::kStarting);
  r.status(0x05);
  VT_CHECK(r.state.status() == PartitionStatus::kUnknown);
  r.state.set_mode(vcore::MasterMode::kPowerlink);
  r.decoder.set_download_mode(true);
  r.status(0x05);
  VT_CHECK(r.state.status() == PartitionStatus::kUnknown);
}

// Five checksum faults inside 600 s are a link problem; F4 faults do not count.
VT_TEST(decode_five_checksum_faults_are_a_problem) {
  DecodeRig &r = fresh_decode();
  r.decoder.reset_connection(r.now);
  const uint8_t a5[] = {0x0D, 0xA5, 0x00, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43, 0x99, 0x0A};
  const uint8_t f4[] = {0x0D, 0xF4, 0x01, 0x00, 0x00, 0x00, 0xE4, 0xC1, 0x0A};
  for (int i = 0; i < 10; i++)
    r.decoder.on_damaged(vcore::ByteView(f4, sizeof(f4)), r.now);
  VT_CHECK(!r.decoder.flags().crc_problem);
  for (int i = 0; i < 4; i++)
    r.decoder.on_damaged(vcore::ByteView(a5, sizeof(a5)), r.now + 10u * static_cast<ms_t>(i));
  VT_CHECK(!r.decoder.flags().crc_problem);
  r.decoder.on_damaged(vcore::ByteView(a5, sizeof(a5)), r.now + 100);
  VT_CHECK(r.decoder.flags().crc_problem);
}

#endif  // !VT_BAREMETAL

// SHA-256, FIPS 180-4 test vector "abc", and a two-block message.
VT_TEST(sha256_known_answers) {
  vcore::Sha256 sha;
  const uint8_t abc[] = {'a', 'b', 'c'};
  uint8_t d[32];
  sha.update(vcore::ByteView(abc, 3));
  sha.finish(d);
  const uint8_t want[8] = {0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea};
  VT_CHECK(std::memcmp(d, want, 8) == 0);
  const char *two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
  sha.update(vcore::ByteView(reinterpret_cast<const uint8_t *>(two), std::strlen(two)));
  sha.finish(d);
  const uint8_t want2[8] = {0x24, 0x8d, 0x6a, 0x61, 0xd2, 0x06, 0x38, 0xb8};
  VT_CHECK(std::memcmp(d, want2, 8) == 0);
}
