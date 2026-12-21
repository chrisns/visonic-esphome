// The panel settings table (vc_map): lookups, the gate, values, and what happens for a
// panel that is not baked in.
//
// The native builds bake in two maps (the Makefile's NATIVE_MAPS): the PowerMaster-30 map
// (type 8, revision 63) and one of the seven maps that do not list the download code
// (type 7, revision 5).
//
// Three kinds of test:
//   * built in: a handful of facts and every rule of the module. These also run bare-metal;
//   * the `smap` vector families of tests/vectors (and two neighbours that ask the same
//     table: the B0 index list and the routes);
//   * every row: tests/native/build/gen/map_expect.jsonl, written at test time by
//     tools/mapgen/expect.py from the reference integration, asks about every setting of
//     both maps. The table and the lookup must answer as the reference does.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <type_traits>
#include <initializer_list>

#if !defined(VT_BAREMETAL)
#include <new>
#endif

#include "vc_map.h"
#include "vt.h"
#include "vt_jsonl.h"
#include "vt_vectors.h"

using namespace vcore;
namespace vm = visonic_map;

// The gate's constants are compile-time values. They need no table and no map.
static_assert(map_gate_address(0x20E, 1) && map_gate_address(0x20F, 1) && map_gate_address(0x20E, 2));
static_assert(map_gate_address(0x20D, 2) && map_gate_address(0x20F, 9) && map_gate_address(0, 0xFFFF));
static_assert(map_gate_address(0x20E, 0), "a length of nothing still asks about one byte");
static_assert(!map_gate_address(0x20D, 1) && !map_gate_address(0x210, 1) && !map_gate_address(0x20C, 2));
// Review finding 6: these two lines used to say the opposite. A span or an index past 16
// bits "was not the download code", so the same memory asked for another way got through.
static_assert(map_gate_address(0xFFFFFFFFu, 0xFFFFFFFFu), "a span that does not fit panel memory is refused");
static_assert(map_gate_address(0x10000 + 0x20E, 2) && map_gate_address(0xFFF0, 0x220) && map_gate_address(0x10000, 1));
static_assert(map_gate_address(0xFFFF, 2) && !map_gate_address(0xFFFF, 1) && !map_gate_address(0xFFF0, 0x10));
static_assert(map_gate_index(0x08) && map_gate_index(0x0F) && map_gate_index(0x55) && map_gate_index(0x13D));
static_assert(!map_gate_index(0) && !map_gate_index(0x10) && !map_gate_index(0x24) && !map_gate_index(0xFFFF));

// A SecretPass cannot be made by hand, and a setting cannot be made from parts.
static_assert(!std::is_default_constructible_v<SecretPass>);
static_assert(std::is_trivially_copyable_v<MapSetting>, "a MapSetting travels in a Result");
static_assert(vm::kGateIndexesCount == 16 && vm::kGateRangesCount == 1 && vm::kDownloadCodeAddr == 0x20E);

namespace {

// A pass, as a check of the table may hold one. Every test that reaches a secret shows it.
const SecretPass kPass = SecretGate::grant(SecretGate::Reason::kTableCheck);
// Where a setting is. There is one way to learn that: map_access, through the gate.
MapAccess where(const MapSetting &s) { return map_access(s, kPass).value; }
uint16_t addr_of(const MapSetting &s) { return where(s).addr; }
[[maybe_unused]] MapTrust trust_of(bool trust) { return trust ? MapTrust::kAlsoUnproven : MapTrust::kProvenOnly; }


const char *const kTypeNames[] = {"BYTE", "BITS", "BYTES", "RFID", "CODE", "CODE_HEX",
                                  "ACCOUNT", "PIN", "PHONE", "STRING", "TIME", "IP_STRING"};
const char *const kKindNames[] = {"", "zone", "keyfob", "keypad", "siren", "pendant", "user", "pgm", "x10"};
static_assert(sizeof(kTypeNames) / sizeof(kTypeNames[0]) == vm::kTypeCount);
static_assert(sizeof(kKindNames) / sizeof(kKindNames[0]) == vm::kKindCount);

#if !defined(VT_BAREMETAL)
// A type by its name. A name the table format does not know gives a value outside the
// enum, which is how an unknown type reaches decode and encode.
MapType type_from(const char *name) {
  for (unsigned n = 0; n < vm::kTypeCount; n++) {
    if (std::strcmp(kTypeNames[n], name) == 0)
      return static_cast<MapType>(n);
  }
  return static_cast<MapType>(0xFF);
}

MapKind kind_from(const char *name) {
  for (unsigned n = 0; n < vm::kKindCount; n++) {
    if (std::strcmp(kKindNames[n], name) == 0)
      return static_cast<MapKind>(n);
  }
  return static_cast<MapKind>(0xFF);
}
#endif

PanelMap pm30() { return PanelMap::find(8, 63).value; }
// A map with no setting at the download code address.
PanelMap unlisted() { return PanelMap::find(7, 5).value; }

MapSetting key(const PanelMap &map, const char *text) {
  const Result<MapSetting> found = map.by_key(text);
  VT_CHECK(found.ok());
  return found.value;
}

bool key_is(const MapSetting &s, const char *expected) {
  char text[kMapNameBytes];
  return map_key_text(s, text, sizeof(text)) == std::strlen(expected) && std::strcmp(text, expected) == 0;
}

}  // namespace

// ---------------------------------------------------------------------------- built in

VT_TEST(map_tables_hold_the_maps_of_this_build) {
  VT_CHECK(PanelMap::baked() == 2);
  const Result<PanelMap> first = PanelMap::at(0);
  VT_CHECK(first.ok() && first.value.valid() && first.value.panel_type() == 8 && first.value.revision() == 63);
  VT_CHECK(first.value.size() == 4200);
  const Result<PanelMap> second = PanelMap::find(7, 5);
  VT_CHECK(second.ok() && second.value.size() == 754 && second.value.panel_type() == 7);
  char name[24];
  VT_CHECK(map_name_text(8, 63, name, sizeof(name)) == 9 && std::strcmp(name, "pmax_8_63") == 0);
  char tiny[6];
  VT_CHECK(map_name_text(13, 171, tiny, sizeof(tiny)) == 11 && std::strcmp(tiny, "pmax_") == 0);
  VT_CHECK(vm::kTableBytes > (VISONIC_MAP_HAS_TEXT ? 30000u : 15000u) && vm::kTableId != 0);
}

VT_TEST(a_panel_that_is_not_baked_in_gets_no_map_and_never_a_crash) {
  // The next PowerMaster-30 revision, a sister panel, nonsense, and numbers past a byte
  // that would match if they were cut down to one.
  const unsigned asked[][2] = {{8, 67}, {10, 67}, {0, 0}, {255, 255}, {8 + 256, 63}, {8, 63 + 256}, {63, 8}, {7, 63}};
  for (const auto &panel : asked) {
    const Result<PanelMap> found = PanelMap::find(panel[0], panel[1]);
    VT_CHECK(!found.ok() && found.status == Status::kNoMap);
    VT_CHECK(std::strcmp(status_name(found.status), "no-map") == 0);
    // The value of a failed Result is a map that knows nothing and lets nothing out.
    const PanelMap none = found.value;
    VT_CHECK(!none.valid() && none.size() == 0 && none.panel_type() == 0 && none.revision() == 0);
    VT_CHECK(none.by_id(0).status == Status::kNoMap && none.by_key("EE_BELL_TIME").status == Status::kNoMap);
    VT_CHECK(none.by_key(nullptr).status == Status::kNoMap);
    VT_CHECK(none.by_name(MapNamed::EE_BELL_TIME, 0).status == Status::kNoMap);
    uint16_t cursor = 0;
    MapSetting page[4];
    VT_CHECK(none.page(&cursor, MapPageFilter{}, page, 4) == 0 && cursor == 0);
    VT_CHECK(none.next_of_device(MapKind::kZone, 1, &cursor).status == Status::kNoMap);
    VT_CHECK(none.rf_class(MapKind::kZone, 1) == nullptr && none.rf_class_for_prefix(MapKind::kZone, 104) == nullptr);
    // With no map every address is refused: nothing is known about this panel's memory.
    VT_CHECK(none.is_secret_address(0, 1) && none.is_secret_address(0x900, 1) && none.is_secret_address(0x20E, 2));
    VT_CHECK(!none.is_sensitive(0x20E, 2));  // "is it in the map's ranges" has no map to ask
  }
  VT_CHECK(PanelMap::at(2).status == Status::kNoMap && PanelMap::at(0xFFFFFFFFu).status == Status::kNoMap);
  // The name to put in the YAML is still to be had.
  char name[24];
  VT_CHECK(map_name_text(8, 67, name, sizeof(name)) == 9 && std::strcmp(name, "pmax_8_67") == 0);
}

