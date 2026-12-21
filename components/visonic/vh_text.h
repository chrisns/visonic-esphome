#pragma once
// Every word the Home Assistant surface shows: entity states, error codes and their fixed
// sentences, event field values. The words are frozen names (docs/design/INDEX.md sections
// 9 and 10, ha-surface.md 2.1, 7.3, 8). Portable: no ESPHome include.

#include <cstddef>
#include <cstdint>

#include "esphome/components/visonic_core/vc_panel_model.h"

namespace esphome::visonic {

// ISO 8601 text of a wall time in UTC, with its offset: 2026-12-19T22:14:05+00:00. Empty
// when the time is not valid. Returns the length.
size_t iso_time(const vcore::WallTime &wall, char *out, size_t cap);
const char *panel_word_text(vcore::PanelWord word);
const char *alarm_kind_text(vcore::AlarmKind kind);
const char *panel_mode_text(vcore::PanelMode mode);
const char *limited_reason_text(vcore::LimitedReason reason);
const char *cloud_stage_text(vcore::CloudStage stage);
// haent: pyvisonic's names of the panel trouble (determine_trouble), and the inputs that set
// it as one word joined by "+" ("status_flag+panel_battery"), "none" when none.
const char *trouble_kind_text(vcore::TroubleKind kind);
size_t trouble_sources_text(uint8_t sources, char *out, size_t cap);
const char *code_doubt_text(vcore::CodeDoubt doubt);
const char *origin_text(vcore::Origin origin);
const char *command_text(vcore::Command command);
const char *capture_origin_text(vcore::CaptureOrigin origin);
const char *capture_end_text(vcore::CaptureEnd end);
const char *capture_type_text(vcore::CaptureFileType type);
const char *zone_shape_text(vcore::ZoneShape shape);
const char *sensor_kind_text(vcore::SensorKind kind);
// The `kind` field of esphome.visonic_zone_trigger.
const char *trigger_kind_text(vcore::SensorKind kind);

// The error codes of ha-surface.md 7.3. The first ten are the command outcomes, in the
// order of vcore::Outcome. The rest belong to the actions and jobs.
enum class ErrorCode : uint8_t {
  kOk = 0,
  kGateOff,
  kNotReady,
  kNotDisarmed,
  kBusy,
  kDenied,
  kInvalid,
  kQueueFull,
  kTimeout,
  kInternal,
  kBudget,
  kUnknownKey,
  kNoMap,
  kSensitive,
  kReadOnly,
  kVerifyFailed,
  kZoneOccupied,
  kUnknownJob,
  kInterrupted,
  kNotApplicable,
  kNoInput,
  kPartitions,
};
inline constexpr unsigned kErrorCodes = 22;

ErrorCode error_of(vcore::Outcome outcome);
// `ok`, or the code word: `gate_off`, `not_ready` and so on.
const char *error_code_text(ErrorCode code);
// "<code>: <sentence>". Fixed text: never a frame, a code or a key.
const char *error_message(ErrorCode code);

// The event text of panel event number `code`: the 152 English texts of today's
// integration. "Unknown" past the end or for an empty entry.
const char *event_text(unsigned code);
// The class of a panel event: the `category` field of esphome.visonic_panel_event.
enum class EventClass : uint8_t {
  kSystem = 0,
  kAlarm,
  kTamper,
  kPanic,
  kFire,
  kEmergency,
  kGas,
  kFlood,
  kTemperature,
  kCancel,
  kArm,
  kDisarm,
  kBattery,
  kPower,
  kJamming,
  kComms,
  kTrouble,
};
struct EventClassOf {
  EventClass cls;
  bool restore;  // the end of a condition: "... Restore"
};
EventClassOf event_class(unsigned code);
const char *event_class_text(EventClass cls);
// One of the 29 events today's alarm-cause automation reports (an alarm class, not a restore).
bool event_is_alarm_cause(unsigned code);
// The name of the event's source in today's form: "System", "Zone 05", "User 01", "Fob 01".
// Writes it to `out` and returns its length. `*zone` is the zone number when the source is
// a zone, else 0.
size_t device_name(unsigned code, char *out, size_t cap, unsigned *zone);

}  // namespace esphome::visonic
