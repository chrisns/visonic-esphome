#include "vh_rules.h"

namespace esphome::visonic {

using vcore::PanelView;
using vcore::PanelWord;
using vcore::SensorKind;
using vcore::ZoneShape;

uint8_t alarm_value(const PanelView &view, bool link_on, uint8_t previous, bool own_recent) {
  // 1: the link is off. The firmware cannot vouch for the state.
  if (!link_on)
    return acp::kUnknown;
  // 2: the siren flag.
  if (view.siren)
    return acp::kTriggered;
  switch (view.word) {
    case PanelWord::kDownloading:
    case PanelWord::kInstaller:
      // 3: our own session keeps the value it had, so that an arm can still reach control()
      // and wait out S5. 4: anybody else's session is not a state we can vouch for.
      return (view.own_session || own_recent) ? previous : acp::kUnknown;
    case PanelWord::kUserTest:
    case PanelWord::kUnknown:
      return acp::kUnknown;
    case PanelWord::kDisarmed:
      return acp::kDisarmed;
    case PanelWord::kArmingHome:
    case PanelWord::kArmingAway:
      return acp::kArming;
    case PanelWord::kEntryDelay:
    case PanelWord::kEntryDelayInstant:
      return acp::kPending;
    case PanelWord::kArmedHome:
    case PanelWord::kArmedHomeBypass:
    case PanelWord::kArmedHomeInstant:
      return acp::kArmedHome;
    case PanelWord::kArmedAway:
    case PanelWord::kArmedAwayBypass:
    case PanelWord::kArmedAwayInstant:
      return acp::kArmedAway;
    case PanelWord::kTriggered:
      return acp::kTriggered;
  }
  return acp::kUnknown;
}

bool LinkDetector::update(const PanelView &view, vcore::ms_t now, vcore::ms_t quiet_ms) {
  if (view.quiet_frozen)
    return on_;
  const bool recent = view.have_frame && now >= view.last_frame_ms && now - view.last_frame_ms < quiet_ms;
  on_ = view.line_up && recent;
  return on_;
}

bool safe_to_update(const PanelView &view, bool job_running) {
  // Disarmed and idle as last decoded. Not disarmed_idle_fresh: that is the 5 s window of the
  // command gate (T-N03), and the panel reports about every 6 s, so the entity flapped
  // (20 Dec 2026). The link (the caller) already says frames are arriving.
  const bool disarmed_idle = view.ready_known && view.word == vcore::PanelWord::kDisarmed && !view.siren &&
                             view.alarm == vcore::AlarmKind::kNone;
  return view.line_up && disarmed_idle && view.startup_download_done && !view.exclusive_held && !view.capture_active &&
         !job_running;
}

const char *hold_end_text(HoldEnd end) {
  switch (end) {
    case HoldEnd::kHolding:
      return "holding";
    case HoldEnd::kStatus:
      return "status";
    case HoldEnd::kZoneList:
      return "zone_list";
    case HoldEnd::kNoLogin:
      return "no_login";
    case HoldEnd::kStartFailed:
      return "start_failed";
    case HoldEnd::kTimeout:
      return "timeout";
  }
  return "holding";
}

HoldEnd boot_hold(bool table_valid, const PanelView &view, vcore::ms_t since_boot, vcore::ms_t hold_ms,
                  vcore::ms_t hold_zone_list_ms) {
  if (table_valid) {
    if (view.line_up)
      return HoldEnd::kStatus;
    return since_boot >= hold_ms ? HoldEnd::kTimeout : HoldEnd::kHolding;
  }
  if (view.zone_list_read)
    return HoldEnd::kZoneList;
  // The list cannot be read now. Waiting longer would only keep Home Assistant from the alarm.
  if (view.boot_no_login)
    return HoldEnd::kNoLogin;
  if (view.start_failed)
    return HoldEnd::kStartFailed;
  return since_boot >= hold_zone_list_ms ? HoldEnd::kTimeout : HoldEnd::kHolding;
}

ZoneShape shape_of(SensorKind kind) {
  switch (kind) {
    case SensorKind::kMagnet:
    case SensorKind::kWired:
      return ZoneShape::kContact;
    case SensorKind::kMotion:
    case SensorKind::kCamera:
    case SensorKind::kGlassBreak:
    case SensorKind::kSound:
    case SensorKind::kSmoke:
    case SensorKind::kFlood:
    case SensorKind::kGas:
    case SensorKind::kShock:
      return ZoneShape::kTrigger;
    case SensorKind::kShockContact:
      return ZoneShape::kContactTrigger;
    case SensorKind::kTemperature:
    case SensorKind::kRepeater:
      return ZoneShape::kNone;
    case SensorKind::kUnknown:
      return ZoneShape::kUnknown;
  }
  return ZoneShape::kUnknown;
}

const char *zone_key_text(ZoneKey key) {
  switch (key) {
    case ZoneKey::kState:
      return "state";
    case ZoneKey::kTrigger:
      return "trigger";
    case ZoneKey::kBypass:
      return "bypass";
    case ZoneKey::kBatteryLow:
      return "battery_low";
    case ZoneKey::kTrouble:
      return "trouble";
    case ZoneKey::kTamper:
      return "tamper";
  }
  return "state";
}

bool slot_shows(ZoneShape shape, ZoneKey key, bool trigger_pulse) {
  if (shape == ZoneShape::kNotEnrolled)
    return false;
  switch (key) {
    case ZoneKey::kState:
      switch (shape) {
        case ZoneShape::kContact:
        case ZoneShape::kContactTrigger:
        case ZoneShape::kUnknown:
          return true;
        case ZoneShape::kTrigger:
          return trigger_pulse;
        case ZoneShape::kNone:
        case ZoneShape::kNotEnrolled:
          return false;
      }
      return true;
    case ZoneKey::kTrigger:
      return shape == ZoneShape::kTrigger || shape == ZoneShape::kContactTrigger || shape == ZoneShape::kUnknown;
    case ZoneKey::kBypass:
    case ZoneKey::kBatteryLow:
    case ZoneKey::kTrouble:
    case ZoneKey::kTamper:
      return true;
  }
  return true;
}

bool zone_trouble(const vcore::ZoneView &zone) {
  return zone.trouble || zone.tamper || zone.missing || zone.inactive || zone.one_way;
}

void boot_shapes(bool table_valid, const vcore::ZoneTableRecord &stored, HoldEnd end,
                 const vcore::ZoneTableRecord &panel_list, vcore::ZoneTableRecord *out) {
  if (table_valid) {
    *out = stored;
    return;
  }
  if (end == HoldEnd::kZoneList) {
    *out = panel_list;
    return;
  }
  // No table and no list: every slot, shape unknown. Hiding would make Home Assistant
  // delete every zone entity.
  *out = vcore::ZoneTableRecord::fallback(vcore::Status::kBlank);
}

bool shapes_differ(const vcore::ZoneTableRecord &built, const vcore::ZoneTableRecord &panel_list, unsigned slots) {
  for (unsigned zone = 1; zone <= slots && zone <= vcore::kZoneSlots; zone++) {
    if (built.shape(zone) != panel_list.shape(zone))
      return true;
  }
  return false;
}

bool entity_command(uint8_t requested, bool arm_home_instant, bool arm_away_instant, vcore::Command *out) {
  switch (requested) {
    case acp::kArmedAway:
      *out = arm_away_instant ? vcore::Command::kArmAwayInstant : vcore::Command::kArmAway;
      return true;
    case acp::kArmedHome:
      *out = arm_home_instant ? vcore::Command::kArmHomeInstant : vcore::Command::kArmHome;
      return true;
    case acp::kDisarmed:
      *out = vcore::Command::kDisarm;
      return true;
    case acp::kPending:  // how the API's TRIGGER reaches control() (spike B2, A8)
    case acp::kTriggered:
      *out = vcore::Command::kSiren;
      return true;
    default:
      return false;
  }
}

}  // namespace esphome::visonic
