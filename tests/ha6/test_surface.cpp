// The surface against the fake panel: the alarm state mapping, the boot hold, the slot pool,
// the panel link, the command path and what it reports, events. docs/design/ha-surface.md.

#include <cmath>

#include "rig.h"

using namespace ha6;
using vcore::PanelWord;
using vcore::ZoneShape;

namespace {

uint8_t value_of(PanelWord word, bool link, bool siren, bool own, uint8_t previous) {
  vcore::PanelView view;
  view.line_up = true;
  view.word = word;
  view.siren = siren;
  view.own_session = own;
  return alarm_value(view, link, previous);
}

}  // namespace

// ha-surface.md 4.2, each row.
VT_TEST(alarm_state_mapping_follows_every_row) {
  // 1: link off, whatever else.
  VT_CHECK(value_of(PanelWord::kArmedAway, false, true, false, acp::kArmedAway) == acp::kUnknown);
  // 2: siren.
  VT_CHECK(value_of(PanelWord::kArmedAway, true, true, false, acp::kArmedAway) == acp::kTriggered);
  // 3: our own session keeps the previous value, installer included.
  VT_CHECK(value_of(PanelWord::kDownloading, true, false, true, acp::kDisarmed) == acp::kDisarmed);
  VT_CHECK(value_of(PanelWord::kInstaller, true, false, true, acp::kDisarmed) == acp::kDisarmed);
  // 4: anyone else's session, user test, unknown.
  for (PanelWord word : {PanelWord::kInstaller, PanelWord::kUserTest, PanelWord::kDownloading, PanelWord::kUnknown})
    VT_CHECK(value_of(word, true, false, false, acp::kDisarmed) == acp::kUnknown);
  // 5 to 9.
  VT_CHECK(value_of(PanelWord::kDisarmed, true, false, false, acp::kUnknown) == acp::kDisarmed);
  VT_CHECK(value_of(PanelWord::kArmingHome, true, false, false, 0) == acp::kArming);
  VT_CHECK(value_of(PanelWord::kArmingAway, true, false, false, 0) == acp::kArming);
  VT_CHECK(value_of(PanelWord::kEntryDelay, true, false, false, 0) == acp::kPending);
  VT_CHECK(value_of(PanelWord::kEntryDelayInstant, true, false, false, 0) == acp::kPending);
  for (PanelWord word : {PanelWord::kArmedHome, PanelWord::kArmedHomeBypass, PanelWord::kArmedHomeInstant})
    VT_CHECK(value_of(word, true, false, false, 0) == acp::kArmedHome);
  for (PanelWord word : {PanelWord::kArmedAway, PanelWord::kArmedAwayBypass, PanelWord::kArmedAwayInstant})
    VT_CHECK(value_of(word, true, false, false, 0) == acp::kArmedAway);
}

VT_TEST(the_alarm_is_unknown_from_setup_and_never_the_base_default) {
  Rig rig;
  rig.store_table();
  rig.start();
  // The very first value is 100, published in setup, before any client can list states.
  VT_CHECK(!rig.rec.alarm_history.empty() && rig.rec.alarm_history.front() == acp::kUnknown);
  VT_CHECK(!rig.surface.can_proceed(rig.now));
  rig.panel.come_up(PanelWord::kArmedAway, false);
  rig.run(20);
  VT_CHECK(rig.surface.hold_ended());
  VT_CHECK(rig.surface.hold_end() == HoldEnd::kStatus);
  VT_CHECK(rig.rec.alarm_value == acp::kArmedAway);
  for (int value : rig.rec.alarm_history)
    VT_CHECK(value != acp::kDisarmed);
}

VT_TEST(boot_hold_with_a_valid_table_ends_at_the_first_status_or_times_out) {
  Rig rig;
  rig.options.hold_ms = 20000;
  rig.store_table();
  rig.start();
  rig.run(19990, 10);
  VT_CHECK(!rig.surface.hold_ended());
  rig.run(20, 10);
  VT_CHECK(rig.surface.hold_end() == HoldEnd::kTimeout);
  // A silent panel: the stored table decides the slots, the alarm is unknown, the link off.
  VT_CHECK(rig.rec.alarm_value == acp::kUnknown);
  VT_CHECK(rig.rec.binaries[static_cast<size_t>(Ent::kPanelLink)] == 1);
  VT_CHECK(!rig.rec.hidden[1][static_cast<size_t>(ZoneKey::kState)]);
  VT_CHECK(rig.rec.hidden[6][static_cast<size_t>(ZoneKey::kState)]);  // not enrolled
}

