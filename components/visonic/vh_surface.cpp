#include "vh_surface.h"

#include <cstdio>
#include <cstring>

#include "esphome/components/visonic_core/vc_map.h"

namespace esphome::visonic {

using vcore::Command;
using vcore::CommandRequest;
using vcore::ms_t;
using vcore::Origin;
using vcore::Outcome;
using vcore::PanelEvent;
using vcore::PanelEventKind;
using vcore::PanelView;
using vcore::ZoneShape;

static constexpr ms_t kCoalesceHoldMs = 1000;    // ha-surface.md 8.1: a 1 s hold
static constexpr ms_t kCoalesceRepeatMs = 5000;  // a repeat inside 5 s is dropped
static constexpr size_t kLastEventMax = 60;

#if !VISONIC_MAP_HAS_TEXT
struct NumberText {
  char text[256][4];
};
static constexpr NumberText make_number_text() {
  NumberText out{};
  for (unsigned n = 0; n < 256; n++) {
    unsigned at = 0;
    if (n >= 100)
      out.text[n][at++] = static_cast<char>('0' + n / 100);
    if (n >= 10)
      out.text[n][at++] = static_cast<char>('0' + (n / 10) % 10);
    out.text[n][at] = static_cast<char>('0' + n % 10);
  }
  return out;
}
static constexpr NumberText kNumberText = make_number_text();
#endif

static const char *hex8(uint32_t value, char *out) {
  std::snprintf(out, 9, "%08x", static_cast<unsigned>(value));
  return out;
}

// ---------------------------------------------------------------------------- boot

void Surface::setup(ms_t now, uint32_t random) {
  now_ = now;
  boot_ms_ = now;
  const vcore::Loaded<vcore::ZoneTableRecord> table = vcore::load<vcore::ZoneTableRecord>(store_);
  table_valid_ = table.stored();
  table_reset_ = vcore::record_was_reset(table.state);
  stored_ = table.value;
  shapes_ = stored_;

  const vcore::Loaded<JobMarkerRecord> marker = vcore::load<JobMarkerRecord>(store_);
  if (marker.stored() && marker.value.set())
    interrupted_ = marker.value;

  jobs_.configure(engine_, &store_, this, random);
  narrator_.configure(NarratorOptions{options_.exit_delay_s, options_.entry_delay_s});
  narrator_.attach_model(&model_);
  desk_.set_listener(this);

  // The first values. The alarm entity never shows the base class's default (disarmed):
  // it is `unknown` until the firmware can vouch for a state.
  alarm_ = acp::kUnknown;
  entities_.alarm(alarm_);
  alarm_published_ = true;
  publish_text_(Ent::kPanelState, "unknown");
  publish_text_(Ent::kAlarmType, "unknown");
  publish_binary_(Ent::kPanelLink, false);
  publish_text_(Ent::kPanelMode, panel_mode_text(vcore::PanelMode::kStarting));
  publish_text_(Ent::kLimitedReason, "none");
  publish_binary_(Ent::kCodeMismatch, false);
  publish_binary_(Ent::kRestartNeeded, false);
  publish_binary_(Ent::kSafeToUpdate, false);
  publish_binary_(Ent::kStoreReset, table_reset_ || model_.view().store_reset);
  publish_binary_(Ent::kCaptureActive, false);
  publish_number_(Ent::kCapturesQueued, 0.0f);
  publish_number_(Ent::kCaptureZone, NAN);
  if (options_.cloud_enabled) {
    publish_binary_(Ent::kCloudLink, false);
    publish_text_(Ent::kCloudState, cloud_stage_text(vcore::CloudStage::kOff));
  }
  if (interrupted_.set()) {
    std::snprintf(last_command_, sizeof(last_command_), "ha_action:%s:interrupted",
                  job_action_text(static_cast<JobOp>(interrupted_.op - 1)));
    entities_.text(Ent::kLastCommand, last_command_);
  }
  for (int16_t &value : config_published_)
    value = -1;

  // Config entities: the option names come from the settings table that was linked.
  if (options_.config_enabled) {
    // fixh (F10): the labels come from the map the engine writes through, when it has one;
    // map 0 only when it has none yet. config_select refuses when the two differ.
    const vcore::Result<vcore::PanelMap> engine_map =
        engine_ != nullptr ? engine_->panel_map() : vcore::Result<vcore::PanelMap>(vcore::Status::kNoMap);
    const vcore::Result<vcore::PanelMap> map = engine_map.ok() ? engine_map : vcore::PanelMap::at(0);
    if (map.ok()) {
      labels_type_ = map.value.panel_type();
      labels_revision_ = map.value.revision();
    }
    for (uint8_t n = 0; n < options_.config_entity_count && n < kConfigEntityMax; n++) {
      const ConfigEntityDef &def = options_.config_entities[n];
      if (def.is_switch || !map.ok())
        continue;
      // A zone entity's labels come from its first candidate row: the zone's class is not
      // known at boot, and a select alias has one row (vc_zone_params.cpp).
      vcore::Applies applies = vcore::Applies::kUnknown;
      const vcore::Result<vcore::MapSetting> setting = config_setting_(map.value, def.key, &applies);
      if (!setting.ok())
        continue;
      const char *labels[32];
      size_t count = 0;
      const unsigned options = vcore::map_option_count(setting.value);
      for (unsigned i = 0; i < options && count < 32; i++) {
#if VISONIC_MAP_HAS_TEXT
        labels[count++] = vcore::map_option_label(setting.value, i);
#else
        // No display text in a lean table: the option's number is its name. The texts are
        // read-only data, so a lean build costs no static RAM for them.
        const unsigned value = vcore::map_option_value(setting.value, i);
        labels[count++] = value < 256 ? kNumberText.text[value] : "?";
#endif
      }
      entities_.config_options(n, labels, count);
    }
  }
}

bool Surface::can_proceed(ms_t now) {
  now_ = now;
  if (hold_end_ != HoldEnd::kHolding)
    return true;
  const HoldEnd end =
      boot_hold(table_valid_, model_.view(), now - boot_ms_, options_.hold_ms, options_.hold_zone_list_ms);
  if (end == HoldEnd::kHolding)
    return false;
  hold_end_ = end;
  end_hold_(now);
  return true;
}

void Surface::end_hold_(ms_t now) {
  const PanelView &view = model_.view();
  boot_shapes(table_valid_, stored_, hold_end_, model_.zone_list(), &shapes_);
  // The slot entities of this boot: decided once, before the API lists anything.
  for (uint8_t slot = 1; slot <= options_.slots; slot++) {
    for (size_t k = 0; k < kZoneKeys; k++) {
      const auto key = static_cast<ZoneKey>(k);
      if (built_(key) && !slot_shows(shapes_.shape(slot), key, options_.trigger_pulse))
        entities_.hide(slot, key);
    }
  }
  store_reset_ = table_reset_ || view.store_reset;
  publish_binary_(Ent::kStoreReset, store_reset_);
  if (view.zone_list_read) {
    if (!table_valid_ || shapes_differ(stored_, model_.zone_list(), vcore::kZoneSlots))
      zone_table_due_ = true;
    if (table_valid_ && shapes_differ(shapes_, model_.zone_list(), options_.slots))
      restart_needed_ = true;
  }
  publish_binary_(Ent::kRestartNeeded, restart_needed_);
  loop(now);
}

// ---------------------------------------------------------------------------- the loop pass

void Surface::loop(ms_t now) {
  now_ = now;
  if (hold_end_ == HoldEnd::kHolding) {
    // Nobody listens yet. The zone list may arrive during the hold: the hold itself reads it.
    PanelEvent event;
    while (model_.next_event(event)) {
      if (event.kind == PanelEventKind::kZoneList)
        continue;
    }
    return;
  }
  const PanelView &view = model_.view();
  const bool link = link_.update(view, now, options_.panel_quiet_ms);
  desk_.tick(now);
  drain_events_(now);
  if (coalesce_.have && !coalesce_.sent && now >= coalesce_.due)
    send_panel_event_(now);
  publish_panel_(now);
  publish_zones_(now);
  narrator_.step(view, link, now);
  jobs_.tick(now);
  tick_inline_(now);
  publish_config_(now);
  for (PendingCall &pending : pending_) {
    if (pending.ticket != 0 && now >= pending.until) {
      respond_error_(pending.call, ErrorCode::kTimeout);
      pending = PendingCall{};
    }
  }
  // The panel's list is written at a quiet moment: a sync writes flash on the loop thread.
  if (zone_table_due_ && !view.exclusive_held && !view.capture_active) {
    vcore::ZoneTableRecord list = model_.zone_list();
    if (vcore::save(store_, list) == vcore::Status::kOk) {
      zone_table_due_ = false;
      stored_ = list;
    }
  }
  link_was_on_ = link;
}

void Surface::publish_panel_(ms_t now) {
  (void) now;
  const PanelView &view = model_.view();
  const bool link = link_.on();
  // Order: alarm type, alarm, ready, last event, panel state (ha-surface.md 2.1).
  publish_text_(Ent::kAlarmType, link ? alarm_kind_text(view.alarm) : "unknown");
  if (view.own_session)
    own_held_at_ = now_ == 0 ? 1 : now_;
  const bool own_recent = own_held_at_ != 0 && now_ - own_held_at_ < kOwnSessionTailMs;
  const uint8_t value = alarm_value(view, link, alarm_, own_recent);
  if (!alarm_published_ || value != alarm_) {
    alarm_ = value;
    alarm_published_ = true;
    entities_.alarm(value);
  }
  if (link && view.ready_known) {
    publish_binary_(Ent::kReady, view.ready);
  } else {
    publish_binary_unknown_(Ent::kReady);
  }
  publish_text_(Ent::kPanelState, link ? panel_word_text(view.word) : "unknown");

  publish_binary_(Ent::kPanelLink, link);
  publish_text_(Ent::kPanelMode, panel_mode_text(view.mode));
  publish_text_(Ent::kLimitedReason, view.limited_decided ? limited_reason_text(view.limited) : "none");
  publish_binary_(Ent::kCodeMismatch, view.code_mismatch);
  if (link && view.trouble_known) {
    publish_binary_(Ent::kPanelTrouble, view.trouble);
  } else {
    publish_binary_unknown_(Ent::kPanelTrouble);
  }
  publish_binary_(Ent::kRestartNeeded, restart_needed_);
  {
    // On only after 30 s without a break (the cloud's sessions, every 6 s or so, made it
    // flap); off at once.
    const bool safe = link && safe_to_update(view, jobs_.running());
    if (!safe)
      safe_since_ = 0;
    else if (safe_since_ == 0)
      safe_since_ = now_ == 0 ? 1 : now_;
    publish_binary_(Ent::kSafeToUpdate, safe && now_ - safe_since_ >= kSafeSteadyMs);
  }
  publish_binary_(Ent::kCaptureActive, view.capture_active);
  publish_number_(Ent::kCapturesQueued, static_cast<float>(view.captures_queued));
  publish_number_(Ent::kCaptureZone, view.capture_active && view.capture_zone != 0
                                         ? static_cast<float>(view.capture_zone)
                                         : NAN);
  if (options_.cloud_enabled) {
    publish_binary_(Ent::kCloudLink, view.cloud_link);
    publish_text_(Ent::kCloudState, cloud_stage_text(view.cloud));
  }
  if (options_.trouble_detail)
    publish_trouble_detail_(link && view.trouble_known);
}

// "none", or the kind and the zones behind it: "communication (missing: 12; low battery: 4, 12)".
// The zones are listed only while the panel itself reports trouble. A list too long for the
// buffer ends in "..." after a whole number.
void Surface::publish_trouble_detail_(bool known) {
  char out[sizeof(trouble_detail_)];
  const vcore::TroubleKind kind = known ? model_.view().trouble_kind : vcore::TroubleKind::kNone;
  size_t n = static_cast<size_t>(std::snprintf(out, sizeof(out), "%s", trouble_kind_text(kind)));
  if (kind != vcore::TroubleKind::kNone) {
    static const char *const kLabel[] = {"missing", "inactive", "tamper", "low battery"};
    uint64_t in[4] = {};
    for (uint8_t slot = 1; slot <= options_.slots; slot++) {
      if (shapes_.shape(slot) == ZoneShape::kNotEnrolled)
        continue;
      const vcore::ZoneView zone = model_.zone(slot);
      const bool set[4] = {zone.missing, zone.inactive, zone.tamper, zone.battery_low};
      for (size_t i = 0; i < 4; i++)
        in[i] |= static_cast<uint64_t>(set[i]) << (slot - 1);
    }
    bool open = false;
    bool full = false;
    for (size_t i = 0; i < 4 && !full; i++) {
      bool first = true;
      for (uint8_t slot = 1; slot <= options_.slots && !full; slot++) {
        if (((in[i] >> (slot - 1)) & 1u) == 0)
          continue;
        char item[24];
        if (first) {
          std::snprintf(item, sizeof(item), "%s%s: %u", open ? "; " : " (", kLabel[i], static_cast<unsigned>(slot));
        } else {
          std::snprintf(item, sizeof(item), ", %u", static_cast<unsigned>(slot));
        }
        const size_t len = std::strlen(item);
        full = n + len + sizeof(", ...)") > sizeof(out);
        n += static_cast<size_t>(std::snprintf(out + n, sizeof(out) - n, "%s", full ? ", ..." : item));
        first = false;
        open = true;
      }
    }
    if (open)
      std::snprintf(out + n, sizeof(out) - n, ")");
  }
  const auto ent = static_cast<size_t>(Ent::kTroubleDetail);
  if (published_[ent] != kNever && std::strcmp(out, trouble_detail_) == 0)
    return;
  published_[ent] = kOn;
  std::memcpy(trouble_detail_, out, sizeof(trouble_detail_));
  entities_.text(Ent::kTroubleDetail, trouble_detail_);
}

bool Surface::built_(ZoneKey key) const {
  switch (key) {
    case ZoneKey::kState:
      return options_.zone_state;
    case ZoneKey::kTrigger:
      return options_.zone_trigger;
    case ZoneKey::kBypass:
      return desk_.flags().ha_bypass;
    case ZoneKey::kBatteryLow:
      return options_.zone_battery_low;
    case ZoneKey::kTrouble:
      return options_.zone_trouble;
    case ZoneKey::kTamper:
      return options_.zone_tamper;
  }
  return false;
}

bool Surface::listed_(uint8_t slot, ZoneKey key) const {
  return slot >= 1 && slot <= options_.slots && built_(key) &&
         slot_shows(shapes_.shape(slot), key, options_.trigger_pulse);
}

void Surface::zone_value_(uint8_t slot, ZoneKey key, bool known, bool value) {
  if (!listed_(slot, key))
    return;
  uint8_t &was = zone_published_[slot - 1][static_cast<size_t>(key)];
  const uint8_t now_state = known ? (value ? kOn : kOff) : kUnknownPublished;
  if (was == now_state)
    return;
  // Nothing was ever published: there is no state to clear.
  if (!known && was == kNever)
    return;
  was = now_state;
  if (known) {
    entities_.zone_binary(slot, key, value);
  } else {
    entities_.zone_unknown(slot, key);
  }
}

void Surface::publish_zones_(ms_t now) {
  const bool link = link_.on();
  for (uint8_t slot = 1; slot <= options_.slots; slot++) {
    const ZoneShape shape = shapes_.shape(slot);
    if (shape == ZoneShape::kNotEnrolled)
      continue;
    const vcore::ZoneView zone = model_.zone(slot);
    const bool known = link && zone.known;
    const uint64_t bit = 1ULL << (slot - 1);
    if (known && zone.open && (zone_open_ & bit) == 0)
      narrator_.note_zone_open(slot, now);
    zone_open_ = known && zone.open ? zone_open_ | bit : zone_open_ & ~bit;
    if (shape == ZoneShape::kTrigger && options_.trigger_pulse) {
      // A pulse: on at each trigger, off `trigger_hold` after the last. Off after boot.
      zone_value_(slot, ZoneKey::kState, link, now < pulse_until_[slot - 1]);
    } else {
      zone_value_(slot, ZoneKey::kState, known, zone.open);
    }
    zone_value_(slot, ZoneKey::kBatteryLow, known, zone.battery_low);
    zone_value_(slot, ZoneKey::kTrouble, known, zone_trouble(zone));
    zone_value_(slot, ZoneKey::kTamper, known, zone.tamper);
    // A switch keeps its last value when the state is not known.
    if (known && listed_(slot, ZoneKey::kBypass) &&
        (!bypass_known_[slot - 1] || bypass_value_[slot - 1] != zone.bypassed)) {
      bypass_known_[slot - 1] = true;
      bypass_value_[slot - 1] = zone.bypassed;
      entities_.zone_bypass(slot, zone.bypassed);
    }
  }
}

void Surface::publish_config_(ms_t) {
  if (!options_.config_enabled || engine_ == nullptr)
    return;
  const vcore::Result<vcore::PanelMap> map = engine_->panel_map();
  if (!map.ok())
    return;
  for (uint8_t n = 0; n < options_.config_entity_count && n < kConfigEntityMax; n++) {
    const ConfigEntityDef &def = options_.config_entities[n];
    vcore::Applies applies = vcore::Applies::kUnknown;
    const vcore::Result<vcore::MapSetting> setting = config_setting_(map.value, def.key, &applies);
    uint64_t value = 0;
    // Never optimistic: no state until the value has been read back. A zone entity whose
    // device has no such setting, or is not known yet, stays unknown.
    if (!setting.ok() || applies != vcore::Applies::kYes || !engine_->known_value(setting.value.id, &value))
      continue;
    int16_t shown = -1;
    if (def.is_switch) {
      shown = value != 0 ? 1 : 0;
    } else {
      const unsigned options = vcore::map_option_count(setting.value);
      for (unsigned i = 0; i < options; i++) {
        if (vcore::map_option_value(setting.value, i) == value)
          shown = static_cast<int16_t>(i);
      }
    }
    if (shown < 0 || shown == config_published_[n])
      continue;
    config_published_[n] = shown;
    if (def.is_switch) {
      entities_.config_switch(n, shown != 0);
    } else {
      entities_.config_select(n, static_cast<size_t>(shown));
    }
  }
}

vcore::Result<vcore::MapSetting> Surface::config_setting_(const vcore::PanelMap &map, const char *key,
                                                          vcore::Applies *applies) const {
  vcore::ZoneClassSource classes;
  if (engine_ != nullptr) {
    classes.ctx = engine_;
    classes.class_of = [](const void *ctx, unsigned zone) -> uint8_t {
      return static_cast<const ConfigEngine *>(ctx)->zone_class(zone);
    };
  }
  return vcore::cfg_resolve_key(map, classes, key, applies);
}

void Surface::publish_text_(Ent ent, const char *value) {
  const auto n = static_cast<size_t>(ent);
  if (published_[n] != kNever && last_word_[n] == value)
    return;
  published_[n] = kOn;
  last_word_[n] = value;
  entities_.text(ent, value);
}

void Surface::publish_binary_(Ent ent, bool value) {
  const auto n = static_cast<size_t>(ent);
  const uint8_t state = value ? kOn : kOff;
  if (published_[n] == state)
    return;
  published_[n] = state;
  entities_.binary(ent, value);
}

void Surface::publish_binary_unknown_(Ent ent) {
  const auto n = static_cast<size_t>(ent);
  if (published_[n] == kNever || published_[n] == kUnknownPublished)
    return;
  published_[n] = kUnknownPublished;
  entities_.binary_unknown(ent);
}

void Surface::publish_number_(Ent ent, float value) {
  const auto n = static_cast<size_t>(ent);
  const bool same = number_published_[n] &&
                    ((std::isnan(value) && std::isnan(last_number_[n])) || value == last_number_[n]);
  if (same)
    return;
  number_published_[n] = true;
  last_number_[n] = value;
  entities_.number(ent, value);
}

// ---------------------------------------------------------------------------- events

void Surface::drain_events_(ms_t now) {
  PanelEvent event;
  while (model_.next_event(event)) {
    counters_.events++;
    switch (event.kind) {
      case PanelEventKind::kPanelEvent:
        panel_event_(event, now);
        break;
      case PanelEventKind::kZoneTrigger:
        zone_trigger_(event, now);
        break;
      case PanelEventKind::kCaptureFile:
        capture_file_(event);
        break;
      case PanelEventKind::kCaptureEnd:
        capture_end_(event);
        break;
      case PanelEventKind::kZoneList:
        zone_list_(now);
        break;
      case PanelEventKind::kCloudCommand: {
        // S7: the cloud armed or disarmed through its own role: the narrator says who=cloud.
        CommandRequest request;
        request.origin = Origin::kCloud;
        request.command = static_cast<Command>(event.event_code);
        request.zone = event.zone;
        narrator_.note_command(request, now);
        // last_command (ha-surface.md 2.4): every command, from any origin. The cloud role
        // gated it and the panel took it on the wire.
        note_(origin_text(Origin::kCloud), command_text(request.command), ErrorCode::kOk);
        break;
      }
    }
  }
}

// The integration's coalescing: an event waits 1 s; a better name than `System` for the
// same event replaces it; the same event with the same name inside 5 s is not sent twice.
void Surface::panel_event_(const PanelEvent &raw, ms_t now) {
  PanelEvent event = raw;
  if (!event.time.valid)
    event.time = wall_;  // pyvisonic stamps an event with the time it arrived
  narrator_.note_panel_event(event, now);
  Coalesce &c = coalesce_;
  if (c.have && c.event.event_code == event.event_code) {
    if (c.event.name_code == event.name_code && now - c.at < kCoalesceRepeatMs) {
      counters_.events_dropped++;
      return;
    }
    if (c.event.name_code != 0 && event.name_code == 0 && now - c.at < kCoalesceRepeatMs) {
      counters_.events_dropped++;
      return;  // the name we hold is better. Later, `System` is a new event
    }
    if (c.event.name_code == 0 && !c.sent) {
      c.event.name_code = event.name_code;  // replace `System`, keep the first time
      c.event.zone = event.zone;
    }
  }
  if (c.have && !c.sent)
    send_panel_event_(now);
  c.have = true;
  c.sent = false;
  c.event = event;
  c.at = now;
  c.due = now + kCoalesceHoldMs;
}

void Surface::send_panel_event_(ms_t now) {
  Coalesce &c = coalesce_;
  c.sent = true;
  if (c.have_last && c.last_code == c.event.event_code && c.last_name == c.event.name_code &&
      c.at - c.last_at < kCoalesceRepeatMs) {
    counters_.events_dropped++;
    return;
  }
  c.have_last = true;
  c.last_code = c.event.event_code;
  c.last_name = c.event.name_code;
  c.last_at = c.at;
  (void) now;

  char name[24];
  unsigned zone = 0;
  device_name(c.event.name_code, name, sizeof(name), &zone);
  const char *text = event_text(c.event.event_code);
  std::snprintf(last_event_, kLastEventMax + 1, "%s: %s", name, text);
  entities_.text(Ent::kLastEvent, last_event_);

  char code[12];
  char name_code[12];
  char zone_text[12] = "";
  std::snprintf(code, sizeof(code), "%u", static_cast<unsigned>(c.event.event_code));
  std::snprintf(name_code, sizeof(name_code), "%u", static_cast<unsigned>(c.event.name_code));
  const char *sensor = "";
  if (zone != 0) {
    std::snprintf(zone_text, sizeof(zone_text), "%u", zone);
    sensor = sensor_kind_text(model_.zone(zone).sensor);
  }
  char when[32] = "";
  iso_time(c.event.time, when, sizeof(when));
  const EventClassOf cls = event_class(c.event.event_code);
  const EventField fields[] = {
      {"action", "panelupdate"}, {"event", text},          {"event_code", code},   {"name", name},
      {"name_code", name_code},  {"zone", zone_text},      {"sensor_type", sensor}, {"time", when},
      {"category", event_class_text(cls.cls)}, {"restore", cls.restore ? "1" : "0"},
  };
  events_.fire("esphome.visonic_panel_event", fields, sizeof(fields) / sizeof(fields[0]));
  if (options_.panel_event)
    entities_.panel_event_entity();
}

void Surface::zone_trigger_(const PanelEvent &event, ms_t now) {
  const uint8_t zone = event.zone;
  if (zone < 1 || zone > vcore::kZoneSlots || !link_.on())
    return;
  char zone_text[12];
  std::snprintf(zone_text, sizeof(zone_text), "%u", static_cast<unsigned>(zone));
  const EventField fields[] = {{"zone", zone_text}, {"kind", trigger_kind_text(model_.zone(zone).sensor)}};
  events_.fire("esphome.visonic_zone_trigger", fields, 2);
  narrator_.note_zone_open(zone, now);
  narrator_.note_zone_trigger(zone, now);
  if (listed_(zone, ZoneKey::kTrigger))
    entities_.zone_trigger(zone);
  if (zone <= options_.slots && shapes_.shape(zone) == ZoneShape::kTrigger && options_.trigger_pulse)
    pulse_until_[zone - 1] = now + options_.trigger_hold_ms;
}

void Surface::capture_file_(const PanelEvent &event) {
  char id[9];
  char zone[12];
  char index[12];
  char count[12] = "";
  char size[12];
  char path[32];
  hex8(event.capture_id, id);
  std::snprintf(zone, sizeof(zone), "%u", static_cast<unsigned>(event.zone));
  std::snprintf(index, sizeof(index), "%u", static_cast<unsigned>(event.index));
  if (event.count != 0)
    std::snprintf(count, sizeof(count), "%u", static_cast<unsigned>(event.count));
  std::snprintf(size, sizeof(size), "%u", static_cast<unsigned>(event.size));
  std::snprintf(path, sizeof(path), "/capture/%s/%u", id, static_cast<unsigned>(event.index));
  const EventField fields[] = {
      {"capture_id", id},
      {"zone", zone},
      {"index", index},
      {"count", count},
      {"type", capture_type_text(event.type)},
      {"size", size},
      {"last", event.last ? "1" : "0"},
      {"origin", capture_origin_text(event.origin)},
      {"path", path},
  };
  events_.fire("esphome.visonic_capture_file", fields, sizeof(fields) / sizeof(fields[0]));
  if (!event.resend) {
    std::snprintf(last_capture_, sizeof(last_capture_), "%s,%u,%u,receiving", id, static_cast<unsigned>(event.zone),
                  static_cast<unsigned>(event.index));
    entities_.text(Ent::kLastCapture, last_capture_);
  }
}

void Surface::capture_end_(const PanelEvent &event) {
  char id[9];
  char zone[12];
  char files[12];
  char lost[12];
  hex8(event.capture_id, id);
  std::snprintf(zone, sizeof(zone), "%u", static_cast<unsigned>(event.zone));
  std::snprintf(files, sizeof(files), "%u", static_cast<unsigned>(event.files));
  std::snprintf(lost, sizeof(lost), "%u", static_cast<unsigned>(event.lost));
  const EventField fields[] = {
      {"capture_id", id}, {"zone", zone}, {"origin", capture_origin_text(event.origin)},
      {"files", files},   {"lost", lost}, {"reason", capture_end_text(event.reason)},
  };
  events_.fire("esphome.visonic_capture", fields, sizeof(fields) / sizeof(fields[0]));
  std::snprintf(last_capture_, sizeof(last_capture_), "%s,%u,%u,%s", id, static_cast<unsigned>(event.zone),
                static_cast<unsigned>(event.files), capture_end_text(event.reason));
  entities_.text(Ent::kLastCapture, last_capture_);
}

void Surface::zone_list_(ms_t) {
  const vcore::ZoneTableRecord &list = model_.zone_list();
  // Entities do not change in this boot (set_internal after setup is undefined, B2 B2).
  if (shapes_differ(shapes_, list, options_.slots))
    restart_needed_ = true;
  if (!table_valid_ || shapes_differ(stored_, list, vcore::kZoneSlots))
    zone_table_due_ = true;
}

// ---------------------------------------------------------------------------- commands

void Surface::note_(const char *origin, const char *command, ErrorCode code) {
  std::snprintf(last_command_, sizeof(last_command_), "%s:%s:%s", origin, command, error_code_text(code));
  entities_.text(Ent::kLastCommand, last_command_);
  if (code != ErrorCode::kOk) {
    counters_.refused++;
    const EventField fields[] = {{"origin", origin}, {"command", command}, {"reason", error_code_text(code)}};
    events_.fire("esphome.visonic_command_failed", fields, 3);
  }
}

void Surface::on_command(const CommandRequest &request, Outcome outcome) {
  counters_.commands++;
  note_(origin_text(request.origin), command_text(request.command), error_of(outcome));
  if (outcome != Outcome::kOk)
    narrator_.drop_command(request);
  // A refused bypass snaps the switch back to what the panel says.
  if ((request.command == Command::kBypassOn || request.command == Command::kBypassOff) && outcome != Outcome::kOk &&
      request.zone >= 1 && request.zone <= vcore::kZoneSlots && listed_(request.zone, ZoneKey::kBypass)) {
    entities_.zone_bypass(request.zone, bypass_value_[request.zone - 1]);
  }
}

void Surface::command_(const CommandRequest &request, uint32_t call, bool want_data) {
  Outcome refused = Outcome::kInternal;
  const vcore::Ticket ticket = desk_.submit(request, vcore::CommandDone{&Surface::command_done_, this}, &refused);
  if (ticket == 0) {
    respond_error_(call, error_of(refused));
    return;
  }
  narrator_.note_command(request, now_);
  for (PendingCall &pending : pending_) {
    if (pending.ticket == 0) {
      pending = PendingCall{ticket, call, request.command == Command::kCaptureRequest, want_data,
                            now_ + kCommandAnswerMs};
      return;
    }
  }
  // The desk holds no more than this table, so this is not reached. Answer anyway.
  respond_ok_(call);
}

void Surface::command_done_(void *ctx, vcore::Ticket ticket, Outcome outcome) {
  auto *self = static_cast<Surface *>(ctx);
  for (PendingCall &pending : self->pending_) {
    if (pending.ticket != ticket || ticket == 0)
      continue;
    const PendingCall was = pending;
    pending = PendingCall{};
    if (outcome != Outcome::kOk) {
      self->respond_error_(was.call, error_of(outcome));
    } else if (was.capture && was.want_data) {
      const vcore::CaptureQueued where = self->model_.capture_queued(ticket);
      self->json_.clear();
      self->json_.begin_object();
      self->json_.kv("result", where == vcore::CaptureQueued::kSent     ? "sent"
                               : where == vcore::CaptureQueued::kQueued ? "queued"
                                                                        : "ignored_full");
      self->json_.kn("queued", self->model_.view().captures_queued);
      self->json_.end_object();
      self->respond_json_(was.call);
    } else {
      self->respond_ok_(was.call);
    }
    return;
  }
}

void Surface::alarm_control(uint8_t requested, ms_t now) {
  now_ = now;
  Command command = Command::kDisarm;
  if (!entity_command(requested, options_.arm_home_instant, options_.arm_away_instant, &command)) {
    const char *what = requested == acp::kArmedVacation       ? "arm_vacation"
                       : requested == acp::kArmedCustomBypass ? "arm_custom_bypass"
                       : requested == acp::kArmedNight        ? "arm_night"
                                                               : "unknown";
    note_(origin_text(Origin::kHaEntity), what, ErrorCode::kInvalid);
    return;
  }
  Outcome refused = Outcome::kInternal;
  const CommandRequest request{Origin::kHaEntity, command, 0, 0};
  if (desk_.submit(request, vcore::CommandDone{}, &refused) != 0)
    narrator_.note_command(request, now);
}

void Surface::bypass_switch(uint8_t slot, bool on, ms_t now) {
  now_ = now;
  Outcome refused = Outcome::kInternal;
  (void) desk_.submit(CommandRequest{Origin::kHaEntity, on ? Command::kBypassOn : Command::kBypassOff, slot, 0},
                      vcore::CommandDone{}, &refused);
}

void Surface::config_select(uint8_t index, size_t option, ms_t now) {
  if (index >= options_.config_entity_count || index >= kConfigEntityMax)
    return;
  const ConfigEntityDef &def = options_.config_entities[index];
  if (!options_.config_allow_write || engine_ == nullptr) {
    note_(origin_text(Origin::kHaEntity), "set_setting", ErrorCode::kGateOff);
    if (config_published_[index] >= 0)
      entities_.config_select(index, static_cast<size_t>(config_published_[index]));
    return;
  }
  JobRequest request{};
  request.op = JobOp::kSetSetting;
  std::snprintf(request.key, sizeof(request.key), "%s", def.key);
  const vcore::Result<vcore::PanelMap> map = engine_->panel_map();
  if (map.ok() && (map.value.panel_type() != labels_type_ || map.value.revision() != labels_revision_)) {
    // fixh (F10): the option shown came from another map: its index means another value here.
    note_(origin_text(Origin::kHaEntity), "set_setting", ErrorCode::kNoMap);
    return;
  }
  vcore::Applies applies = vcore::Applies::kUnknown;
  const vcore::Result<vcore::MapSetting> setting =
      map.ok() ? config_setting_(map.value, def.key, &applies) : vcore::Result<vcore::MapSetting>(vcore::Status::kNoMap);
  if (!setting.ok() || option >= vcore::map_option_count(setting.value)) {
    note_(origin_text(Origin::kHaEntity), "set_setting", ErrorCode::kInvalid);
    return;
  }
  std::snprintf(request.value, sizeof(request.value), "%u",
                static_cast<unsigned>(vcore::map_option_value(setting.value, static_cast<unsigned>(option))));
  job_action_(0, false, request, false, now);
}

void Surface::config_switch(uint8_t index, bool on, ms_t now) {
  if (index >= options_.config_entity_count || index >= kConfigEntityMax)
    return;
  if (!options_.config_allow_write || engine_ == nullptr) {
    note_(origin_text(Origin::kHaEntity), "set_setting", ErrorCode::kGateOff);
    if (config_published_[index] >= 0)
      entities_.config_switch(index, config_published_[index] != 0);
    return;
  }
  JobRequest request{};
  request.op = JobOp::kSetSetting;
  std::snprintf(request.key, sizeof(request.key), "%s", options_.config_entities[index].key);
  std::snprintf(request.value, sizeof(request.value), "%u", on ? 1U : 0U);
  job_action_(0, false, request, false, now);
}

void Surface::refresh_button(ms_t now) {
  JobRequest request{};
  request.op = JobOp::kRefresh;
  std::snprintf(request.key, sizeof(request.key), "entities");
  job_action_(0, false, request, false, now);
}

// ---------------------------------------------------------------------------- actions

void Surface::respond_error_(uint32_t call, ErrorCode code) {
  responses_.respond(call, false, error_message(code), nullptr, 0);
}

void Surface::respond_ok_(uint32_t call) { responses_.respond(call, true, "", nullptr, 0); }

void Surface::respond_json_(uint32_t call) {
  if (json_.overflow()) {
    counters_.responses_cut++;
    respond_error_(call, ErrorCode::kInternal);
    return;
  }
  responses_.respond(call, true, "", json_.data(), json_.size());
}

static bool arm_mode(const char *mode, Command *out) {
  if (std::strcmp(mode, "home") == 0) {
    *out = Command::kArmHome;
  } else if (std::strcmp(mode, "away") == 0) {
    *out = Command::kArmAway;
  } else if (std::strcmp(mode, "home_instant") == 0) {
    *out = Command::kArmHomeInstant;
  } else if (std::strcmp(mode, "away_instant") == 0) {
    *out = Command::kArmAwayInstant;
  } else {
    return false;
  }
  return true;
}

void Surface::act_arm(uint32_t call, const char *mode, ms_t now) {
  now_ = now;
  Command command = Command::kArmAway;
  if (!arm_mode(mode, &command)) {
    respond_error_(call, ErrorCode::kInvalid);
    return;
  }
  command_(CommandRequest{Origin::kHaAction, command, 0, 0}, call, false);
}

void Surface::act_disarm(uint32_t call, ms_t now) {
  now_ = now;
  command_(CommandRequest{Origin::kHaAction, Command::kDisarm, 0, 0}, call, false);
}

void Surface::act_panel_command(uint32_t call, const char *command, ms_t now) {
  now_ = now;
  Command what = Command::kMute;
  if (std::strcmp(command, "mute") == 0) {
    what = Command::kMute;
  } else if (std::strcmp(command, "panic") == 0) {
    what = Command::kPanic;
  } else if (std::strcmp(command, "trigger") == 0) {
    what = Command::kSiren;
  } else {
    respond_error_(call, ErrorCode::kInvalid);
    return;
  }
  command_(CommandRequest{Origin::kHaAction, what, 0, 0}, call, false);
}

void Surface::act_set_bypass(uint32_t call, int32_t zone, bool bypass, ms_t now) {
  now_ = now;
  if (zone < 1 || zone > static_cast<int32_t>(vcore::kZoneSlots)) {
    respond_error_(call, ErrorCode::kInvalid);
    return;
  }
  command_(CommandRequest{Origin::kHaAction, bypass ? Command::kBypassOn : Command::kBypassOff,
                          static_cast<uint8_t>(zone), 0},
           call, false);
}

void Surface::act_request_capture(uint32_t call, bool want_data, int32_t zone, int32_t frames, ms_t now) {
  now_ = now;
  if (zone < 1 || zone > static_cast<int32_t>(vcore::kZoneSlots) || frames < 1 || frames > 10) {
    respond_error_(call, ErrorCode::kInvalid);
    return;
  }
  command_(CommandRequest{Origin::kHaAction, Command::kCaptureRequest, static_cast<uint8_t>(zone),
                          static_cast<uint8_t>(frames)},
           call, want_data);
}

void Surface::act_capture_index(uint32_t call) {
  vcore::CaptureFile files[16];
  const size_t count = files_ != nullptr ? files_->list(files, 16) : 0;
  json_.clear();
  json_.begin_object();
  json_.key("captures");
  json_.begin_array();
  for (size_t n = 0; n < count; n++) {
    bool first_of_capture = true;
    for (size_t m = 0; m < n; m++)
      first_of_capture = first_of_capture && files[m].capture_id != files[n].capture_id;
    if (!first_of_capture)
      continue;
    char id[9];
    json_.begin_object();
    json_.kv("capture_id", hex8(files[n].capture_id, id));
    json_.kn("zone", files[n].zone);
    json_.kv("origin", capture_origin_text(files[n].origin));
    json_.key("files");
    json_.begin_array();
    for (size_t m = n; m < count; m++) {
      if (files[m].capture_id != files[n].capture_id)
        continue;
      json_.begin_object();
      json_.kn("index", files[m].index);
      json_.kv("type", capture_type_text(files[m].type));
      json_.kn("size", files[m].size);
      json_.end_object();
    }
    json_.end_array();
    json_.end_object();
  }
  json_.end_array();
  json_.end_object();
  respond_json_(call);
}

void Surface::act_status(uint32_t call, ms_t now) {
  const PanelView &view = model_.view();
  char id[9];
  json_.clear();
  json_.begin_object();
  json_.kv("build", options_.build_summary);
  json_.kv("table_id", hex8(visonic_map::kTableId, id));
  json_.kn("maps", vcore::PanelMap::baked());
  json_.kv("panel_mode", panel_mode_text(view.mode));
  json_.kv("panel_state", link_.on() ? panel_word_text(view.word) : "unknown");
  json_.kv("limited_reason", view.limited_decided ? limited_reason_text(view.limited) : "none");
  json_.kv("code_doubt", code_doubt_text(view.code_doubt));
  json_.kb("panel_link", link_.on());
  json_.key("clock");
  json_.begin_object();
  json_.kb("ok", view.clock_ok);
  json_.kn("writes", view.clock_writes);
  json_.kb("last_write_failed", view.clock_write_failed);
  json_.end_object();
  {
    char bits[17], prev[17];
    std::snprintf(bits, sizeof(bits), "%016llx", static_cast<unsigned long long>(view.trig_bits));
    std::snprintf(prev, sizeof(prev), "%016llx", static_cast<unsigned long long>(view.trig_prev_bits));
    json_.key("triggers");
    json_.begin_object();
    json_.kv("bitmap", bits);
    json_.kv("bitmap_before", prev);
    json_.kn("bitmap_len", view.trig_len);
    json_.kn("bitmap_frames", view.trig_bitmap_frames);
    json_.kn("zone_events", view.trig_zone_events);
    json_.kn("last_events", view.trig_last_events);
    json_.kn("records_local_now", view.trig_rec_local_now);
    json_.key("records");
    json_.begin_array();
    for (uint8_t r = 0; r < view.trig_rec_n; r++) {
      json_.begin_array();
      json_.num(view.trig_rec_zone[r]);
      json_.num(view.trig_rec_code[r]);
      json_.num(view.trig_rec_prev[r]);
      json_.num(view.trig_rec_stamp[r]);
      json_.end_array();
    }
    json_.end_array();
    json_.end_object();
  }
  // haent: the panel trouble, its kind as pyvisonic names it and the inputs that set it.
  {
    char sources[64];
    (void) trouble_sources_text(view.trouble_sources, sources, sizeof(sources));
    json_.key("trouble");
    json_.begin_object();
    json_.kb("known", view.trouble_known);
    json_.kv("kind", trouble_kind_text(view.trouble_kind));
    json_.kv("sources", sources);
    json_.end_object();
  }
  json_.key("cloud");
  json_.begin_object();
  json_.kb("link", view.cloud_link);
  json_.kv("state", cloud_stage_text(view.cloud));
  json_.end_object();
  if (view.have_frame && now >= view.last_frame_ms) {
    json_.kn("link_age_s", static_cast<int64_t>((now - view.last_frame_ms) / 1000));
  } else {
    json_.key("link_age_s");
    json_.null();
  }
  json_.kv("boot_hold", hold_end_text(hold_end_));
  json_.key("store");
  json_.begin_object();
  json_.kv("zone_table", table_valid_ ? "ok" : table_reset_ ? "reset" : "ok");
  json_.kb("reset", store_reset_);
  json_.end_object();
  if (interrupted_.set()) {
    json_.key("interrupted");
    json_.begin_object();
    json_.kv("op", job_action_text(static_cast<JobOp>(interrupted_.op - 1)));
    const char kind[2] = {static_cast<char>(interrupted_.kind), '\0'};
    json_.kv("kind", kind);
    json_.kn("number", interrupted_.number);
    json_.end_object();
  }
  json_.key("counters");
  json_.begin_object();
  json_.kn("commands", counters_.commands);
  json_.kn("refused", counters_.refused);
  json_.kn("events", counters_.events);
  json_.kn("events_coalesced", counters_.events_dropped);
  json_.kn("jobs", static_cast<int64_t>(jobs_.used()));
  json_.end_object();
  const vcore::CommandFlags &flags = desk_.flags();
  json_.key("gates");
  json_.begin_object();
  json_.kb("allow_arm", flags.ha_arm);
  json_.kb("allow_disarm", flags.ha_disarm);
  json_.kb("allow_bypass", flags.ha_bypass);
  json_.kb("allow_mute", flags.ha_mute);
  json_.kb("allow_panic", flags.ha_panic);
  json_.kb("allow_siren", flags.ha_siren);
  json_.kb("allow_capture_request", flags.ha_capture);
  json_.kb("config_write", options_.config_allow_write);
  json_.kb("config_enrol", options_.config_allow_enrol);
  json_.end_object();
  json_.end_object();
  respond_json_(call);
}

void Surface::act_zone_info(uint32_t call, int32_t first) {
  if (first < 1 || first > options_.slots) {
    respond_error_(call, ErrorCode::kInvalid);
    return;
  }
  char id[9];
  json_.clear();
  json_.begin_object();
  json_.kv("table_id", hex8(visonic_map::kTableId, id));
  json_.key("zones");
  json_.begin_array();
  int32_t next = -1;
  bool any = false;
  for (int32_t slot = first; slot <= options_.slots; slot++) {
    const JsonOut::Mark mark = json_.mark();
    const auto zone = static_cast<uint8_t>(slot);
    const ZoneShape shape = shapes_.shape(zone);
    const vcore::ZoneView view = model_.zone(zone);
    json_.begin_object();
    json_.kn("zone", slot);
    json_.kb("enrolled", shape != ZoneShape::kNotEnrolled);
    json_.kv("shape", zone_shape_text(shape));
    json_.kv("sensor_type", sensor_kind_text(view.sensor));
    // Model, zone type, location and chime come from the config engine (Phase 5).
    json_.kv("model", "");
    json_.kv("zone_type", "");
    json_.kv("location", "");
    json_.kv("chime", "");
    json_.kb("known", view.known);
    json_.kb("open", view.open);
    json_.kb("bypass", view.bypassed);
    json_.kb("tamper", view.tamper);
    json_.kb("battery_low", view.battery_low);
    json_.kb("missing", view.missing);
    json_.kb("inactive", view.inactive);
    json_.kb("one_way", view.one_way);
    json_.kv("trouble", zone_trouble(view) ? "trouble" : "none");
    json_.end_object();
    if (any && !json_.fits_with_reserve()) {
      json_.rewind(mark);
      next = slot;
      break;
    }
    any = true;
  }
  json_.end_array();
  json_.kn("next", next);
  json_.end_object();
  respond_json_(call);
}

static bool map_kind(const char *kind, vcore::MapKind *out) {
  struct Pair {
    const char *name;
    vcore::MapKind kind;
  };
  static const Pair PAIRS[] = {
      {"panel", vcore::MapKind::kNone},     {"zone", vcore::MapKind::kZone},   {"keypad", vcore::MapKind::kKeypad},
      {"keyfob", vcore::MapKind::kKeyfob},  {"user", vcore::MapKind::kUser},   {"pendant", vcore::MapKind::kPendant},
      {"siren", vcore::MapKind::kSiren},
  };
  for (const Pair &pair : PAIRS) {
    if (std::strcmp(pair.name, kind) == 0) {
      *out = pair.kind;
      return true;
    }
  }
  return false;
}

void Surface::act_get_settings(uint32_t call, const char *kind, int32_t number, int32_t cursor, int32_t detail) {
  vcore::MapKind map_kind_value = vcore::MapKind::kNone;
  if (!map_kind(kind, &map_kind_value) || cursor < 0 || cursor > 0xFFFF || number < 0 || number > 255 ||
      (map_kind_value == vcore::MapKind::kNone && number != 0) || detail < 0 || detail > 1) {
    respond_error_(call, ErrorCode::kInvalid);
    return;
  }
  if (engine_ == nullptr) {
    respond_error_(call, ErrorCode::kNoMap);
    return;
  }
  const vcore::Result<vcore::PanelMap> map = engine_->panel_map();
  if (!map.ok()) {
    respond_error_(call, ErrorCode::kNoMap);
    return;
  }
  char id[9];
  json_.clear();
  json_.begin_object();
  json_.kv("table_id", hex8(visonic_map::kTableId, id));
  json_.kv("kind", kind);
  json_.kn("number", number);
  json_.key("settings");
  json_.begin_array();
  vcore::MapPageFilter filter{};
  filter.no_secrets = true;
  filter.one_device = true;
  filter.kind = map_kind_value;
  filter.number = static_cast<uint8_t>(number);
  auto at = static_cast<uint16_t>(cursor);
  int32_t next = -1;
  bool any = false;
  while (true) {
    const uint16_t before = at;
    vcore::MapSetting setting;
    if (map.value.page(&at, filter, &setting, 1) == 0)
      break;
    if (vcore::map_is_secret(setting))
      continue;  // sensitive settings are never listed
    const JsonOut::Mark mark = json_.mark();
    char key[sizeof(JobRequest::key)];  // a listed key is one get_setting and set_setting take
    if (vcore::map_key_text(setting, key, sizeof(key)) >= sizeof(key))
      continue;  // never list a key cut short: it could name another setting
    uint64_t value = 0;
    const bool known = engine_->known_value(setting.id, &value);
    const char *label = nullptr;
    const unsigned options = vcore::map_option_count(setting);
#if VISONIC_MAP_HAS_TEXT
    for (unsigned i = 0; known && i < options; i++) {
      if (vcore::map_option_value(setting, i) == value)
        label = vcore::map_option_label(setting, i);
    }
#endif
    json_.begin_object();
    json_.kv("key", key);
#if VISONIC_MAP_HAS_TEXT
    json_.kv("name", vcore::map_label(setting));
#else
    json_.kv("name", key);
#endif
    json_.kb("known", known);
    json_.key("value");
    if (known) {
      json_.num(static_cast<int64_t>(value));
    } else {
      json_.null();
    }
    json_.key("label");
    if (label != nullptr) {
      json_.str(label);
    } else {
      json_.null();
    }
    json_.kb("writable", setting.writable_type() && !setting.record_field() && setting.nbytes() == 1);
    if (detail == 1) {
#if VISONIC_MAP_HAS_TEXT
      char menu[96];
      vcore::map_path_text(setting, menu, sizeof(menu));
      json_.kv("menu", menu);
#endif
      json_.key("options");
      json_.begin_array();
      bool cut = false;
      for (unsigned i = 0; i < options; i++) {
        const JsonOut::Mark option_mark = json_.mark();
        json_.begin_array();
        json_.num(vcore::map_option_value(setting, i));
#if VISONIC_MAP_HAS_TEXT
        json_.str(vcore::map_option_label(setting, i));
#endif
        json_.end_array();
        if (!json_.fits_with_reserve()) {
          json_.rewind(option_mark);
          cut = true;
          break;
        }
      }
      json_.end_array();
      if (cut)
        json_.kb("truncated", true);
    }
    json_.end_object();
    if (!json_.fits_with_reserve()) {
      json_.rewind(mark);
      if (any) {
        next = before;
        break;
      }
      counters_.responses_cut++;
      continue;
    }
    any = true;
  }
  json_.end_array();
  json_.kn("next", next);
  json_.end_object();
  respond_json_(call);
}

void Surface::job_action_(uint32_t call, bool want_data, const JobRequest &request, bool inline_wait, ms_t now) {
  now_ = now;
  if (engine_ == nullptr) {
    respond_error_(call, ErrorCode::kNoMap);
    return;
  }
  const JobTable::Started started = jobs_.submit(request, now);
  if (started.error != ErrorCode::kOk) {
    respond_error_(call, started.error);
    if (call == 0)
      note_(origin_text(Origin::kHaEntity), job_action_text(request.op), started.error);
    return;
  }
  if (inline_wait && call != 0) {
    for (InlineCall &waiting : inline_) {
      if (waiting.call == 0) {
        waiting = InlineCall{started.id, call, now + options_.inline_wait_ms, want_data};
        return;
      }
    }
  }
  if (!want_data) {
    respond_ok_(call);
    return;
  }
  json_.clear();
  json_.begin_object();
  json_.kn("job_id", started.id);
  json_.kv("state", job_state_text(started.state));
  json_.end_object();
  respond_json_(call);
}

void Surface::job_result_json_(const JobTable::View &view) {
  json_.clear();
  json_.begin_object();
  json_.kn("job_id", view.id);
  json_.kv("op", job_op_text(view.op));
  json_.kv("state", job_state_text(view.state));
  json_.kn("progress", view.progress);
  json_.key("result");
  if (view.result != nullptr && view.result[0] == '{') {
    json_.raw_value(view.result);
  } else {
    json_.begin_object();
    json_.end_object();
  }
  json_.kv("error", view.error == ErrorCode::kOk ? "" : error_message(view.error));
  json_.end_object();
}

void Surface::tick_inline_(ms_t now) {
  for (InlineCall &waiting : inline_) {
    if (waiting.call == 0 || now < waiting.until)
      continue;
    // Not done in time: the caller polls job_status.
    json_.clear();
    json_.begin_object();
    json_.kn("job_id", waiting.job);
    json_.kv("state", "running");
    json_.end_object();
    respond_json_(waiting.call);
    waiting = InlineCall{};
  }
}

void Surface::on_job_done(uint32_t id, JobOp op, ErrorCode error) {
  char job[12];
  std::snprintf(job, sizeof(job), "%u", static_cast<unsigned>(id));
  const EventField fields[] = {{"job_id", job},
                               {"op", job_op_text(op)},
                               {"result", error == ErrorCode::kOk ? "ok" : "error"},
                               {"error", error == ErrorCode::kOk ? "" : error_code_text(error)}};
  events_.fire("esphome.visonic_job_done", fields, 4);
  // The mark of an interrupted job stays until a later write job on the same target ends
  // (ha-surface.md 7.5). fixh (F10): it was cleared by any write job.
  JobRequest request{};
  if (job_writes(op) && interrupted_.set() && jobs_.request_of(id, &request)) {
    const JobMarkerRecord ended = job_marker_of(request);
    if (ended.kind == interrupted_.kind && ended.number == interrupted_.number)
      interrupted_ = JobMarkerRecord{0, 0, 0, 0};
  }
  // fixh (F8): an enrol, or the remove of a zone, that may have changed the zone list (its
  // result says restart_required, which an enrol whose outcome is unknown says too). The
  // entities change only after a restart.
  if (op == JobOp::kEnrol || op == JobOp::kRemove) {
    const JobTable::View view = jobs_.find(id);
    if (view.found && std::strstr(view.result, "\"restart_required\":true") != nullptr &&
        (op == JobOp::kEnrol || std::strstr(view.result, "\"kind\":\"zone\"") != nullptr))
      restart_needed_ = true;
  }
  for (InlineCall &waiting : inline_) {
    if (waiting.call == 0 || waiting.job != id)
      continue;
    const InlineCall was = waiting;
    waiting = InlineCall{};
    if (error != ErrorCode::kOk) {
      respond_error_(was.call, error);
    } else if (!was.want_data) {
      respond_ok_(was.call);
    } else {
      job_result_json_(jobs_.find(id));
      respond_json_(was.call);
    }
  }
}

void Surface::act_get_setting(uint32_t call, const char *key, ms_t now) {
  if (key == nullptr || key[0] == '\0' || std::strlen(key) >= sizeof(JobRequest::key)) {
    respond_error_(call, ErrorCode::kInvalid);
    return;
  }
  JobRequest request{};
  request.op = JobOp::kGetSetting;
  std::snprintf(request.key, sizeof(request.key), "%s", key);
  job_action_(call, true, request, true, now);
}

void Surface::act_set_setting(uint32_t call, bool want_data, const char *key, const char *value, ms_t now) {
  if (key == nullptr || key[0] == '\0' || std::strlen(key) >= sizeof(JobRequest::key) || value == nullptr ||
      std::strlen(value) >= sizeof(JobRequest::value)) {
    respond_error_(call, ErrorCode::kInvalid);
    return;
  }
  JobRequest request{};
  request.op = JobOp::kSetSetting;
  std::snprintf(request.key, sizeof(request.key), "%s", key);
  std::snprintf(request.value, sizeof(request.value), "%s", value);
  job_action_(call, want_data, request, true, now);
}

void Surface::act_refresh_start(uint32_t call, bool want_data, const char *scope, ms_t now) {
  const bool zone_scope = std::strncmp(scope, "zone:", 5) == 0;
  if (std::strcmp(scope, "core") != 0 && std::strcmp(scope, "entities") != 0 && std::strcmp(scope, "panel") != 0 &&
      !zone_scope) {
    respond_error_(call, ErrorCode::kInvalid);
    return;
  }
  JobRequest request{};
  request.op = JobOp::kRefresh;
  std::snprintf(request.key, sizeof(request.key), "%s", scope);
  job_action_(call, want_data, request, false, now);
}

void Surface::act_enrol_start(uint32_t call, bool want_data, int32_t zone, const char *enrol_id,
                              const char *zone_type, const char *location, const char *chime, const char *partitions,
                              ms_t now) {
  if (zone < 1 || zone > static_cast<int32_t>(vcore::kZoneSlots) || std::strlen(enrol_id) >= 12 ||
      std::strlen(zone_type) >= 24 || std::strlen(location) >= 24 || std::strlen(chime) >= 16 ||
      std::strlen(partitions) >= 12 || enrol_id[0] == '\0') {
    respond_error_(call, ErrorCode::kInvalid);
    return;
  }
  JobRequest request{};
  request.op = JobOp::kEnrol;
  request.number = zone;
  std::snprintf(request.enrol_id, sizeof(request.enrol_id), "%s", enrol_id);
  std::snprintf(request.zone_type, sizeof(request.zone_type), "%s", zone_type);
  std::snprintf(request.location, sizeof(request.location), "%s", location);
  std::snprintf(request.chime, sizeof(request.chime), "%s", chime);
  std::snprintf(request.partitions, sizeof(request.partitions), "%s", partitions);
  // fixh (F8): Restart needed is raised when the job ends having changed the zone list
  // (on_job_done), not here: a refused call changes nothing.
  job_action_(call, want_data, request, false, now);
}

void Surface::act_remove_start(uint32_t call, bool want_data, const char *kind, int32_t number, ms_t now) {
  vcore::MapKind map_kind_value = vcore::MapKind::kNone;
  if (!map_kind(kind, &map_kind_value) || map_kind_value == vcore::MapKind::kNone || number < 1 || number > 64) {
    respond_error_(call, ErrorCode::kInvalid);
    return;
  }
  JobRequest request{};
  request.op = JobOp::kRemove;
  request.number = number;
  std::snprintf(request.key, sizeof(request.key), "%s", kind);
  job_action_(call, want_data, request, false, now);  // fixh (F8): see act_enrol_start
}

void Surface::act_job_status(uint32_t call, int32_t job_id) {
  const JobTable::View view = jobs_.find(job_id > 0 ? static_cast<uint32_t>(job_id) : 0);
  if (!view.found) {
    respond_error_(call, ErrorCode::kUnknownJob);
    return;
  }
  job_result_json_(view);
  respond_json_(call);
}

}  // namespace esphome::visonic
