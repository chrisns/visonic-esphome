#pragma once
// The rules of the Home Assistant surface as plain functions and small state machines,
// so that each is tested natively: the alarm state mapping (ha-surface.md 4.2), the boot
// hold (4.3 and section 6), the quiet-panel detector behind `Panel link` (2.1, T-H08),
// `Safe to update`, the slot shapes and what each shape shows (3.2), and the mapping of an
// entity command (4.4). Portable: no ESPHome include.

#include <cstddef>
#include <cstdint>

#include "esphome/components/visonic_core/vc_panel_model.h"
#include "esphome/components/visonic_core/vc_records.h"

namespace esphome::visonic {

// The alarm entity's values: ESPHome's AlarmControlPanelState numbers (the glue checks
// them against ESPHome's enum at compile time), and the out-of-range value that Home
// Assistant shows as `unknown`. It must stay below 128: the API sends the enum as one
// byte, and 128 or more breaks the frame and drops the client (spike B2, A6).
namespace acp {
inline constexpr uint8_t kDisarmed = 0;
inline constexpr uint8_t kArmedHome = 1;
inline constexpr uint8_t kArmedAway = 2;
inline constexpr uint8_t kArmedNight = 3;
inline constexpr uint8_t kArmedVacation = 4;
inline constexpr uint8_t kArmedCustomBypass = 5;
inline constexpr uint8_t kPending = 6;
inline constexpr uint8_t kArming = 7;
inline constexpr uint8_t kTriggered = 9;
inline constexpr uint8_t kUnknown = 100;
}  // namespace acp
static_assert(acp::kUnknown < 128, "the unknown value must stay below 128");

// ha-surface.md 4.2, first match wins. `link_on` is the value of `Panel link`. `previous`
// is the value the entity holds now (rule 3 keeps it).
// `own_recent`: our own session ended inside the session gap. The panel's download or
// installer report lags our release (the clock write, 20 Dec 2026), and such a report is
// still ours for the displayed value only; command gating reads view.own_session.
uint8_t alarm_value(const vcore::PanelView &view, bool link_on, uint8_t previous, bool own_recent = false);

// `Panel link`: on while the line is up and a valid frame came within `quiet_ms`. Off at
// boot until the first decoded state. While the detector is frozen (restart wait, flood
// silence, parked) it keeps the value it had.
class LinkDetector {
 public:
  bool update(const vcore::PanelView &view, vcore::ms_t now, vcore::ms_t quiet_ms);
  bool on() const { return on_; }

 private:
  bool on_ = false;
};

// `Safe to update`.
bool safe_to_update(const vcore::PanelView &view, bool job_running);

// The boot hold (ha-surface.md 4.3 and 6). Why it ended, or that it has not.
enum class HoldEnd : uint8_t {
  kHolding = 0,
  kStatus,       // a valid zone table, and the first decoded status
  kZoneList,     // no valid table, and the zone list was read
  kNoLogin,      // no valid table, and the boot decided not to log in: every slot is shown
  kStartFailed,  // no valid table, and the start ended in a fault: every slot is shown
  kTimeout,      // the hold ran out
};
const char *hold_end_text(HoldEnd end);

HoldEnd boot_hold(bool table_valid, const vcore::PanelView &view, vcore::ms_t since_boot, vcore::ms_t hold_ms,
                  vcore::ms_t hold_zone_list_ms);

// Slot shapes (ha-surface.md 3.2).
vcore::ZoneShape shape_of(vcore::SensorKind kind);

// The per-slot entities, in the order the glue keeps them.
enum class ZoneKey : uint8_t { kState = 0, kTrigger, kBypass, kBatteryLow, kTrouble, kTamper };
inline constexpr size_t kZoneKeys = 6;
const char *zone_key_text(ZoneKey key);

// Does a slot of this shape show this entity (if it was compiled at all)?
bool slot_shows(vcore::ZoneShape shape, ZoneKey key, bool trigger_pulse);

// `Zone NN trouble`: zone trouble, tamper, missing, inactive or one-way.
bool zone_trouble(const vcore::ZoneView &zone);

// The shapes this boot builds its entities from (ha-surface.md section 6). A sound zone
// table decides. Without one, the panel's list when the hold ended with it, else every
// slot shown with shape unknown. Never "hide everything" for want of a table.
void boot_shapes(bool table_valid, const vcore::ZoneTableRecord &stored, HoldEnd end,
                 const vcore::ZoneTableRecord &panel_list, vcore::ZoneTableRecord *out);

// True when the panel's list differs from the shapes this boot built from, over the
// first `slots` zones. That is `Restart needed`.
bool shapes_differ(const vcore::ZoneTableRecord &built, const vcore::ZoneTableRecord &panel_list, unsigned slots);

// An entity command after the base class (ha-surface.md 4.4). `requested` is the state
// the call asks for. False: refused as `invalid` (arm vacation, custom bypass, night).
bool entity_command(uint8_t requested, bool arm_home_instant, bool arm_away_instant, vcore::Command *out);

}  // namespace esphome::visonic