VT_TEST(map_finds_a_setting_by_key_id_and_name) {
  const PanelMap map = pm30();
  const MapSetting bell = key(map, "EE_BELL_TIME");
  VT_CHECK(bell.id == 2821 && addr_of(bell) == 0x104 && bell.type() == MapType::kByte && bell.bits() == 8);
  VT_CHECK(bell.kind() == MapKind::kNone && bell.number == 0 && bell.nbytes() == 1 && !bell.partial());
  VT_CHECK(bell.show() && !bell.flagged_sensitive() && !bell.record_field() && bell.writable_type());
  VT_CHECK(bell.named() == MapNamed::EE_BELL_TIME && where(bell).end() == 0x105 && where(bell).rf_class_addr == 0);
  VT_CHECK(map_option_count(bell) > 2 && map_option_value(bell, 0) == 1 && map_option_value(bell, 1) == 3);
  VT_CHECK(map_is_option(bell, 3) && !map_is_option(bell, 2) && map_option_value(bell, 999) == 0);
  int32_t low = 0, high = 0;
  VT_CHECK(!map_range_of(bell, &low, &high));

  const MapSetting zone13 = key(map, "EE_ZONE_TYPE+12");
  VT_CHECK(zone13.id == 538 && addr_of(zone13) == 0x90C && zone13.kind() == MapKind::kZone && zone13.number == 13);
  VT_CHECK(zone13.named() == MapNamed::EE_ZONE_TYPE && key_is(zone13, "EE_ZONE_TYPE+12"));
  char base[kMapNameBytes];
  VT_CHECK(map_base_text(zone13, base, sizeof(base)) == 12 && std::strcmp(base, "EE_ZONE_TYPE") == 0);
  char tiny[4];
  VT_CHECK(map_key_text(zone13, tiny, sizeof(tiny)) == 15 && std::strcmp(tiny, "EE_") == 0);  // cut, and it says how long
  VT_CHECK(map_key_text(zone13, nullptr, 0) == 15);

  // The same setting three ways.
  const Result<MapSetting> by_id = map.by_id(538);
  const Result<MapSetting> by_name = map.by_name(MapNamed::EE_ZONE_TYPE, 13);
  VT_CHECK(by_id.ok() && addr_of(by_id.value) == 0x90C && by_name.ok() && by_name.value.id == 538);
  VT_CHECK(map.by_name(MapNamed::EE_ZONE_TYPE, 0).status == Status::kNotFound);   // a zone setting has no panel form
  VT_CHECK(map.by_name(MapNamed::EE_ZONE_TYPE, 65).status == Status::kNotFound);  // no zone 65
  VT_CHECK(map.by_name(MapNamed::EE_BELL_TIME, 0).value.id == 2821);
  VT_CHECK(map.by_name(MapNamed::EE_BELL_TIME, 3).status == Status::kNotFound);
  VT_CHECK(map.by_name(MapNamed::kNotNamed, 0).status == Status::kNotFound);
  VT_CHECK(map.by_id(4199).ok() && map.by_id(4200).status == Status::kNotFound);
  VT_CHECK(map.by_id(0x10000 + 538).status == Status::kNotFound);  // not cut down to 16 bits

  // Keys as people type them. Stray whitespace is forgiven, anything else is not.
  VT_CHECK(key(map, "EE_DET_TEMP_FREEZER 49").id == 2196 && key(map, "EE_DET_TEMP_FREEZER49").id == 2196);
  VT_CHECK(key(map, " EE_ZONE_TYPE+12 ").id == 538 && key(map, "EE_ZONE_ TYPE+1 2").id == 538);
  const char *const missing[] = {"", " ", "EE_ZONE_TYPE", "EE_ZONE_TYPE+", "EE_ZONE_TYPE+64", "EE_ZONE_TYPE+012",
                                 "EE_ZONE_TYPE+-1", "EE_ZONE_TYPE+1212", "ee_zone_type+12", "EE_ZONE_TYPE+12x",
                                 "NO_SUCH_KEY", "EE_ZONE_SUBTYPE+125", "EE_ZONE_TYPE+99999999999"};
  for (const char *text : missing) {
    vt::g_where = text;
    VT_CHECK(map.by_key(text).status == Status::kNotFound);
  }
  vt::g_where = "";
  VT_CHECK(map.by_key(nullptr).status == Status::kNotFound);
  // A step of ten: zone 13's device record sits at key number 120.
  VT_CHECK(key(map, "EE_ZONE_SUBTYPE+120").number == 13 && key(map, "EE_ZONE_SUBTYPE+120").record_field());
  // A key the map lists twice finds the first one.
  const MapSetting twice = key(map, "EE_BS8243_ABORT_TIME");
  const Result<MapSetting> later = map.by_id(twice.id + 1u);
  VT_CHECK(later.ok() && key_is(twice, "EE_BS8243_ABORT_TIME"));

  // Conditions: zone 5's chime applies for some device classes of that same zone.
  const MapSetting chime = key(map, "EE_ZONE_CHIME+4");
  VT_CHECK(map_condition_count(chime) == 11 && map_condition_count(bell) == 0);
  uint16_t value = 0;
  const Result<MapSetting> asked = map_condition(chime, 0, &value);
  VT_CHECK(asked.ok() && value == 41 && key_is(asked.value, "EE_ZONE_SUBTYPE+40") && asked.value.number == 5);
  VT_CHECK(map_condition(chime, 11, &value).status == Status::kNotFound && value == 0);

#if VISONIC_MAP_HAS_TEXT
  VT_CHECK(std::strcmp(map_label(bell), "Siren Time") == 0 && std::strcmp(map_option_label(bell, 0), "1 minute") == 0);
  VT_CHECK(map_option_label(bell, 999)[0] == '\0');
  char path[kMapNameBytes];
  const char expected[] = {'Z', 'O', 'N', 'E', 'S', ' ', 'D', 'E', 'F', 'I', 'N', 'I', 'T', 'I', 'O', 'N', vm::kMarkPathPart,
                           'Z', 'o', 'n', 'e', ' ', 'N', 'o', '.', ' ', '1', '3', '\0'};
  VT_CHECK(map_path_text(zone13, path, sizeof(path)) == sizeof(expected) - 1 && std::strcmp(path, expected) == 0);
  // A label with a character outside ASCII comes out as UTF-8 on every compiler.
  const MapSetting freezer = key(map, "EE_DET_TEMP_FREEZER 49");
  VT_CHECK(std::strcmp(map_label(freezer), "freezer   -10\xc2\xb0" "c") == 0);
  const vm::RfClass *contact = map.rf_class_for_prefix(MapKind::kZone, 104);
  VT_CHECK(contact != nullptr && map_rf_class_name(*contact) != nullptr);
#endif
  const vm::RfClass *cls = map.rf_class(MapKind::kZone, 1);
  VT_CHECK(cls != nullptr && cls->prefix == 120 && map.rf_class_for_prefix(MapKind::kZone, 120) == cls);
  VT_CHECK(map.rf_class(MapKind::kZone, 256 + 1) == nullptr && map.rf_class_for_prefix(MapKind::kZone, 1000) == nullptr);
  VT_CHECK(map.rf_class_for_prefix(MapKind::kUser, 120) == nullptr);
}

VT_TEST(map_pages_through_settings_without_building_the_whole_answer) {
  const PanelMap map = pm30();
  MapSetting page[64];
  MapPageFilter everything;
  everything.no_secrets = false;
  // Any page size walks every id once, in order, and ends with a short page.
  for (const size_t size : {size_t{1}, size_t{7}, size_t{64}}) {
    uint16_t cursor = 0;
    uint32_t next = 0;
    unsigned calls = 0;
    for (;;) {
      const uint16_t before = cursor;
      const size_t got = map.page(&cursor, everything, page, size);
      calls++;
      for (size_t n = 0; n < got; n++)
        VT_CHECK(page[n].id == next + n);
      next += static_cast<uint32_t>(got);
      VT_CHECK(cursor == before + got);  // the cursor is the next id and nothing more
      if (got < size)
        break;
    }
    VT_CHECK(next == 4200 && cursor == 4200 && calls == 4200 / size + 1);
  }
  // A page from the middle is the same as that part of a full walk: no state is kept.
  uint16_t cursor = 3000;
  VT_CHECK(map.page(&cursor, everything, page, 5) == 5 && page[0].id == 3000 && page[4].id == 3004 && cursor == 3005);
  cursor = 4199;
  VT_CHECK(map.page(&cursor, everything, page, 5) == 1 && page[0].id == 4199 && cursor == 4200);
  VT_CHECK(map.page(&cursor, everything, page, 5) == 0 && cursor == 4200);
  cursor = 60000;
  VT_CHECK(map.page(&cursor, everything, page, 5) == 0 && cursor == 4200);
  cursor = 0;
  VT_CHECK(map.page(&cursor, everything, page, 0) == 0 && map.page(nullptr, everything, page, 5) == 0);
  VT_CHECK(map.page(&cursor, everything, nullptr, 5) == 0 && cursor == 0);

  // Filters. Each count is checked against the same walk done one setting at a time.
  unsigned shown = 0, open = 0, panel = 0;
  for (uint32_t id = 0; id < map.size(); id++) {
    const MapSetting s = map.by_id(id).value;
    shown += s.show() ? 1 : 0;
    open += !map_is_secret(s) ? 1 : 0;
    panel += s.kind() == MapKind::kNone ? 1 : 0;
  }
  VT_CHECK(shown == 4199 && open == 4200 - 62 && panel == 188);
  MapPageFilter filter;
  filter.no_secrets = false;  // this count is of what the map shows, codes included
  filter.shown_only = true;
  unsigned counted = 0;
  cursor = 0;
  for (size_t got = map.page(&cursor, filter, page, 64); got != 0; got = map.page(&cursor, filter, page, 64)) {
    for (size_t n = 0; n < got; n++)
      VT_CHECK(page[n].show());
    counted += static_cast<unsigned>(got);
  }
  VT_CHECK(counted == shown);
  filter = MapPageFilter{};
  filter.no_secrets = true;
  counted = 0;
  cursor = 0;
  for (size_t got = map.page(&cursor, filter, page, 64); got != 0; got = map.page(&cursor, filter, page, 64)) {
    for (size_t n = 0; n < got; n++)
      VT_CHECK(!map_is_secret(page[n]) && !page[n].flagged_sensitive());
    counted += static_cast<unsigned>(got);
  }
  VT_CHECK(counted == open);
  filter = MapPageFilter{};
  filter.no_secrets = false;
  filter.one_device = true;  // kind kNone, number 0: the panel's own settings
  counted = 0;
  cursor = 0;
  for (size_t got = map.page(&cursor, filter, page, 64); got != 0; got = map.page(&cursor, filter, page, 64)) {
    for (size_t n = 0; n < got; n++)
      VT_CHECK(page[n].kind() == MapKind::kNone && page[n].number == 0);
    counted += static_cast<unsigned>(got);
  }
  VT_CHECK(counted == panel);
}

VT_TEST(map_lists_the_settings_of_one_zone_or_device) {
  const PanelMap map = pm30();
  // Zone 5: 44 settings, ids 180 to 223.
  uint16_t cursor = 0;
  unsigned count = 0;
  for (Result<MapSetting> s = map.next_of_device(MapKind::kZone, 5, &cursor); s.ok();
       s = map.next_of_device(MapKind::kZone, 5, &cursor)) {
    VT_CHECK(s.value.id == 180 + count && s.value.kind() == MapKind::kZone && s.value.number == 5);
    VT_CHECK(cursor == s.value.id + 1);
    count++;
  }
  VT_CHECK(count == 44);
  VT_CHECK(map.next_of_device(MapKind::kZone, 5, &cursor).status == Status::kNotFound);
  // The same through a page, in one call and in pieces.
  MapPageFilter zone5;
  zone5.no_secrets = false;
  zone5.one_device = true;
  zone5.kind = MapKind::kZone;
  zone5.number = 5;
  MapSetting page[64];
  cursor = 0;
  VT_CHECK(map.page(&cursor, zone5, page, 64) == 44 && page[0].id == 180 && page[43].id == 223);
  cursor = 200;
  VT_CHECK(map.page(&cursor, zone5, page, 10) == 10 && page[0].id == 200 && cursor == 210);
  cursor = 224;
  VT_CHECK(map.page(&cursor, zone5, page, 10) == 0);
  // User 1 has one setting and users 2 to 48 have four: two runs of the same kind.
  cursor = 0;
  VT_CHECK(map.next_of_device(MapKind::kUser, 1, &cursor).value.id == 3004);
  VT_CHECK(map.next_of_device(MapKind::kUser, 1, &cursor).status == Status::kNotFound);
  cursor = 0;
  count = 0;
  while (map.next_of_device(MapKind::kUser, 2, &cursor).ok())
    count++;
  VT_CHECK(count == 4 && cursor > 3008);
  // Devices that do not exist, and a kind and number that do not go together.
  for (const unsigned number : {0u, 65u, 200u, 256u, 256u + 5u}) {
    cursor = 0;
    VT_CHECK(map.next_of_device(MapKind::kZone, number, &cursor).status == Status::kNotFound);
  }
  cursor = 0;
  VT_CHECK(map.next_of_device(MapKind::kNone, 3, &cursor).status == Status::kNotFound);
  VT_CHECK(map.next_of_device(MapKind::kPgm, 1, &cursor).status == Status::kNotFound);
  VT_CHECK(map.next_of_device(MapKind::kZone, 5, nullptr).status == Status::kNotFound);
  cursor = 0;
  VT_CHECK(map.next_of_device(MapKind::kNone, 0, &cursor).value.id == 0);  // the panel's own settings
}

