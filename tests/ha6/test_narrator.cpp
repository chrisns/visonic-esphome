// The alarm narrator (vh_narrator.h) against the fake panel: esphome.visonic_alarm_event,
// its fields and its order, the `category` of esphome.visonic_panel_event, and the three
// `Alarm cause` entities. docs/design/ha-surface.md 2.4 and 8.8.

#include <cmath>
#include <cstdlib>
#include <map>

#include "rig.h"

using namespace ha6;
using vcore::AlarmKind;
using vcore::PanelWord;

namespace {

constexpr const char *kAlarmEvent = "esphome.visonic_alarm_event";

// The alarm events, oldest first, from `from` on.
std::vector<std::string> told(const Recorder &rec, size_t from = 0) {
  std::vector<std::string> out;
  for (size_t n = from; n < rec.events.size(); n++) {
    if (rec.events[n].rfind(kAlarmEvent, 0) == 0)
      out.push_back(rec.events[n]);
  }
  return out;
}

// One field of a recorded event line ("name k=v k=v ..."). Values have no " k=" inside.
std::string field(const std::string &line, const std::string &key) {
  const std::string tag = " " + key + "=";
  const size_t at = line.find(tag);
  if (at == std::string::npos)
    return "<missing>";
  const size_t start = at + tag.size();
  size_t end = line.size();
  // The next " word=" ends the value. Values may hold spaces ("User 01").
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

std::string types(const std::vector<std::string> &lines) {
  std::string out;
  if (std::getenv("NARR_DEBUG") != nullptr)
    for (const std::string &line : lines)
      std::printf("  told: %s\n", line.c_str());
  for (const std::string &line : lines)
    out += (out.empty() ? "" : ",") + field(line, "type");
  return out;
}

struct NarrRig : Rig {
  NarrRig() {
    options.exit_delay_s = 30;
    options.entry_delay_s = 20;
  }
  void boot_armed_away() {
    store_table();
    panel_zones();
    start();
    panel.come_up(PanelWord::kArmedAway, true);
    run(50);
  }
};

}  // namespace

VT_TEST(narrator_a_restart_while_armed_tells_nothing) {
  NarrRig rig;
  rig.boot_armed_away();
  rig.run(5000);
  VT_CHECK(told(rig.rec).empty());
  VT_CHECK(rig.surface.alarm_state() == acp::kArmedAway);
}

VT_TEST(narrator_an_arm_from_ha_tells_the_exit_delay_and_the_arm_with_who) {
  NarrRig rig;
  rig.boot_disarmed();
  rig.panel.set_exit_delay(1500);
  rig.surface.alarm_control(acp::kArmedAway, rig.now);
  rig.run(400);
  std::vector<std::string> lines = told(rig.rec);
  VT_CHECK(lines.size() == 1);
  if (lines.size() >= 1) {
    VT_CHECK(field(lines[0], "type") == "exit_delay");
    VT_CHECK(field(lines[0], "state") == "arming_away");
    VT_CHECK(field(lines[0], "from") == "disarmed");
    VT_CHECK(field(lines[0], "mode") == "away");
    VT_CHECK(field(lines[0], "seconds") == "30");
    VT_CHECK(field(lines[0], "who") == "ha");
    VT_CHECK(field(lines[0], "name") == "ha_entity");
  }
  rig.run(1200);  // the exit delay ends 1500 ms after the ack
  VT_CHECK(told(rig.rec).size() == 1);
  rig.run(100);
  lines = told(rig.rec);
  VT_CHECK(types(lines) == "exit_delay,armed");
  if (lines.size() == 2) {
    VT_CHECK(field(lines[1], "mode") == "away");
    VT_CHECK(field(lines[1], "from") == "arming_away");
    // The arm that ends our own exit delay is ours, told at once (the panel would name
    // the build's user slot, User 01, as for a keypad arm with that code).
    VT_CHECK(field(lines[1], "who") == "ha");
    VT_CHECK(field(lines[1], "name") == "ha_entity");
  }
}

// S7 origin tagging (round 2, camera2): the cloud armed and disarmed through its own role.
// The cloud side tells the surface the command reached the panel; the narrator says who=cloud.
VT_TEST(narrator_a_cloud_arm_and_disarm_say_who_cloud) {
  NarrRig rig;
  rig.boot_disarmed();
  rig.panel.cloud_command(vcore::Command::kArmHome);
  rig.run(20);
  rig.panel.set_word(PanelWord::kArmedHome);  // no exit delay: armed at once
  rig.run(20);
  std::vector<std::string> lines = told(rig.rec);
  VT_CHECK(types(lines) == "armed");
  if (!lines.empty()) {
    VT_CHECK(field(lines[0], "who") == "cloud");
    VT_CHECK(field(lines[0], "name") == "cloud");
  }
  VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kLastCommand)] == "cloud:arm_home:ok");
  rig.run(10000);
  rig.panel.cloud_command(vcore::Command::kDisarm);
  rig.run(20);
  rig.panel.set_word(PanelWord::kDisarmed);
  rig.run(20);
  lines = told(rig.rec);
  VT_CHECK(types(lines) == "armed,disarmed");
  if (lines.size() == 2) {
    VT_CHECK(field(lines[1], "who") == "cloud");
    VT_CHECK(field(lines[1], "name") == "cloud");
  }
  // A capture request of the cloud is no arm: the next keypad arm is not the cloud's.
  rig.run(10000);
  rig.panel.cloud_command(vcore::Command::kCaptureRequest, 4);
  rig.run(20);
  VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kLastCommand)] == "cloud:request_capture:ok");
  rig.panel.set_word(PanelWord::kArmedHome);
  rig.panel.panel_event(81, 98);  // User 02
  rig.run(20);
  lines = told(rig.rec);
  VT_CHECK(types(lines) == "armed,disarmed,armed");
  if (lines.size() == 3)
    VT_CHECK(field(lines[2], "who") == "user");
}