// ha-surface.md section 6, the rows with a blank or corrupt store.
VT_TEST(gate_n17_corrupt_store_fails_closed) {
  // Blank store, panel disarmed, the list is read: the panel's list decides and is stored.
  {
    Rig rig;
    rig.panel_zones();
    rig.start();
    VT_CHECK(rig.rec.binaries[static_cast<size_t>(Ent::kStoreReset)] == 2);
    rig.panel.come_up(PanelWord::kDisarmed, true);
    rig.run(50);
    VT_CHECK(rig.surface.hold_end() == HoldEnd::kZoneList);
    VT_CHECK(!rig.rec.hidden[1][static_cast<size_t>(ZoneKey::kState)]);
    VT_CHECK(rig.rec.hidden[6][static_cast<size_t>(ZoneKey::kState)]);
    const vcore::Loaded<vcore::ZoneTableRecord> stored = vcore::load<vcore::ZoneTableRecord>(rig.store);
    VT_CHECK(stored.stored() && stored.value.shape(4) == ZoneShape::kTrigger);
  }
  // Corrupt store, the boot decides not to log in (the panel is armed): every slot shown.
  {
    Rig rig;
    rig.store_table();
    rig.store.corrupt(vcore::store_key(vcore::RecordId::kZoneTable));
    rig.options.slots = 10;
    rig.start();
    VT_CHECK(rig.rec.binaries[static_cast<size_t>(Ent::kStoreReset)] == 2);
    rig.panel.come_up(PanelWord::kArmedAway, false);
    rig.run(100);
    VT_CHECK(!rig.surface.hold_ended());
    rig.panel.boot_no_login();
    rig.run(20);
    VT_CHECK(rig.surface.hold_end() == HoldEnd::kNoLogin);
    for (uint8_t slot = 1; slot <= 10; slot++) {
      VT_CHECK(!rig.rec.hidden[slot][static_cast<size_t>(ZoneKey::kState)]);
      VT_CHECK(!rig.rec.hidden[slot][static_cast<size_t>(ZoneKey::kTrigger)]);
    }
    VT_CHECK(rig.rec.alarm_value == acp::kArmedAway);
  }
  // Blank store and a silent panel: the zone-list hold times out, every slot shown.
  {
    Rig rig;
    rig.options.slots = 8;
    rig.options.hold_zone_list_ms = 30000;
    rig.start();
    rig.run(30010, 50);
    VT_CHECK(rig.surface.hold_end() == HoldEnd::kTimeout);
    for (uint8_t slot = 1; slot <= 8; slot++)
      VT_CHECK(!rig.rec.hidden[slot][static_cast<size_t>(ZoneKey::kState)]);
    VT_CHECK(rig.rec.alarm_value == acp::kUnknown);
  }
}

VT_TEST(slot_shapes_show_the_right_entities) {
  Rig rig;
  rig.options.zone_tamper = true;
  rig.boot_disarmed();
  const auto hidden = [&](int slot, ZoneKey key) { return rig.rec.hidden[slot][static_cast<size_t>(key)]; };
  // Contact: state, no trigger. Motion: trigger, no state. Shock with contact: both.
  VT_CHECK(!hidden(1, ZoneKey::kState) && hidden(1, ZoneKey::kTrigger));
  VT_CHECK(hidden(4, ZoneKey::kState) && !hidden(4, ZoneKey::kTrigger));
  VT_CHECK(!hidden(5, ZoneKey::kState) && !hidden(5, ZoneKey::kTrigger));
  // Every enrolled slot: bypass, battery, trouble, tamper.
  for (int slot = 1; slot <= 5; slot++) {
    VT_CHECK(!hidden(slot, ZoneKey::kBypass) && !hidden(slot, ZoneKey::kBatteryLow));
    VT_CHECK(!hidden(slot, ZoneKey::kTrouble) && !hidden(slot, ZoneKey::kTamper));
  }
  // A spare slot shows nothing.
  for (size_t k = 0; k < kZoneKeys; k++)
    VT_CHECK(hidden(6, static_cast<ZoneKey>(k)));
  // The table of 3.2, unknown and none shapes.
  VT_CHECK(slot_shows(ZoneShape::kUnknown, ZoneKey::kState, false) && slot_shows(ZoneShape::kUnknown, ZoneKey::kTrigger, false));
  VT_CHECK(!slot_shows(ZoneShape::kNone, ZoneKey::kState, false) && !slot_shows(ZoneShape::kNone, ZoneKey::kTrigger, false));
  VT_CHECK(slot_shows(ZoneShape::kNone, ZoneKey::kBatteryLow, false));
  VT_CHECK(slot_shows(ZoneShape::kTrigger, ZoneKey::kState, true));
  VT_CHECK(shape_of(vcore::SensorKind::kShock) == ZoneShape::kTrigger);
  VT_CHECK(shape_of(vcore::SensorKind::kRepeater) == ZoneShape::kNone);
}

