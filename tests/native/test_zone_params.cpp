// Per-device sensor settings (vc_zone_params.h): which zones a named setting applies to, by
// the map's show_if rule on the zone's device class, the "zone:<n>:<alias>" key form, the
// value encode and decode of each named setting, and the config engine's refusals for them
// (not_applicable, not_ready, not_disarmed) before any frame. docs/sensor-settings.md.
#include <cstdio>
#include <cstring>
#include <new>

#include "vc_cfg_engine.h"
#include "vc_zone_params.h"
#include "vt.h"
#include "vt_cfg_rig.h"

using vcore::Applies;
using vcore::MapNamed;
using vcore::MapSetting;
using vcore::PanelMap;
using vcore::PanelState;
using vcore::Result;
using vcore::Status;
using vcore::ZoneAlias;

namespace {

PanelMap pm30_map() { return PanelMap::find(8, 63).value; }

void put_class(PanelState &state, unsigned zone, uint8_t cls) {
  vcore::ZoneState *z = state.zone_rw(zone);
  z->present = true;
  z->device_type = cls;
}

struct Resolved {
  bool ok;
  Applies applies;
  MapNamed named;
  uint8_t number;
};

Resolved resolve(const PanelMap &map, ZoneAlias alias, unsigned zone, uint8_t cls) {
  PanelState state;
  if (cls != 0xFF)
    put_class(state, zone, cls);
  Applies a = Applies::kYes;
  const Result<MapSetting> s = vcore::zone_alias_setting(map, alias, zone, state, &a);
  return Resolved{s.ok(), a, s.ok() ? s.value.named() : MapNamed::kNotNamed, s.ok() ? s.value.number : uint8_t{0}};
}

uint16_t addr_of(const MapSetting &s) {
  const Result<vcore::MapAccess> a = vcore::map_access(s);
  return a.ok() ? a.value.addr : 0;
}

}  // namespace

// The class the firmware decodes (vc_decode.cpp: byte 5 of the 10-byte zone record read at
// 47218) is the byte the map's show_if rules test, EE_ZONE_SUBTYPE, for every zone.
VT_TEST(zone_params_decoded_class_is_the_maps_subtype_byte) {
  const PanelMap map = pm30_map();
  char key[24];
  for (unsigned zone = 1; zone <= 64; zone++) {
    std::snprintf(key, sizeof(key), "EE_ZONE_SUBTYPE+%u", 10 * (zone - 1));
    const Result<MapSetting> s = map.by_key(key);
    VT_CHECK(s.ok() && s.value.record_field() && s.value.number == zone);
    if (s.ok())
      VT_CHECK(addr_of(s.value) == 47218 + 10 * (zone - 1) + 5);
  }
}

// PIR sensitivity (EE_DET_MOTION_PIR_SENSITIVITY) is in the PowerMaster-30 map for device
// classes 8 and 10 only, with options LOW 1, HIGH 3 and One Region 4.
VT_TEST(zone_params_pir_sensitivity) {
  const PanelMap map = pm30_map();
  for (uint8_t cls : {uint8_t{8}, uint8_t{10}}) {
    const Resolved r = resolve(map, ZoneAlias::kPirSensitivity, 4, cls);
    VT_CHECK(r.ok && r.applies == Applies::kYes && r.named == MapNamed::EE_DET_MOTION_PIR_SENSITIVITY && r.number == 4);
  }
  for (uint8_t cls : {uint8_t{1}, uint8_t{4}, uint8_t{42}, uint8_t{51}})
    VT_CHECK(resolve(map, ZoneAlias::kPirSensitivity, 4, cls).applies == Applies::kNo);
  VT_CHECK(resolve(map, ZoneAlias::kPirSensitivity, 4, 0).applies == Applies::kUnknown);
  PanelState state;
  put_class(state, 4, 8);
  Applies ap = Applies::kNo;
  const Result<MapSetting> s = vcore::zone_alias_setting(map, ZoneAlias::kPirSensitivity, 4, state, &ap);
  VT_CHECK(s.ok() && vcore::map_option_count(s.value) == 3 && vcore::map_is_option(s.value, 1) &&
           vcore::map_is_option(s.value, 3) && vcore::map_is_option(s.value, 4) && !vcore::map_is_option(s.value, 2));
  VT_CHECK(!vcore::zone_alias_is_switch(ZoneAlias::kPirSensitivity));
  unsigned zone = 0;
  ZoneAlias alias = ZoneAlias::kReedSwitch;
  VT_CHECK(vcore::parse_zone_key("zone:4:pir_sensitivity", &zone, &alias) && zone == 4 &&
           alias == ZoneAlias::kPirSensitivity);
}