VT_TEST(map_gate_refuses_codes_by_address_setting_and_index) {
  const PanelMap map = pm30();
  // A user code: flagged, inside a range, refused whichever way it is asked.
  const MapSetting code = key(map, "PP_USER_CODE_2");
  VT_CHECK(code.type() == MapType::kCode && code.flagged_sensitive() && map_is_secret(code));
  VT_CHECK(map.is_sensitive(addr_of(code), 2) && map.is_secret_address(addr_of(code), 2));
  VT_CHECK(map_access(code).status == Status::kSecret);
  const Result<MapAccess> allowed = map_access(code, kPass);
  VT_CHECK(allowed.ok() && allowed.value.route == MapRoute::kMemory && allowed.value.addr == 0xA9A && allowed.value.nbytes == 2);
  // The edges of a range: (2712, 2808) holds the user codes.
  VT_CHECK(!map.is_sensitive(2711, 1) && map.is_sensitive(2711, 2) && map.is_sensitive(2712, 1));
  VT_CHECK(map.is_sensitive(2807, 1) && !map.is_sensitive(2808, 1) && map.is_sensitive(2807, 50));
  VT_CHECK(map.is_sensitive(2712, 0));  // a length of nothing asks about one byte
  VT_CHECK(map.is_sensitive(0, 0xFFFF) && !map.is_sensitive(0xFFFF, 1) && map.is_sensitive(0xFFFFFFFFu, 0xFFFFFFFFu));
  // A plain setting is open, by setting and by address.
  const MapSetting bell = key(map, "EE_BELL_TIME");
  VT_CHECK(!map_is_secret(bell) && !map.is_secret_address(addr_of(bell), 1) && map_access(bell).ok());
  // The index list is the same for every panel.
  VT_CHECK(map_gate_index(0x0F) && map_gate_index(0x11D) && !map_gate_index(0x30));
  // A number past 16 bits is no index: cut down, it could be one the gate lists. A runtime
  // check (not a static_assert), so that the mutant which drops the rule is caught by a test.
  volatile uint32_t past = 0x10008;
  VT_CHECK(map_gate_index(past) && map_gate_index(past - 8) && map_gate_index(past | 0xFFFFFFF0u));
  unsigned listed = 0;
  for (uint32_t index = 0; index < 0x200; index++)
    listed += map_gate_index(index) ? 1 : 0;
  VT_CHECK(listed == 16);
}

VT_TEST(the_download_code_is_refused_on_a_map_that_does_not_list_it) {
  // The PowerMaster-30 map lists the download code as a setting, so its own ranges cover it.
  const PanelMap listed = pm30();
  VT_CHECK(listed.is_sensitive(0x20E, 2) && listed.is_secret_address(0x20E, 2));
  VT_CHECK(key_is(key(listed, "PP_DOWNLOAD_CODE"), "PP_DOWNLOAD_CODE") && addr_of(key(listed, "PP_DOWNLOAD_CODE")) == 0x20E);
  // This map has no such setting and its ranges stop one byte short. Only the gate's
  // constant stands between a raw read and the code.
  const PanelMap map = unlisted();
  VT_CHECK(map.valid() && map.by_key("PP_DOWNLOAD_CODE").status == Status::kNotFound);
  VT_CHECK(map.is_sensitive(0x20D, 1) && !map.is_sensitive(0x20E, 1) && !map.is_sensitive(0x20F, 1));
  VT_CHECK(!map.is_sensitive(0x20E, 2));
  VT_CHECK(map.is_secret_address(0x20E, 1) && map.is_secret_address(0x20F, 1) && map.is_secret_address(0x20E, 2));
  VT_CHECK(map.is_secret_address(0x20F, 4) && map.is_secret_address(0x200, 0x20));
  VT_CHECK(!map.is_secret_address(0x210, 1) && !map.is_secret_address(0x210, 8));
  // A range that does not fit panel memory is never let out, with or without a map.
  VT_CHECK(map.is_secret_address(0x10000 + 0x20E, 2) && map.is_secret_address(0xFFF0, 0x220));
  VT_CHECK(map.is_secret_address(0x10000, 1) && map.is_secret_address(0xFFFF, 2) && !map.is_secret_address(0xFFFF, 1));
  VT_CHECK(map.is_secret_address(0xFFFFFFFFu, 0xFFFFFFFFu) && map.is_secret_address(0, 0x10001));
  VT_CHECK(map.is_sensitive(0x10000 + 0x20D, 1) && map.is_sensitive(0xFFFF, 2));
  VT_CHECK(map_gate_address(0x10000 + 0x20E, 2) && map_gate_address(0xFFF0, 0x220) && !map_gate_address(0xFFF0, 0x10));
  // A setting that lay over those bytes would be refused too, flag or no flag. This map
  // has none. The rows that no baked map holds are put to the gate's rule itself, in
  // the_gate_rule_for_a_setting_row_by_row.
  const MapSetting plain = key(map, "EE_BELL_TIME");
  VT_CHECK(!map_is_secret(plain) && map_access(plain).ok());
  VT_CHECK(map_check_write(plain, MapValue::of_int(map_option_value(plain, 0))) == Status::kOk);
}

VT_TEST(map_access_gives_the_address_or_the_index) {
  const PanelMap map = pm30();
  // Setting 0 has a proven scalar index, zone settings 7 and 10 a table.
  const MapSetting scalar = map.by_id(0).value;
  const Result<MapAccess> a = map_access(scalar);
  VT_CHECK(a.ok() && a.value.route == MapRoute::kIndexScalar && a.value.index == 48 && a.value.element == 0);
  VT_CHECK(a.value.addr == addr_of(scalar) && a.value.nbytes == 1);
  const MapSetting zone9 = key(map, "EE_ZONE_TYPE+8");
  const Result<MapAccess> t = map_access(zone9);
  VT_CHECK(t.ok() && t.value.route == MapRoute::kIndexTable && t.value.element == 8 && t.value.addr == 0x908);
  // Everything else goes by memory, in a download session.
  const MapSetting bits = key(map, "EE_FLAGS7_QUICK_ARM");
  const Result<MapAccess> m = map_access(bits);
  VT_CHECK(m.ok() && m.value.route == MapRoute::kMemory && m.value.addr == 0x11B && m.value.nbytes == 1 && m.value.index == 0);
  // The other map has no index file at all.
  const PanelMap other = unlisted();
  unsigned by_index = 0;
  for (uint32_t id = 0; id < other.size(); id++) {
    const Result<MapAccess> access = map_access(other.by_id(id).value, kPass, MapTrust::kAlsoUnproven);
    by_index += access.ok() && access.value.route != MapRoute::kMemory ? 1 : 0;
  }
  VT_CHECK(by_index == 0);
}

VT_TEST(map_decodes_and_encodes_values) {
  char text[kMapTextBytes];
  uint8_t out[kMapMaxBytes + 1];
  MapShape shape;
  // A byte.
  const uint8_t byte[] = {0x2A};
  Result<MapDecoded> d = map_decode(shape, ByteView(byte, 1), text, sizeof(text));
  VT_CHECK(d.ok() && !d.value.is_text && d.value.number == 42);
  VT_CHECK(map_decode(shape, ByteView(byte, 0), text, sizeof(text)).status == Status::kBadValue);
  Result<uint16_t> e = map_encode(shape, MapValue::of_int(200), nullptr, out, sizeof(out));
  VT_CHECK(e.ok() && e.value == 1 && out[0] == 200);
  VT_CHECK(map_encode(shape, MapValue::of_int(256), nullptr, out, sizeof(out)).status == Status::kBadValue);
  VT_CHECK(map_encode(shape, MapValue::of_int(-1), nullptr, out, sizeof(out)).status == Status::kBadValue);
  VT_CHECK(map_encode(shape, MapValue::of_text(" 0x10 "), nullptr, out, sizeof(out)).ok() && out[0] == 16);
  VT_CHECK(map_encode(shape, MapValue::of_text("Perimeter"), nullptr, out, sizeof(out)).status == Status::kBadValue);
  VT_CHECK(map_encode(shape, MapValue::of_bool(true), nullptr, out, sizeof(out)).status == Status::kBadValue);
  VT_CHECK(map_encode(shape, MapValue::of_int(1), nullptr, out, 0).status == Status::kOverflow);
  // Three bits in the middle of a byte: the neighbours are kept.
  shape = MapShape{};
  shape.type = MapType::kBits;
  shape.bits = 3;
  shape.bitoff = 2;
  const uint8_t flags[] = {0xFF};
  d = map_decode(shape, ByteView(flags, 1), text, sizeof(text));
  VT_CHECK(d.ok() && d.value.number == 7);
  const ByteView current(flags, 1);
  e = map_encode(shape, MapValue::of_int(2), &current, out, sizeof(out));
  VT_CHECK(e.ok() && out[0] == 0xEB);
  VT_CHECK(map_encode(shape, MapValue::of_int(2), nullptr, out, sizeof(out)).status == Status::kBadValue);  // neighbours unknown
  VT_CHECK(map_encode(shape, MapValue::of_int(8), &current, out, sizeof(out)).status == Status::kBadValue);
  // A code: decimal digits, two a byte. The fixture code.
  shape = MapShape{};
  shape.type = MapType::kCode;
  shape.bits = 16;
  e = map_encode(shape, MapValue::of_text("1234"), nullptr, out, sizeof(out));
  VT_CHECK(e.ok() && e.value == 2 && out[0] == 0x12 && out[1] == 0x34);
  e = map_encode(shape, MapValue::of_int(34), nullptr, out, sizeof(out));
  VT_CHECK(e.ok() && out[0] == 0x00 && out[1] == 0x34);
  VT_CHECK(map_encode(shape, MapValue::of_text("12a4"), nullptr, out, sizeof(out)).status == Status::kBadValue);
  VT_CHECK(map_encode(shape, MapValue::of_int(10000), nullptr, out, sizeof(out)).status == Status::kBadValue);
  d = map_decode(shape, ByteView(out, 2), text, sizeof(text));
  VT_CHECK(d.ok() && d.value.is_text && d.value.text_len == 4 && std::strcmp(text, "0034") == 0);
  char small[4];
  VT_CHECK(map_decode(shape, ByteView(out, 2), small, sizeof(small)).status == Status::kOverflow);
  VT_CHECK(map_decode(shape, ByteView(out, 2), nullptr, 0).status == Status::kOverflow);
  // A time.
  shape = MapShape{};
  shape.type = MapType::kTime;
  shape.bits = 16;
  e = map_encode(shape, MapValue::of_text(" 7 : 5 "), nullptr, out, sizeof(out));
  VT_CHECK(e.ok() && out[0] == 7 && out[1] == 5);
  d = map_decode(shape, ByteView(out, 2), text, sizeof(text));
  VT_CHECK(d.ok() && std::strcmp(text, "07:05") == 0);
  VT_CHECK(map_encode(shape, MapValue::of_text("24:00"), nullptr, out, sizeof(out)).status == Status::kBadValue);
  // A name: ASCII, and one zero byte always stays.
  shape = MapShape{};
  shape.type = MapType::kString;
  shape.bits = 64;
  e = map_encode(shape, MapValue::of_text("SEVEN77"), nullptr, out, sizeof(out));
  VT_CHECK(e.ok() && e.value == 8 && out[6] == '7' && out[7] == 0);
  VT_CHECK(map_encode(shape, MapValue::of_text("EIGHT888"), nullptr, out, sizeof(out)).status == Status::kBadValue);
  const uint8_t name[] = {'A', 0x80, 'B', ' ', ' ', 0x00, 'C', 0xFF};
  d = map_decode(shape, ByteView(name, 8), text, sizeof(text));
  VT_CHECK(d.ok() && std::strcmp(text, "A\xef\xbf\xbd" "B") == 0 && d.value.text_len == 5);
  // Types that are read only here, and a type the format does not know.
  shape = MapShape{};
  shape.type = MapType::kRfid;
  shape.bits = 32;
  const uint8_t id[] = {0x27, 0x1E, 0x00, 0x00};
  d = map_decode(shape, ByteView(id, 4), text, sizeof(text));
  VT_CHECK(d.ok() && d.value.number == 0x1E27);
  VT_CHECK(map_encode(shape, MapValue::of_int(1), nullptr, out, sizeof(out)).status == Status::kNotSupported);
  shape.type = static_cast<MapType>(0xFF);
  VT_CHECK(map_decode(shape, ByteView(id, 4), text, sizeof(text)).status == Status::kNotSupported);
  VT_CHECK(map_decode(shape, ByteView(id, 3), text, sizeof(text)).status == Status::kBadValue);  // the size comes first
  VT_CHECK(map_encode(shape, MapValue::of_int(1), nullptr, out, sizeof(out)).status == Status::kNotSupported);
  // 64 bits behind a bit offset: nine bytes, and nothing is lost.
  shape = MapShape{};
  shape.type = MapType::kBytes;
  shape.bits = 64;
  shape.bitoff = 4;
  const uint8_t nine[9] = {0xF0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x0F};
  d = map_decode(shape, ByteView(nine, 9), text, sizeof(text));
  VT_CHECK(d.ok() && d.value.number == UINT64_MAX);
}

