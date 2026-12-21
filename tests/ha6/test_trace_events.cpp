// The Home Assistant events on the real decode path: the recorded scenarios of the mock panel
// (tests/scenarios/mo_*.jsonl, each made by pyvisonic 4.1.6 against tools/mock_panel) are
// walked through the whole master (a Core with its PanelLink, as tests/native/test_master3b
// does), and a Surface reads that master's DecodedPanelModel the way the hub does. What the
// surface fires on the bus is then checked for each scenario: the alarm events
// (ha-surface.md 8.8) in order with their fields, and the panel events (8.1) with their
// category.
//
// The trace's commands go to the master directly, as the walker plays them (origin: Home
// Assistant action). They do not pass the surface's desk, so the firmware's own command
// record is not exercised here: the panel's own naming of the user is (test_narrator.cpp
// covers our own commands against the fake panel).

#include <cstdio>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#include "rig.h"
#include "vt_master.h"
#include "vt_trace.h"

using namespace ha6;

namespace {

vcore::ms_t ms_of(vt::us_t us) { return static_cast<vcore::ms_t>((us + 999) / 1000); }

// The master under the walker, with a Surface over its model.
class SurfaceSubject final : public vt::TraceSubject {
 public:
  explicit SurfaceSubject(vt::TraceSerial &serial) : master_(serial) {}
  ~SurfaceSubject() { drop_(); }

  void start(vt::us_t now, uint32_t saved_baud, bool download_code_given) override {
    drop_();
    master_.start(now, saved_baud, download_code_given);
    vcore::PanelModel &model = master_.core()->link().model;
    desk_ = new (desk_mem_) vcore::CommandDesk(model, Rig::all_flags());
    surface_ = new (surface_mem_) Surface(model, *desk_, store_, rec, rec, rec, response_, sizeof(response_));
    SurfaceOptions options;
    options.exit_delay_s = 30;
    options.entry_delay_s = 30;
    surface_->configure(options);
    surface_->setup(ms_of(now), 0x1234u);
    pass_(now);
  }
  void stop(vt::us_t now) override {
    master_.stop(now);
    pass_(now);
  }
  const char *command(vt::us_t now, const char *cmd, const char *args, vt::CommandOrigin origin, bool allowed) override {
    const char *out = master_.command(now, cmd, args, origin, allowed);
    pass_(now);
    return out;
  }
  void on_frame(vt::us_t now, vcore::ByteView bytes) override {
    master_.on_frame(now, bytes);
    // Round 2 (eprom): the panel's delays, as a read of 257-259 would bring them. pyvisonic's
    // list does not make that read, so it is handed to the decoder alone, right after the
    // download's read of 260: the master writes nothing for it and the walk is unchanged.
    if (inject_delays && bytes.size >= 5 && bytes[1] == 0x3F && bytes[2] == 0x04 && bytes[3] == 0x01 &&
        master_.core() != nullptr) {
      const uint8_t f[] = {0x0D, 0x3F, 0x01, 0x01, 0x03, 45, 15, 60, 0x00, 0x0A};  // entry 1, entry 2, exit
      master_.core()->link().decoder.on_panel_frame(vcore::ByteView(f, sizeof(f)), ms_of(now));
    }
    pass_(now);
  }
  bool inject_delays = false;
  void tick(vt::us_t now) override {
    master_.tick(now);
    pass_(now);
  }
  bool next_wake(vt::us_t *out) override {
    // The surface's own holds (who, cause) need passes too: every 50 ms is enough.
    vt::us_t wake = 0;
    const bool any = master_.next_wake(&wake);
    const vt::us_t ours = last_ + 50000;
    *out = any && wake < ours ? wake : ours;
    return true;
  }
  bool state(const char *kind, int zone, const char *key, char *out, size_t cap) override {
    return master_.state(kind, zone, key, out, cap);
  }
  bool next_event(char *out, size_t cap) override {
    if (master_.next_event(out, cap))
      return true;
    pass_(last_);
    return false;
  }