VT_TEST(a_changed_zone_list_sets_restart_needed_and_changes_no_entity) {
  Rig rig;
  rig.store_table();
  rig.panel_zones();
  rig.panel.set_zone(7, vcore::SensorKind::kMagnet, true);  // enrolled since the table was stored
  rig.start();
  rig.panel.come_up(PanelWord::kDisarmed, true);
  rig.run(50);
  VT_CHECK(rig.rec.binaries[static_cast<size_t>(Ent::kRestartNeeded)] == 2);
  VT_CHECK(rig.rec.hidden[7][static_cast<size_t>(ZoneKey::kState)]);  // not until the restart
  const vcore::Loaded<vcore::ZoneTableRecord> stored = vcore::load<vcore::ZoneTableRecord>(rig.store);
  VT_CHECK(stored.value.shape(7) == ZoneShape::kContact);
}

VT_TEST(panel_link_follows_the_quiet_panel_detector) {
  Rig rig;
  rig.options.panel_quiet_ms = 60000;
  rig.boot_disarmed();
  const size_t link = static_cast<size_t>(Ent::kPanelLink);
  VT_CHECK(rig.rec.binaries[link] == 2);
  rig.panel.go_quiet(false);
  rig.run(59000, 100);
  VT_CHECK(rig.rec.binaries[link] == 2);
  rig.run(1100, 100);
  VT_CHECK(rig.rec.binaries[link] == 1);
  VT_CHECK(rig.rec.alarm_value == acp::kUnknown);
  VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kPanelState)] == "unknown");
  // Zone states go to unknown while the link is off.
  VT_CHECK(rig.rec.zone[1][static_cast<size_t>(ZoneKey::kState)] == 3);
  // Frozen detector: a restart wait keeps the value it had.
  rig.panel.come_up(PanelWord::kDisarmed, false);
  rig.run(20);
  VT_CHECK(rig.rec.binaries[link] == 2);
  rig.panel.go_quiet(false);
  rig.panel.edit().quiet_frozen = true;
  rig.run(120000, 1000);
  VT_CHECK(rig.rec.binaries[link] == 2);
  // The detector unfreezes: 60 s have long passed.
  rig.panel.edit().quiet_frozen = false;
  rig.run(20);
  VT_CHECK(rig.rec.binaries[link] == 1);
}

// The master's restart wait (boot-recovery.md rows R8 and R20): the line reads down and the
// detector is frozen, but the panel's frames are still decoded. A link that was on stays on,
// the alarm follows the decoded word, and "safe to update" stays off.
VT_TEST(restart_wait_keeps_the_link_and_follows_the_decoded_word) {
  Rig rig;
  rig.options.panel_quiet_ms = 60000;
  rig.boot_disarmed();
  const size_t link = static_cast<size_t>(Ent::kPanelLink);
  const size_t safe = static_cast<size_t>(Ent::kSafeToUpdate);
  rig.run(31000, 100);
  VT_CHECK(rig.rec.binaries[link] == 2);
  VT_CHECK(rig.rec.binaries[safe] == 2);
  rig.panel.edit().line_up = false;
  rig.panel.edit().quiet_frozen = true;
  rig.panel.edit().restart_wait = true;
  rig.run(1000, 100);
  VT_CHECK(rig.rec.binaries[link] == 2);
  VT_CHECK(rig.rec.binaries[safe] == 1);
  // Armed away at the keypad, decoded in the wait.
  rig.panel.set_word(PanelWord::kArmedAway);
  rig.run(1000, 100);
  VT_CHECK(rig.rec.binaries[link] == 2);
  VT_CHECK(rig.rec.alarm_value == acp::kArmedAway);
  VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kPanelState)] != "unknown");
  rig.panel.set_word(PanelWord::kDisarmed);
  rig.run(1000, 100);
  VT_CHECK(rig.rec.alarm_value == acp::kDisarmed);
  VT_CHECK(rig.rec.binaries[safe] == 1);
}