// The PowerMaster-30 map: each alias resolves to the row of the zone's own class.
VT_TEST(zone_params_capability_per_device_class) {
  const PanelMap map = pm30_map();
  VT_CHECK(map.valid());
  // Reed switch: class 42 (contact with aux input) and 52, 53, 54 (shock with contact).
  Resolved r = resolve(map, ZoneAlias::kReedSwitch, 5, 42);
  VT_CHECK(r.ok && r.applies == Applies::kYes && r.named == MapNamed::EE_DET_CONT_REED_SWITCH_N1 && r.number == 5);
  for (uint8_t cls : {uint8_t{52}, uint8_t{53}, uint8_t{54}}) {
    r = resolve(map, ZoneAlias::kReedSwitch, 7, cls);
    VT_CHECK(r.ok && r.applies == Applies::kYes && r.named == MapNamed::EE_DETECTOR_SHOCK_REED_SW);
  }
  // A plain contact (41), a shock+aux without contact (51), a PIR (1) have no reed setting.
  for (uint8_t cls : {uint8_t{41}, uint8_t{51}, uint8_t{1}, uint8_t{5}}) {
    r = resolve(map, ZoneAlias::kReedSwitch, 5, cls);
    VT_CHECK(r.ok && r.applies == Applies::kNo);
  }
  // Class 0 (not read yet) and a zone the state does not have: not known.
  VT_CHECK(resolve(map, ZoneAlias::kReedSwitch, 5, 0).applies == Applies::kUnknown);
  VT_CHECK(resolve(map, ZoneAlias::kReedSwitch, 5, 0xFF).applies == Applies::kUnknown);
  // Shock settings: 51 to 54. The aux input of a shock device: 51 and 53 only.
  for (uint8_t cls : {uint8_t{51}, uint8_t{52}, uint8_t{53}, uint8_t{54}}) {
    VT_CHECK(resolve(map, ZoneAlias::kShockSensitivity, 3, cls).applies == Applies::kYes);
    VT_CHECK(resolve(map, ZoneAlias::kShockAccumulated, 3, cls).applies == Applies::kYes);
    VT_CHECK(resolve(map, ZoneAlias::kAlarmLed, 3, cls).named == MapNamed::EE_DETECTOR_SHOCK_ALARM_LED);
  }
  VT_CHECK(resolve(map, ZoneAlias::kShockAuxInput, 3, 51).applies == Applies::kYes);
  VT_CHECK(resolve(map, ZoneAlias::kShockAuxInput, 3, 52).applies == Applies::kNo);
  VT_CHECK(resolve(map, ZoneAlias::kShockSensitivity, 3, 42).applies == Applies::kNo);
  // Contact aux input: 42 only. Alarm LED of contacts: 41 and 42. Of PIRs: 1, 3, 4, 6, 7, 8, 10.
  VT_CHECK(resolve(map, ZoneAlias::kAuxInput, 9, 42).applies == Applies::kYes);
  VT_CHECK(resolve(map, ZoneAlias::kAuxInput, 9, 41).applies == Applies::kNo);
  VT_CHECK(resolve(map, ZoneAlias::kAlarmLed, 9, 41).named == MapNamed::EE_DETECTOR_CONTACT_ALARM_LED);
  VT_CHECK(resolve(map, ZoneAlias::kAlarmLed, 9, 1).named == MapNamed::EE_DETECTOR_MOTION_ALARM_LED);
  VT_CHECK(resolve(map, ZoneAlias::kAlarmLed, 9, 45).applies == Applies::kNo);  // vanishing contact
  // Motion sensitivity (the event counter): 1, 4, 6, 7. Not a curtain (3), not glass break (5).
  for (uint8_t cls : {uint8_t{1}, uint8_t{4}, uint8_t{6}, uint8_t{7}})
    VT_CHECK(resolve(map, ZoneAlias::kMotionSensitivity, 2, cls).applies == Applies::kYes);
  VT_CHECK(resolve(map, ZoneAlias::kMotionSensitivity, 2, 3).applies == Applies::kNo);
  // Glass break (class 5) has no setting at all in the map.
  for (size_t a = 0; a < vcore::kZoneAliasCount; a++)
    VT_CHECK(resolve(map, static_cast<ZoneAlias>(a), 4, 5).applies == Applies::kNo);
}