  Recorder rec;

 private:
  void pass_(vt::us_t now) {
    last_ = now;
    if (surface_ == nullptr || master_.core() == nullptr)
      return;
    // The walker hands the decoded events to the model one by one (next_event), and judges
    // them: the surface takes only what the model already holds at this pass.
    surface_->set_wall(master_.clock().wall());
    const vcore::ms_t t = ms_of(now);
    if (!surface_->hold_ended())
      (void) surface_->can_proceed(t);
    else
      surface_->loop(t);
    if (std::getenv("TRACE_TIMES") != nullptr) {
      for (; shown_ < rec.events.size(); shown_++)
        std::printf("  %8.3f s  %s\n", static_cast<double>(now) / 1e6, rec.events[shown_].substr(0, 140).c_str());
    }
  }
  void drop_() {
    if (surface_ != nullptr)
      surface_->~Surface();
    if (desk_ != nullptr)
      desk_->~CommandDesk();
    surface_ = nullptr;
    desk_ = nullptr;
  }

  vt::MasterSubject master_;
  MemStore store_;
  char response_[2048];
  alignas(vcore::CommandDesk) unsigned char desk_mem_[sizeof(vcore::CommandDesk)];
  alignas(Surface) unsigned char surface_mem_[sizeof(Surface)];
  vcore::CommandDesk *desk_ = nullptr;
  Surface *surface_ = nullptr;
  vt::us_t last_ = 0;
  size_t shown_ = 0;  // TRACE_TIMES: the events printed so far
};

vt::TraceWalker g_walker;
vt::TraceSerial g_serial;
vt::TraceReport g_report;
alignas(SurfaceSubject) unsigned char g_subject_mem[sizeof(SurfaceSubject)];

std::string value_of(const std::string &line, const std::string &key) {
  const std::string tag = " " + key + "=";
  const size_t at = line.find(tag);
  if (at == std::string::npos)
    return "<missing>";
  const size_t start = at + tag.size();
  size_t end = line.size();
  for (size_t p = start; p < line.size(); p++) {
    if (line[p] != ' ')
      continue;
    size_t q = p + 1;
    while (q < line.size() && (std::isalnum(static_cast<unsigned char>(line[q])) || line[q] == '_'))
      q++;
    if (q < line.size() && line[q] == '=' && q > p + 1) {
      end = p;
      break;
    }
  }
  return line.substr(start, end - start);
}

// Walk one scenario and return what the surface fired, as "type" or "type key=value ..." for
// the keys asked for. The walk itself must still pass: the surface may not disturb the master.
struct Walked {
  bool walked = false;
  std::vector<std::string> alarm;   // esphome.visonic_alarm_event lines
  std::vector<std::string> panel;   // esphome.visonic_panel_event lines
  std::string causes;               // the Alarm cause entity, in publish order, "|" between
};

Walked walk(const char *trace, bool inject_delays = false) {
  Walked out;
  g_serial.reset();
  auto *subject = new (g_subject_mem) SurfaceSubject(g_serial);
  subject->inject_delays = inject_delays;
  g_report = vt::TraceReport();
  vt::TraceOptions options;
  out.walked = g_walker.walk(trace, *subject, g_serial, options, &g_report);
  if (!out.walked)
    std::printf("  walk of %s: %s\n", trace, g_report.text);
  for (const std::string &line : subject->rec.events) {
    if (line.rfind("esphome.visonic_alarm_event", 0) == 0)
      out.alarm.push_back(line);
    if (line.rfind("esphome.visonic_panel_event", 0) == 0)
      out.panel.push_back(line);
  }
  const std::string ent = "text" + std::to_string(static_cast<int>(Ent::kAlarmCause)) + "=";
  for (const std::string &line : subject->rec.all) {
    if (line.rfind(ent, 0) == 0)
      out.causes += (out.causes.empty() ? "" : "|") + line.substr(ent.size());
  }
  if (std::getenv("NARR_DEBUG") != nullptr) {
    for (const std::string &line : out.alarm)
      std::printf("  %s\n", line.c_str());
    for (const std::string &line : out.panel)
      std::printf("  %s\n", line.c_str());
  }
  subject->~SurfaceSubject();
  return out;
}

std::string summary(const std::vector<std::string> &lines, std::initializer_list<const char *> keys) {
  std::string out;
  for (const std::string &line : lines) {
    out += out.empty() ? "" : "; ";
    out += value_of(line, "type");
    for (const char *key : keys) {
      const std::string v = value_of(line, key);
      if (!v.empty())
        out += std::string(" ") + key + "=" + v;
    }
  }
  return out;
}

bool check_summary(const Walked &w, std::initializer_list<const char *> keys, const std::string &want) {
  const std::string got = summary(w.alarm, keys);
  if (got != want)
    std::printf("  alarm events:\n    got:  %s\n    want: %s\n", got.c_str(), want.c_str());
  return got == want;
}

}  // namespace

