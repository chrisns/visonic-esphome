#include "va_ha.h"
#include "va_home.h"

#ifdef USE_VISONIC_HA

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"
#include "esphome/core/version.h"
#ifdef USE_ESP32
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <esp_timer.h>
#endif
#ifdef USE_API
#include "esphome/components/api/api_server.h"
#include "esphome/components/api/user_services.h"
#endif

#include "visonic_generated.h"  // written by codegen to the top of the build's src/ directory
#include "visonic_secrets.h"    // the capture token, as data. Never logged

namespace esphome::visonic {

static const char *const TAG = "visonic.ha";

// The entity's values are ESPHome's own enum numbers.
static_assert(acp::kDisarmed == alarm_control_panel::ACP_STATE_DISARMED);
static_assert(acp::kArmedHome == alarm_control_panel::ACP_STATE_ARMED_HOME);
static_assert(acp::kArmedAway == alarm_control_panel::ACP_STATE_ARMED_AWAY);
static_assert(acp::kArmedNight == alarm_control_panel::ACP_STATE_ARMED_NIGHT);
static_assert(acp::kArmedVacation == alarm_control_panel::ACP_STATE_ARMED_VACATION);
static_assert(acp::kArmedCustomBypass == alarm_control_panel::ACP_STATE_ARMED_CUSTOM_BYPASS);
static_assert(acp::kPending == alarm_control_panel::ACP_STATE_PENDING);
static_assert(acp::kArming == alarm_control_panel::ACP_STATE_ARMING);
static_assert(acp::kTriggered == alarm_control_panel::ACP_STATE_TRIGGERED);
// The response buffer: at most a quarter of what the API carries (ha-surface.md 7.4).
static_assert(16380 * 4 <= 65521);

// ---------------------------------------------------------------------------- entities

void HaAlarm::control(const alarm_control_panel::AlarmControlPanelCall &call) {
  // The code, if a caller sent one, is not even looked at (G-H04).
  if (!call.get_state().has_value() || ha_ == nullptr)
    return;
  ha_->alarm_control(static_cast<uint8_t>(*call.get_state()));
}

void HaBypassSwitch::write_state(bool state) {
  if (ha_ != nullptr)
    ha_->bypass(slot_, state);
}

void HaConfigSelect::control(size_t index) {
  if (ha_ != nullptr)
    ha_->on_config_select(index_, index);
}

void HaConfigSwitch::write_state(bool state) {
  if (ha_ != nullptr)
    ha_->on_config_switch(index_, state);
}

void HaRefreshButton::press_action() {
  if (ha_ != nullptr)
    ha_->refresh();
}

void HaSurface::set_zone_binary(uint8_t slot, ZoneKey key, binary_sensor::BinarySensor *b) {
  if (slot < 1 || slot > VISONIC_HA_SLOTS)
    return;
  switch (key) {
    case ZoneKey::kState:
      zone_state_[slot - 1] = b;
      break;
    case ZoneKey::kBatteryLow:
      zone_battery_[slot - 1] = b;
      break;
    case ZoneKey::kTrouble:
      zone_trouble_[slot - 1] = b;
      break;
    case ZoneKey::kTamper:
      zone_tamper_[slot - 1] = b;
      break;
    case ZoneKey::kTrigger:
    case ZoneKey::kBypass:
      break;
  }
}

binary_sensor::BinarySensor *HaSurface::zone_binary_(uint8_t slot, ZoneKey key) const {
  if (slot < 1 || slot > VISONIC_HA_SLOTS)
    return nullptr;
  switch (key) {
    case ZoneKey::kState:
      return zone_state_[slot - 1];
    case ZoneKey::kBatteryLow:
      return zone_battery_[slot - 1];
    case ZoneKey::kTrouble:
      return zone_trouble_[slot - 1];
    case ZoneKey::kTamper:
      return zone_tamper_[slot - 1];
    case ZoneKey::kTrigger:
    case ZoneKey::kBypass:
      return nullptr;
  }
  return nullptr;
}

void HaSurface::set_config_select(uint8_t index, const char *key, HaConfigSelect *s) {
  if (index >= VISONIC_HA_CONFIG_ENTITIES)
    return;
  config_selects_[index] = s;
  config_defs_[index] = ConfigEntityDef{key, false};
}

void HaSurface::set_config_switch(uint8_t index, const char *key, HaConfigSwitch *s) {
  if (index >= VISONIC_HA_CONFIG_ENTITIES)
    return;
  config_switches_[index] = s;
  config_defs_[index] = ConfigEntityDef{key, true};
}

// ---------------------------------------------------------------------------- the debug dump

// What the platform knows, for the dump: fixed words and numbers only.
static void dump_platform(DumpPlatform *out) {
#ifdef USE_ESP32
  out->heap_free = static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
  out->heap_min = static_cast<uint32_t>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
  out->heap_largest = static_cast<uint32_t>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
  out->uptime_ms = static_cast<uint64_t>(esp_timer_get_time() / 1000);
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: out->reset_reason = "power_on"; break;
    case ESP_RST_EXT: out->reset_reason = "external_pin"; break;
    case ESP_RST_SW: out->reset_reason = "software"; break;
    case ESP_RST_PANIC: out->reset_reason = "panic"; break;
    case ESP_RST_INT_WDT: out->reset_reason = "interrupt_watchdog"; break;
    case ESP_RST_TASK_WDT: out->reset_reason = "task_watchdog"; break;
    case ESP_RST_WDT: out->reset_reason = "other_watchdog"; break;
    case ESP_RST_DEEPSLEEP: out->reset_reason = "deep_sleep"; break;
    case ESP_RST_BROWNOUT: out->reset_reason = "brownout"; break;
    case ESP_RST_SDIO: out->reset_reason = "sdio"; break;
    default: out->reset_reason = "unknown"; break;
  }
#else
  out->uptime_ms = millis();
  out->reset_reason = "host";
#endif
}