VT_TEST(narrator_an_arm_waits_for_the_panel_to_name_its_user) {
  NarrRig rig;
  rig.boot_disarmed();
  rig.panel.set_word(PanelWord::kArmedHome);  // a quick arm at the keypad: no exit delay
  rig.run(20);
  VT_CHECK(told(rig.rec).empty());  // waiting for who
  rig.panel.panel_event(81, 0);     // the status-made event names nobody
  rig.run(20);
  VT_CHECK(told(rig.rec).empty());
  rig.panel.panel_event(81, 98);  // User 02
  rig.run(20);
  const std::vector<std::string> lines = told(rig.rec);
  VT_CHECK(types(lines) == "armed");
  if (!lines.empty()) {
    VT_CHECK(field(lines[0], "mode") == "home");
    VT_CHECK(field(lines[0], "who") == "user");
    VT_CHECK(field(lines[0], "name") == "User 02");
  }
}

VT_TEST(narrator_a_keyfob_disarm_names_the_keyfob_and_an_unnamed_one_gives_up_after_2_s) {
  NarrRig rig;
  rig.boot_armed_away();
  rig.panel.panel_event(85, 65);  // Fob 01, a moment before the status
  rig.run(20);
  rig.panel.set_word(PanelWord::kDisarmed);
  rig.run(20);
  std::vector<std::string> lines = told(rig.rec);
  VT_CHECK(types(lines) == "disarmed");
  if (!lines.empty()) {
    VT_CHECK(field(lines[0], "who") == "keyfob");
    VT_CHECK(field(lines[0], "name") == "Fob 01");
    VT_CHECK(field(lines[0], "from") == "armed_away");
  }
  // Armed again by nobody the panel names, then disarmed the same way.
  rig.run(10000);
  rig.panel.set_word(PanelWord::kArmedAway);
  rig.run(1900);
  VT_CHECK(told(rig.rec).size() == 1);
  rig.run(200);
  lines = told(rig.rec);
  VT_CHECK(types(lines) == "disarmed,armed");
  if (lines.size() == 2)
    VT_CHECK(field(lines[1], "who") == "unknown");
}

