#pragma once
// The Phase 6 native rig: recording sinks for the surface, an in-memory store with the
// exact-length rule of the real backends, and a builder that wires a FakePanel, a command
// desk and a Surface the way the hub does.

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "esphome/components/visonic_core/vc_command_desk.h"
#include "esphome/components/visonic_core/vc_ports.h"
#include "vh_fake_panel.h"
#include "vh_surface.h"
#include "vt.h"

namespace ha6 {

using namespace esphome::visonic;

// One thing the surface published, emitted or answered, as text.
struct Line {
  std::string what;
};

class MemStore final : public vcore::Store {
 public:
  struct Item {
    uint32_t key;
    std::vector<uint8_t> bytes;
  };
  vcore::Status read(uint32_t key, uint8_t *out, size_t len) override {
    for (const Item &item : items) {
      if (item.key == key) {
        if (item.bytes.size() != len)
          return vcore::Status::kBlank;
        std::memcpy(out, item.bytes.data(), len);
        return vcore::Status::kOk;
      }
    }
    return vcore::Status::kBlank;
  }
  vcore::Status write(uint32_t key, const uint8_t *data, size_t len) override {
    writes++;
    for (Item &item : items) {
      if (item.key == key) {
        item.bytes.assign(data, data + len);
        return vcore::Status::kOk;
      }
    }
    items.push_back(Item{key, std::vector<uint8_t>(data, data + len)});
    return vcore::Status::kOk;
  }
  vcore::Status sync() override { return vcore::Status::kOk; }
  void corrupt(uint32_t key) {
    for (Item &item : items) {
      if (item.key == key && !item.bytes.empty())
        item.bytes[item.bytes.size() / 2] ^= 0x5A;
    }
  }
  std::vector<Item> items;
  unsigned writes = 0;
};

class Recorder final : public EntitySink, public EventSink, public ResponseSink {
 public:
  // ---- EntitySink
  void alarm(uint8_t value) override {
    alarm_value = value;
    alarm_history.push_back(value);
    log("alarm=" + std::to_string(value));
  }
  void text(Ent ent, const char *value) override {
    texts[static_cast<size_t>(ent)] = value;
    log("text" + std::to_string(static_cast<int>(ent)) + "=" + value);
  }
  void binary(Ent ent, bool value) override {
    binaries[static_cast<size_t>(ent)] = value ? 2 : 1;
    log("bin" + std::to_string(static_cast<int>(ent)) + "=" + (value ? "on" : "off"));
  }
  void binary_unknown(Ent ent) override {
    binaries[static_cast<size_t>(ent)] = 3;
    log("bin" + std::to_string(static_cast<int>(ent)) + "=unknown");
  }
  void number(Ent ent, float value) override {
    numbers[static_cast<size_t>(ent)] = value;
    log("num" + std::to_string(static_cast<int>(ent)));
  }
  void zone_binary(uint8_t slot, ZoneKey key, bool value) override {
    zone[slot][static_cast<size_t>(key)] = value ? 2 : 1;
  }
  void zone_unknown(uint8_t slot, ZoneKey key) override { zone[slot][static_cast<size_t>(key)] = 3; }
  void zone_trigger(uint8_t slot) override { triggers.push_back(slot); }
  void zone_bypass(uint8_t slot, bool value) override {
    bypass[slot] = value ? 2 : 1;
    bypass_publishes++;
  }
  void hide(uint8_t slot, ZoneKey key) override { hidden[slot][static_cast<size_t>(key)] = true; }
  void config_options(uint8_t index, const char *const *options, size_t count) override {
    option_counts[index] = count;
    if (count > 0)
      first_option[index] = options[0];
  }
  void config_select(uint8_t index, size_t option) override { selects[index] = static_cast<int>(option); }
  void config_switch(uint8_t index, bool value) override { switches[index] = value ? 1 : 0; }
  void panel_event_entity() override { panel_event_entities++; }

  // ---- EventSink
  void fire(const char *event, const EventField *fields, size_t count) override {
    std::string line = event;
    for (size_t n = 0; n < count; n++)
      line += std::string(" ") + fields[n].key + "=" + fields[n].value;
    events.push_back(line);
    log("event " + line);
  }

  // ---- ResponseSink
  struct Response {
    uint32_t call;
    bool ok;
    std::string error;
    std::string json;
  };
  void respond(uint32_t call, bool ok, const char *error, const char *json, size_t length) override {
    responses.push_back(Response{call, ok, error != nullptr ? error : "", json != nullptr ? std::string(json, length) : ""});
    log("respond " + std::to_string(call) + (ok ? " ok " : " error ") + responses.back().error + " " +
        responses.back().json);
  }