// ---------------------------------------------------------------------------- the hub's calls

void HaSurface::setup(vcore::Store &store, vcore::ms_t now, uint32_t random) {
  now_ = now;
#ifdef USE_VISONIC_FAKE_PANEL
  if (use_fake_) {
    model_ = &fake_;
    fake_configure_(now);
  }
#endif
  desk_ = new (desk_storage_) vcore::CommandDesk(*model_, flags_);
  surface_ = new (surface_storage_) Surface(*model_, *desk_, store, *this, *this, *this, response_, response_cap_);
  options_.config_entities = config_defs_;
  options_.build_summary = visonic_generated::BUILD_SUMMARY;
#ifdef USE_VISONIC_FAKE_PANEL
  if (use_fake_) {
    files_ = &fake_;
    if (options_.config_enabled)
      engine_ = &fake_;
    fake_.tick(now);
  }
#endif
  surface_->set_capture_files(files_);
  if (options_.config_enabled)
    surface_->set_config_engine(engine_);
  surface_->configure(options_);
  // The capture endpoint: the build's token, never anything from the YAML at run time.
  endpoint_.configure(visonic_generated::CAPTURE_TOKEN, files_);
  // The debug dump, on the same endpoint and behind the same token. It reads no secret.
  if (options_.endpoint_enabled) {
    dump_parts_.version = visonic_generated::COMPONENT_VERSION;
    dump_parts_.esphome_version = ESPHOME_VERSION;
    dump_parts_.summary = visonic_generated::BUILD_SUMMARY;
    dump_parts_.flags = &flags_;
    dump_parts_.options = &options_;
    dump_parts_.platform = &dump_platform;
    dump_parts_.model = model_;
    dump_parts_.surface = surface_;
    endpoint_.configure_dump(&dump_parts_);
  }
  surface_->setup(now, random);
  register_actions_();
  ESP_LOGI(TAG, "Home Assistant surface: %u zone slots, panel model %s, holding setup for the first panel state",
           (unsigned) options_.slots, use_fake_ ? "FAKE (test build)" : "none until the master exists");
}

bool HaSurface::can_proceed(vcore::ms_t now) {
  now_ = now;
  fake_tick_(now);
  if (surface_ == nullptr)
    return true;
  const bool was = surface_->hold_ended();
  const bool done = surface_->can_proceed(now);
  if (done && !was)
    ESP_LOGI(TAG, "boot hold ended: %s, after %u hub loop passes during the hold", hold_end_text(surface_->hold_end()),
             (unsigned) hold_passes_);
  return done;
}