VT_TEST(narrator_the_entry_delay_names_the_zone_that_opened) {
  NarrRig rig;
  rig.boot_armed_away();
  rig.panel.set_zone_open(1, true);
  rig.run(100);
  rig.panel.set_word(PanelWord::kEntryDelay);
  rig.run(20);
  const std::vector<std::string> lines = told(rig.rec);
  VT_CHECK(types(lines) == "entry_delay");
  if (!lines.empty()) {
    VT_CHECK(field(lines[0], "seconds") == "20");
    VT_CHECK(field(lines[0], "zone") == "1");
    VT_CHECK(field(lines[0], "name") == "Zone 01");
    VT_CHECK(field(lines[0], "state") == "entry_delay");
  }
}

VT_TEST(narrator_an_alarm_waits_for_its_cause_and_keeps_it_in_the_entities) {
  NarrRig rig;
  rig.boot_armed_away();
  // MO-07: the status first, the event 1 s later.
  rig.panel.set_word(PanelWord::kTriggered);
  rig.panel.set_siren(true);
  rig.run(20);
  VT_CHECK(types(told(rig.rec)) == "siren_on");  // the alarm waits for its cause
  rig.panel.panel_event(1, 4);                    // Interior Alarm, Zone 04
  rig.run(20);
  std::vector<std::string> lines = told(rig.rec);
  VT_CHECK(types(lines) == "siren_on,triggered");
  if (lines.size() == 2) {
    VT_CHECK(field(lines[1], "cause") == "Interior Alarm");
    VT_CHECK(field(lines[1], "cause_code") == "1");
    VT_CHECK(field(lines[1], "zone") == "4");
    VT_CHECK(field(lines[1], "name") == "Zone 04");
    VT_CHECK(field(lines[1], "state") == "triggered");
  }
  VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kAlarmCause)] == "Interior Alarm");
  VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kAlarmSource)] == "Zone 04");
  VT_CHECK(rig.rec.numbers[static_cast<size_t>(Ent::kAlarmZone)] == 4.0f);
  // A restore and a second alarm event do not replace the first cause of this alarm.
  rig.panel.panel_event(17, 4);
  rig.panel.panel_event(2, 2);
  rig.run(2000);
  VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kAlarmCause)] == "Interior Alarm");
  // The disarm: siren off, the alarm's end with its cause, then the disarm by HA.
  const size_t mark = rig.rec.events.size();
  rig.surface.alarm_control(acp::kDisarmed, rig.now);
  rig.run(200);
  lines = told(rig.rec, mark);
  VT_CHECK(types(lines) == "siren_off,alarm_cancelled,disarmed");
  if (lines.size() == 3) {
    VT_CHECK(field(lines[1], "reason") == "disarmed");
    VT_CHECK(field(lines[1], "cause") == "Interior Alarm");
    VT_CHECK(field(lines[2], "who") == "ha");
    VT_CHECK(field(lines[2], "from") == "triggered");
  }
  // The cause entities keep the last alarm's cause after the disarm.
  VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kAlarmCause)] == "Interior Alarm");
}

VT_TEST(narrator_a_cause_that_came_first_is_told_at_once) {
  NarrRig rig;
  rig.boot_armed_away();
  // MO-08: the event first, the status later.
  rig.panel.panel_event(3, 1);  // Delay Alarm, Zone 01
  rig.run(5000);
  rig.panel.set_word(PanelWord::kTriggered);
  rig.run(20);
  const std::vector<std::string> lines = told(rig.rec);
  VT_CHECK(types(lines) == "triggered");
  if (!lines.empty()) {
    VT_CHECK(field(lines[0], "cause") == "Delay Alarm");
    VT_CHECK(field(lines[0], "zone") == "1");
  }
}

