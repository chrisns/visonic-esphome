#pragma once
// The Home Assistant surface in ESPHome: the entities the codegen made, the 15 actions, the
// bus events, the capture endpoint, all wired to the portable Surface (vh_surface.*).
// Built only when the YAML has `api:` (USE_VISONIC_HA). Contract: docs/design/ha-surface.md.
//
// Threads: everything here runs on the loop thread, except the esp_http_server handler,
// which hands its request to the loop thread and waits for the answer (va_ha_http_esp32.cpp).

#include "esphome/core/defines.h"

#ifdef USE_VISONIC_HA

#include <cstddef>
#include <cstdint>
#include <new>

#include "esphome/components/alarm_control_panel/alarm_control_panel.h"
#include "esphome/components/binary_sensor/binary_sensor.h"
#include "esphome/components/button/button.h"
#include "esphome/components/event/event.h"
#include "esphome/components/select/select.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/switch/switch.h"
#include "esphome/components/text_sensor/text_sensor.h"
#include "esphome/components/visonic_core/vc_command_desk.h"
#include "esphome/components/visonic_core/vc_panel_model.h"
#include "esphome/core/component.h"

#include "vh_capture.h"
#include "vh_fake_panel.h"
#include "vh_surface.h"

#ifndef VISONIC_HA_SLOTS
#define VISONIC_HA_SLOTS 36
#endif
#ifndef VISONIC_HA_CONFIG_ENTITIES
#define VISONIC_HA_CONFIG_ENTITIES 8
#endif

namespace esphome::visonic {

class HaSurface;
class HomeLink;

class HaAlarm : public alarm_control_panel::AlarmControlPanel {
 public:
  void set_surface(HaSurface *ha, uint32_t features) {
    ha_ = ha;
    features_ = features;
  }
  uint32_t get_supported_features() const override { return features_; }
  // Home Assistant shows no keypad and sends no code it needs (G-H04).
  bool get_requires_code() const override { return false; }
  bool get_requires_code_to_arm() const override { return false; }
  // The value the surface asks for, including the out-of-range `unknown`.
  void show(uint8_t value) { this->publish_state(static_cast<alarm_control_panel::AlarmControlPanelState>(value)); }

 protected:
  void control(const alarm_control_panel::AlarmControlPanelCall &call) override;
  HaSurface *ha_{nullptr};
  uint32_t features_{0};
};

class HaBypassSwitch : public switch_::Switch {
 public:
  void set_surface(HaSurface *ha, uint8_t slot) {
    ha_ = ha;
    slot_ = slot;
  }

 protected:
  void write_state(bool state) override;
  HaSurface *ha_{nullptr};
  uint8_t slot_{0};
};

class HaConfigSelect : public select::Select {
 public:
  void set_surface(HaSurface *ha, uint8_t index) {
    ha_ = ha;
    index_ = index;
  }

 protected:
  void control(size_t index) override;
  HaSurface *ha_{nullptr};
  uint8_t index_{0};
};

class HaConfigSwitch : public switch_::Switch {
 public:
  void set_surface(HaSurface *ha, uint8_t index) {
    ha_ = ha;
    index_ = index;
  }

 protected:
  void write_state(bool state) override;
  HaSurface *ha_{nullptr};
  uint8_t index_{0};
};

class HaRefreshButton : public button::Button {
 public:
  void set_surface(HaSurface *ha) { ha_ = ha; }