VT_TEST(safe_to_update_needs_disarmed_idle_and_nothing_running) {
  Rig rig;
  rig.boot_disarmed();
  const size_t safe = static_cast<size_t>(Ent::kSafeToUpdate);
  // On only after 30 s without a break (20 Dec 2026: it flapped every few seconds live).
  VT_CHECK(rig.rec.binaries[safe] == 1);
  rig.run(30100);
  VT_CHECK(rig.rec.binaries[safe] == 2);
  // A state reading older than the command gate's 5 s window does not make it unsafe: the
  // panel reports about every 6 s.
  rig.panel.edit().disarmed_idle_fresh = false;
  rig.run(20);
  VT_CHECK(rig.rec.binaries[safe] == 2);
  rig.panel.edit().disarmed_idle_fresh = true;
  rig.panel.start_capture(4, 2, vcore::CaptureOrigin::kHa);
  rig.run(20);
  VT_CHECK(rig.rec.binaries[safe] == 1);
  rig.run(2000);
  VT_CHECK(rig.rec.binaries[safe] == 1);  // the capture is over, the 30 s run again
  rig.run(30100);
  VT_CHECK(rig.rec.binaries[safe] == 2);
  rig.panel.edit().exclusive_held = true;
  rig.run(20);
  VT_CHECK(rig.rec.binaries[safe] == 1);
  rig.panel.edit().exclusive_held = false;
  // Each term of the rule on its own, from a steady `on`. A break shorter than 30 s
  // starts the window again.
  rig.run(30100);
  VT_CHECK(rig.rec.binaries[safe] == 2);
  rig.panel.set_word(PanelWord::kArmedHome);
  rig.run(20);
  VT_CHECK(rig.rec.binaries[safe] == 1);
  rig.panel.set_word(PanelWord::kDisarmed);
  rig.run(20000);
  VT_CHECK(rig.rec.binaries[safe] == 1);
  rig.run(10200);
  VT_CHECK(rig.rec.binaries[safe] == 2);
  rig.panel.edit().siren = true;
  rig.run(20);
  VT_CHECK(rig.rec.binaries[safe] == 1);
  rig.panel.edit().siren = false;
  rig.run(30100);
  VT_CHECK(rig.rec.binaries[safe] == 2);
  rig.panel.edit().alarm = vcore::AlarmKind::kIntruder;
  rig.run(20);
  VT_CHECK(rig.rec.binaries[safe] == 1);
  rig.panel.edit().alarm = vcore::AlarmKind::kNone;
  rig.run(30100);
  VT_CHECK(rig.rec.binaries[safe] == 2);
  rig.panel.edit().ready_known = false;
  rig.run(20);
  VT_CHECK(rig.rec.binaries[safe] == 1);
}

VT_TEST(entity_commands_map_and_refusals_show_in_last_command) {
  vcore::CommandFlags flags;
  flags.ha_arm = true;  // no disarm flag
  Rig rig(flags);
  rig.boot_disarmed();
  rig.surface.alarm_control(acp::kArmedAway, rig.now);
  rig.run(200);
  VT_CHECK(rig.panel.sent_count() == 1 && rig.panel.sent(0).request.command == vcore::Command::kArmAway);
  VT_CHECK(rig.panel.sent(0).request.origin == vcore::Origin::kHaEntity);
  VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kLastCommand)] == "ha_entity:arm_away:ok");
  rig.run(2000);
  VT_CHECK(rig.rec.alarm_value == acp::kArmedAway);
  // Disarm with the flag off: refused, shown, and a command_failed event.
  rig.surface.alarm_control(acp::kDisarmed, rig.now);
  rig.run(50);
  VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kLastCommand)] == "ha_entity:disarm:gate_off");
  VT_CHECK(rig.rec.events_named("esphome.visonic_command_failed") == 1);
  VT_CHECK(rig.rec.events.back() == "esphome.visonic_command_failed origin=ha_entity command=disarm reason=gate_off");
  // Arm vacation reaches control() and is refused as invalid.
  rig.surface.alarm_control(acp::kArmedVacation, rig.now);
  VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kLastCommand)] == "ha_entity:arm_vacation:invalid");
  // TRIGGER arrives as PENDING: the siren, behind its own flag.
  rig.surface.alarm_control(acp::kPending, rig.now);
  VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kLastCommand)] == "ha_entity:trigger:gate_off");
}