// MO-08 then a siren that times out: the alarm told from its event is handed to the word
// when the panel shows triggered, so it ends when the siren stops like any other, and a
// second zone while still armed is a new alarm with its own cause.
VT_TEST(narrator_an_event_first_alarm_ends_with_the_siren_and_the_next_one_is_told) {
  NarrRig rig;
  rig.boot_armed_away();
  rig.panel.set_word(PanelWord::kEntryDelay);
  rig.run(100);
  rig.panel.panel_event(3, 1);  // Delay Alarm, Zone 01, before the status
  rig.run(100);
  rig.panel.set_word(PanelWord::kTriggered);
  rig.panel.set_siren(true);
  rig.run(100);
  rig.panel.set_siren(false);  // the siren times out, the panel goes back to armed
  rig.panel.set_word(PanelWord::kArmedAway);
  rig.run(6000);
  rig.panel.panel_event(1, 4);  // Interior Alarm, Zone 04
  rig.run(100);
  const std::vector<std::string> lines = told(rig.rec);
  VT_CHECK(types(lines) == "entry_delay,triggered,siren_on,siren_off,alarm_cancelled,triggered");
  if (lines.size() == 6) {
    VT_CHECK(field(lines[1], "cause") == "Delay Alarm");
    VT_CHECK(field(lines[1], "state") == "entry_delay");
    VT_CHECK(field(lines[4], "reason") == "siren_stopped");
    VT_CHECK(field(lines[5], "cause") == "Interior Alarm");
    VT_CHECK(field(lines[5], "zone") == "4");
  }
  VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kAlarmCause)] == "Interior Alarm");
}

// A disarm while the alarm still waits for its cause: everything behind it waits in order,
// and nothing is pushed out of the queue early (an early tell would lose the cause).
VT_TEST(narrator_a_disarm_during_the_cause_wait_keeps_the_order_and_the_cause) {
  NarrRig rig;
  rig.boot_armed_away();
  rig.panel.set_word(PanelWord::kTriggered);
  rig.panel.set_siren(true);
  rig.run(20);
  rig.panel.set_siren(false);
  rig.panel.set_word(PanelWord::kDisarmed);  // a keypad disarm, its user not named yet
  rig.run(20);
  rig.panel.set_word(PanelWord::kArmingHome);  // and at once an arm from the keypad
  rig.run(20);
  rig.panel.panel_event(1, 4);  // the cause, 60 ms late
  rig.run(5000);
  const std::vector<std::string> lines = told(rig.rec);
  VT_CHECK(types(lines) == "siren_on,triggered,siren_off,alarm_cancelled,disarmed,exit_delay");
  if (lines.size() == 6) {
    VT_CHECK(field(lines[1], "cause") == "Interior Alarm");
    VT_CHECK(field(lines[3], "cause") == "Interior Alarm");
  }
}

// MO-35: alarms the panel reports with no event frame. A perimeter zone told only by the
// B0 13 trigger bitmap names its zone; a panic told only by the alarm type names the panic.
// pyvisonic pushes neither with a cause (the old automation keyed on the panel event).
VT_TEST(narrator_an_alarm_with_no_event_takes_its_zone_trigger_or_its_alarm_type) {
  {
    NarrRig rig;
    rig.boot_armed_away();
    rig.panel.trigger(2);
    rig.panel.set_word(PanelWord::kTriggered);
    rig.panel.set_siren(true);
    rig.run(3200);
    const std::vector<std::string> lines = told(rig.rec);
    VT_CHECK(types(lines) == "siren_on,triggered");
    if (lines.size() == 2) {
      VT_CHECK(field(lines[1], "cause") == "Zone triggered");
      VT_CHECK(field(lines[1], "cause_code").empty());
      VT_CHECK(field(lines[1], "zone") == "2");
      VT_CHECK(field(lines[1], "name") == "Zone 02");
    }
    VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kAlarmCause)] == "Zone triggered");
    VT_CHECK(rig.rec.numbers[static_cast<size_t>(Ent::kAlarmZone)] == 2.0f);
  }
  {
    NarrRig rig;
    rig.boot_disarmed();
    rig.panel.edit().alarm = AlarmKind::kPanic;
    rig.run(3200);
    const std::vector<std::string> lines = told(rig.rec);
    VT_CHECK(types(lines) == "triggered");
    if (!lines.empty()) {
      VT_CHECK(field(lines[0], "cause") == "Panic");
      VT_CHECK(field(lines[0], "zone").empty());
    }
  }
  {
    // A trigger long before the alarm is not its cause.
    NarrRig rig;
    rig.boot_armed_away();
    rig.panel.trigger(2);
    rig.run(15000);
    rig.panel.set_word(PanelWord::kTriggered);
    rig.run(3200);
    const std::vector<std::string> lines = told(rig.rec);
    VT_CHECK(types(lines) == "triggered");
    if (!lines.empty())
      VT_CHECK(field(lines[0], "cause") == "Unknown");
  }
}