// The rows are one byte per zone: zone n is the first zone's address plus n - 1, for each
// candidate, and every one is a plain byte a session can write.
VT_TEST(zone_params_rows_are_one_byte_per_zone) {
  const PanelMap map = pm30_map();
  for (size_t a = 0; a < vcore::kZoneAliasCount; a++) {
    const Resolved first = resolve(map, static_cast<ZoneAlias>(a), 1, 0);
    VT_CHECK(first.ok);
    for (unsigned zone = 1; zone <= 64; zone++) {
      PanelState state;
      Applies ap = Applies::kYes;
      const Result<MapSetting> s1 = vcore::zone_alias_setting(map, static_cast<ZoneAlias>(a), 1, state, &ap);
      const Result<MapSetting> sn = vcore::zone_alias_setting(map, static_cast<ZoneAlias>(a), zone, state, &ap);
      VT_CHECK(s1.ok() && sn.ok());
      if (!s1.ok() || !sn.ok())
        continue;
      VT_CHECK(addr_of(sn.value) == addr_of(s1.value) + zone - 1);
      VT_CHECK(sn.value.nbytes() == 1 && !sn.value.partial() && !sn.value.record_field() && !vcore::map_is_secret(sn.value));
      VT_CHECK(sn.value.type() == vcore::MapType::kByte);
    }
  }
}

// No class is taken by two candidates of one alias, in either native map, and a select's
// candidates are one row (their labels are set before the class is known).
VT_TEST(zone_params_candidates_never_overlap) {
  for (unsigned m = 0; m < PanelMap::baked(); m++) {
    const PanelMap map = PanelMap::at(m).value;
    for (size_t a = 0; a < vcore::kZoneAliasCount; a++) {
      for (unsigned cls = 1; cls < 256; cls++) {
        PanelState state;
        put_class(state, 6, static_cast<uint8_t>(cls));
        unsigned taken = 0;
        Applies ap = Applies::kNo;
        const Result<MapSetting> s = vcore::zone_alias_setting(map, static_cast<ZoneAlias>(a), 6, state, &ap);
        if (!s.ok())
          continue;
        if (ap == Applies::kYes)
          taken++;
        if (static_cast<ZoneAlias>(a) == ZoneAlias::kReedSwitch) {
          const Result<MapSetting> c = map.by_name(MapNamed::EE_DET_CONT_REED_SWITCH_N1, 6);
          const Result<MapSetting> k = map.by_name(MapNamed::EE_DETECTOR_SHOCK_REED_SW, 6);
          const bool c_yes = c.ok() && vcore::setting_applies(c.value, state) == Applies::kYes;
          const bool k_yes = k.ok() && vcore::setting_applies(k.value, state) == Applies::kYes;
          VT_CHECK(!(c_yes && k_yes));
        }
        if (static_cast<ZoneAlias>(a) == ZoneAlias::kAlarmLed) {
          unsigned yes = 0;
          for (MapNamed n : {MapNamed::EE_DETECTOR_MOTION_ALARM_LED, MapNamed::EE_DETECTOR_CONTACT_ALARM_LED,
                             MapNamed::EE_DETECTOR_SHOCK_ALARM_LED}) {
            const Result<MapSetting> c = map.by_name(n, 6);
            yes += c.ok() && vcore::setting_applies(c.value, state) == Applies::kYes ? 1u : 0u;
          }
          VT_CHECK(yes <= 1);
        }
        VT_CHECK(taken <= 1);
      }
      if (!vcore::zone_alias_is_switch(static_cast<ZoneAlias>(a))) {
        // A select: one candidate row (checked through the alias text table being single).
        PanelState state;
        Applies ap = Applies::kNo;
        const Result<MapSetting> s = vcore::zone_alias_setting(map, static_cast<ZoneAlias>(a), 6, state, &ap);
        VT_CHECK(!s.ok() || vcore::map_option_count(s.value) >= 2);
      }
    }
  }
}