VT_TEST(map_write_checks_follow_the_order_of_the_reference) {
  const PanelMap map = pm30();
  uint8_t out[kMapMaxBytes + 1];
  // An option setting takes its options and nothing else.
  const MapSetting bell = key(map, "EE_BELL_TIME");
  VT_CHECK(map_check_write(bell, MapValue::of_int(3)) == Status::kOk);
  VT_CHECK(map_check_write(bell, MapValue::of_int(2)) == Status::kBadValue);
  VT_CHECK(map_check_write(bell, MapValue::of_text("3")) == Status::kOk);
  // A secret is refused before anything else is looked at, unless it is allowed.
  const MapSetting code = key(map, "PP_USER_CODE_2");
  VT_CHECK(map_check_write(code, MapValue::of_text("1234")) == Status::kSecret);
  VT_CHECK(map_check_write(code, MapValue::of_text("nonsense")) == Status::kSecret);
  VT_CHECK(map_check_write(code, MapValue::of_text("1234"), kPass) == Status::kOk);
  VT_CHECK(map_check_write(code, MapValue::of_text("12345"), kPass) == Status::kBadValue);
  VT_CHECK(map_encode_setting(code, MapValue::of_text("1234"), nullptr, out, sizeof(out)).status == Status::kSecret);
  const Result<uint16_t> written = map_encode_setting(code, MapValue::of_text("1234"), nullptr, kPass, out, sizeof(out));
  VT_CHECK(written.ok() && written.value == 2 && out[0] == 0x12 && out[1] == 0x34);
  char text[kMapTextBytes];
  VT_CHECK(map_decode_setting(code, ByteView(out, 2), text, sizeof(text)).status == Status::kSecret);
  VT_CHECK(map_decode_setting(code, ByteView(out, 2), kPass, text, sizeof(text)).ok() && std::strcmp(text, "1234") == 0);
  // A device record field: enrol or remove the device instead, whatever the value.
  const MapSetting subtype = key(map, "EE_ZONE_SUBTYPE+120");
  VT_CHECK(map_check_write(subtype, MapValue::of_int(1)) == Status::kDeviceRecord);
  VT_CHECK(map_check_write(subtype, MapValue::of_int(-5), kPass) == Status::kDeviceRecord);
  const MapSetting device_id = key(map, "EE_ZONE_RFID+0");
  VT_CHECK(device_id.record_field() && !device_id.writable_type() && where(device_id).rf_class_addr == addr_of(device_id) + 5);
  VT_CHECK(map_check_write(device_id, MapValue::of_int(1)) == Status::kDeviceRecord);
  // A shared byte: the check needs no current bytes, the encode does.
  const MapSetting quick = key(map, "EE_FLAGS7_QUICK_ARM");
  VT_CHECK(map_check_write(quick, MapValue::of_bool(true)) == Status::kOk);
  VT_CHECK(map_encode_setting(quick, MapValue::of_bool(true), nullptr, out, sizeof(out)).status == Status::kBadValue);
  const uint8_t now[] = {0x80};
  const ByteView current(now, 1);
  VT_CHECK(map_encode_setting(quick, MapValue::of_bool(true), &current, out, sizeof(out)).ok() && out[0] == 0x88);
  // The range of a code.
  int32_t low = -1, high = -1;
  VT_CHECK(map_range_of(code, &low, &high) && low == 0 && high == 9999);
}

VT_TEST(map_self_test_passes_on_these_tables) {
  const MapSelfTest quick = map_self_test(false);
  VT_CHECK(quick.failures == 0 && quick.maps == 2 && quick.settings == 8 && quick.checks > 20);
  VT_CHECK(quick.table_id == vm::kTableId);
  const MapSelfTest full = map_self_test(true);
  VT_CHECK(full.failures == 0 && full.maps == 2 && full.settings == 4200 + 754 && full.checks > 5 * full.settings);
}

// ---------------------------------------------------------------------------- vectors
#if !defined(VT_BAREMETAL)

namespace {

// One vector or expectation file, read a line at a time and checked against the fixture
// rules as it goes. The file reader holds a whole line, so it lives in static storage.
class Lines {
 public:
  Lines(const char *path, const char *fn) : path_(path), fn_(fn), failures_before_(vt::g_failures) {
    reader_ = new (storage_) vt::JsonFile(path);
    opened_ = reader_->is_open();
    VT_CHECK(opened_);
    if (!opened_) {
      std::printf("FAIL cannot open %s\n", path);
      return;
    }
    vt::JsonLine head;
    opened_ = reader_->next(&head) && check_.header(head) && (fn == nullptr || head.str_equals("fn", fn));
    VT_CHECK(opened_);
  }
  ~Lines() { reader_->~JsonFile(); }
  Lines(const Lines &) = delete;
  Lines &operator=(const Lines &) = delete;

  bool next(vt::JsonLine *line) {
    if (!opened_ || !reader_->next(line))
      return false;
    if (!check_.body(*line)) {
      std::printf("FAIL %s:%d: %s\n", path_, reader_->line_number(), check_.error());
      VT_CHECK(false);
      return false;
    }
    line->get_str("id", id_, sizeof(id_));
    vt::g_where = id_;
    return true;
  }
  // After the last line: nothing failed to parse and the count is the header's.
  void finish() {
    vt::g_where = "";
    VT_CHECK(opened_ && !reader_->failed() && check_.finish());
    if (reader_->failed())
      std::printf("FAIL %s:%d: %s\n", path_, reader_->line_number(), reader_->error());
    // Phase 2: the vector inventory counts the families this file reads.
    if (fn_ != nullptr)
      vt::vector_family_consumed(fn_, check_.body_lines(), vt::g_failures - failures_before_);
  }
  int count() const { return check_.body_lines(); }
  int line_number() const { return reader_->line_number(); }

 private:
  alignas(vt::JsonFile) static char storage_[sizeof(vt::JsonFile)];
  const char *path_;
  const char *fn_;
  int failures_before_;
  vt::JsonFile *reader_ = nullptr;
  vt::FixtureCheck check_;
  bool opened_ = false;
  char id_[32] = "";
};
alignas(vt::JsonFile) char Lines::storage_[sizeof(vt::JsonFile)];

int64_t int_of(const vt::JsonLine &line, const char *name, int64_t fallback = 0) {
  int64_t value = fallback;
  line.get_int(name, &value);
  return value;
}

bool bool_of(const vt::JsonLine &line, const char *name) {
  bool value = false;
  VT_CHECK(line.get_bool(name, &value));
  return value;
}

// The decimal digits of ((1 << bits) - 1) << bitoff, for masks of any width.
void mask_digits(unsigned bits, unsigned bitoff, char *out, size_t cap) {
  uint8_t digits[200] = {0};  // least significant first
  size_t count = 1;
  for (unsigned step = 0; step < bits + bitoff; step++) {
    unsigned carry = step < bits ? 1 : 0;
    for (size_t n = 0; n < count; n++) {
      const unsigned value = digits[n] * 2u + carry;
      digits[n] = static_cast<uint8_t>(value % 10);
      carry = value / 10;
    }
    if (carry != 0 && count < sizeof(digits))
      digits[count++] = static_cast<uint8_t>(carry);
  }
  size_t used = 0;
  while (count > 0 && used + 1 < cap)
    out[used++] = static_cast<char>('0' + digits[--count]);
  out[used] = '\0';
}

// A list of numbers with commas between them.
size_t numbers_of(const char *text, uint16_t *out, size_t cap) {
  size_t count = 0;
  const char *p = text;
  while (*p != '\0' && count < cap) {
    unsigned value = 0;
    while (*p >= '0' && *p <= '9')
      value = value * 10 + static_cast<unsigned>(*p++ - '0');
    out[count++] = static_cast<uint16_t>(value);
    if (*p == ',')
      p++;
  }
  return count;
}

// The shape a vector describes by s_type, s_bits, s_bitoff, s_min, s_max and s_options.
MapShape shape_of(const vt::JsonLine &line, uint16_t *options, size_t options_cap) {
  MapShape shape;
  char name[24] = "";
  VT_CHECK(line.get_str("s_type", name, sizeof(name)));
  shape.type = type_from(name);
  shape.bits = static_cast<uint16_t>(int_of(line, "s_bits"));
  shape.bitoff = static_cast<uint8_t>(int_of(line, "s_bitoff"));
  shape.has_min = line.get_int("s_min", &shape.min);
  shape.has_max = line.get_int("s_max", &shape.max);
  static char list[512];
  if (line.get_str("s_options", list, sizeof(list))) {
    shape.option_count = static_cast<uint16_t>(numbers_of(list, options, options_cap));
    shape.options = options;
  }
  return shape;
}

// The value a vector or an expectation gives by v_kind and v_int, v_str or v_bool.
MapValue value_of(const vt::JsonLine &line, char *text, size_t text_cap) {
  if (line.str_equals("v_kind", "int"))
    return MapValue::of_int(int_of(line, "v_int"));
  if (line.str_equals("v_kind", "bool"))
    return MapValue::of_bool(bool_of(line, "v_bool"));
  VT_CHECK(line.str_equals("v_kind", "str") && line.get_str("v_str", text, text_cap));
  return MapValue::of_text(text);
}

// x_ok false: the Python exception class says which Status it must be.
Status status_for(const vt::JsonLine &line) {
  if (line.str_equals("x_err", "NotImplementedError") || line.str_equals("x_why", "unsupported"))
    return Status::kNotSupported;
  return Status::kBadValue;
}

void check_decoded(const vt::JsonLine &line, const Result<MapDecoded> &got, const char *text) {
  static char expected[512];
  if (!bool_of(line, "x_ok")) {
    VT_CHECK(!got.ok() && got.status == status_for(line));
    return;
  }
  VT_CHECK(got.ok());
  if (!got.ok())
    return;
  if (line.str_equals("x_kind", "int")) {
    int64_t number = -1;
    VT_CHECK(!got.value.is_text && line.get_int("x_int", &number) && got.value.number == static_cast<uint64_t>(number));
  } else {
    VT_CHECK(line.str_equals("x_kind", "str") && line.get_str("x_str", expected, sizeof(expected)));
    VT_CHECK(got.value.is_text && std::strcmp(text, expected) == 0 && got.value.text_len == std::strlen(expected));
  }
}

}  // namespace