// A real panel may send the exit delay's Delay Alarm later than the mock does (MO-10). A
// Delay Alarm while plainly armed is never an alarm on its own: a delay zone that opens
// while armed starts the entry delay first (MO-07, MO-08), so only then does it count.
VT_TEST(narrator_a_late_delay_alarm_while_armed_is_no_alarm) {
  NarrRig rig;
  rig.boot_disarmed();
  rig.panel.set_exit_delay(1000);
  rig.surface.alarm_control(acp::kArmedAway, rig.now);
  rig.run(6000);  // armed at 1150 ms
  const size_t mark = rig.rec.events.size();
  rig.panel.panel_event(3, 1);  // 5 s after the arm: outside the 3 s window
  rig.run(5000);
  VT_CHECK(types(told(rig.rec, mark)).empty());
  // A perimeter alarm event while armed still is one (MO-08's rule for the other codes).
  rig.panel.panel_event(2, 2);
  rig.run(100);
  VT_CHECK(types(told(rig.rec, mark)) == "triggered");
}

// A report that is no alarm in itself (a zone or keypad tamper, a PIR mask, a temperature
// alert) while armed is not an alarm on its own: the panel shows triggered when it sounds
// for one. Before this rule such a report while armed home overnight raised a critical
// ALARM push, held the alarm open until the disarm, and so swallowed the `triggered` of a
// real alarm later that night (its push came only from the backstop, with the stale cause).
VT_TEST(narrator_a_tamper_or_temperature_report_while_armed_is_no_alarm_on_its_own) {
  const unsigned reports[] = {6, 7, 103, 111, 117, 134};
  for (const unsigned code : reports) {
    NarrRig rig;
    rig.boot_armed_away();
    rig.panel.panel_event(static_cast<uint8_t>(code), 5);
    rig.run(60000);  // past the 30 s in which it could stand as a cause
    VT_CHECK(told(rig.rec).empty());
    // A real alarm later is told, with its own cause.
    rig.panel.panel_event(1, 4);  // Interior Alarm, Zone 04, before the status (MO-08)
    rig.run(100);
    rig.panel.set_word(PanelWord::kTriggered);
    rig.panel.set_siren(true);
    rig.run(100);
    const std::vector<std::string> lines = told(rig.rec);
    VT_CHECK(types(lines) == "triggered,siren_on");
    if (!lines.empty())
      VT_CHECK(field(lines[0], "cause") == "Interior Alarm");
    VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kAlarmCause)] == "Interior Alarm");
  }
  // The tamper alarm itself (8, 9) while armed still is one, as are the burglary codes.
  NarrRig rig;
  rig.boot_armed_away();
  rig.panel.panel_event(8, 5);
  rig.run(100);
  VT_CHECK(types(told(rig.rec)) == "triggered");
}

