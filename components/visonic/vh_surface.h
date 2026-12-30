#pragma once
// The Home Assistant surface: every entity, action and event of docs/design/ha-surface.md,
// as logic with no ESPHome in it. The glue (va_ha.*) turns its three sinks into ESPHome
// entities, API action responses and Home Assistant bus events, and calls its entry points
// from the hub's loop pass, from entity commands and from actions. The native tests
// (tests/ha6) drive the same class with recording sinks.
//
// What it reads: the panel model (vc_panel_model.h), through the command desk for every
// command (S7). What it writes to the store: `zone_table` when the panel's list is read,
// and `job_marker` through the job table. It never stores a state, and no code ever passes
// through it: an entity call's code is not even handed in (G-H04).

#include <cmath>
#include <cstddef>
#include <cstdint>

#include "esphome/components/visonic_core/vc_command_desk.h"
#include "esphome/components/visonic_core/vc_panel_model.h"
#include "esphome/components/visonic_core/vc_records.h"
#include "esphome/components/visonic_core/vc_store.h"
#include "esphome/components/visonic_core/vc_zone_params.h"
#include "vh_capture.h"
#include "vh_jobs.h"
#include "vh_json.h"
#include "vh_narrator.h"
#include "vh_rules.h"
#include "vh_text.h"

namespace esphome::visonic {

// The panel-level entities other than the alarm (ha-surface.md section 2), in the order the
// glue keeps them. The names as compiled are in the codegen (ha_codegen.py, PANEL_ENTITIES).
enum class Ent : uint8_t {
  kPanelState = 0,
  kReady,
  kAlarmType,
  kLastEvent,
  kPanelLink,
  kPanelMode,
  kLimitedReason,
  kCodeMismatch,
  kPanelTrouble,
  kLastCommand,
  kStoreReset,
  kRestartNeeded,
  kSafeToUpdate,
  kCaptureActive,
  kCapturesQueued,
  kCaptureZone,
  kLastCapture,
  kCloudLink,
  kCloudState,
  kTroubleDetail,
  // The cause of the last alarm (vh_narrator.h). Appended: the order above is frozen.
  kAlarmCause,
  kAlarmSource,
  kAlarmZone,
};
inline constexpr size_t kEntCount = 23;

class EntitySink {
 public:
  virtual void alarm(uint8_t value) = 0;
  virtual void text(Ent ent, const char *value) = 0;
  virtual void binary(Ent ent, bool value) = 0;
  // Home Assistant shows `unknown` (invalidate_state on a binary sensor).
  virtual void binary_unknown(Ent ent) = 0;
  // NaN is unknown.
  virtual void number(Ent ent, float value) = 0;
  virtual void zone_binary(uint8_t slot, ZoneKey key, bool value) = 0;
  virtual void zone_unknown(uint8_t slot, ZoneKey key) = 0;
  virtual void zone_trigger(uint8_t slot) = 0;
  virtual void zone_bypass(uint8_t slot, bool value) = 0;
  // Only between setup and the end of the boot hold: the entity is not listed this boot.
  virtual void hide(uint8_t slot, ZoneKey key) = 0;
  // Config entities: the option list (selects) is set once, before the API lists entities.
  virtual void config_options(uint8_t index, const char *const *options, size_t count) = 0;
  virtual void config_select(uint8_t index, size_t option) = 0;
  virtual void config_switch(uint8_t index, bool value) = 0;
  virtual void panel_event_entity() = 0;

 protected:
  ~EntitySink() = default;
};

struct EventField {
  const char *key;
  const char *value;
};

class EventSink {
 public:
  virtual void fire(const char *event, const EventField *fields, size_t count) = 0;

 protected:
  ~EventSink() = default;
};

class ResponseSink {
 public:
  // `call` 0 means nobody waits. `json` may be null for an answer without data.
  virtual void respond(uint32_t call, bool ok, const char *error, const char *json, size_t length) = 0;