VT_TEST(smap_filename_vectors) {
  // The port has no map files. What it has of this function is the name of the map a panel
  // needs, which is the file name without ".json".
  Lines lines("tests/vectors/smap_filename.jsonl", "smap_filename");
  vt::JsonLine line;
  while (lines.next(&line)) {
    char expected[48], got[48];
    VT_CHECK(line.get_str("x_name", expected, sizeof(expected)));
    const size_t length = map_name_text(static_cast<unsigned>(int_of(line, "ptype")), static_cast<unsigned>(int_of(line, "rev")),
                                        got, sizeof(got));
    VT_CHECK(length + 5 == std::strlen(expected) && std::strncmp(got, expected, length) == 0);
    VT_CHECK(std::strcmp(expected + length, ".json") == 0);
  }
  lines.finish();
  VT_CHECK(lines.count() == 4);
}

VT_TEST(smap_setting_vectors) {
  const PanelMap map = pm30();
  Lines lines("tests/vectors/smap_setting.jsonl", "smap_setting");
  vt::JsonLine line;
  int found = 0, wide_masks = 0;
  while (lines.next(&line)) {
    char text[64], want[160], got[160];
    VT_CHECK(line.get_str("setting", text, sizeof(text)));
    const Result<MapSetting> hit = map.by_key(text);
    VT_CHECK(hit.ok() == bool_of(line, "x_found"));
    if (!hit.ok()) {
      VT_CHECK(hit.status == Status::kNotFound);
      continue;
    }
    found++;
    const MapSetting &s = hit.value;
    VT_CHECK(line.str_equals("x_type", kTypeNames[static_cast<unsigned>(s.type())]));
    VT_CHECK(int_of(line, "x_addr", -1) == addr_of(s) && int_of(line, "x_bits", -1) == s.bits());
    VT_CHECK(int_of(line, "x_bitoff", -1) == s.bitoff() && int_of(line, "x_nbytes", -1) == s.nbytes());
    VT_CHECK(int_of(line, "x_end", -1) == where(s).end());
    // The mask of a setting of 64 bits or more does not fit an integer of the format, so
    // it is compared digit by digit.
    mask_digits(s.bits(), s.bitoff(), got, sizeof(got));
    VT_CHECK(line.get_digits("x_mask", want, sizeof(want)) && std::strcmp(want, got) == 0);
    wide_masks += line.is_big_int("x_mask") ? 1 : 0;
    VT_CHECK(bool_of(line, "x_partial") == s.partial() && bool_of(line, "x_sensitive") == s.flagged_sensitive());
    VT_CHECK(bool_of(line, "x_writable") == s.writable_type());
    if (line.has("x_kind")) {
      VT_CHECK(line.str_equals("x_kind", kKindNames[static_cast<unsigned>(s.kind())]) && int_of(line, "x_number", -1) == s.number);
    } else {
      VT_CHECK(s.kind() == MapKind::kNone && s.number == 0 && !line.has("x_number"));
    }
  }
  lines.finish();
  VT_CHECK(lines.count() == 120 && found == 119 && wide_masks == 3);
}

VT_TEST(smap_sensitive_vectors) {
  const PanelMap map = pm30();
  Lines lines("tests/vectors/smap_sensitive.jsonl", "smap_sensitive");
  vt::JsonLine line;
  int yes = 0;
  while (lines.next(&line)) {
    const int64_t addr = int_of(line, "addr", -1), count = int_of(line, "n", -1);
    VT_CHECK(addr >= 0 && addr <= 0xFFFFFFFFll && count >= 0 && count <= 0xFFFFFFFFll);
    const bool expected = bool_of(line, "x_sensitive");
    VT_CHECK(map.is_sensitive(static_cast<uint32_t>(addr), static_cast<uint32_t>(count)) == expected);
    // The gate may refuse more than the map's own ranges, never less.
    VT_CHECK(!expected || map.is_secret_address(static_cast<uint32_t>(addr), static_cast<uint32_t>(count)));
    yes += expected ? 1 : 0;
  }
  lines.finish();
  VT_CHECK(lines.count() == 83 && yes > 10 && yes < 80);
}

VT_TEST(smap_decode_vectors) {
  Lines lines("tests/vectors/smap_decode.jsonl", "smap_decode");
  vt::JsonLine line;
  int ok = 0;
  while (lines.next(&line)) {
    uint16_t options[64];
    const MapShape shape = shape_of(line, options, 64);
    uint8_t raw[kMapMaxBytes + 8];
    size_t size = 0;
    VT_CHECK(line.get_hex("raw", raw, sizeof(raw), &size));
    char text[kMapTextBytes];
    const Result<MapDecoded> got = map_decode(shape, ByteView(raw, size), text, sizeof(text));
    check_decoded(line, got, text);
    ok += got.ok() ? 1 : 0;
  }
  lines.finish();
  VT_CHECK(lines.count() == 388 && ok == 363);
}

VT_TEST(smap_encode_vectors) {
  Lines lines("tests/vectors/smap_encode.jsonl", "smap_encode");
  vt::JsonLine line;
  int ok = 0;
  while (lines.next(&line)) {
    uint16_t options[64];
    const MapShape shape = shape_of(line, options, 64);
    char text[64];
    const MapValue value = value_of(line, text, sizeof(text));
    uint8_t now[kMapMaxBytes + 8];
    size_t now_size = 0;
    const bool has_current = line.get_hex("current", now, sizeof(now), &now_size);
    VT_CHECK(has_current == line.has("current"));
    const ByteView current(now, now_size);
    uint8_t out[kMapMaxBytes + 1];
    const Result<uint16_t> got = map_encode(shape, value, has_current ? &current : nullptr, out, sizeof(out));
    if (bool_of(line, "x_ok")) {
      uint8_t want[kMapMaxBytes + 8];
      size_t want_size = 0;
      VT_CHECK(line.get_hex("x_raw", want, sizeof(want), &want_size));
      VT_CHECK(got.ok() && got.value == want_size && ByteView(out, want_size).equals(ByteView(want, want_size)));
      ok++;
    } else {
      VT_CHECK(!got.ok() && got.status == status_for(line));
    }
  }
  lines.finish();
  VT_CHECK(lines.count() == 789 && ok == 722);
}

VT_TEST(the_index_list_is_the_cloud_filter_and_the_engine_refusal) {
  // Two lists in the reference, one for what never goes to the cloud and one for what the
  // engine never reads. They are the same list, and the firmware has one.
  Lines lines("tests/vectors/arb_sensitive_index.jsonl", "arb_sensitive_index");
  vt::JsonLine line;
  int listed = 0;
  while (lines.next(&line)) {
    const int64_t index = int_of(line, "index", -1);
    VT_CHECK(index >= 0);
    const bool refused = map_gate_index(static_cast<uint32_t>(index));
    VT_CHECK(refused == bool_of(line, "x_cloud_filter") && refused == bool_of(line, "x_engine_refuses"));
    listed += refused ? 1 : 0;
  }
  lines.finish();
  VT_CHECK(lines.count() == 320 && listed == 16);
}

VT_TEST(eng_route_vectors) {
  const PanelMap map = pm30();
  Lines lines("tests/vectors/eng_route.jsonl", "eng_route");
  vt::JsonLine line;
  int by_index = 0;
  while (lines.next(&line)) {
    char text[64];
    VT_CHECK(line.get_str("setting", text, sizeof(text)));
    const Result<MapSetting> hit = map.by_key(text);
    VT_CHECK(hit.ok());
    if (!hit.ok())
      continue;
    // The reference's route says "none" for a secret too. Here that is kMemory when the
    // secret is allowed, and a refusal when it is not.
    const Result<MapAccess> access = map_access(hit.value, kPass);
    VT_CHECK(access.ok());
    const MapRoute route = access.value.route;
    const char *name = route == MapRoute::kMemory ? "none" : route == MapRoute::kIndexScalar ? "scalar" : "table";
    VT_CHECK(line.str_equals("x_route", name) && bool_of(line, "x_needs_session") == (route == MapRoute::kMemory));
    if (route != MapRoute::kMemory) {
      VT_CHECK(int_of(line, "x_index", -1) == access.value.index && int_of(line, "x_element", -1) == access.value.element);
      by_index++;
    } else {
      VT_CHECK(!line.has("x_index") && !line.has("x_element"));
    }
    VT_CHECK(map_access(hit.value).ok() == !map_is_secret(hit.value));
  }
  lines.finish();
  VT_CHECK(lines.count() == 119 && by_index == 41);
}

// ---------------------------------------------------------------------------- every row