VT_TEST(narrator_the_exit_delays_own_delay_alarm_is_no_cause) {
  // MO-10: with the end of the exit delay the panel sends a Delay Alarm with nothing
  // breached. Either just before the armed status (order 0) or just after it (order 1).
  for (int order = 0; order < 2; order++) {
    NarrRig rig;
    rig.boot_disarmed();
    rig.panel.set_exit_delay(1000);
    rig.surface.alarm_control(acp::kArmedAway, rig.now);
    rig.run(order == 0 ? 1100 : 1200);  // armed at 1150 ms: the ack, then the delay
    rig.panel.panel_event(3, 1);
    rig.run(20000);
    VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kAlarmCause)].empty());
    const size_t mark = rig.rec.events.size();
    // Within 30 s an alarm whose event never comes: the stale Delay Alarm is not its cause.
    rig.panel.set_word(PanelWord::kTriggered);
    rig.run(2900);
    VT_CHECK(told(rig.rec, mark).empty());
    rig.run(200);
    const std::vector<std::string> lines = told(rig.rec, mark);
    VT_CHECK(types(lines) == "triggered");
    if (!lines.empty()) {
      VT_CHECK(field(lines[0], "cause") == "Unknown");
      VT_CHECK(field(lines[0], "zone").empty());
    }
    VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kAlarmCause)] == "Unknown");
    VT_CHECK(std::isnan(rig.rec.numbers[static_cast<size_t>(Ent::kAlarmZone)]));
  }
}

VT_TEST(narrator_a_fire_is_an_alarm_although_the_panel_never_shows_triggered) {
  NarrRig rig;
  rig.boot_disarmed();
  rig.panel.panel_event(32, 6);  // Fire, Zone 06
  rig.panel.edit().alarm = AlarmKind::kFire;
  rig.run(20);
  std::vector<std::string> lines = told(rig.rec);
  VT_CHECK(types(lines) == "triggered");
  if (!lines.empty()) {
    VT_CHECK(field(lines[0], "alarm_type") == "fire");
    VT_CHECK(field(lines[0], "cause") == "Fire");
    VT_CHECK(field(lines[0], "state") == "disarmed");
  }
  rig.panel.edit().alarm = AlarmKind::kNone;
  rig.run(20);
  lines = told(rig.rec);
  VT_CHECK(types(lines) == "triggered,alarm_cancelled");
  if (lines.size() == 2) {
    VT_CHECK(field(lines[1], "reason") == "disarmed");
    VT_CHECK(field(lines[1], "cause") == "Fire");
  }
}

VT_TEST(narrator_an_intruder_flag_alone_is_no_alarm) {
  NarrRig rig;
  rig.boot_armed_away();
  rig.panel.edit().alarm = AlarmKind::kIntruder;  // MO-10 keeps it until the disarm
  rig.run(5000);
  VT_CHECK(told(rig.rec).empty());
}

VT_TEST(narrator_a_lost_link_tells_what_waits_and_starts_a_new_baseline) {
  NarrRig rig;
  rig.boot_armed_away();
  rig.panel.set_word(PanelWord::kDisarmed);
  rig.run(20);
  VT_CHECK(told(rig.rec).empty());  // waits for who
  rig.panel.go_quiet(true);
  rig.run(100);
  std::vector<std::string> lines = told(rig.rec);
  VT_CHECK(types(lines) == "disarmed");
  // Back up armed: the new baseline, nothing told.
  rig.panel.come_up(PanelWord::kArmedHome, true);
  rig.run(5000);
  VT_CHECK(told(rig.rec).size() == 1);
}

VT_TEST(narrator_every_alarm_event_carries_the_same_fields_in_the_same_order) {
  NarrRig rig;
  rig.boot_disarmed();
  rig.panel.set_exit_delay(500);
  rig.surface.alarm_control(acp::kArmedHome, rig.now);
  rig.run(3000);
  rig.panel.set_word(PanelWord::kTriggered);
  rig.panel.set_siren(true);
  rig.run(4000);
  rig.surface.alarm_control(acp::kDisarmed, rig.now);
  rig.run(3000);
  const std::vector<std::string> lines = told(rig.rec);
  VT_CHECK(types(lines) == "exit_delay,armed,siren_on,triggered,siren_off,alarm_cancelled,disarmed");
  const char *keys[] = {"type", "state", "from", "mode", "seconds", "zone", "name", "who", "cause", "cause_code",
                        "alarm_type", "reason", "time"};
  for (const std::string &line : lines) {
    size_t at = 0;
    for (const char *key : keys) {
      const size_t found = line.find(std::string(" ") + key + "=", at);
      VT_CHECK(found != std::string::npos);
      at = found == std::string::npos ? at : found + 1;
    }
  }
}