// A map without these rows (the older PowerMaster-10 map of the native builds) answers
// kNotFound, never a stray row.
VT_TEST(zone_params_missing_rows_are_not_found) {
  const Result<PanelMap> old = PanelMap::find(7, 5);
  VT_CHECK(old.ok());
  if (!old.ok())
    return;
  PanelState state;
  put_class(state, 3, 42);
  Applies ap = Applies::kYes;
  VT_CHECK(vcore::zone_alias_setting(old.value, ZoneAlias::kReedSwitch, 3, state, &ap).status == Status::kNotFound);
  VT_CHECK(vcore::zone_alias_setting(old.value, ZoneAlias::kShockSensitivity, 3, state, &ap).status ==
           Status::kNotFound);
  VT_CHECK(vcore::zone_alias_setting(PanelMap{}, ZoneAlias::kReedSwitch, 3, state, &ap).status == Status::kNoMap);
}

VT_TEST(zone_params_key_form) {
  unsigned zone = 0;
  ZoneAlias alias = ZoneAlias::kAlarmLed;
  VT_CHECK(vcore::parse_zone_key("zone:5:reed_switch", &zone, &alias) && zone == 5 && alias == ZoneAlias::kReedSwitch);
  VT_CHECK(vcore::parse_zone_key("zone:64:motion_sensitivity", &zone, &alias) && zone == 64 &&
           alias == ZoneAlias::kMotionSensitivity);
  VT_CHECK(vcore::parse_zone_key("zone:07:shock_sensitivity", &zone, &alias) && zone == 7);
  const char *bad[] = {"zone:0:reed_switch", "zone:65:reed_switch", "zone:5", "zone:5:", "zone::reed_switch",
                       "zone:5:reed", "zone:5:reed_switch ", "zone:123:reed_switch", "Zone:5:reed_switch",
                       "EE_DET_CONT_REED_SWITCH_N1+4", "zone:-1:reed_switch", ""};
  for (const char *key : bad)
    VT_CHECK(!vcore::parse_zone_key(key, &zone, &alias));
  VT_CHECK(!vcore::parse_zone_key(nullptr, &zone, &alias));
  for (size_t a = 0; a < vcore::kZoneAliasCount; a++) {
    ZoneAlias back = ZoneAlias::kCount;
    VT_CHECK(vcore::zone_alias_of(vcore::zone_alias_text(static_cast<ZoneAlias>(a)), &back) &&
             back == static_cast<ZoneAlias>(a));
  }
  // The resolver takes both forms and the raw key gets the same applies answer.
  const PanelMap map = pm30_map();
  PanelState state;
  put_class(state, 5, 41);
  Applies ap = Applies::kYes;
  const Result<MapSetting> raw = vcore::cfg_resolve_key(map, state, "EE_DET_CONT_REED_SWITCH_N1+4", &ap);
  VT_CHECK(raw.ok() && raw.value.number == 5 && ap == Applies::kNo);
  const Result<MapSetting> named = vcore::cfg_resolve_key(map, state, "zone:5:reed_switch", &ap);
  VT_CHECK(named.ok() && named.value.id == raw.value.id && ap == Applies::kNo);
  VT_CHECK(vcore::cfg_resolve_key(map, state, "EE_KP_BEEPS_VOL_LEVEL", &ap).ok() && ap == Applies::kYes);
}

