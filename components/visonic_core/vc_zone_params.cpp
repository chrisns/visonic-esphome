// Per-device sensor settings by name, and the show_if check against the decoded zone class.
// The rule is the reference's SettingsMap.applies (settings_map.py), on ZoneState::device_type.
#include "vc_zone_params.h"

#include <cstring>

namespace vcore {

namespace {

using visonic_map::kZoneAliases;

const visonic_map::ZoneAliasRow &row_of(ZoneAlias alias) {
  const auto n = static_cast<size_t>(alias);
  return kZoneAliases[n < kZoneAliasCount ? n : 0];
}

}  // namespace

const char *zone_alias_text(ZoneAlias alias) {
  return static_cast<size_t>(alias) < kZoneAliasCount ? row_of(alias).text : "";
}

bool zone_alias_is_switch(ZoneAlias alias) { return row_of(alias).is_switch; }

bool zone_alias_of(const char *text, ZoneAlias *out) {
  if (text == nullptr)
    return false;
  for (size_t n = 0; n < kZoneAliasCount; n++) {
    if (std::strcmp(text, kZoneAliases[n].text) == 0) {
      *out = static_cast<ZoneAlias>(n);
      return true;
    }
  }
  return false;
}

bool parse_zone_key(const char *key, unsigned *zone, ZoneAlias *alias) {
  if (key == nullptr || std::strncmp(key, "zone:", 5) != 0)
    return false;
  const char *p = key + 5;
  unsigned n = 0;
  int digits = 0;
  while (*p >= '0' && *p <= '9') {
    n = n * 10u + static_cast<unsigned>(*p - '0');
    if (++digits > 2)
      return false;
    p++;
  }
  if (digits == 0 || n < 1 || n > 64 || *p != ':')
    return false;
  ZoneAlias found = ZoneAlias::kReedSwitch;
  if (!zone_alias_of(p + 1, &found))
    return false;
  *zone = n;
  *alias = found;
  return true;
}

namespace {
uint8_t state_class(const void *ctx, unsigned zone) {
  const ZoneState *z = static_cast<const PanelState *>(ctx)->zone(zone);
  return z != nullptr ? z->device_type : uint8_t{0};
}
}  // namespace

ZoneClassSource zone_classes_of(const PanelState &state) { return ZoneClassSource{&state_class, &state}; }

Applies setting_applies(const MapSetting &s, uint8_t zone_class) {
  if (!s.valid() || s.kind() != MapKind::kZone || s.number == 0)
    return Applies::kYes;
  const unsigned count = map_condition_count(s);
  bool class_rule = false;
  for (unsigned n = 0; n < count; n++) {
    uint16_t want = 0;
    const Result<MapSetting> c = map_condition(s, n, &want);
    // A rule on the zone's own device record names its class (EE_ZONE_SUBTYPE: the only
    // record field a zone row's show_if names in the maps). Any other rule (a partition
    // setting) is not decided here, as before.
    if (!c.ok() || !c.value.record_field() || c.value.kind() != MapKind::kZone || c.value.number != s.number)
      continue;
    class_rule = true;
    if (zone_class != 0 && want == zone_class)
      return Applies::kYes;
  }
  if (!class_rule)
    return Applies::kYes;
  return zone_class != 0 ? Applies::kNo : Applies::kUnknown;
}

Applies setting_applies(const MapSetting &s, const PanelState &state) {
  return setting_applies(s, s.valid() ? zone_classes_of(state).of(s.number) : uint8_t{0});
}

Result<MapSetting> zone_alias_setting(const PanelMap &map, ZoneAlias alias, unsigned zone, uint8_t zone_class,
                                      Applies *applies) {
  *applies = Applies::kUnknown;
  if (!map.valid())
    return Status::kNoMap;
  if (static_cast<size_t>(alias) >= kZoneAliasCount || zone < 1 || zone > 64)
    return Status::kNotFound;
  Result<MapSetting> first = Status::kNotFound;
  Applies first_applies = Applies::kUnknown;
  for (MapNamed named : row_of(alias).named) {
    if (named == MapNamed::kNotNamed)
      break;
    const Result<MapSetting> s = map.by_name(named, zone);
    if (!s.ok())
      continue;
    const Applies a = setting_applies(s.value, zone_class);
    if (a == Applies::kYes) {
      *applies = a;
      return s;
    }
    if (!first.ok()) {
      first = s;
      first_applies = a;
    }
  }
  *applies = first_applies;
  return first;
}

Result<MapSetting> zone_alias_setting(const PanelMap &map, ZoneAlias alias, unsigned zone, const PanelState &state,
                                      Applies *applies) {
  return zone_alias_setting(map, alias, zone, zone_classes_of(state).of(zone), applies);
}

Result<MapSetting> cfg_resolve_key(const PanelMap &map, const ZoneClassSource &classes, const char *key,
                                   Applies *applies) {
  *applies = Applies::kUnknown;
  unsigned zone = 0;
  ZoneAlias alias = ZoneAlias::kReedSwitch;
  if (parse_zone_key(key, &zone, &alias))
    return zone_alias_setting(map, alias, zone, classes.of(zone), applies);
  if (!map.valid())
    return Status::kNoMap;
  const Result<MapSetting> s = map.by_key(key);
  if (s.ok())
    *applies = setting_applies(s.value, classes.of(s.value.number));
  return s;
}

Result<MapSetting> cfg_resolve_key(const PanelMap &map, const PanelState &state, const char *key, Applies *applies) {
  return cfg_resolve_key(map, zone_classes_of(state), key, applies);
}

InputGuard contact_input_guard(const PanelMap &map, const MapSetting &target, uint64_t value, const KnownSource &known) {
  if (!map.valid() || !target.valid() || value != visonic_map::kContactInputOff)
    return InputGuard::kFine;
  const MapNamed named = target.named();
  for (uint32_t n = 0; n < visonic_map::kContactInputsCount; n++) {
    const visonic_map::ContactInputs &pair = visonic_map::kContactInputs[n];
    MapNamed other = MapNamed::kNotNamed;
    if (named == pair.a)
      other = pair.b;
    else if (named == pair.b)
      other = pair.a;
    else
      continue;
    const Result<MapSetting> partner = map.by_name(other, target.number);
    if (!partner.ok())
      return InputGuard::kFine;
    uint64_t now = 0;
    if (!known.get(partner.value.id, &now))
      return InputGuard::kPartnerUnknown;
    return now == visonic_map::kContactInputOff ? InputGuard::kNoInput : InputGuard::kFine;
  }
  return InputGuard::kFine;
}

}  // namespace vcore