 protected:
  void press_action() override;
  HaSurface *ha_{nullptr};
};

class HaSurface final : public EntitySink, public EventSink, public ResponseSink {
 public:
  // ---- codegen
  void set_flags(const vcore::CommandFlags &flags) { flags_ = flags; }
  void set_options(const SurfaceOptions &options) { options_ = options; }
  void set_response_buffer(char *buffer, size_t cap) {
    response_ = buffer;
    response_cap_ = cap;
  }
  void set_alarm(HaAlarm *alarm) { alarm_ = alarm; }
  void set_text(Ent ent, text_sensor::TextSensor *t) { texts_[static_cast<size_t>(ent)] = t; }
  void set_binary(Ent ent, binary_sensor::BinarySensor *b) { binaries_[static_cast<size_t>(ent)] = b; }
  void set_sensor(Ent ent, sensor::Sensor *s) { sensors_[static_cast<size_t>(ent)] = s; }
  void set_zone_binary(uint8_t slot, ZoneKey key, binary_sensor::BinarySensor *b);
  void set_zone_event(uint8_t slot, event::Event *e) {
    if (slot >= 1 && slot <= VISONIC_HA_SLOTS)
      zone_events_[slot - 1] = e;
  }
  void set_zone_bypass(uint8_t slot, HaBypassSwitch *s) {
    if (slot >= 1 && slot <= VISONIC_HA_SLOTS)
      zone_bypass_[slot - 1] = s;
  }
  void set_config_select(uint8_t index, const char *key, HaConfigSelect *s);
  void set_config_switch(uint8_t index, const char *key, HaConfigSwitch *s);
  void set_panel_event(event::Event *e) { panel_event_ = e; }
  void set_endpoint_port(uint16_t port) { endpoint_port_ = port; }
  void set_fake_panel(bool on) { use_fake_ = on; }
  // The real parts, when they exist: the master (Phase 3), the capture arena (Phase 4) and
  // the config engine (Phase 5). Call before the hub's setup(). Until then the surface runs
  // on NullPanelModel, serves no file and answers config actions with `no_map`.
  void set_panel_model(vcore::PanelModel *model) { model_ = model; }
  void set_capture_files(vcore::CaptureFiles *files) { files_ = files; }
  void set_config_engine(ConfigEngine *engine) { engine_ = engine; }
  // The config entities of the YAML (panel and zone ones), for the engine's `entities` scope.
  uint8_t config_keys(const char **out, uint8_t cap) const {
    uint8_t n = 0;
    for (uint8_t i = 0; i < VISONIC_HA_CONFIG_ENTITIES && n < cap; i++) {
      if (config_defs_[i].key != nullptr)
        out[n++] = config_defs_[i].key;
    }
    return n;
  }
  // The debug dump (vh_dump.h, GET /visonic/dump on the capture endpoint): the core's parts
  // and the cloud's flags as booleans. Call before setup(). Null parts: their sections say so.
  void set_dump_core(const vcore::PanelLink *link, const vcore::CfgEngine *cfg, const vcore::CloudSide *side,
                     uint16_t cloud_bits) {
    dump_parts_.link = link;
    dump_parts_.cfg = cfg;
    dump_parts_.side = side;
    dump_parts_.cloud = cloud_bits;
  }
  // The wall clock: the `time` of the panel and alarm events.
  void set_clock(vcore::Clock *clock) { clock_ = clock; }
  vcore::WallTime wall() const { return clock_ != nullptr ? clock_->wall() : vcore::WallTime{}; }

  // ---- the hub
  void setup(vcore::Store &store, vcore::ms_t now, uint32_t random);
  bool can_proceed(vcore::ms_t now);
  void loop(vcore::ms_t now);
  void dump_config();

  // ---- entity commands
  void alarm_control(uint8_t requested);
  void bypass(uint8_t slot, bool on);
  void on_config_select(uint8_t index, size_t option);
  void on_config_switch(uint8_t index, bool on);
  void refresh();

  // ---- EntitySink
  void alarm(uint8_t value) override;
  void text(Ent ent, const char *value) override;
  void binary(Ent ent, bool value) override;
  void binary_unknown(Ent ent) override;
  void number(Ent ent, float value) override;
  void zone_binary(uint8_t slot, ZoneKey key, bool value) override;
  void zone_unknown(uint8_t slot, ZoneKey key) override;
  void zone_trigger(uint8_t slot) override;
  void zone_bypass(uint8_t slot, bool value) override;
  void hide(uint8_t slot, ZoneKey key) override;
  void config_options(uint8_t index, const char *const *options, size_t count) override;
  void config_select(uint8_t index, size_t option) override;
  void config_switch(uint8_t index, bool value) override;
  void panel_event_entity() override;

  // ---- EventSink, ResponseSink
  void fire(const char *event, const EventField *fields, size_t count) override;
  void respond(uint32_t call, bool ok, const char *error, const char *json, size_t length) override;