// Each named setting's value goes to one byte and back through the map's own encode and
// decode, for every option the map lists, and a value off the list is refused.
VT_TEST(zone_params_value_round_trip) {
  const PanelMap map = pm30_map();
  for (size_t a = 0; a < vcore::kZoneAliasCount; a++) {
    PanelState state;
    Applies ap = Applies::kNo;
    const Result<MapSetting> s = vcore::zone_alias_setting(map, static_cast<ZoneAlias>(a), 12, state, &ap);
    VT_CHECK(s.ok());
    if (!s.ok())
      continue;
    const unsigned options = vcore::map_option_count(s.value);
    VT_CHECK(options >= 2);
    if (vcore::zone_alias_is_switch(static_cast<ZoneAlias>(a))) {
      VT_CHECK(options == 2 && vcore::map_is_option(s.value, 0) && vcore::map_is_option(s.value, 1));
    }
    for (unsigned i = 0; i < options; i++) {
      const uint16_t value = vcore::map_option_value(s.value, i);
      uint8_t out[4] = {};
      const uint8_t current = 0xA5;
      const vcore::ByteView cur(&current, 1);
      const Result<uint16_t> n =
          vcore::map_encode_setting(s.value, vcore::MapValue::of_int(value), &cur, out, sizeof(out));
      VT_CHECK(n.ok() && n.value == 1 && out[0] == value);
      char text[vcore::kMapTextBytes];
      const Result<vcore::MapDecoded> back = vcore::map_decode_setting(s.value, vcore::ByteView(out, 1), text, sizeof(text));
      VT_CHECK(back.ok() && !back.value.is_text && back.value.number == value);
#if VISONIC_MAP_HAS_TEXT
      // And by the option's label, as Home Assistant's select sends it.
      const Result<uint16_t> by_label = vcore::map_option_by_label(s.value, vcore::map_option_label(s.value, i));
      VT_CHECK(by_label.ok() && by_label.value == value);
#endif
    }
    uint8_t out[4] = {};
    VT_CHECK(vcore::map_encode_setting(s.value, vcore::MapValue::of_int(200), nullptr, out, sizeof(out)).status ==
             Status::kBadValue);
  }
  // Shock sensitivity is 1 to 19; motion sensitivity is HIGH 1 or LOW 2; aux input 0 to 3.
  PanelState state;
  Applies ap = Applies::kNo;
  const Result<MapSetting> shock = vcore::zone_alias_setting(map, ZoneAlias::kShockSensitivity, 1, state, &ap);
  VT_CHECK(shock.ok() && vcore::map_option_count(shock.value) == 19 && !vcore::map_is_option(shock.value, 0) &&
           vcore::map_is_option(shock.value, 19) && !vcore::map_is_option(shock.value, 20));
  const Result<MapSetting> pir = vcore::zone_alias_setting(map, ZoneAlias::kMotionSensitivity, 1, state, &ap);
  VT_CHECK(pir.ok() && vcore::map_option_count(pir.value) == 2 && vcore::map_is_option(pir.value, 1) &&
           vcore::map_is_option(pir.value, 2));
  const Result<MapSetting> aux = vcore::zone_alias_setting(map, ZoneAlias::kAuxInput, 1, state, &ap);
  VT_CHECK(aux.ok() && vcore::map_option_count(aux.value) == 4);
  const Result<MapSetting> saux = vcore::zone_alias_setting(map, ZoneAlias::kShockAuxInput, 1, state, &ap);
  VT_CHECK(saux.ok() && vcore::map_option_count(saux.value) == 5);
}

#if !VCORE_OBSERVER
namespace {

using vcore::CfgCode;
using vt::Asked;
using vt::CfgRig;

CfgCode run_op(CfgRig &rig, const vcore::CfgRequest &request) {
  const vcore::Started s = rig.start(request);
  if (!s.ok())
    return rig.engine->outcome().code;
  VT_CHECK(rig.run_until_done());
  return rig.engine->outcome().code;
}

void rebuild_engine(CfgRig &rig) {
  rig.engine->~CfgEngine();
  rig.engine = new (rig.engine_storage) vcore::CfgEngine(rig.exec, rig.ops, rig.line, rig.state, rig.options);
  rig.engine->attach();
}

uint16_t rig_addr(CfgRig &rig, const char *key) {
  Applies ap = Applies::kNo;
  const Result<MapSetting> s = vcore::cfg_resolve_key(rig.options.map, rig.state, key, &ap);
  return s.ok() ? addr_of(s.value) : 0;
}

}  // namespace