  void log(const std::string &line) { all.push_back(line); }
  const Response *response(uint32_t call) const {
    for (const Response &r : responses) {
      if (r.call == call)
        return &r;
    }
    return nullptr;
  }
  size_t events_named(const char *name) const {
    size_t count = 0;
    for (const std::string &e : events)
      count += e.rfind(name, 0) == 0 && (e.size() == std::strlen(name) || e[std::strlen(name)] == ' ') ? 1 : 0;
    return count;
  }
  // Every byte the surface handed out, for leak scans.
  std::string everything() const {
    std::string out;
    for (const std::string &line : all)
      out += line + "\n";
    return out;
  }

  int alarm_value = -1;
  std::vector<int> alarm_history;
  std::string texts[kEntCount];
  int binaries[kEntCount] = {};
  float numbers[kEntCount] = {};
  int zone[65][kZoneKeys] = {};
  bool hidden[65][kZoneKeys] = {};
  int bypass[65] = {};
  unsigned bypass_publishes = 0;
  std::vector<int> triggers;
  size_t option_counts[32] = {};
  const char *first_option[32] = {};
  int selects[32];
  int switches[32];
  unsigned panel_event_entities = 0;
  std::vector<std::string> events;
  std::vector<Response> responses;
  std::vector<std::string> all;

  Recorder() {
    for (int &s : selects)
      s = -1;
    for (int &s : switches)
      s = -1;
  }
};

inline const ConfigEntityDef kDefaultConfigEntities[] = {
    {"EE_KP_BEEPS_VOL_LEVEL", false},      {"EE_CHIME_SIGNAL_VOL_LEVEL", false},
    {"EE_EXIT_ENTRY_BEEPS_VOL_LEVEL", false}, {"EE_CONFIRM_BEEPS_VOL_LEVEL", false},
    {"EE_TROUBLE_BEEPS_VOL_LEVEL", false}, {"EE_VOICE_VOLUME_VOL_LEVEL", false},
    {"EE_VOICE_OPTIONS", true},            {"EE_SQUAWK_OPTION", true},
};

// The hub's wiring, with a fake panel and a clock the test moves.
struct Rig {
  explicit Rig(const vcore::CommandFlags &flags = all_flags(), size_t response_cap = 4096)
      : desk(panel, flags), response(response_cap, '\0'),
        surface(panel, desk, store, rec, rec, rec, response.data(), response.size()) {
    options.config_entities = kDefaultConfigEntities;
    options.config_entity_count = 8;
  }

  static vcore::CommandFlags all_flags() {
    vcore::CommandFlags f;
    f.ha_arm = f.ha_disarm = f.ha_bypass = f.ha_mute = f.ha_panic = f.ha_siren = f.ha_capture = true;
    return f;
  }

  // Store a valid zone table: zones 1 to 3 contacts, 4 a motion detector, 5 shock with contact.
  void store_table() {
    vcore::ZoneTableRecord table{};
    table.set(1, vcore::ZoneShape::kContact);
    table.set(2, vcore::ZoneShape::kContact);
    table.set(3, vcore::ZoneShape::kContact);
    table.set(4, vcore::ZoneShape::kTrigger);
    table.set(5, vcore::ZoneShape::kContactTrigger);
    (void) vcore::save(store, table);
  }
  void panel_zones() {
    panel.set_zone(1, vcore::SensorKind::kMagnet, true);
    panel.set_zone(2, vcore::SensorKind::kMagnet, true);
    panel.set_zone(3, vcore::SensorKind::kWired, true);
    panel.set_zone(4, vcore::SensorKind::kMotion, true);
    panel.set_zone(5, vcore::SensorKind::kShockContact, true);
  }

  void start() {
    surface.set_capture_files(&panel);
    surface.set_config_engine(&panel);
    surface.configure(options);
    panel.tick(now);
    surface.setup(now, 0x1234u);
  }
  // Move the clock in steps of `step` ms, running the hub's loop pass at each step.
  void run(vcore::ms_t ms, vcore::ms_t step = 10) {
    const vcore::ms_t end = now + ms;
    while (now < end) {
      now += step;
      pass();
    }
  }
  void pass() {
    panel.tick(now);
    if (!surface.hold_ended()) {
      (void) surface.can_proceed(now);
    } else {
      surface.loop(now);
    }
  }
  // Boot with a stored table and a panel that comes up disarmed at once.
  void boot_disarmed() {
    store_table();
    panel_zones();
    start();
    panel.come_up(vcore::PanelWord::kDisarmed, true);
    run(50);
  }

  FakePanel panel;
  vcore::CommandDesk desk;
  MemStore store;
  Recorder rec;
  std::string response;
  SurfaceOptions options;
  Surface surface;
  vcore::ms_t now = 1000;
};

}  // namespace ha6