namespace {

struct Seen {
  int map = 0, row = 0, text = 0, acc = 0, key = 0, dev = 0, sens = 0, idx = 0, name = 0, rfp = 0, rfc = 0, chk = 0, dec = 0;
  int other = 0;
  int text_skipped = 0;
};

#if VISONIC_MAP_HAS_TEXT
// Lists in the file are joined by a line feed. This walks one.
bool next_part(const char **at, char *out, size_t cap) {
  if (*at == nullptr)
    return false;
  size_t used = 0;
  const char *p = *at;
  while (*p != '\0' && *p != '\n') {
    if (used + 1 < cap)
      out[used++] = *p;
    p++;
  }
  out[used] = '\0';
  *at = *p == '\n' ? p + 1 : nullptr;
  return true;
}
#endif

void check_row(const PanelMap &map, const vt::JsonLine &line) {
  static char want[1024], got[1024];
  const Result<MapSetting> hit = map.by_id(static_cast<uint32_t>(int_of(line, "id", -1)));
  VT_CHECK(hit.ok());
  if (!hit.ok())
    return;
  const MapSetting &s = hit.value;
  VT_CHECK(line.str_equals("type", kTypeNames[static_cast<unsigned>(s.type())]));
  VT_CHECK(int_of(line, "addr", -1) == addr_of(s) && int_of(line, "bits", -1) == s.bits() && int_of(line, "bitoff", -1) == s.bitoff());
  VT_CHECK(int_of(line, "nbytes", -1) == s.nbytes() && int_of(line, "end", -1) == where(s).end());
  VT_CHECK(bool_of(line, "partial") == s.partial());
  VT_CHECK(line.str_equals("kind", kKindNames[static_cast<unsigned>(s.kind())]) && int_of(line, "number", -1) == s.number);
  VT_CHECK(bool_of(line, "sensitive") == s.flagged_sensitive() && bool_of(line, "show") == s.show());
  VT_CHECK(int_of(line, "rfc", -1) == where(s).rf_class_addr);
  int32_t low = 0, high = 0;
  const bool ranged = map_range_of(s, &low, &high);
  VT_CHECK(ranged == line.has("min") && ranged == line.has("max"));
  if (ranged)
    VT_CHECK(int_of(line, "min") == low && int_of(line, "max") == high);
  VT_CHECK(int_of(line, "named", -1) == static_cast<int64_t>(s.named()));
  VT_CHECK(bool_of(line, "record") == s.record_field() && bool_of(line, "writable") == s.writable_type());
  // The legal values, in menu order.
  static uint16_t options[256];
  VT_CHECK(line.get_str("options", want, sizeof(want)));
  const size_t count = numbers_of(want, options, 256);
  VT_CHECK(count == map_option_count(s));
  for (size_t n = 0; n < count && n < map_option_count(s); n++)
    VT_CHECK(options[n] == map_option_value(s, static_cast<unsigned>(n)) && map_is_option(s, options[n]));
  const MapShape shape = map_shape(s);
  VT_CHECK(shape.option_count == count && shape.bits == s.bits() && shape.type == s.type());
  // Key and base key, and the key leads back to this setting or to an earlier one with the same key.
  VT_CHECK(line.get_str("key", want, sizeof(want)) && map_key_text(s, got, sizeof(got)) == std::strlen(want));
  VT_CHECK(std::strcmp(want, got) == 0);
  VT_CHECK(line.get_str("base", want, sizeof(want)) && map_base_text(s, got, sizeof(got)) == std::strlen(want));
  VT_CHECK(std::strcmp(want, got) == 0);
  // Conditions, as "id:value" pairs, "?" for a setting the map does not have.
  VT_CHECK(line.get_str("show_if", want, sizeof(want)));
  size_t used = 0;
  got[0] = '\0';
  for (unsigned n = 0; n < map_condition_count(s); n++) {
    uint16_t value = 0;
    const Result<MapSetting> asked = map_condition(s, n, &value);
    if (asked.ok())
      used += static_cast<size_t>(std::snprintf(got + used, sizeof(got) - used, "%s%u:%u", n ? "," : "", asked.value.id, value));
    else
      used += static_cast<size_t>(std::snprintf(got + used, sizeof(got) - used, "%s?:%u", n ? "," : "", value));
    if (used >= sizeof(got))
      break;
  }
  VT_CHECK(std::strcmp(want, got) == 0);
}

void check_text(const PanelMap &map, const vt::JsonLine &line, Seen *seen) {
#if VISONIC_MAP_HAS_TEXT
  static char want[8192], got[512], part[256];
  const Result<MapSetting> hit = map.by_id(static_cast<uint32_t>(int_of(line, "id", -1)));
  VT_CHECK(hit.ok());
  if (!hit.ok())
    return;
  const MapSetting &s = hit.value;
  VT_CHECK(line.get_str("label", want, sizeof(want)) && std::strcmp(want, map_label(s)) == 0);
  // The menu path: the file joins the parts with a line feed, the table with its own mark.
  VT_CHECK(line.get_str("path", want, sizeof(want)));
  VT_CHECK(map_path_text(s, got, sizeof(got)) == std::strlen(want));
  for (char *p = got; *p != '\0'; p++) {
    if (*p == vm::kMarkPathPart)
      *p = '\n';
  }
  VT_CHECK(std::strcmp(want, got) == 0);
  VT_CHECK(line.get_str("olabels", want, sizeof(want)));
  const char *at = map_option_count(s) != 0 ? want : nullptr;
  unsigned n = 0;
  while (next_part(&at, part, sizeof(part))) {
    VT_CHECK(n < map_option_count(s) && std::strcmp(part, map_option_label(s, n)) == 0);
    n++;
  }
  VT_CHECK(n == map_option_count(s));
  (void) seen;
#else
  (void) map;
  (void) line;
  seen->text_skipped++;  // a lean table holds no display text
#endif
}

void check_access(const PanelMap &map, const vt::JsonLine &line) {
  const Result<MapSetting> hit = map.by_id(static_cast<uint32_t>(int_of(line, "id", -1)));
  VT_CHECK(hit.ok());
  if (!hit.ok())
    return;
  const MapSetting &s = hit.value;
  const bool secret = bool_of(line, "secret");
  VT_CHECK(map_is_secret(s) == secret && map.is_secret_address(addr_of(s), s.nbytes()) == secret);
  VT_CHECK(map_access(s).ok() == !secret);
  if (secret)
    VT_CHECK(map_access(s).status == Status::kSecret);
  const struct {
    bool trust;
    const char *route, *index, *element;
  } forms[] = {{false, "route", "index", "element"}, {true, "route_u", "index_u", "element_u"}};
  for (const auto &form : forms) {
    const Result<MapAccess> access = map_access(s, kPass, trust_of(form.trust));
    VT_CHECK(access.ok() && access.value.addr == addr_of(s) && access.value.nbytes == s.nbytes());
    const MapRoute route = access.value.route;
    const char *name = route == MapRoute::kMemory ? "none" : route == MapRoute::kIndexScalar ? "scalar" : "table";
    VT_CHECK(line.str_equals(form.route, name));
    VT_CHECK(int_of(line, form.index, -1) == access.value.index && int_of(line, form.element, -1) == access.value.element);
  }
}

void check_device(const PanelMap &map, const vt::JsonLine &line) {
  static char want[8192], got[8192], kind[16];
  VT_CHECK(line.get_str("kind", kind, sizeof(kind)) && line.get_str("ids", want, sizeof(want)));
  const int64_t number = int_of(line, "number", -1);
  uint16_t cursor = 0;
  size_t used = 0;
  got[0] = '\0';
  for (Result<MapSetting> s = map.next_of_device(kind_from(kind), static_cast<unsigned>(number), &cursor); s.ok();
       s = map.next_of_device(kind_from(kind), static_cast<unsigned>(number), &cursor)) {
    used += static_cast<size_t>(std::snprintf(got + used, sizeof(got) - used, "%s%u", used ? "," : "", s.value.id));
    if (used >= sizeof(got))
      break;
  }
  VT_CHECK(std::strcmp(want, got) == 0);
}

// Option names the reference took and refused, as counted from the expectation file.
int g_names_taken = 0;
int g_names_refused = 0;

void check_write(const PanelMap &map, const vt::JsonLine &line) {
  static char text[512];
  const Result<MapSetting> hit = map.by_id(static_cast<uint32_t>(int_of(line, "id", -1)));
  VT_CHECK(hit.ok());
  if (!hit.ok())
    return;
  const MapSetting &s = hit.value;
  const MapValue value = value_of(line, text, sizeof(text));
  const bool allow = bool_of(line, "allow");
  const Status verdict = allow ? map_check_write(s, value, kPass) : map_check_write(s, value);
  uint8_t out[kMapMaxBytes + 1];
  const uint8_t zeros[kMapMaxBytes + 1] = {};
  const ByteView current(zeros, s.nbytes());
  const Result<uint16_t> written = allow ? map_encode_setting(s, value, &current, kPass, out, sizeof(out))
                                         : map_encode_setting(s, value, &current, out, sizeof(out));
  VT_CHECK(written.status == verdict);
  bool by_name = false;
  if (line.get_bool("by_name", &by_name) && by_name) {
    (line.str_equals("x", "ok") ? g_names_taken : g_names_refused)++;
    // Text that is not a number: an option's name. The lookup on its own must agree with
    // the write check, and a build without display text knows no names at all.
    const Result<uint16_t> named = map_option_by_label(s, text);
    if (VISONIC_MAP_HAS_TEXT == 0) {
      VT_CHECK(!named.ok() && named.status == Status::kBadValue);
      if (line.str_equals("x", "ok")) {
        VT_CHECK(verdict == Status::kBadValue);
        return;
      }
    } else if (line.str_equals("x", "ok")) {
      VT_CHECK(named.ok() && map_is_option(s, named.value));
    } else if (line.str_equals("x", "bad")) {
      // Refused for its value. Either the name is no option, or it names one that does not
      // fit the setting's bits, which no map has.
      VT_CHECK(!named.ok());
    }
  }
  if (line.str_equals("x", "ok")) {
    uint8_t want[kMapMaxBytes + 8];
    size_t want_size = 0;
    VT_CHECK(line.get_hex("x_raw", want, sizeof(want), &want_size));
    VT_CHECK(verdict == Status::kOk && written.ok() && written.value == want_size);
    VT_CHECK(ByteView(out, want_size).equals(ByteView(want, want_size)));
  } else if (line.str_equals("x", "secret")) {
    VT_CHECK(verdict == Status::kSecret);
  } else if (line.str_equals("x", "record")) {
    VT_CHECK(verdict == Status::kDeviceRecord);
  } else if (line.str_equals("x", "unsupported")) {
    VT_CHECK(verdict == Status::kNotSupported);
  } else {
    VT_CHECK(line.str_equals("x", "bad") && verdict == Status::kBadValue);
  }
}

void check_decode(const PanelMap &map, const vt::JsonLine &line) {
  const Result<MapSetting> hit = map.by_id(static_cast<uint32_t>(int_of(line, "id", -1)));
  VT_CHECK(hit.ok());
  if (!hit.ok())
    return;
  uint8_t raw[kMapMaxBytes + 8];
  size_t size = 0;
  VT_CHECK(line.get_hex("raw", raw, sizeof(raw), &size));
  static char text[4 * kMapTextBytes];
  const Result<MapDecoded> got = map_decode_setting(hit.value, ByteView(raw, size), kPass, text, sizeof(text));
  check_decoded(line, got, text);
  if (map_is_secret(hit.value))
    VT_CHECK(map_decode_setting(hit.value, ByteView(raw, size), text, sizeof(text)).status == Status::kSecret);
}

}  // namespace