VT_TEST(arm_instant_options_change_what_the_entity_sends) {
  Rig rig;
  rig.options.arm_away_instant = true;
  rig.boot_disarmed();
  rig.surface.alarm_control(acp::kArmedAway, rig.now);
  rig.run(200);
  VT_CHECK(rig.panel.sent_count() == 1 && rig.panel.sent(0).request.command == vcore::Command::kArmAwayInstant);
}

VT_TEST(actions_answer_after_the_panel_and_carry_error_codes) {
  Rig rig;
  rig.boot_disarmed();
  rig.surface.act_arm(11, "away", rig.now);
  VT_CHECK(rig.rec.response(11) == nullptr);  // not inside the call
  rig.run(200);
  VT_CHECK(rig.rec.response(11) != nullptr && rig.rec.response(11)->ok);
  rig.surface.act_arm(12, "sideways", rig.now);
  VT_CHECK(rig.rec.response(12) != nullptr && !rig.rec.response(12)->ok);
  VT_CHECK(rig.rec.response(12)->error.rfind("invalid: ", 0) == 0);
  // Access denied: the call fails with `denied` and Code mismatch turns on.
  rig.panel.deny_next();
  rig.surface.act_disarm(13, rig.now);
  rig.run(200);
  VT_CHECK(rig.rec.response(13) != nullptr && rig.rec.response(13)->error.rfind("denied: ", 0) == 0);
  VT_CHECK(rig.rec.binaries[static_cast<size_t>(Ent::kCodeMismatch)] == 2);
  // The link down: not_ready, at once.
  rig.panel.go_quiet(true);
  rig.run(20);
  rig.surface.act_disarm(14, rig.now);
  VT_CHECK(rig.rec.response(14) != nullptr && rig.rec.response(14)->error.rfind("not_ready: ", 0) == 0);
  // A command the panel never answers is answered `timeout` inside the API's 30 s.
  rig.panel.come_up(PanelWord::kArmedAway, false);
  rig.run(20);
  rig.panel.swallow_next();
  rig.surface.act_disarm(15, rig.now);
  rig.run(24000, 100);
  VT_CHECK(rig.rec.response(15) == nullptr);
  rig.run(2000, 100);
  VT_CHECK(rig.rec.response(15) != nullptr && rig.rec.response(15)->error.rfind("timeout: ", 0) == 0);
}

// Option B: a change of mode goes through the arm action, which the base class cannot drop.
VT_TEST(the_arm_action_changes_mode_while_armed) {
  Rig rig;
  rig.boot_disarmed();
  rig.surface.act_arm(21, "home", rig.now);
  rig.run(2000);
  VT_CHECK(rig.rec.alarm_value == acp::kArmedHome);
  rig.surface.act_arm(22, "away", rig.now);
  rig.run(2000);
  VT_CHECK(rig.rec.response(22) != nullptr && rig.rec.response(22)->ok);
  VT_CHECK(rig.rec.alarm_value == acp::kArmedAway);
}

// The panel's last state is old: the switch still works, as the desk asks for a fresh one
// (31 Dec 2026, found from Apple Home on a real panel).
VT_TEST(bypass_switch_works_on_an_old_state) {
  Rig rig;
  rig.boot_disarmed();
  rig.panel.edit().disarmed_idle_fresh = false;
  rig.panel.edit().disarmed_idle_stale = true;
  rig.surface.bypass_switch(2, true, rig.now);
  rig.run(1000);
  VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kLastCommand)] == "ha_entity:bypass_on:ok");
  VT_CHECK(rig.rec.bypass[2] == 2);
}

VT_TEST(bypass_switch_snaps_back_when_refused) {
  Rig rig;
  rig.boot_disarmed();
  const unsigned before = rig.rec.bypass_publishes;
  rig.panel.set_word(PanelWord::kArmedHome);
  rig.run(20);
  rig.surface.bypass_switch(2, true, rig.now);
  VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kLastCommand)] == "ha_entity:bypass_on:not_disarmed");
  VT_CHECK(rig.rec.bypass_publishes > before && rig.rec.bypass[2] == 1);
  rig.panel.set_word(PanelWord::kDisarmed);
  rig.run(20);
  rig.surface.bypass_switch(2, true, rig.now);
  rig.run(300);
  VT_CHECK(rig.rec.bypass[2] == 2);  // the panel reported it
}