// A write by name to a zone whose device has the setting: one read, one write with its ACK,
// the read-back, each in its own session (no index for device settings), and the known value.
VT_TEST(zone_params_engine_writes_by_name_with_read_back) {
  CfgRig rig;
  put_class(rig.state, 5, 42);
  const uint16_t addr = rig_addr(rig, "zone:5:reed_switch");
  VT_CHECK(addr == rig.panel.addr_of("EE_DET_CONT_REED_SWITCH_N1+4"));
  rig.panel.poke(addr, 1);
  // Turning the reed switch off needs the wired input known to be on (the contact input guard).
  rig.panel.poke(rig_addr(rig, "zone:5:aux_input"), 1);
  VT_CHECK(run_op(rig, vt::cfg_get("zone:5:aux_input")) == CfgCode::kOk);
  VT_CHECK(run_op(rig, vt::cfg_set("zone:5:reed_switch", "0")) == CfgCode::kOk);
  VT_CHECK(rig.panel.mem[addr] == 0);
  const vcore::CfgOutcome &out = rig.engine->outcome();
  VT_CHECK(out.verified && out.changed && !out.by_index && out.old_value == 1 && out.new_value == 0);
  VT_CHECK(rig.panel.count(Asked::kWrite) == 1);
  uint64_t v = 9;
  VT_CHECK(rig.engine->known_value(out.setting_id, &v) && v == 0);
  // Shock sensitivity by name on a shock+contact device, by the option's number.
  put_class(rig.state, 7, 52);
  VT_CHECK(run_op(rig, vt::cfg_set("zone:7:shock_sensitivity", "12")) == CfgCode::kOk);
  VT_CHECK(rig.panel.mem[rig_addr(rig, "zone:7:shock_sensitivity")] == 12);
  // And a read by name.
  VT_CHECK(run_op(rig, vt::cfg_get("zone:7:shock_sensitivity")) == CfgCode::kOk);
  VT_CHECK(rig.engine->outcome().value.number == 12);
}

// The contact input guard: a contact with an aux input (class 42) keeps at least one input.
// Reed switch off with the wired input disabled, or the wired input disabled with the reed
// switch off, is no_input; with the other input not read yet it is not_ready. Nothing leaves.
VT_TEST(zone_params_engine_contact_keeps_an_input) {
  CfgRig rig;
  put_class(rig.state, 5, 42);
  const uint16_t reed = rig_addr(rig, "zone:5:reed_switch");
  const uint16_t aux = rig_addr(rig, "zone:5:aux_input");
  VT_CHECK(reed != 0 && aux != 0 && reed != aux);
  rig.panel.poke(reed, 1);
  rig.panel.poke(aux, 0);
  // The other input not known yet: an off write waits for it; an on write needs nothing.
  size_t before = rig.sent_count;
  VT_CHECK(run_op(rig, vt::cfg_set("zone:5:reed_switch", "0")) == CfgCode::kNotReady);
  VT_CHECK(run_op(rig, vt::cfg_set("EE_DET_CONT_REED_SWITCH_N1+4", "0")) == CfgCode::kNotReady);  // by map key too
  VT_CHECK(rig.sent_count == before);
  // Wired input read as Disabled: the reed switch may not go off, by name or by map key.
  VT_CHECK(run_op(rig, vt::cfg_get("zone:5:aux_input")) == CfgCode::kOk);
  before = rig.sent_count;
  VT_CHECK(run_op(rig, vt::cfg_set("zone:5:reed_switch", "0")) == CfgCode::kNoInput);
#if VISONIC_MAP_HAS_TEXT
  VT_CHECK(run_op(rig, vt::cfg_set("zone:5:reed_switch", "Disable")) == CfgCode::kNoInput);  // by label
#endif
  VT_CHECK(run_op(rig, vt::cfg_set("EE_DET_CONT_REED_SWITCH_N1+4", "0")) == CfgCode::kNoInput);
  VT_CHECK(rig.sent_count == before);
  VT_CHECK(rig.panel.mem[reed] == 1 && rig.panel.count(Asked::kWrite) == 0);
  // Wired input on: now the reed switch may go off; then the wired input may not be disabled.
  VT_CHECK(run_op(rig, vt::cfg_set("zone:5:aux_input", "2")) == CfgCode::kOk);
  VT_CHECK(run_op(rig, vt::cfg_set("zone:5:reed_switch", "0")) == CfgCode::kOk);
  VT_CHECK(rig.panel.mem[reed] == 0);
  before = rig.sent_count;
  VT_CHECK(run_op(rig, vt::cfg_set("zone:5:aux_input", "0")) == CfgCode::kNoInput);
  VT_CHECK(rig.sent_count == before && rig.panel.mem[aux] == 2);
  // Other values of the wired input, and the reed switch back on, are fine.
  VT_CHECK(run_op(rig, vt::cfg_set("zone:5:aux_input", "3")) == CfgCode::kOk);
  VT_CHECK(run_op(rig, vt::cfg_set("zone:5:reed_switch", "1")) == CfgCode::kOk);
  VT_CHECK(run_op(rig, vt::cfg_set("zone:5:aux_input", "0")) == CfgCode::kOk);
  VT_CHECK(rig.panel.mem[aux] == 0 && rig.panel.mem[reed] == 1);
  // A shock+contact device keeps its shock sensor: its reed switch is not guarded (a fresh
  // rig: the writes above spent the hour's login budget).
  CfgRig shock;
  put_class(shock.state, 7, 52);
  VT_CHECK(run_op(shock, vt::cfg_set("zone:7:reed_switch", "0")) == CfgCode::kOk);
  VT_CHECK(std::strcmp(vcore::cfg_code_text(CfgCode::kNoInput), "no_input") == 0);
}