// MO-04: armed away from Home Assistant, the exit delay, then disarmed. The panel names the
// user slot of the build's code (User 01) when the arm completes and at the disarm.
VT_TEST(trace_events_mo04_arm_away_exit_delay_disarm) {
  const Walked w = walk("tests/scenarios/mo_04_arm_away_exit_delay_disarm.jsonl");
  VT_CHECK(w.walked);
  VT_CHECK(check_summary(w, {"mode", "seconds", "who", "name", "from"},
                         "exit_delay mode=away seconds=30 who=unknown from=disarmed; "
                         "armed mode=away who=user name=User 01 from=arming_away; "
                         "disarmed who=user name=User 01 from=armed_away"));
}

// MO-06: the front door opens while armed away: the entry delay names zone 1, by the panel's
// own text for it from the start-up download (round 2, eprom: the mock's zone 1 is "Front
// door", name reference 12). The seconds are the YAML's: the download does not read 257-259.
VT_TEST(trace_events_mo06_entry_delay_names_the_door) {
  const Walked w = walk("tests/scenarios/mo_06_entry_delay_disarm.jsonl");
  VT_CHECK(w.walked);
  VT_CHECK(check_summary(w, {"seconds", "zone", "name", "who"},
                         "exit_delay seconds=30 who=unknown; armed name=User 01 who=user; "
                         "entry_delay seconds=30 zone=1 name=Front door; disarmed name=User 01 who=user"));
}

// Round 2 (eprom): MO-06 again, with the panel's delays delivered by a read of 257-259
// (entry delay 1 45 s, entry delay 2 15 s, exit delay 60 s, py_eprom.py:89-90). The countdown
// events carry the downloaded seconds instead of the YAML's 30, the entry delay the one zone 1
// (type delay_1) starts, and the zone keeps its downloaded name. The walk is unchanged.
VT_TEST(trace_events_eprom_mo06_countdowns_carry_the_downloaded_seconds) {
  const Walked w = walk("tests/scenarios/mo_06_entry_delay_disarm.jsonl", true);
  VT_CHECK(w.walked);
  VT_CHECK(check_summary(w, {"seconds", "zone", "name", "who"},
                         "exit_delay seconds=60 who=unknown; armed name=User 01 who=user; "
                         "entry_delay seconds=45 zone=1 name=Front door; disarmed name=User 01 who=user"));
}

// Round 2 (eprom): MO-09 with the delays delivered: the alarm still carries the zone's name.
VT_TEST(trace_events_eprom_mo09_alarm_carries_the_downloaded_zone_name) {
  const Walked w = walk("tests/scenarios/mo_09_instant_zone_alarm.jsonl", true);
  VT_CHECK(w.walked);
  VT_CHECK(check_summary(w, {"seconds", "cause", "zone", "name"},
                         "exit_delay seconds=60; armed name=User 01; siren_on; triggered cause=Perimeter Alarm zone=2 name=Kitchen; "
                         "siren_off; alarm_cancelled cause=Perimeter Alarm zone=2 name=Kitchen; disarmed name=User 01"));
}