  // ---- the capture endpoint (both servers call these on the loop thread)
  CaptureEndpoint &endpoint() { return endpoint_; }
  Surface *surface() { return surface_; }
  vcore::PanelModel &model() { return *model_; }
  vcore::CaptureFiles *files() { return files_; }
  const vcore::CommandFlags &flags() const { return flags_; }
  const SurfaceOptions &options() const { return options_; }
#ifdef USE_VISONIC_HOME
  // Apple Home and the board's own page (va_home.h): calls numbered from kDirectCall are theirs.
  static constexpr uint32_t kDirectCall = 0x80000000;
  void set_direct(HomeLink *direct) { direct_ = direct; }
#endif
  vcore::ms_t now() const { return now_; }

 private:
  void register_actions_();
  void endpoint_loop_(vcore::ms_t now);
  binary_sensor::BinarySensor *zone_binary_(uint8_t slot, ZoneKey key) const;

  vcore::CommandFlags flags_{};
  SurfaceOptions options_{};
  vcore::Clock *clock_{nullptr};
  char *response_{nullptr};
  size_t response_cap_{0};

  HaAlarm *alarm_{nullptr};
  text_sensor::TextSensor *texts_[kEntCount]{};
  binary_sensor::BinarySensor *binaries_[kEntCount]{};
  sensor::Sensor *sensors_[kEntCount]{};
  // Per slot: state, battery low, trouble, tamper. The trigger is an event, bypass a switch.
  binary_sensor::BinarySensor *zone_state_[VISONIC_HA_SLOTS]{};
  binary_sensor::BinarySensor *zone_battery_[VISONIC_HA_SLOTS]{};
  binary_sensor::BinarySensor *zone_trouble_[VISONIC_HA_SLOTS]{};
  binary_sensor::BinarySensor *zone_tamper_[VISONIC_HA_SLOTS]{};
  event::Event *zone_events_[VISONIC_HA_SLOTS]{};
  HaBypassSwitch *zone_bypass_[VISONIC_HA_SLOTS]{};
  HaConfigSelect *config_selects_[VISONIC_HA_CONFIG_ENTITIES]{};
  HaConfigSwitch *config_switches_[VISONIC_HA_CONFIG_ENTITIES]{};
  ConfigEntityDef config_defs_[VISONIC_HA_CONFIG_ENTITIES]{};
  event::Event *panel_event_{nullptr};

  // The panel model: the master from Phase 3. Until then a panel that never speaks, or on a
  // host test build the fake panel.
  vcore::NullPanelModel null_model_;
#ifdef USE_VISONIC_FAKE_PANEL
  FakePanel fake_;
#endif
  bool use_fake_{false};
  // Host test build: when the fake panel comes up, and how (VCORE_FAKE_* in the environment).
  vcore::ms_t fake_up_at_{0};
  int fake_up_how_{0};  // 0 never, 1 disarmed with its list, 2 armed without, 3 armed and the boot declines a login
  void fake_configure_(vcore::ms_t now);
  void fake_tick_(vcore::ms_t now);
  vcore::PanelModel *model_{&null_model_};
  vcore::CaptureFiles *files_{nullptr};
  ConfigEngine *engine_{nullptr};
  // Hub loop passes that ran while the boot hold waited: the master must run in that window.
  uint32_t hold_passes_{0};

  // Built in setup(), in static storage, once the model and the store are known.
  alignas(vcore::CommandDesk) unsigned char desk_storage_[sizeof(vcore::CommandDesk)]{};
  alignas(Surface) unsigned char surface_storage_[sizeof(Surface)]{};
  vcore::CommandDesk *desk_{nullptr};
  Surface *surface_{nullptr};

  CaptureEndpoint endpoint_;
  DumpParts dump_parts_{};
  uint16_t endpoint_port_{0};
  bool endpoint_started_{false};
  EndpointStartRetry endpoint_start_;  // httpd_start is tried again with backoff
  vcore::ms_t now_{0};
#ifdef USE_VISONIC_HOME
  HomeLink *direct_{nullptr};
#endif
};

}  // namespace esphome::visonic

#endif  // USE_VISONIC_HA