// The guard itself, on a table of known values.
VT_TEST(zone_params_contact_input_guard_pure) {
  const PanelMap map = pm30_map();
  const Result<MapSetting> reed = map.by_key("EE_DET_CONT_REED_SWITCH_N1+2");
  const Result<MapSetting> aux = map.by_name(MapNamed::EE_DETECTOR_CONTACT_INPUT_1, 3);
  const Result<MapSetting> led = map.by_name(MapNamed::EE_DETECTOR_CONTACT_ALARM_LED, 3);
  VT_CHECK(reed.ok() && aux.ok() && led.ok() && reed.value.number == 3);
  struct Table {
    uint16_t id;
    uint64_t value;
    bool have;
  } table{aux.value.id, 0, false};
  vcore::KnownSource known;
  known.ctx = &table;
  known.value_of = [](const void *ctx, uint16_t id, uint64_t *v) {
    const auto *t = static_cast<const Table *>(ctx);
    if (!t->have || t->id != id)
      return false;
    *v = t->value;
    return true;
  };
  using vcore::InputGuard;
  VT_CHECK(vcore::contact_input_guard(map, reed.value, 0, known) == InputGuard::kPartnerUnknown);
  VT_CHECK(vcore::contact_input_guard(map, reed.value, 1, known) == InputGuard::kFine);
  table.have = true;
  VT_CHECK(vcore::contact_input_guard(map, reed.value, 0, known) == InputGuard::kNoInput);
  table.value = 1;
  VT_CHECK(vcore::contact_input_guard(map, reed.value, 0, known) == InputGuard::kFine);
  table = Table{reed.value.id, 0, true};
  VT_CHECK(vcore::contact_input_guard(map, aux.value, 0, known) == InputGuard::kNoInput);
  VT_CHECK(vcore::contact_input_guard(map, aux.value, 1, known) == InputGuard::kFine);
  VT_CHECK(vcore::contact_input_guard(map, led.value, 0, known) == InputGuard::kFine);  // not an input
  VT_CHECK(vcore::contact_input_guard(PanelMap{}, reed.value, 0, known) == InputGuard::kFine);
}

// The refusals, each before any frame leaves.
VT_TEST(zone_params_engine_refusals_send_nothing) {
  CfgRig rig;
  put_class(rig.state, 5, 41);  // a plain contact: no reed setting
  put_class(rig.state, 6, 0);   // class not read yet
  const size_t before = rig.sent_count;
  VT_CHECK(run_op(rig, vt::cfg_set("zone:5:reed_switch", "0")) == CfgCode::kNotApplicable);
  VT_CHECK(run_op(rig, vt::cfg_set("EE_DET_CONT_REED_SWITCH_N1+4", "0")) == CfgCode::kNotApplicable);
  VT_CHECK(run_op(rig, vt::cfg_get("zone:5:reed_switch")) == CfgCode::kNotApplicable);
  VT_CHECK(run_op(rig, vt::cfg_set("zone:6:reed_switch", "0")) == CfgCode::kNotReady);
  VT_CHECK(run_op(rig, vt::cfg_get("zone:6:reed_switch")) == CfgCode::kNotReady);
  VT_CHECK(run_op(rig, vt::cfg_set("zone:9:shock_sensitivity", "3")) == CfgCode::kNotReady);  // no such zone
  VT_CHECK(run_op(rig, vt::cfg_set("zone:65:reed_switch", "0")) == CfgCode::kUnknownKey);
  VT_CHECK(run_op(rig, vt::cfg_set("zone:5:glass_break", "1")) == CfgCode::kUnknownKey);
  put_class(rig.state, 7, 51);
  VT_CHECK(run_op(rig, vt::cfg_set("zone:7:shock_sensitivity", "20")) == CfgCode::kInvalid);  // 1 to 19
  VT_CHECK(rig.sent_count == before);
  VT_CHECK(rig.engine->stats().refused_early >= 8);
  VT_CHECK(std::strcmp(vcore::cfg_code_text(CfgCode::kNotApplicable), "not_applicable") == 0);
}