// MO-07: nobody disarms; the entry delay runs out, the status comes first, then the Delay
// Alarm of zone 1. The alarm is told with that cause; the disarm ends it.
VT_TEST(trace_events_mo07_entry_delay_expiry_has_its_cause) {
  const Walked w = walk("tests/scenarios/mo_07_entry_delay_expiry_alarm.jsonl");
  VT_CHECK(w.walked);
  VT_CHECK(check_summary(w, {"cause", "zone", "reason", "who"},
                         "exit_delay who=unknown; armed who=user; entry_delay zone=1; siren_on; "
                         "triggered cause=Delay Alarm zone=1; siren_off; "
                         "alarm_cancelled cause=Delay Alarm zone=1 reason=disarmed; disarmed who=user"));
  VT_CHECK(w.causes == "Delay Alarm");
}

// MO-08: the same with the event before the status. pyvisonic then never shows triggered (D2
// section 3.5); the firmware does, at the status (parity.md D21). The alarm is told once, with
// its cause, at the event; the siren follows at the status. The mock sends the disarm event
// before its status too, so the siren stops (and the alarm ends with it) 9 ms before the word
// reads disarmed.
VT_TEST(trace_events_mo08_cause_before_the_status_is_still_an_alarm) {
  const Walked w = walk("tests/scenarios/mo_08_entry_delay_expiry_event_first.jsonl");
  VT_CHECK(w.walked);
  VT_CHECK(check_summary(w, {"state", "cause", "zone", "reason"},
                         "exit_delay state=arming_away; armed state=armed_away; entry_delay state=entry_delay zone=1; "
                         "triggered state=entry_delay cause=Delay Alarm zone=1; siren_on state=triggered; "
                         "siren_off state=armed_away; "
                         "alarm_cancelled state=armed_away cause=Delay Alarm zone=1 reason=siren_stopped; disarmed state=disarmed"));
  VT_CHECK(w.causes == "Delay Alarm");
}

// MO-09: an instant (perimeter) zone while armed away. The alarm names the zone by the
// panel's text from the download (round 2, eprom: the mock's zone 2 is "Kitchen").
VT_TEST(trace_events_mo09_instant_zone_is_a_perimeter_alarm) {
  const Walked w = walk("tests/scenarios/mo_09_instant_zone_alarm.jsonl");
  VT_CHECK(w.walked);
  VT_CHECK(check_summary(w, {"cause", "zone", "name", "reason"},
                         "exit_delay; armed name=User 01; siren_on; triggered cause=Perimeter Alarm zone=2 name=Kitchen; "
                         "siren_off; alarm_cancelled cause=Perimeter Alarm zone=2 name=Kitchen reason=disarmed; "
                         "disarmed name=User 01"));
  VT_CHECK(w.causes == "Perimeter Alarm");
}

// MO-10: the Delay Alarm that comes with the end of the exit delay is no alarm: nothing is
// told about it, and the cause entities stay as they were.
VT_TEST(trace_events_mo10_exit_end_delay_alarm_is_not_an_alarm) {
  const Walked w = walk("tests/scenarios/mo_10_exit_delay_end_alarm_delay_event.jsonl");
  VT_CHECK(w.walked);
  VT_CHECK(check_summary(w, {}, "exit_delay; armed; disarmed"));
  VT_CHECK(w.causes.empty());
  // The panel event itself is still on the bus, as today, with its class.
  bool seen = false;
  for (const std::string &line : w.panel) {
    if (value_of(line, "event") == "Delay Alarm") {
      seen = true;
      VT_CHECK(value_of(line, "category") == "alarm");
      VT_CHECK(value_of(line, "restore") == "0");
    }
  }
  VT_CHECK(seen);
}