VT_TEST(zone_triggers_fire_only_while_the_link_is_up_and_pulse_when_asked) {
  Rig rig;
  rig.options.trigger_pulse = true;
  rig.options.trigger_hold_ms = 5000;
  rig.boot_disarmed();
  rig.panel.trigger(4);
  rig.run(20);
  VT_CHECK(rig.rec.events_named("esphome.visonic_zone_trigger") == 1);
  VT_CHECK(rig.rec.events.back() == "esphome.visonic_zone_trigger zone=4 kind=motion");
  VT_CHECK(rig.rec.triggers.size() == 1 && rig.rec.triggers[0] == 4);
  VT_CHECK(rig.rec.zone[4][static_cast<size_t>(ZoneKey::kState)] == 2);
  rig.run(3000);
  rig.panel.trigger(4);  // inside the hold: extends it, no new `on`
  rig.run(4000);
  VT_CHECK(rig.rec.zone[4][static_cast<size_t>(ZoneKey::kState)] == 2);
  rig.run(1100);
  VT_CHECK(rig.rec.zone[4][static_cast<size_t>(ZoneKey::kState)] == 1);
  rig.panel.go_quiet(true);
  rig.run(20);
  rig.panel.trigger(4);
  rig.run(20);
  VT_CHECK(rig.rec.events_named("esphome.visonic_zone_trigger") == 2);
}

VT_TEST(panel_events_are_coalesced_as_today) {
  Rig rig;
  rig.boot_disarmed();
  // System first, then a better name for the same event: one event, with the better name.
  rig.panel.panel_event(85, 0);
  rig.run(100);
  rig.panel.panel_event(85, 97);
  rig.run(1200);
  VT_CHECK(rig.rec.events_named("esphome.visonic_panel_event") == 1);
  VT_CHECK(rig.rec.events.back().find("event=Disarmed") != std::string::npos);
  VT_CHECK(rig.rec.events.back().find("name=User 01") != std::string::npos);
  VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kLastEvent)] == "User 01: Disarmed");
  // The same again inside 5 s: dropped. After 5 s: sent.
  rig.panel.panel_event(85, 97);
  rig.run(1200);
  VT_CHECK(rig.rec.events_named("esphome.visonic_panel_event") == 1);
  rig.run(4000);
  rig.panel.panel_event(85, 97);
  rig.run(1200);
  VT_CHECK(rig.rec.events_named("esphome.visonic_panel_event") == 2);
  // A zone event carries the zone and its sensor type.
  rig.panel.panel_event(3, 4);
  rig.run(1200);
  VT_CHECK(rig.rec.events.back().find("name=Zone 04") != std::string::npos);
  VT_CHECK(rig.rec.events.back().find("zone=4 sensor_type=motion") != std::string::npos);
  VT_CHECK(rig.rec.events.back().find("action=panelupdate") != std::string::npos);
  // A better name wins only near its event: the same code from `System` 10 s later is new.
  const size_t before = rig.rec.events_named("esphome.visonic_panel_event");
  rig.run(10000);
  rig.panel.panel_event(3, 0);
  rig.run(1200);
  VT_CHECK(rig.rec.events_named("esphome.visonic_panel_event") == before + 1);
}

VT_TEST(captures_fire_file_and_end_events_and_keep_the_last_capture) {
  Rig rig;
  rig.boot_disarmed();
  rig.surface.act_request_capture(31, true, 4, 2, rig.now);
  rig.run(2000);
  const Recorder::Response *answer = rig.rec.response(31);
  VT_CHECK(answer != nullptr && answer->ok && answer->json == "{\"result\":\"sent\",\"queued\":0}");
  VT_CHECK(rig.rec.events_named("esphome.visonic_capture_file") == 2);
  VT_CHECK(rig.rec.events_named("esphome.visonic_capture") == 1);
  VT_CHECK(rig.rec.events.back().find("files=2 lost=0 reason=last") != std::string::npos);
  const std::string &last = rig.rec.texts[static_cast<size_t>(Ent::kLastCapture)];
  VT_CHECK(last.size() > 9 && last.substr(8) == ",4,2,last");
  bool first_without_count = false;
  for (const std::string &e : rig.rec.events) {
    if (e.find("visonic_capture_file") != std::string::npos && e.find("index=1 count= ") != std::string::npos)
      first_without_count = true;
  }
  VT_CHECK(first_without_count);
}

