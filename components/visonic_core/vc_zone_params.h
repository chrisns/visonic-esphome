#pragma once
// Per-device sensor settings by a readable name: "zone:5:reed_switch" in place of the
// irregular map keys (EE_DET_CONT_REED_SWITCH_N1+4, EE_DETECTOR_CONTACT_INPUT_14, ...), and
// the check that a setting applies to the device enrolled in its zone.
//
// Which device class a zone holds is ZoneState::device_type: byte 5 of the zone's 10-byte
// record, the same EPROM byte as the map's EE_ZONE_SUBTYPE that every per-device row's
// show_if rule tests. So the reference's SettingsMap.applies is answered here from the
// decoded state, with no extra panel read. Pure functions, no state, no heap.

#include <cstddef>
#include <cstdint>

#include "vc_map.h"
#include "vc_panel_state.h"
#include "vc_result.h"

namespace vcore {

// The per-device settings that have a name. The list is written once, in
// tools/mapgen/facts.py ZONE_ALIASES: the generator makes this enum and the table behind it,
// and the ESPHome schema reads the same list. Append only: the YAML and the docs use the texts.
using ZoneAlias = visonic_map::ZoneAlias;
inline constexpr size_t kZoneAliasCount = visonic_map::kZoneAliasCount;

const char *zone_alias_text(ZoneAlias alias);
// True for the aliases that are on or off (a switch), false for a list of options (a select).
bool zone_alias_is_switch(ZoneAlias alias);
// The alias that `text` names. False when none does.
bool zone_alias_of(const char *text, ZoneAlias *out);
// "zone:<n>:<alias>", n 1 to 64. False for anything else, which is then a map key.
bool parse_zone_key(const char *key, unsigned *zone, ZoneAlias *alias);

// Does a setting apply to the device enrolled in its zone?
enum class Applies : uint8_t {
  kYes = 0,
  kNo,       // the zone holds a device of another class
  kUnknown,  // the zone's class is not known yet (no zone, or class 0)
};
// Where a zone's device class comes from: the decoded state in the firmware, a table in a
// test or the fake panel. 0 means not known.
struct ZoneClassSource {
  uint8_t (*class_of)(const void *ctx, unsigned zone) = nullptr;
  const void *ctx = nullptr;
  uint8_t of(unsigned zone) const { return class_of != nullptr ? class_of(ctx, zone) : uint8_t{0}; }
};
// ZoneState::device_type of a present zone, else 0.
ZoneClassSource zone_classes_of(const PanelState &state);

// The map's show_if rule against a zone's class (0: not known). A setting with no rule on
// the device class (a panel setting, or a zone setting that every class has) always applies.
Applies setting_applies(const MapSetting &s, uint8_t zone_class);
Applies setting_applies(const MapSetting &s, const PanelState &state);

// The map setting an alias names for one zone: the first of its candidates whose show_if
// rule takes the zone's class. `applies` says whether that was decided by the class; with
// the class unknown, or no candidate taking it, the first candidate the map holds is given
// (for its option labels), with kUnknown or kNo. kNotFound when the map has none of them.
Result<MapSetting> zone_alias_setting(const PanelMap &map, ZoneAlias alias, unsigned zone, uint8_t zone_class,
                                      Applies *applies);
Result<MapSetting> zone_alias_setting(const PanelMap &map, ZoneAlias alias, unsigned zone, const PanelState &state,
                                      Applies *applies);

// A key as the actions and the config entities give it: "zone:<n>:<alias>" or a map key.
// `applies` is set for both forms. The one resolver: the engine and the surface both use it.
Result<MapSetting> cfg_resolve_key(const PanelMap &map, const ZoneClassSource &classes, const char *key,
                                   Applies *applies);
Result<MapSetting> cfg_resolve_key(const PanelMap &map, const PanelState &state, const char *key, Applies *applies);

// The contact input guard. A contact with a wired input has two inputs, its reed switch and
// the wired one (tools/mapgen/facts.py CONTACT_INPUTS); with both off it reports nothing. A
// write that would turn the last one off is refused.
enum class InputGuard : uint8_t {
  kFine = 0,        // not one of a pair, not an off value, or the other input is on
  kNoInput,         // the other input is known to be off: the contact would have no input
  kPartnerUnknown,  // the other input's value has not been read yet
};
// Where a setting's last read value comes from: the engine's known values, or a test table.
struct KnownSource {
  bool (*value_of)(const void *ctx, uint16_t setting_id, uint64_t *value) = nullptr;
  const void *ctx = nullptr;
  bool get(uint16_t setting_id, uint64_t *value) const {
    return value_of != nullptr && value_of(ctx, setting_id, value);
  }
};
// Would writing `value` to `target` leave its contact with no input? A map that lacks the
// other input of the pair is not guarded (it has nothing to compare against).
InputGuard contact_input_guard(const PanelMap &map, const MapSetting &target, uint64_t value, const KnownSource &known);

}  // namespace vcore