VT_TEST(panel_events_carry_their_category_and_restore) {
  NarrRig rig;
  rig.boot_disarmed();
  const struct {
    uint8_t code;
    const char *category;
    const char *restore;
  } rows[] = {
      {43, "power", "0"},   {44, "power", "1"},   {47, "jamming", "0"}, {48, "jamming", "1"},
      {49, "comms", "0"},   {41, "battery", "0"}, {45, "battery", "0"}, {6, "tamper", "0"},
      {22, "tamper", "1"},  {15, "trouble", "0"}, {1, "alarm", "0"},    {28, "cancel", "0"},
      {85, "disarm", "0"},  {82, "arm", "0"},     {32, "fire", "0"},    {11, "panic", "0"},
      {96, "system", "0"},
  };
  for (const auto &row : rows) {
    rig.panel.panel_event(row.code, 0);
    rig.run(1200);
    const std::string &line = rig.rec.events.back();
    VT_CHECK(line.rfind("esphome.visonic_panel_event", 0) == 0);
    VT_CHECK(field(line, "category") == row.category);
    VT_CHECK(field(line, "restore") == row.restore);
    VT_CHECK(field(line, "event_code") == std::to_string(row.code));
  }
}

VT_TEST(the_29_alarm_cause_names_of_todays_automation_are_exactly_the_alarm_classes) {
  // The event names a typical automation for the old integration reports as an alarm cause.
  const char *names[] = {
      "Interior Alarm", "Perimeter Alarm", "Delay Alarm", "24h Silent Alarm", "24h Audible Alarm", "Tamper",
      "Control Panel Tamper", "Tamper Alarm", "Panic From Keyfob", "Panic From Control Panel", "Duress",
      "Confirm Alarm", "Fire", "Emergency", "Confirm Alarm Emergency", "Gas Alert", "Flood Alert",
      "Extreme Hot Alert", "Freeze Alert", "Human Cold Alert", "Human Hot Alert", "PIR Mask", "Repeater tamper",
      "Sensor outdoor alarm", "Guard sensor alarmed", "Basic KP tamper", "Heat", "CO alarm", "Confirm panic event",
  };
  std::map<std::string, bool> listed;
  for (const char *name : names)
    listed[name] = true;
  VT_CHECK(listed.size() == 29);
  for (unsigned code = 0; code < 152; code++) {
    const bool cause = event_is_alarm_cause(code);
    const bool in_list = listed.count(event_text(code)) != 0;
    if (cause != in_list)
      std::printf("  code %u (%s): cause %d, listed %d\n", code, event_text(code), cause, in_list);
    VT_CHECK(cause == in_list);
  }
}

VT_TEST(event_times_are_iso_utc_from_the_wall_clock) {
  NarrRig rig;
  rig.boot_armed_away();
  vcore::WallTime wall;
  wall.valid = true;
  wall.unix_s = 1797718445;  // 2026-12-19T22:14:05Z
  rig.surface.set_wall(wall);
  rig.panel.panel_event(1, 4);
  rig.panel.set_word(PanelWord::kTriggered);
  rig.run(1200);
  bool seen_panel = false;
  for (const std::string &line : rig.rec.events) {
    if (line.rfind("esphome.visonic_panel_event", 0) == 0) {
      VT_CHECK(field(line, "time") == "2026-12-19T22:14:05+00:00");
      seen_panel = true;
    }
  }
  VT_CHECK(seen_panel);
  const std::vector<std::string> lines = told(rig.rec);
  VT_CHECK(types(lines) == "triggered");
  if (!lines.empty())
    VT_CHECK(field(lines[0], "time") == "2026-12-19T22:14:05+00:00");
  char out[32];
  vcore::WallTime early;
  early.valid = true;
  early.unix_s = 951782400;  // 2000-02-29T00:00:00Z, a leap day
  iso_time(early, out, sizeof(out));
  VT_CHECK(std::string(out) == "2000-02-29T00:00:00+00:00");
  early.valid = false;
  iso_time(early, out, sizeof(out));
  VT_CHECK(std::string(out).empty());
}