void HaSurface::loop(vcore::ms_t now) {
  now_ = now;
  if (surface_ == nullptr)
    return;
  fake_tick_(now);
  if (!surface_->hold_ended()) {
    hold_passes_++;  // the hub's loop runs while its can_proceed() holds setup
    return;
  }
  if (clock_ != nullptr)
    surface_->set_wall(clock_->wall());
  surface_->loop(now);
  endpoint_loop_(now);
}

void HaSurface::dump_config() {
  ESP_LOGCONFIG(TAG, "  Home Assistant surface: %u zone slots, %u config entities, endpoint %s, boot hold %s",
                (unsigned) options_.slots, (unsigned) options_.config_entity_count,
                options_.endpoint_enabled ? "on" : "off",
                surface_ != nullptr ? hold_end_text(surface_->hold_end()) : "not set up");
  ESP_LOGCONFIG(TAG, "  Gates: arm %d disarm %d bypass %d mute %d panic %d siren %d capture %d", flags_.ha_arm,
                flags_.ha_disarm, flags_.ha_bypass, flags_.ha_mute, flags_.ha_panic, flags_.ha_siren, flags_.ha_capture);
}

// The fake panel of a host test build takes its zones and its start from the environment:
//   VCORE_FAKE_ZONES  "1=magnet,2=magnet,4=motion,5=shock_contact"
//   VCORE_FAKE_START  disarmed (default), armed, no_login or silent
//   VCORE_FAKE_UP_MS  when the panel first answers, from boot (default 300)
void HaSurface::fake_configure_(vcore::ms_t now) {
#if defined(USE_VISONIC_FAKE_PANEL) && defined(USE_HOST)
  static const struct {
    const char *name;
    vcore::SensorKind kind;
  } KINDS[] = {{"magnet", vcore::SensorKind::kMagnet},          {"wired", vcore::SensorKind::kWired},
               {"motion", vcore::SensorKind::kMotion},          {"camera", vcore::SensorKind::kCamera},
               {"shock", vcore::SensorKind::kShock},            {"shock_contact", vcore::SensorKind::kShockContact},
               {"smoke", vcore::SensorKind::kSmoke},            {"repeater", vcore::SensorKind::kRepeater},
               {"unknown", vcore::SensorKind::kUnknown}};
  const char *zones = std::getenv("VCORE_FAKE_ZONES");
  const std::string all = zones != nullptr ? zones : "1=magnet,2=magnet,4=motion,5=shock_contact";
  size_t at = 0;
  while (at < all.size()) {
    size_t end = all.find(',', at);
    if (end == std::string::npos)
      end = all.size();
    const size_t eq = all.find('=', at);
    if (eq != std::string::npos && eq < end) {
      const int zone = std::atoi(all.substr(at, eq - at).c_str());
      const std::string kind = all.substr(eq + 1, end - eq - 1);
      for (const auto &k : KINDS) {
        if (kind == k.name)
          fake_.set_zone(static_cast<unsigned>(zone), k.kind, true);
      }
    }
    at = end + 1;
  }
  const char *start = std::getenv("VCORE_FAKE_START");
  const std::string how = start != nullptr ? start : "disarmed";
  fake_up_how_ = how == "disarmed" ? 1 : how == "armed" ? 2 : how == "no_login" ? 3 : 0;
  const char *up = std::getenv("VCORE_FAKE_UP_MS");
  fake_up_at_ = now + (up != nullptr ? std::strtoull(up, nullptr, 10) : 300);
  fake_.set_exit_delay(1500);
#else
  (void) now;
#endif
}

void HaSurface::fake_tick_(vcore::ms_t now) {
#ifdef USE_VISONIC_FAKE_PANEL
  if (!use_fake_)
    return;
  if (fake_up_how_ != 0 && now >= fake_up_at_) {
    if (fake_up_how_ == 1)
      fake_.come_up(vcore::PanelWord::kDisarmed, true);
    if (fake_up_how_ >= 2)
      fake_.come_up(vcore::PanelWord::kArmedAway, false);
    if (fake_up_how_ == 3)
      fake_.boot_no_login();
    fake_up_how_ = 0;
  }
  fake_.tick(now);
#else
  (void) now;
#endif
}