#if VISONIC_MAP_HAS_TEXT
VT_TEST(an_option_is_written_by_its_name_and_a_name_that_fits_two_is_refused) {
  // A real setting with a list of options, and the names the table holds for them.
  const Result<PanelMap> map = PanelMap::at(0);
  const Result<MapSetting> bell = map.value.by_key("EE_BELL_TIME");
  VT_CHECK(map.ok() && bell.ok() && map_option_count(bell.value) >= 2);
  if (!bell.ok() || map_option_count(bell.value) < 2)
    return;
  const MapSetting &s = bell.value;
  const MapShape shape = map_shape(s);
  VT_CHECK(shape.option_labels != nullptr);
  uint8_t out[4] = {0xEE, 0xEE, 0xEE, 0xEE};
  const uint8_t zeros[4] = {};
  const ByteView current(zeros, s.nbytes());
  for (unsigned n = 0; n < shape.option_count; n++) {
    const char *name = map_option_label(s, n);
    // By its name, the setting takes the bytes it takes for the option's number.
    const Result<uint16_t> found = map_option_by_label(s, name);
    VT_CHECK(found.ok() && found.value == map_option_value(s, n));
    uint8_t by_number[4] = {};
    VT_CHECK(map_encode_setting(s, MapValue::of_int(map_option_value(s, n)), &current, by_number, sizeof(by_number)).ok());
    VT_CHECK(map_encode_setting(s, MapValue::of_text(name), &current, out, sizeof(out)).ok());
    VT_CHECK(ByteView(out, s.nbytes()).equals(ByteView(by_number, s.nbytes())));
    VT_CHECK(map_check_write(s, MapValue::of_text(name)) == Status::kOk);
  }
  VT_CHECK(map_option_by_label(s, "no such option").status == Status::kBadValue);
  VT_CHECK(map_option_by_label(s, nullptr).status == Status::kBadValue);
  VT_CHECK(map_check_write(s, MapValue::of_text("no such option")) == Status::kBadValue);

  // The same list with one name given to two options: the name then says nothing, and it
  // is refused. No map of this build has such a list, so it is made here.
  const uint16_t values[2] = {shape.options[0], shape.options[1]};
  const visonic_map::StrRef twice[2] = {shape.option_labels[0], shape.option_labels[0]};
  const visonic_map::StrRef apart[2] = {shape.option_labels[0], shape.option_labels[1]};
  MapShape made = shape;
  made.options = values;
  made.option_count = 2;
  made.option_labels = apart;
  const char *first_name = map_option_label(s, 0);
  Result<uint16_t> written = map_encode(made, MapValue::of_text(first_name), &current, out, sizeof(out));
  VT_CHECK(written.ok());
  made.option_labels = twice;
  written = map_encode(made, MapValue::of_text(first_name), &current, out, sizeof(out));
  VT_CHECK(!written.ok() && written.status == Status::kBadValue);
  // A shape with no names (built by hand, or from a build without display text) takes numbers only.
  made.option_labels = nullptr;
  VT_CHECK(map_encode(made, MapValue::of_text(first_name), &current, out, sizeof(out)).status == Status::kBadValue);
  VT_CHECK(map_encode(made, MapValue::of_int(values[1]), &current, out, sizeof(out)).ok());
}
// Review finding 9a: letter case and the menu number were pinned only by the reference
// rows, which a machine without the reference tree skips. These rows are designed: an
// option of a real map, asked for in capitals, and asked for without its menu number.
VT_TEST(an_option_name_is_found_in_any_letter_case_and_without_its_menu_number) {
  const Result<PanelMap> map = PanelMap::at(0);
  VT_CHECK(map.ok());
  if (!map.ok())
    return;
  unsigned upper_tried = 0, ordinal_tried = 0;
  for (uint16_t id = 0; id < map.value.size() && (upper_tried < 20 || ordinal_tried < 20); id++) {
    const Result<MapSetting> s = map.value.by_id(id);
    if (!s.ok() || map_option_count(s.value) < 2)
      continue;
    for (unsigned n = 0; n < map_option_count(s.value); n++) {
      const char *name = map_option_label(s.value, n);
      if (name == nullptr)
        continue;
      char upper[64] = {}, bare[64] = {};
      size_t len = std::strlen(name);
      if (len == 0 || len >= sizeof(upper))
        continue;
      bool has_lower = false;
      for (size_t i = 0; i < len; i++) {
        const char c = name[i];
        has_lower |= c >= 'a' && c <= 'z';
        upper[i] = c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
      }
      // The same name in capitals must name the same option, unless another option has it too.
      if (has_lower) {
        const Result<uint16_t> found = map_option_by_label(s.value, upper);
        if (found.ok()) {
          VT_CHECK(found.value == map_option_value(s.value, n));
          upper_tried++;
        }
      }
      // "07. Perimeter" is found as "Perimeter".
      size_t i = 0;
      while (name[i] >= '0' && name[i] <= '9')
        i++;
      if (i == 0 || name[i] != '.')
        continue;
      i++;
      while (name[i] == ' ')
        i++;
      if (name[i] < 'A' || name[i] > 'Z')
        continue;
      std::strncpy(bare, name + i, sizeof(bare) - 1);
      const Result<uint16_t> found = map_option_by_label(s.value, bare);
      if (found.ok()) {
        VT_CHECK(found.value == map_option_value(s.value, n));
        ordinal_tried++;
      }
    }
  }
  VT_CHECK(upper_tried >= 20 && ordinal_tried >= 20);
}
#endif

VT_TEST(the_reference_agrees_on_every_row_of_the_baked_maps) {
  // Written by `make` just before this suite runs: tools/mapgen/expect.py asks the
  // reference loader and engine, with their own map files, about both maps of this build.
  //
  // That needs the reference tree, which a clone of this repo alone does not have. `make`
  // then says so in the environment (VT_REFERENCE=absent) and this one test is skipped,
  // with a line that says so. Without that word a missing file is a failure, as it must
  // be on a machine that has the tree.
  const char *reference = std::getenv("VT_REFERENCE");
  if (reference != nullptr && std::strcmp(reference, "absent") == 0) {
    std::printf("skip  the_reference_agrees_on_every_row_of_the_baked_maps: there is no reference tree on this machine\n");
    return;
  }
  const char *file = std::getenv("VT_MAP_EXPECT");
  Lines lines(file != nullptr ? file : "tests/native/build/gen/map_expect.jsonl", nullptr);
  vt::JsonLine line;
  Seen seen;
  int rows[2] = {0, 0};
  static char text[512], kind[16];
  while (lines.next(&line)) {
    const int64_t index = int_of(line, "m", -1);
    const Result<PanelMap> at = PanelMap::at(static_cast<unsigned>(index));
    VT_CHECK(at.ok() && index < 2);
    if (!at.ok() || index >= 2)
      continue;
    const PanelMap map = at.value;
    char where[48];
    std::snprintf(where, sizeof(where), "map_expect.jsonl line %d", lines.line_number());
    vt::g_where = where;
    if (line.str_equals("q", "map")) {
      seen.map++;
      VT_CHECK(int_of(line, "ptype", -1) == map.panel_type() && int_of(line, "rev", -1) == map.revision());
      VT_CHECK(int_of(line, "settings", -1) == map.size());
      char want[32], got[32];
      VT_CHECK(line.get_str("name", want, sizeof(want)) && map_name_text(map.panel_type(), map.revision(), got, sizeof(got)) > 0);
      VT_CHECK(std::strcmp(want, got) == 0);
    } else if (line.str_equals("q", "row")) {
      seen.row++;
      VT_CHECK(int_of(line, "id", -1) == rows[index]);  // every id, in order, none left out
      rows[index]++;
      check_row(map, line);
    } else if (line.str_equals("q", "text")) {
      seen.text++;
      check_text(map, line, &seen);
    } else if (line.str_equals("q", "acc")) {
      seen.acc++;
      check_access(map, line);
    } else if (line.str_equals("q", "key")) {
      seen.key++;
      VT_CHECK(line.get_str("key", text, sizeof(text)));
      const Result<MapSetting> hit = map.by_key(text);
      const int64_t want = int_of(line, "id", -2);
      VT_CHECK(want == (hit.ok() ? static_cast<int64_t>(hit.value.id) : -1));
      VT_CHECK(hit.ok() || hit.status == Status::kNotFound);
    } else if (line.str_equals("q", "dev")) {
      seen.dev++;
      check_device(map, line);
    } else if (line.str_equals("q", "sens")) {
      seen.sens++;
      const uint32_t addr = static_cast<uint32_t>(int_of(line, "addr")), count = static_cast<uint32_t>(int_of(line, "n"));
      VT_CHECK(map.is_sensitive(addr, count) == bool_of(line, "sensitive"));
      VT_CHECK(map.is_secret_address(addr, count) == bool_of(line, "secret"));
    } else if (line.str_equals("q", "idx")) {
      seen.idx++;
      VT_CHECK(map_gate_index(static_cast<uint32_t>(int_of(line, "index", -1))) == bool_of(line, "secret"));
    } else if (line.str_equals("q", "name")) {
      seen.name++;
      const Result<MapSetting> hit = map.by_name(static_cast<MapNamed>(int_of(line, "name")), static_cast<unsigned>(int_of(line, "zone")));
      VT_CHECK(int_of(line, "id", -2) == (hit.ok() ? static_cast<int64_t>(hit.value.id) : -1));
    } else if (line.str_equals("q", "rfp")) {
      seen.rfp++;
      VT_CHECK(line.get_str("kind", kind, sizeof(kind)));
      const vm::RfClass *cls = map.rf_class_for_prefix(kind_from(kind), static_cast<unsigned>(int_of(line, "prefix")));
      VT_CHECK(int_of(line, "cls", -2) == (cls != nullptr ? static_cast<int64_t>(cls->cls) : -1));
    } else if (line.str_equals("q", "rfc")) {
      seen.rfc++;
      VT_CHECK(line.get_str("kind", kind, sizeof(kind)));
      const vm::RfClass *cls = map.rf_class(kind_from(kind), static_cast<unsigned>(int_of(line, "cls")));
      VT_CHECK((cls != nullptr) == bool_of(line, "known"));
      if (cls != nullptr) {
        VT_CHECK(int_of(line, "prefix", -2) == (cls->prefix == vm::kNone ? -1 : static_cast<int64_t>(cls->prefix)));
#if VISONIC_MAP_HAS_TEXT
        const char *name = map_rf_class_name(*cls);
        VT_CHECK((name != nullptr) == line.has("cname"));
        if (name != nullptr)
          VT_CHECK(line.get_str("cname", text, sizeof(text)) && std::strcmp(text, name) == 0);
#endif
      }
    } else if (line.str_equals("q", "chk")) {
      seen.chk++;
      check_write(map, line);
    } else if (line.str_equals("q", "dec")) {
      seen.dec++;
      check_decode(map, line);
    } else {
      seen.other++;
    }
  }
  lines.finish();
  std::printf("     map_expect: %d lines: %d rows, %d texts, %d routes, %d keys, %d devices, %d spans, %d names, %d writes, "
              "%d decodes\n",
              lines.count(), seen.row, seen.text, seen.acc, seen.key, seen.dev, seen.sens, seen.name, seen.chk, seen.dec);
  // Every setting of both maps was asked about, in each of the per-setting forms.
  VT_CHECK(seen.map == 2 && rows[0] == 4200 && rows[1] == 754 && seen.row == 4954 && seen.acc == 4954 && seen.text == 4954);
  VT_CHECK(seen.other == 0 && seen.text_skipped == (VISONIC_MAP_HAS_TEXT ? 0 : 4954));
  VT_CHECK(seen.key > 15000 && seen.dev > 250 && seen.sens > 4000 && seen.idx == 336 && seen.name > 4000);
  VT_CHECK(seen.rfp > 50 && seen.rfc > 45 && seen.chk > 60000 && seen.dec > 9000);
  // Writing an option by its name: thousands of names the reference takes, and as many it refuses.
  std::printf("     map_expect: option names: %d taken by the reference, %d refused\n", g_names_taken, g_names_refused);
  VT_CHECK(g_names_taken > 2000 && g_names_refused > 2000);
}

#endif  // !VT_BAREMETAL

// ---------------------------------------------------------------- the gate's rules, row by row
//
// The two baked-in maps agree with themselves: every flagged row lies in a sensitive range,
// no index route leads to a code, every route is marked proven. So on those maps a gate
// that asked only the flag, or only the ranges, or forgot the index list, would give the
// same answers (review finding 9e). The rules are pure functions of the ranges and
// routes they are given, and these are the rows no baked map holds.