 protected:
  ~ResponseSink() = default;
};

// One config entity: a select or a switch on a panel setting (ha-surface.md 2.3), or on a
// per-device setting of one zone, whose key is "zone:<n>:<alias>" (docs/sensor-settings.md).
struct ConfigEntityDef {
  const char *key;
  bool is_switch;
};
// How many config entities a build may have, panel and zone ones together.
inline constexpr uint8_t kConfigEntityMax = 32;

struct SurfaceOptions {
  uint8_t slots = 36;
  // Which per-slot entities were compiled (zones.entities). `bypass` follows allow_bypass.
  bool zone_state = true;
  bool zone_trigger = true;
  bool zone_battery_low = true;
  bool zone_trouble = true;
  bool zone_tamper = false;
  bool trigger_pulse = false;
  vcore::ms_t trigger_hold_ms = 120000;
  bool arm_home_instant = false;
  bool arm_away_instant = false;
  vcore::ms_t hold_ms = 20000;
  vcore::ms_t hold_zone_list_ms = 90000;
  vcore::ms_t panel_quiet_ms = 60000;
  vcore::ms_t inline_wait_ms = 20000;
  bool cloud_enabled = false;
  bool config_enabled = false;
  bool config_allow_write = false;
  bool config_allow_enrol = false;
  bool endpoint_enabled = false;
  bool trouble_detail = false;
  bool panel_event = false;
  // The panel's exit and entry delays in seconds for esphome.visonic_alarm_event. 0: unknown.
  uint16_t exit_delay_s = 0;
  uint16_t entry_delay_s = 0;
  const ConfigEntityDef *config_entities = nullptr;
  uint8_t config_entity_count = 0;
  const char *build_summary = "";
};

class Surface final : public vcore::CommandListener, public JobListener {
 public:
  Surface(vcore::PanelModel &model, vcore::CommandDesk &desk, vcore::Store &store, EntitySink &entities,
          EventSink &events, ResponseSink &responses, char *response_buffer, size_t response_cap)
      : model_(model),
        desk_(desk),
        store_(store),
        entities_(entities),
        events_(events),
        responses_(responses),
        json_(response_buffer, response_cap),
        narrator_(events, entities) {}

  void configure(const SurfaceOptions &options) { options_ = options; }
  void set_capture_files(vcore::CaptureFiles *files) { files_ = files; }
  void set_config_engine(ConfigEngine *engine) { engine_ = engine; }
  // The wall clock of the coming pass: the `time` of an event the panel did not stamp.
  void set_wall(vcore::WallTime wall) {
    wall_ = wall;
    narrator_.set_wall(wall);
  }

  // Boot. Reads the store, publishes the first values (the alarm entity: `unknown`, never
  // the base class's default of disarmed).
  void setup(vcore::ms_t now, uint32_t random);
  // The boot hold. True once it has ended; the slot entities are then decided.
  bool can_proceed(vcore::ms_t now);
  bool hold_ended() const { return hold_end_ != HoldEnd::kHolding; }
  HoldEnd hold_end() const { return hold_end_; }
  // One loop pass, after the core's tick.
  void loop(vcore::ms_t now);

  // ---- entity commands. The base class has had its say (ha-surface.md 4.4).
  void alarm_control(uint8_t requested, vcore::ms_t now);
  void bypass_switch(uint8_t slot, bool on, vcore::ms_t now);
  void config_select(uint8_t index, size_t option, vcore::ms_t now);
  void config_switch(uint8_t index, bool on, vcore::ms_t now);
  void refresh_button(vcore::ms_t now);