// ---------------------------------------------------------------------------- entity commands

void HaSurface::alarm_control(uint8_t requested) {
  if (surface_ != nullptr)
    surface_->alarm_control(requested, now_);
}
void HaSurface::bypass(uint8_t slot, bool on) {
  if (surface_ != nullptr)
    surface_->bypass_switch(slot, on, now_);
}
void HaSurface::on_config_select(uint8_t index, size_t option) {
  if (surface_ != nullptr)
    surface_->config_select(index, option, now_);
}
void HaSurface::on_config_switch(uint8_t index, bool on) {
  if (surface_ != nullptr)
    surface_->config_switch(index, on, now_);
}
void HaSurface::refresh() {
  if (surface_ != nullptr)
    surface_->refresh_button(now_);
}

// ---------------------------------------------------------------------------- EntitySink

void HaSurface::alarm(uint8_t value) {
  if (alarm_ != nullptr)
    alarm_->show(value);
}

void HaSurface::text(Ent ent, const char *value) {
  text_sensor::TextSensor *t = texts_[static_cast<size_t>(ent)];
  if (t != nullptr)
    t->publish_state(value);
}

void HaSurface::binary(Ent ent, bool value) {
  binary_sensor::BinarySensor *b = binaries_[static_cast<size_t>(ent)];
  if (b != nullptr)
    b->publish_state(value);
}

void HaSurface::binary_unknown(Ent ent) {
  binary_sensor::BinarySensor *b = binaries_[static_cast<size_t>(ent)];
  if (b != nullptr)
    b->invalidate_state();
}

void HaSurface::number(Ent ent, float value) {
  sensor::Sensor *s = sensors_[static_cast<size_t>(ent)];
  if (s != nullptr)
    s->publish_state(value);
}

void HaSurface::zone_binary(uint8_t slot, ZoneKey key, bool value) {
  binary_sensor::BinarySensor *b = zone_binary_(slot, key);
  if (b != nullptr)
    b->publish_state(value);
}

void HaSurface::zone_unknown(uint8_t slot, ZoneKey key) {
  binary_sensor::BinarySensor *b = zone_binary_(slot, key);
  if (b != nullptr)
    b->invalidate_state();
}

void HaSurface::zone_trigger(uint8_t slot) {
  if (slot >= 1 && slot <= VISONIC_HA_SLOTS && zone_events_[slot - 1] != nullptr)
    zone_events_[slot - 1]->trigger("triggered");
}

void HaSurface::zone_bypass(uint8_t slot, bool value) {
  if (slot >= 1 && slot <= VISONIC_HA_SLOTS && zone_bypass_[slot - 1] != nullptr)
    zone_bypass_[slot - 1]->publish_state(value);
}

void HaSurface::hide(uint8_t slot, ZoneKey key) {
  if (slot < 1 || slot > VISONIC_HA_SLOTS)
    return;
  // set_internal() once per boot, before the API server lists entities (spike B2, B1 and B2).
  EntityBase *entity = nullptr;
  if (key == ZoneKey::kTrigger) {
    entity = zone_events_[slot - 1];
  } else if (key == ZoneKey::kBypass) {
    entity = zone_bypass_[slot - 1];
  } else {
    entity = zone_binary_(slot, key);
  }
  if (entity != nullptr)
    entity->set_internal(true);
}

void HaSurface::config_options(uint8_t index, const char *const *options, size_t count) {
  if (index >= VISONIC_HA_CONFIG_ENTITIES || config_selects_[index] == nullptr)
    return;
  // Before the API lists entities. The labels are read-only data of the settings table.
  FixedVector<const char *> list;
  list.init(count);
  for (size_t n = 0; n < count; n++)
    list.push_back(options[n]);
  config_selects_[index]->traits.set_options(list);
}

void HaSurface::config_select(uint8_t index, size_t option) {
  if (index < VISONIC_HA_CONFIG_ENTITIES && config_selects_[index] != nullptr)
    config_selects_[index]->publish_state(option);
}