// MO-11: a fire while disarmed: never `triggered` in the panel word, but an alarm.
VT_TEST(trace_events_mo11_fire_is_told_as_an_alarm) {
  const Walked w = walk("tests/scenarios/mo_11_fire_alarm.jsonl");
  VT_CHECK(w.walked);
  const std::string got = summary(w.alarm, {"cause", "zone", "alarm_type", "reason"});
  std::printf("  MO-11 alarm events: %s\n", got.c_str());
  VT_CHECK(got.rfind("triggered cause=Fire zone=6 alarm_type=fire", 0) == 0 ||
           got.find("; triggered cause=Fire zone=6 alarm_type=fire") != std::string::npos);
  VT_CHECK(got.find("alarm_cancelled cause=Fire zone=6") != std::string::npos);
  VT_CHECK(w.causes == "Fire");
}

// MO-36: a zone tamper and a battery trouble while disarmed: panel events with their class,
// no alarm.
VT_TEST(trace_events_mo36_tamper_and_trouble_carry_their_category) {
  const Walked w = walk("tests/scenarios/mo_36_tamper_and_trouble.jsonl");
  VT_CHECK(w.walked);
  VT_CHECK(w.alarm.empty());
  std::string tamper;
  for (const std::string &line : w.panel)
    if (value_of(line, "category") == "tamper")
      tamper += value_of(line, "event") + "/" + value_of(line, "zone") + "/" + value_of(line, "restore") + " ";
  VT_CHECK(tamper == "Tamper/2/0 Tamper Restore/2/1 ");
}

// MO-37 and MO-38: a mute and a panic from Home Assistant.
VT_TEST(trace_events_mo37_mo38_mute_and_panic) {
  const Walked mute = walk("tests/scenarios/mo_37_mute_siren.jsonl");
  VT_CHECK(mute.walked);
  const std::string m = summary(mute.alarm, {"cause", "reason"});
  std::printf("  MO-37 alarm events: %s\n", m.c_str());
  VT_CHECK(m.find("triggered cause=Perimeter Alarm") != std::string::npos);
  const Walked panic = walk("tests/scenarios/mo_38_panic_command.jsonl");
  VT_CHECK(panic.walked);
  const std::string p = summary(panic.alarm, {"cause", "alarm_type", "reason"});
  std::printf("  MO-38 alarm events: %s\n", p.c_str());
  VT_CHECK(p.find("triggered cause=Panic From Control Panel alarm_type=panic") != std::string::npos);
}

// MO-35: the panic and the perimeter alarm reported by B0 frames with no event frame: the
// causes come from the alarm type and the zone trigger.
VT_TEST(trace_events_mo35_alarms_reported_by_b0) {
  const Walked w = walk("tests/scenarios/mo_35_alarm_reported_by_b0.jsonl");
  VT_CHECK(w.walked);
  VT_CHECK(check_summary(w, {"cause", "zone", "alarm_type"},
                         "triggered cause=Panic alarm_type=panic; alarm_cancelled cause=Panic alarm_type=none; "
                         "exit_delay alarm_type=none; armed alarm_type=none; siren_on alarm_type=intruder; "
                         "triggered cause=Zone triggered zone=2 alarm_type=intruder; siren_off alarm_type=none; "
                         "alarm_cancelled cause=Zone triggered zone=2 alarm_type=none; disarmed alarm_type=none"));
}

// MO-39: the siren from Home Assistant's trigger command: the panel's 24h Audible Alarm.
VT_TEST(trace_events_mo39_siren_trigger) {
  const Walked w = walk("tests/scenarios/mo_39_siren_trigger.jsonl");
  VT_CHECK(w.walked);
  VT_CHECK(check_summary(w, {"cause", "reason"},
                         "exit_delay; armed; siren_on; triggered cause=24h Audible Alarm; siren_off; "
                         "alarm_cancelled cause=24h Audible Alarm reason=disarmed; disarmed"));
}