  // ---- actions (ha-surface.md 7.1). `call` 0: the caller wants no answer.
  void act_arm(uint32_t call, const char *mode, vcore::ms_t now);
  void act_disarm(uint32_t call, vcore::ms_t now);
  void act_panel_command(uint32_t call, const char *command, vcore::ms_t now);
  void act_set_bypass(uint32_t call, int32_t zone, bool bypass, vcore::ms_t now);
  void act_request_capture(uint32_t call, bool want_data, int32_t zone, int32_t frames, vcore::ms_t now);
  void act_capture_index(uint32_t call);
  void act_status(uint32_t call, vcore::ms_t now);
  void act_zone_info(uint32_t call, int32_t first);
  void act_get_settings(uint32_t call, const char *kind, int32_t number, int32_t cursor, int32_t detail);
  void act_get_setting(uint32_t call, const char *key, vcore::ms_t now);
  void act_set_setting(uint32_t call, bool want_data, const char *key, const char *value, vcore::ms_t now);
  void act_refresh_start(uint32_t call, bool want_data, const char *scope, vcore::ms_t now);
  void act_enrol_start(uint32_t call, bool want_data, int32_t zone, const char *enrol_id, const char *zone_type,
                       const char *location, const char *chime, const char *partitions, vcore::ms_t now);
  void act_remove_start(uint32_t call, bool want_data, const char *kind, int32_t number, vcore::ms_t now);
  void act_job_status(uint32_t call, int32_t job_id);
  // A command of Apple Home or of the board's own page, with its own origin (S7). The answer
  // comes like that of any action; a refusal comes before this returns.
  void act_command(uint32_t call, const vcore::CommandRequest &request, vcore::ms_t now) {
    now_ = now;
    command_(request, call, false);
  }
  bool link_on() const { return link_.on(); }
  bool safe_now() const { return safe_since_ != 0; }
  bool restart_needed() const { return restart_needed_; }
  const char *last_command() const { return last_command_; }

  // The shapes this boot built its entities from.
  const vcore::ZoneTableRecord &shapes() const { return shapes_; }
  JobTable &jobs() { return jobs_; }
  uint8_t alarm_state() const { return alarm_; }

  struct Counters {
    uint32_t commands = 0;
    uint32_t refused = 0;
    uint32_t events = 0;
    uint32_t events_dropped = 0;  // coalesced away
    uint32_t responses_cut = 0;   // a record that could not fit even alone
  };
  const Counters &counters() const { return counters_; }

  // CommandListener, JobListener.
  void on_command(const vcore::CommandRequest &request, vcore::Outcome outcome) override;
  void on_job_done(uint32_t id, JobOp op, ErrorCode error) override;

 private:
  // A command action waiting for the panel.
  struct PendingCall {
    vcore::Ticket ticket = 0;
    uint32_t call = 0;
    bool capture = false;
    bool want_data = false;
    vcore::ms_t until = 0;  // answered `timeout` then, well inside the API's 30 s
  };
  static constexpr vcore::ms_t kCommandAnswerMs = 25000;
  // A job action waiting inline (get_setting, set_setting).
  struct InlineCall {
    uint32_t job = 0;
    uint32_t call = 0;
    vcore::ms_t until = 0;
    bool want_data = false;
  };
  // Tri-state of a published binary value: 0 unknown or never, 1 off, 2 on.
  enum : uint8_t { kNever = 0, kOff = 1, kOn = 2, kUnknownPublished = 3 };

  void command_(const vcore::CommandRequest &request, uint32_t call, bool want_data);
  static void command_done_(void *ctx, vcore::Ticket ticket, vcore::Outcome outcome);
  void respond_error_(uint32_t call, ErrorCode code);
  void respond_json_(uint32_t call);
  void respond_ok_(uint32_t call);

  void end_hold_(vcore::ms_t now);
  void publish_panel_(vcore::ms_t now);
  void publish_zones_(vcore::ms_t now);
  void publish_text_(Ent ent, const char *value);
  void publish_trouble_detail_(bool known);
  void publish_binary_(Ent ent, bool value);
  void publish_binary_unknown_(Ent ent);
  void publish_number_(Ent ent, float value);
  void zone_value_(uint8_t slot, ZoneKey key, bool known, bool value);
  bool built_(ZoneKey key) const;
  bool listed_(uint8_t slot, ZoneKey key) const;