// S3: a write by name while armed is refused, with no login and no write.
VT_TEST(zone_params_engine_refused_while_armed) {
  CfgRig rig;
  put_class(rig.state, 5, 42);
  VT_CHECK(run_op(rig, vt::cfg_get("EE_KP_BEEPS_VOL_LEVEL")) == CfgCode::kOk);  // identified while disarmed
  rig.raw_status = 0x04;
  rig.decode(0x04);
  rig.panel.armed = true;
  const size_t before = rig.sent_count;
  VT_CHECK(run_op(rig, vt::cfg_set("zone:5:reed_switch", "1")) == CfgCode::kNotDisarmed);
  VT_CHECK(run_op(rig, vt::cfg_set("zone:5:aux_input", "2")) == CfgCode::kNotDisarmed);
  VT_CHECK(rig.sent_count == before && rig.panel.count(Asked::kLogin) == 0);
}

// The entities scope reads the zone entities that apply, and skips the ones that do not,
// or whose class is not known.
VT_TEST(zone_params_entities_scope_reads_only_what_applies) {
  CfgRig rig;
  put_class(rig.state, 5, 42);
  put_class(rig.state, 6, 41);
  put_class(rig.state, 7, 52);
  static const char *const kKeys[] = {"zone:5:reed_switch", "zone:6:reed_switch", "zone:7:shock_sensitivity",
                                      "zone:8:alarm_led"};
  rig.options.entity_keys = kKeys;
  rig.options.entity_count = 4;
  rebuild_engine(rig);
  rig.panel.poke(rig_addr(rig, "zone:5:reed_switch"), 1);
  rig.panel.poke(rig_addr(rig, "zone:7:shock_sensitivity"), 9);
  VT_CHECK(run_op(rig, vt::cfg_refresh("entities")) == CfgCode::kOk);
  Applies ap = Applies::kNo;
  uint64_t v = 0;
  const Result<MapSetting> reed5 = vcore::cfg_resolve_key(rig.options.map, rig.state, "zone:5:reed_switch", &ap);
  VT_CHECK(rig.engine->known_value(reed5.value.id, &v) && v == 1);
  const Result<MapSetting> shock7 = vcore::cfg_resolve_key(rig.options.map, rig.state, "zone:7:shock_sensitivity", &ap);
  VT_CHECK(rig.engine->known_value(shock7.value.id, &v) && v == 9);
  const Result<MapSetting> reed6 = vcore::cfg_resolve_key(rig.options.map, rig.state, "zone:6:reed_switch", &ap);
  VT_CHECK(!rig.engine->known_value(reed6.value.id, &v));
  // Two tables (reed, shock sensitivity) far apart: two session reads, nothing for zone 6 or 8.
  VT_CHECK(rig.panel.count(Asked::kLogin) == 2 && rig.panel.count(Asked::kRead) == 2);
}

// A zone refresh reads only the rows the zone's device has.
VT_TEST(zone_params_zone_refresh_skips_rows_that_do_not_apply) {
  CfgRig all;
  VT_CHECK(run_op(all, vt::cfg_refresh("zone:5")) == CfgCode::kOk);
  const size_t logins_unknown = all.panel.count(Asked::kLogin);
  CfgRig rig;
  put_class(rig.state, 5, 42);
  VT_CHECK(run_op(rig, vt::cfg_refresh("zone:5")) == CfgCode::kOk);
  VT_CHECK(rig.panel.count(Asked::kLogin) < logins_unknown);
  Applies ap = Applies::kNo;
  uint64_t v = 0;
  const Result<MapSetting> reed = vcore::cfg_resolve_key(rig.options.map, rig.state, "zone:5:reed_switch", &ap);
  const Result<MapSetting> shock = vcore::cfg_resolve_key(rig.options.map, rig.state, "zone:5:shock_sensitivity", &ap);
  VT_CHECK(!rig.engine->known_value(shock.value.id, &v));
  (void) reed;
}
#endif