VT_TEST(no_user_code_in_any_state_event_or_answer) {
  // Part of gate G-N14 (its frozen test also scans the store and the log: Phase 7).
  // The surface never holds a code, so none can leave it. This scans everything it handed
  // out in a busy session for the fixture user code and download code, in the forms a
  // careless format would give them.
  Rig rig;
  rig.boot_disarmed();
  rig.surface.act_arm(41, "away", rig.now);
  rig.run(2000);
  rig.surface.act_disarm(42, rig.now);
  rig.panel.panel_event(85, 97);
  rig.run(2000);
  rig.surface.act_status(43, rig.now);
  rig.surface.act_zone_info(44, 1);
  const std::string all = rig.rec.everything();
  for (const char *code : {"1234", "5678", "12 34", "56 78", "0x12, 0x34"})
    VT_CHECK(all.find(code) == std::string::npos);
}

VT_TEST(the_first_values_follow_the_never_unknown_rules) {
  Rig rig;
  rig.store_table();
  rig.start();
  VT_CHECK(rig.rec.binaries[static_cast<size_t>(Ent::kCodeMismatch)] == 1);
  VT_CHECK(rig.rec.binaries[static_cast<size_t>(Ent::kPanelLink)] == 1);
  VT_CHECK(rig.rec.binaries[static_cast<size_t>(Ent::kSafeToUpdate)] == 1);
  VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kLimitedReason)] == "none");
  VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kPanelState)] == "unknown");
  VT_CHECK(std::isnan(rig.rec.numbers[static_cast<size_t>(Ent::kCaptureZone)]));
}

VT_TEST(publish_order_inside_one_pass) {
  Rig rig;
  rig.boot_disarmed();
  rig.rec.all.clear();
  rig.panel.set_word(PanelWord::kArmedHome);
  rig.panel.edit().alarm = vcore::AlarmKind::kNone;
  rig.run(10);
  // alarm type, alarm, ready, last event, panel state.
  size_t alarm = 0, ready = 0, state = 0;
  for (size_t n = 0; n < rig.rec.all.size(); n++) {
    const std::string &line = rig.rec.all[n];
    if (line.rfind("alarm=", 0) == 0)
      alarm = n + 1;
    if (line == "bin" + std::to_string(static_cast<int>(Ent::kReady)) + "=off")
      ready = n + 1;
    if (line == "text" + std::to_string(static_cast<int>(Ent::kPanelState)) + "=armed_home")
      state = n + 1;
  }
  VT_CHECK(alarm != 0 && ready != 0 && state != 0);
  VT_CHECK(alarm < ready && ready < state);
}

// 20 Dec 2026: the panel reported downloading for a moment after our own clock write had
// released the line, and the alarm read unknown for 4 s. A download or installer report
// inside the session gap after our own session keeps the value shown; later, or with no
// session of ours before it, it is unknown. Command gating is not changed (view.own_session).
VT_TEST(alarm_keeps_its_value_through_the_lagging_report_of_our_own_session) {
  Rig rig;
  rig.boot_disarmed();
  VT_CHECK(rig.rec.alarm_value == acp::kDisarmed);
  rig.panel.edit().own_session = true;
  rig.panel.set_word(PanelWord::kDownloading);
  rig.run(200);
  VT_CHECK(rig.rec.alarm_value == acp::kDisarmed);
  rig.panel.edit().own_session = false;  // released; the panel still says downloading
  rig.run(5000);
  VT_CHECK(rig.rec.alarm_value == acp::kDisarmed);
  rig.run(5200);
  VT_CHECK(rig.rec.alarm_value == acp::kUnknown);
  rig.panel.set_word(PanelWord::kDisarmed);
  rig.run(200);
  VT_CHECK(rig.rec.alarm_value == acp::kDisarmed);
  // Somebody else's session with none of ours before it: unknown at once.
  rig.run(20000);
  rig.panel.set_word(PanelWord::kDownloading);
  rig.run(200);
  VT_CHECK(rig.rec.alarm_value == acp::kUnknown);
}