void HaSurface::config_switch(uint8_t index, bool value) {
  if (index < VISONIC_HA_CONFIG_ENTITIES && config_switches_[index] != nullptr)
    config_switches_[index]->publish_state(value);
}

void HaSurface::panel_event_entity() {
  if (panel_event_ != nullptr)
    panel_event_->trigger("panel_event");
}

// ---------------------------------------------------------------------------- events and answers

void HaSurface::fire(const char *event, const EventField *fields, size_t count) {
#ifdef USE_VISONIC_HOME
  // Apple Home's motion: the event comes for every zone, whatever entities were compiled.
  if (direct_ != nullptr && count > 0 && std::strcmp(event, "esphome.visonic_zone_trigger") == 0)
    direct_->triggered(static_cast<uint8_t>(std::atoi(fields[0].value)), now_);
#endif
#if defined(USE_API) && defined(USE_API_HOMEASSISTANT_SERVICES)
  if (api::global_api_server == nullptr || !api::global_api_server->is_connected())
    return;  // nobody to tell: an event is not queued (spike B2, E3)
  api::HomeassistantActionRequest request;
  // ESPHome 2026.12 made these fields a ProgmemStringRef, built from a StringRef. The cast
  // is right for both.
  request.service = decltype(request.service)(StringRef(event));
  request.is_event = true;
  request.data.init(count);
  for (size_t n = 0; n < count; n++) {
    auto &entry = request.data.emplace_back();
    entry.key = decltype(entry.key)(StringRef(fields[n].key));
    entry.value = decltype(entry.value)(StringRef(fields[n].value));
  }
  api::global_api_server->send_homeassistant_action(request);
#else
  (void) event;
  (void) fields;
  (void) count;
#endif
}

void HaSurface::respond(uint32_t call, bool ok, const char *error, const char *json, size_t length) {
#ifdef USE_VISONIC_HOME
  if ((call & kDirectCall) != 0) {
    if (direct_ != nullptr)
      direct_->answered(call, ok, error, json, length);
    return;
  }
#endif
#if defined(USE_API) && defined(USE_API_USER_DEFINED_ACTION_RESPONSES)
  if (call == 0 || api::global_api_server == nullptr)
    return;
  if (json == nullptr || length == 0) {
    api::global_api_server->send_action_response(call, ok, StringRef(error));
  } else {
    api::global_api_server->send_action_response(call, ok, StringRef(error),
                                                 reinterpret_cast<const uint8_t *>(json), length);
  }
  // A component-owned action ends its own call; the YAML path does this by itself.
  api::global_api_server->unregister_active_action_call(call);
#else
  (void) call;
  (void) ok;
  (void) error;
  (void) json;
  (void) length;
#endif
}

// ---------------------------------------------------------------------------- actions

#if defined(USE_API) && defined(USE_API_CUSTOM_SERVICES) && defined(USE_API_USER_DEFINED_ACTION_RESPONSES)

using api::enums::SUPPORTS_RESPONSE_NONE;
using api::enums::SUPPORTS_RESPONSE_ONLY;
using api::enums::SUPPORTS_RESPONSE_OPTIONAL;
using api::enums::SUPPORTS_RESPONSE_STATUS;

// A component-owned action that can answer with data. CustomAPIDevice's register_service()
// cannot (it reports "no response"), so this derives from the class YAML actions use and
// registers through register_user_service(), which `api: custom_services: true` provides.
template<typename... Ts> class HaAction final : public api::UserServiceBase<Ts...> {
 public:
  using Fn = std::function<void(uint32_t, bool, Ts...)>;
  HaAction(const char *const *strings, uint32_t key, api::enums::SupportsResponseType mode, Fn &&fn)
      : api::UserServiceBase<Ts...>(strings, key, mode), fn_(std::move(fn)) {}

 protected:
  void execute(uint32_t call, bool want_data, Ts... args) override { fn_(call, want_data, args...); }
  Fn fn_;
};

// The api component's string table: the name, then per argument its name, with empty
// description slots when another action declares metadata.
static const char *const *action_strings(const char *name, std::initializer_list<const char *> args) {
  const size_t count = api::USER_ACTION_HEADER_STRINGS + args.size() * api::USER_ACTION_ARG_STRINGS;
  auto **table = new const char *[count]();  // once, at setup, for the life of the firmware
  table[0] = name;
  size_t n = 0;
  for (const char *arg : args)
    table[api::USER_ACTION_HEADER_STRINGS + (n++) * api::USER_ACTION_ARG_STRINGS] = arg;
  return table;
}