namespace {

constexpr vm::AddrRange kTwoRanges[] = {{0x0100, 0x0104}, {0x0A00, 0x0A20}};
constexpr uint8_t kPlain = 0;
constexpr uint8_t kFlagged = vm::kFlagSensitive;
constexpr uint8_t kOtherFlags = vm::kFlagShow | vm::kFlagRecord | vm::kFlagNumbered;

struct SecretRow {
  uint8_t flags;
  uint32_t addr;
  uint32_t nbytes;
  bool with_ranges;
  bool secret;
  const char *why;
  // The same bytes asked for as a raw address: the flag has no say there.
  constexpr bool by_address() const { return secret && flags != kFlagged; }
};

constexpr SecretRow kSecretRows[] = {
    {kPlain, 0x0050, 1, true, false, "plain, outside every range"},
    {kOtherFlags, 0x0050, 1, true, false, "the other flags are not the sensitive flag"},
    {kFlagged, 0x0050, 1, true, true, "flag on, outside every range: the flag alone is enough"},
    {kFlagged, 0x0050, 1, false, true, "flag on, in a map with no ranges at all"},
    {kPlain, 0x0100, 1, true, true, "flag off, first byte of a range: the range alone is enough"},
    {kPlain, 0x0103, 1, true, true, "flag off, last byte of a range"},
    {kPlain, 0x0104, 1, true, false, "flag off, the byte after a range"},
    {kPlain, 0x00FF, 1, true, false, "flag off, the byte before a range"},
    {kPlain, 0x00FF, 2, true, true, "flag off, straddles the start of a range"},
    {kPlain, 0x0103, 4, true, true, "flag off, straddles the end of a range"},
    {kPlain, 0x00F0, 0x40, true, true, "flag off, holds a whole range inside it"},
    {kPlain, 0x0A1F, 1, true, true, "flag off, last byte of the second range"},
    {kPlain, 0x0100, 1, false, false, "the same byte in a map that does not list the range"},
    {kPlain, 0x020E, 1, false, true, "flag off, no ranges: the first download code byte, by the constant"},
    {kPlain, 0x020F, 1, true, true, "flag off, the second download code byte"},
    {kPlain, 0x020D, 2, true, true, "flag off, straddles onto the download code"},
    {kPlain, 0x0210, 1, true, false, "the byte after the download code"},
    {kPlain, 0xFFFF, 1, true, false, "the last byte of panel memory"},
    {kPlain, 0xFFFF, 2, true, true, "runs past the top of panel memory"},
    {kPlain, 0x10050, 1, true, true, "an address past 16 bits"},
    {kPlain, 0x0050, 0x10000, true, true, "a length past 16 bits"},
    {kPlain, 0x0050, 0, true, false, "a length of nothing asks about one byte"},
    {kPlain, 0x0100, 0, true, true, "a length of nothing, on a range"},
};

struct RouteRow {
  bool secret;
  bool whole_byte;
  uint16_t row;
  uint8_t number;
  bool trust;
  int route;  // the place in kRoutes, or -1 for "by memory"
  const char *why;
};

// Row 7 has a proven single index, row 8 a proven table, row 9 an index that is not
// proven, row 10 a proven index the gate lists (0x0F, the download code), row 11 a table
// that is not proven, row 12 two routes of which the first counts.
constexpr vm::B0Route kRoutes[] = {
    {7, 0x0024, vm::kB0Verified, {}},
    {8, 0x0031, static_cast<uint8_t>(vm::kB0Verified | vm::kB0Table), {}},
    {9, 0x0025, 0, {}},
    {10, 0x000F, vm::kB0Verified, {}},
    {11, 0x0032, vm::kB0Table, {}},
    {12, 0x0008, vm::kB0Verified, {}},
    {12, 0x0026, vm::kB0Verified, {}},
};

constexpr RouteRow kRouteRows[] = {
    {false, true, 7, 0, false, 0, "a plain byte with a proven index"},
    {true, true, 7, 0, false, -1, "the same row, but a secret: a code never travels by index"},
    {true, true, 7, 0, true, -1, "a secret, and the caller trusts everything: still by memory"},
    {false, false, 7, 0, false, -1, "not a whole byte: by memory"},
    {false, true, 6, 0, false, -1, "a row with no route"},
    {false, true, 8, 3, false, 1, "a zone setting with a proven table"},
    {false, true, 8, 0, false, -1, "a table route for a panel setting: wrong shape"},
    {false, true, 7, 3, false, -1, "a single index for a zone setting: wrong shape"},
    {false, true, 9, 0, false, -1, "an index that is not proven, not trusted"},
    {false, true, 9, 0, true, 2, "an index that is not proven, trusted by the caller"},
    {false, true, 10, 0, false, -1, "a proven index that the gate lists"},
    {false, true, 10, 0, true, -1, "a listed index is refused whoever trusts it"},
    {false, true, 11, 5, false, -1, "a table that is not proven, not trusted"},
    {false, true, 11, 5, true, 4, "a table that is not proven, trusted"},
    {false, true, 12, 0, false, -1, "the first route of the row is a listed index: no second try"},
};

}  // namespace

VT_TEST(the_gate_rule_for_a_setting_row_by_row) {
  for (const SecretRow &row : kSecretRows) {
    vt::g_where = row.why;
    const vm::AddrRange *ranges = row.with_ranges ? kTwoRanges : nullptr;
    const unsigned count = row.with_ranges ? 2 : 0;
    VT_CHECK(map_rules::secret_setting(row.flags, ranges, count, row.addr, row.nbytes) == row.secret);
    // The same memory asked for as a raw address has the same answer, flag aside, and
    // with no map at all everything is a secret.
    VT_CHECK(map_rules::secret_address(true, ranges, count, row.addr, row.nbytes) == row.by_address());
    VT_CHECK(map_rules::secret_address(false, ranges, count, row.addr, row.nbytes));
  }
  vt::g_where = "";
  // The two halves on their own, so that neither can stand in for the other.
  VT_CHECK(!map_rules::touches(kTwoRanges, 2, 0x0050, 1) && map_rules::touches(kTwoRanges, 2, 0x0A00, 1));
  VT_CHECK(!map_rules::touches(kTwoRanges, 1, 0x0A00, 1));  // only as many ranges as it is given
  VT_CHECK(map_rules::outside_memory(0xFFFF, 2) && !map_rules::outside_memory(0xFFFF, 1));
  VT_CHECK(map_rules::outside_memory(0x10000, 0) && !map_rules::outside_memory(0xFFFF, 0));
}

VT_TEST(the_gate_rule_for_a_route_row_by_row) {
  for (const RouteRow &row : kRouteRows) {
    vt::g_where = row.why;
    map_rules::RouteFacts facts;
    facts.secret = row.secret;
    facts.whole_byte = row.whole_byte;
    facts.row = row.row;
    facts.number = row.number;
    facts.trust_unverified = row.trust;
    VT_CHECK(map_rules::index_route(facts, kRoutes, 7) == row.route);
  }
  vt::g_where = "";
  // A set of facts that was never filled in is a secret: it has no route.
  VT_CHECK(map_rules::index_route(map_rules::RouteFacts{}, kRoutes, 7) == -1);
  map_rules::RouteFacts plain;
  plain.secret = false;
  plain.whole_byte = true;
  plain.row = 7;
  VT_CHECK(map_rules::index_route(plain, kRoutes, 0) == -1 && map_rules::index_route(plain, nullptr, 0) == -1);
}

VT_TEST(the_gate_for_an_index_and_for_a_setting_that_names_nothing) {
  const PanelMap map = PanelMap::find(8, 63).value;
  const PanelMap none;
  for (const uint16_t listed : vm::kGateIndexes)
    VT_CHECK(map.is_secret_index(listed) && none.is_secret_index(listed));
  VT_CHECK(map.is_secret_index(0x10000) && map.is_secret_index(0x10000u + 0x24) && map.is_secret_index(0xFFFFFFFFu));
  VT_CHECK(none.is_secret_index(0) && none.is_secret_index(0x24));  // with no map nothing may leave
  // Every index this map routes to is one it lets out, and what it routes there is no secret.
  uint16_t cursor = 0;
  MapPageFilter everything;
  everything.no_secrets = false;
  MapSetting page[16];
  unsigned by_index = 0;
  for (size_t got = map.page(&cursor, everything, page, 16); got != 0; got = map.page(&cursor, everything, page, 16)) {
    for (size_t n = 0; n < got; ++n) {
      const Result<MapAccess> open = map_access(page[n]);
      const Result<MapAccess> passed = map_access(page[n], kPass, MapTrust::kAlsoUnproven);
      VT_CHECK(passed.ok() && open.ok() == !map_is_secret(page[n]));
      if (!open.ok())
        VT_CHECK(open.status == Status::kSecret && passed.value.route == MapRoute::kMemory);
      if (passed.value.route != MapRoute::kMemory) {
        by_index++;
        VT_CHECK(!map_is_secret(page[n]) && !map.is_secret_index(passed.value.index));
      }
    }
  }
  VT_CHECK(by_index > 0);

  // A lookup that failed hands back a setting that names nothing. A caller that forgets
  // to look at the status must not crash the firmware and must be given nothing (finding 6.3).
  const Result<MapSetting> missing = map.by_key("NO_SUCH_KEY_AT_ALL");
  VT_CHECK(missing.status == Status::kNotFound && !missing.value.valid());
  const MapSetting &nothing = missing.value;
  VT_CHECK(map_is_secret(nothing) && nothing.flagged_sensitive() && nothing.nbytes() == 1 && !nothing.show());
  VT_CHECK(map_access(nothing).status == Status::kNotFound && map_access(nothing, kPass).status == Status::kNotFound);
  VT_CHECK(map_check_write(nothing, MapValue::of_int(1)) == Status::kNotFound);
  VT_CHECK(map_check_write(nothing, MapValue::of_int(1), kPass) == Status::kNotFound);
  uint8_t out[4];
  char text[kMapNameBytes] = "x";
  const uint8_t raw[1] = {0};
  VT_CHECK(map_encode_setting(nothing, MapValue::of_int(1), nullptr, out, sizeof(out)).status == Status::kNotFound);
  VT_CHECK(map_decode_setting(nothing, ByteView(raw, 1), kPass, text, sizeof(text)).status == Status::kNotFound);
  VT_CHECK(map_key_text(nothing, text, sizeof(text)) == 0 && text[0] == '\0');
  VT_CHECK(map_base_text(nothing, text, sizeof(text)) == 0 && map_option_count(nothing) == 0);
  VT_CHECK(map_option_value(nothing, 0) == 0 && !map_is_option(nothing, 0) && map_condition_count(nothing) == 0);
  int32_t low = 0, high = 0;
  uint16_t value = 0;
  VT_CHECK(!map_range_of(nothing, &low, &high) && map_condition(nothing, 0, &value).status == Status::kNotFound);
  VT_CHECK(map_option_by_label(nothing, "x").status == Status::kBadValue);
#if VISONIC_MAP_HAS_TEXT
  VT_CHECK(map_label(nothing)[0] == '\0' && map_option_label(nothing, 0)[0] == '\0');
  VT_CHECK(map_path_text(nothing, text, sizeof(text)) == 0);
#endif
}

VT_TEST(a_list_of_settings_leaves_the_secrets_out_unless_it_is_asked_for_them) {
  // Review finding 6.2: the default page listed all 62 secret settings of the first map.
  const PanelMap map = PanelMap::find(8, 63).value;
  uint16_t cursor = 0;
  MapSetting page[32];
  unsigned listed = 0, secrets = 0;
  const MapPageFilter by_default;
  for (size_t got = map.page(&cursor, by_default, page, 32); got != 0; got = map.page(&cursor, by_default, page, 32)) {
    for (size_t n = 0; n < got; ++n) {
      listed++;
      if (map_is_secret(page[n]))
        secrets++;
    }
  }
  VT_CHECK(secrets == 0 && listed > 0 && listed < map.size());
  MapPageFilter all;
  all.no_secrets = false;
  cursor = 0;
  unsigned every = 0;
  for (size_t got = map.page(&cursor, all, page, 32); got != 0; got = map.page(&cursor, all, page, 32))
    every += static_cast<unsigned>(got);
  VT_CHECK(every == map.size() && every - listed == 62);
}