// Round 2 (eprom): the delays the start-up download read win over the YAML's. The entry delay
// is the one the opening zone starts: entry delay 2 for a zone of type delay_2.
VT_TEST(narrator_eprom_downloaded_delays_win_over_the_yaml) {
  NarrRig rig;
  rig.boot_disarmed();
  rig.panel.set_download_delays(60, 45, 15);
  rig.panel.set_zone_delay2(3, true);
  rig.panel.set_exit_delay(1500);
  rig.surface.alarm_control(acp::kArmedAway, rig.now);
  rig.run(2000);
  std::vector<std::string> lines = told(rig.rec);
  VT_CHECK(types(lines) == "exit_delay,armed");
  if (!lines.empty())
    VT_CHECK(field(lines[0], "seconds") == "60");
  size_t mark = rig.rec.events.size();
  rig.panel.set_zone_open(1, true);
  rig.run(100);
  rig.panel.set_word(PanelWord::kEntryDelay);
  rig.run(20);
  lines = told(rig.rec, mark);
  VT_CHECK(types(lines) == "entry_delay");
  if (!lines.empty()) {
    VT_CHECK(field(lines[0], "seconds") == "45");
    VT_CHECK(field(lines[0], "zone") == "1");
  }
  // Back to armed, then a delay_2 zone opens: entry delay 2.
  rig.panel.set_zone_open(1, false);
  rig.panel.set_word(PanelWord::kArmedAway);
  rig.run(3000);
  mark = rig.rec.events.size();
  rig.panel.set_zone_open(3, true);
  rig.run(100);
  rig.panel.set_word(PanelWord::kEntryDelay);
  rig.run(20);
  lines = told(rig.rec, mark);
  VT_CHECK(types(lines) == "entry_delay");
  if (!lines.empty()) {
    VT_CHECK(field(lines[0], "seconds") == "15");
    VT_CHECK(field(lines[0], "zone") == "3");
  }
}

// Round 2 (eprom): with only some delays delivered, each missing one falls back to the YAML.
VT_TEST(narrator_eprom_a_delay_not_delivered_keeps_the_yaml) {
  NarrRig rig;
  rig.boot_disarmed();
  rig.panel.set_download_delays(-1, 0, -1);  // entry delay 1 "None" (0 s) is a value
  rig.panel.set_exit_delay(1500);
  rig.surface.alarm_control(acp::kArmedAway, rig.now);
  rig.run(2000);
  std::vector<std::string> lines = told(rig.rec);
  if (!lines.empty())
    VT_CHECK(field(lines[0], "seconds") == "30");
  const size_t mark = rig.rec.events.size();
  rig.panel.set_zone_open(1, true);
  rig.run(100);
  rig.panel.set_word(PanelWord::kEntryDelay);
  rig.run(20);
  lines = told(rig.rec, mark);
  VT_CHECK(types(lines) == "entry_delay");
  if (!lines.empty())
    VT_CHECK(field(lines[0], "seconds") == "0");
}

// Round 2 (eprom): an alarm and the entry delay name the zone by the panel's own text when
// the download gave one. The Alarm source entity keeps the device name.
VT_TEST(narrator_eprom_alarm_names_the_zone_by_its_downloaded_text) {
  NarrRig rig;
  rig.panel.set_zone_label(4, "Back door");
  rig.boot_armed_away();
  rig.panel.set_word(PanelWord::kTriggered);
  rig.panel.set_siren(true);
  rig.panel.panel_event(1, 4);  // Interior Alarm, Zone 04
  rig.run(40);
  const std::vector<std::string> lines = told(rig.rec);
  VT_CHECK(types(lines) == "siren_on,triggered");
  if (lines.size() == 2) {
    VT_CHECK(field(lines[1], "zone") == "4");
    VT_CHECK(field(lines[1], "name") == "Back door");
  }
  VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kAlarmSource)] == "Zone 04");
}