template<typename... Ts>
static void add_action(const char *name, std::initializer_list<const char *> args,
                       api::enums::SupportsResponseType mode, typename HaAction<Ts...>::Fn fn) {
  api::global_api_server->register_user_service(
      new HaAction<Ts...>(action_strings(name, args), fnv1_hash(name), mode, std::move(fn)));
}

void HaSurface::register_actions_() {
  if (api::global_api_server == nullptr)
    return;
  Surface *s = surface_;
  // An action whose gate is off is not registered, so Home Assistant never lists an action
  // that can only fail (as set_bypass). panel_command stays while any of its gates is on.
  if (flags_.ha_arm) {
    add_action<std::string>("arm", {"mode"}, SUPPORTS_RESPONSE_STATUS,
                            [this, s](uint32_t call, bool, std::string mode) { s->act_arm(call, mode.c_str(), now_); });
  }
  if (flags_.ha_disarm)
    add_action<>("disarm", {}, SUPPORTS_RESPONSE_STATUS, [this, s](uint32_t call, bool) { s->act_disarm(call, now_); });
  if (flags_.ha_mute || flags_.ha_panic || flags_.ha_siren) {
    add_action<std::string>("panel_command", {"command"}, SUPPORTS_RESPONSE_STATUS,
                            [this, s](uint32_t call, bool, std::string command) {
                              s->act_panel_command(call, command.c_str(), now_);
                            });
  }
  if (flags_.ha_bypass) {
    add_action<int32_t, bool>("set_bypass", {"zone", "bypass"}, SUPPORTS_RESPONSE_STATUS,
                              [this, s](uint32_t call, bool, int32_t zone, bool on) {
                                s->act_set_bypass(call, zone, on, now_);
                              });
  }
  add_action<int32_t, int32_t>("request_capture", {"zone", "frames"}, SUPPORTS_RESPONSE_OPTIONAL,
                               [this, s](uint32_t call, bool want, int32_t zone, int32_t frames) {
                                 s->act_request_capture(call, want, zone, frames, now_);
                               });
  if (options_.endpoint_enabled) {
    add_action<>("capture_index", {}, SUPPORTS_RESPONSE_ONLY, [s](uint32_t call, bool) { s->act_capture_index(call); });
  }
  add_action<>("status", {}, SUPPORTS_RESPONSE_ONLY, [this, s](uint32_t call, bool) { s->act_status(call, now_); });
  add_action<int32_t>("zone_info", {"first"}, SUPPORTS_RESPONSE_ONLY,
                      [s](uint32_t call, bool, int32_t first) { s->act_zone_info(call, first); });
  if (options_.config_enabled) {
    add_action<std::string, int32_t, int32_t, int32_t>(
        "get_settings", {"kind", "number", "cursor", "detail"}, SUPPORTS_RESPONSE_ONLY,
        [s](uint32_t call, bool, std::string kind, int32_t number, int32_t cursor, int32_t detail) {
          s->act_get_settings(call, kind.c_str(), number, cursor, detail);
        });
    add_action<std::string>("get_setting", {"key"}, SUPPORTS_RESPONSE_ONLY,
                            [this, s](uint32_t call, bool, std::string key) { s->act_get_setting(call, key.c_str(), now_); });
    add_action<std::string>("refresh_start", {"scope"}, SUPPORTS_RESPONSE_OPTIONAL,
                            [this, s](uint32_t call, bool want, std::string scope) {
                              s->act_refresh_start(call, want, scope.c_str(), now_);
                            });
  }
  if (options_.config_allow_write) {
    add_action<std::string, std::string>("set_setting", {"key", "value"}, SUPPORTS_RESPONSE_OPTIONAL,
                                         [this, s](uint32_t call, bool want, std::string key, std::string value) {
                                           s->act_set_setting(call, want, key.c_str(), value.c_str(), now_);
                                         });
  }
  if (options_.config_allow_enrol) {
    add_action<int32_t, std::string, std::string, std::string, std::string, std::string>(
        "enrol_start", {"zone", "enrol_id", "zone_type", "location", "chime", "partitions"}, SUPPORTS_RESPONSE_OPTIONAL,
        [this, s](uint32_t call, bool want, int32_t zone, std::string enrol_id, std::string zone_type,
                  std::string location, std::string chime, std::string partitions) {
          s->act_enrol_start(call, want, zone, enrol_id.c_str(), zone_type.c_str(), location.c_str(), chime.c_str(),
                             partitions.c_str(), now_);
        });
    add_action<std::string, int32_t>("remove_start", {"kind", "number"}, SUPPORTS_RESPONSE_OPTIONAL,
                                     [this, s](uint32_t call, bool want, std::string kind, int32_t number) {
                                       s->act_remove_start(call, want, kind.c_str(), number, now_);
                                     });
  }
  add_action<int32_t>("job_status", {"job_id"}, SUPPORTS_RESPONSE_ONLY,
                      [s](uint32_t call, bool, int32_t job) { s->act_job_status(call, job); });

#ifdef USE_VISONIC_FAKE_PANEL
  if (!use_fake_)
    return;
  // Test drivers of the fake panel. Only in a host test build: a device build has no fake.
  FakePanel *f = &fake_;
  add_action<std::string>("test_panel", {"state"}, SUPPORTS_RESPONSE_NONE, [f](uint32_t, bool, std::string state) {
    static const struct {
      const char *name;
      vcore::PanelWord word;
    } WORDS[] = {{"disarmed", vcore::PanelWord::kDisarmed},     {"armed_home", vcore::PanelWord::kArmedHome},
                 {"armed_away", vcore::PanelWord::kArmedAway},  {"arming_away", vcore::PanelWord::kArmingAway},
                 {"entry_delay", vcore::PanelWord::kEntryDelay}, {"installer", vcore::PanelWord::kInstaller},
                 {"user_test", vcore::PanelWord::kUserTest},     {"unknown", vcore::PanelWord::kUnknown}};
    for (const auto &w : WORDS) {
      if (state == w.name) {
        f->set_word(w.word);
        return;
      }
    }
    if (state == "come_up")
      f->come_up(vcore::PanelWord::kDisarmed, true);
    else if (state == "come_up_armed")
      f->come_up(vcore::PanelWord::kArmedAway, false);
    else if (state == "link_down")
      f->go_quiet(true);
    else if (state == "own_session")
      f->set_own_session(true);
    else if (state == "own_session_end")
      f->set_own_session(false);
    else if (state == "siren")
      f->set_siren(true);
    else if (state == "deny_next")
      f->deny_next();
    else if (state == "no_login")
      f->boot_no_login();
  });
  add_action<int32_t, std::string, bool>("test_zone", {"zone", "field", "value"}, SUPPORTS_RESPONSE_NONE,
                                         [f](uint32_t, bool, int32_t zone, std::string field, bool value) {
                                           if (field == "open")
                                             f->set_zone_open(static_cast<unsigned>(zone), value);
                                           else
                                             f->set_zone_flag(static_cast<unsigned>(zone), field.c_str(), value);
                                         });
  add_action<int32_t>("test_trigger", {"zone"}, SUPPORTS_RESPONSE_NONE,
                      [f](uint32_t, bool, int32_t zone) { f->trigger(static_cast<unsigned>(zone)); });
  add_action<int32_t, int32_t>("test_event", {"event_code", "name_code"}, SUPPORTS_RESPONSE_NONE,
                               [f](uint32_t, bool, int32_t code, int32_t name) {
                                 f->panel_event(static_cast<uint8_t>(code), static_cast<uint8_t>(name));
                               });
  add_action<int32_t, int32_t>("test_capture", {"zone", "files"}, SUPPORTS_RESPONSE_NONE,
                               [f](uint32_t, bool, int32_t zone, int32_t files) {
                                 f->start_capture(static_cast<uint8_t>(zone), static_cast<uint8_t>(files),
                                                  vcore::CaptureOrigin::kPanel);
                               });
#endif
}

#else
void HaSurface::register_actions_() {}
#endif

}  // namespace esphome::visonic

#endif  // USE_VISONIC_HA