  void drain_events_(vcore::ms_t now);
  void panel_event_(const vcore::PanelEvent &event, vcore::ms_t now);
  void send_panel_event_(vcore::ms_t now);
  void zone_trigger_(const vcore::PanelEvent &event, vcore::ms_t now);
  void capture_file_(const vcore::PanelEvent &event);
  void capture_end_(const vcore::PanelEvent &event);
  void zone_list_(vcore::ms_t now);
  void tick_inline_(vcore::ms_t now);
  void note_(const char *origin, const char *command, ErrorCode code);
  void job_action_(uint32_t call, bool want_data, const JobRequest &request, bool inline_wait, vcore::ms_t now);
  void job_result_json_(const JobTable::View &view);
  void publish_config_(vcore::ms_t now);
  // A config entity's setting, by the one resolver of vc_zone_params.h, with the zone
  // classes the engine knows.
  vcore::Result<vcore::MapSetting> config_setting_(const vcore::PanelMap &map, const char *key,
                                                   vcore::Applies *applies) const;

  vcore::PanelModel &model_;
  vcore::CommandDesk &desk_;
  vcore::Store &store_;
  EntitySink &entities_;
  EventSink &events_;
  ResponseSink &responses_;
  JsonOut json_;
  vcore::CaptureFiles *files_ = nullptr;
  ConfigEngine *engine_ = nullptr;
  SurfaceOptions options_{};
  JobTable jobs_;
  LinkDetector link_;
  AlarmNarrator narrator_;
  vcore::WallTime wall_{};
  uint64_t zone_open_ = 0;  // bit n: zone n+1 was known open at the last pass

  vcore::ms_t boot_ms_ = 0;
  vcore::ms_t own_held_at_ = 0;  // our own session was last held at (alarm_value's own_recent)
  static constexpr vcore::ms_t kOwnSessionTailMs = 10000;  // the session gap
  vcore::ms_t safe_since_ = 0;  // safe_to_update has held since (0: not safe)
  static constexpr vcore::ms_t kSafeSteadyMs = 30000;
  bool table_valid_ = false;
  bool table_reset_ = false;
  HoldEnd hold_end_ = HoldEnd::kHolding;
  vcore::ZoneTableRecord stored_{};
  vcore::ZoneTableRecord shapes_{};
  bool restart_needed_ = false;
  bool store_reset_ = false;
  bool zone_table_due_ = false;  // the panel's list must be written at a quiet moment
  JobMarkerRecord interrupted_{0, 0, 0, 0};
  bool alarm_published_ = false;
  uint8_t alarm_ = acp::kUnknown;

  uint8_t published_[kEntCount] = {};
  const char *last_word_[kEntCount] = {};  // texts of fixed words: the word's own pointer
  float last_number_[kEntCount] = {};
  bool number_published_[kEntCount] = {};
  char last_event_[64] = {};
  char last_command_[64] = {};
  char last_capture_[48] = {};
  char trouble_detail_[160] = {};
  uint8_t zone_published_[vcore::kZoneSlots][kZoneKeys] = {};
  vcore::ms_t pulse_until_[vcore::kZoneSlots] = {};
  bool bypass_known_[vcore::kZoneSlots] = {};
  bool bypass_value_[vcore::kZoneSlots] = {};
  int16_t config_published_[kConfigEntityMax] = {};
  // fixh (config-ha review F10): the map the config selects' option labels came from. A
  // select is written only through the same map.
  uint8_t labels_type_ = 0;
  uint8_t labels_revision_ = 0;
  bool link_was_on_ = false;
  vcore::ms_t now_ = 0;

  // Panel event coalescing (the integration's panel_event_coordinator, ha-surface.md 8.1).
  struct Coalesce {
    bool have = false;
    bool sent = false;
    vcore::PanelEvent event{};
    vcore::ms_t at = 0;
    vcore::ms_t due = 0;
    bool have_last = false;
    uint8_t last_code = 0;
    uint8_t last_name = 0;
    vcore::ms_t last_at = 0;
  } coalesce_;

  PendingCall pending_[8]{};
  InlineCall inline_[JobTable::kCap]{};
  Counters counters_{};
};

}  // namespace esphome::visonic
