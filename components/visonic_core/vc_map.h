#pragma once
// Mirrors the reference tree's settings map loader.
//
// The panel settings table: finding a setting, the gate that keeps codes in, checking a
// value before a write, and turning panel bytes into values and back.
//
// The data is the generated "visonic_map_table.h" of this build (tools/mapgen). It is
// read-only data made of indexes. Nothing here allocates, parses or keeps state: every
// function is a pure lookup, so the module needs no object in the Core.
//
// A build bakes in the maps its YAML lists. A panel whose type and revision are not baked
// in gets Status::kNoMap, and with no map the gate refuses every address.
//
// Which Python `raise` became which Status:
//   no map for the panel                      kNoMap
//   no such key, id or device                 kNotFound
//   a code or another secret, not allowed     kSecret
//   part of a device record                   kDeviceRecord
//   a value the map does not allow            kBadValue      (ValueError)
//   a type that cannot be read or written     kNotSupported  (NotImplementedError)
//   the caller's buffer is too small          kOverflow

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"
#include "vc_result.h"
#include "visonic_map_table.h"

namespace vcore {

using MapType = visonic_map::Type;
using MapKind = visonic_map::Kind;
using MapNamed = visonic_map::Named;

// The widest setting any map holds is 512 bits.
inline constexpr size_t kMapMaxBytes = 64;
// Room for any decoded text and its closing zero. The longest is two hex digits per byte.
inline constexpr size_t kMapTextBytes = 2 * kMapMaxBytes + 1;
// Room for any key, base key or menu path the generator packs.
inline constexpr size_t kMapNameBytes = 192;

// ---------------------------------------------------------------- the gate, with no map

// Panel memory is addressed with 16 bits. An address past it has no meaning of its own:
// whoever puts it on the wire cuts it down, or the panel wraps it, and it then names
// memory inside the space. So the gate refuses any range that is not wholly inside.
inline constexpr uint32_t kMapAddressSpace = 0x10000;

// True when any byte of [addr, addr + nbytes) holds a code on every panel (the download
// code), or the range is not wholly inside panel memory. A compile-time constant of the
// build: it needs no table and no map.
constexpr bool map_gate_address(uint32_t addr, uint32_t nbytes) { return visonic_map::gate_address(addr, nbytes); }
// True for a B0 index or table id that holds a code, a password or a key on any panel, and
// for a number that is no index at all (past 16 bits). Such an index is never read or
// written, and a reply that carries one stays in the firmware.
constexpr bool map_gate_index(uint32_t index) { return index > 0xFFFF || visonic_map::gate_index(index); }

// ---------------------------------------------------------------- leave to reach a secret

// The capability a caller must show to be given the address of a secret, its decoded
// value, or bytes to write to it. It cannot be made by hand: it has no public constructor,
// and SecretGate::grant is the one place that hands one out. Without it every function
// here answers kSecret for a code, whatever else the caller passes.
class SecretPass {
 public:
  constexpr SecretPass(const SecretPass &) = default;

 private:
  friend class SecretGate;
  constexpr SecretPass() = default;
};

// The one place a SecretPass comes from. Every call names its reason, so every place in
// the firmware that reaches a secret is one line that can be searched for, and
// tests/native/negcompile/run.sh fails when a file that is not on its list asks.
// A new reason is added here and nowhere else, with the gate of
// docs/design/safety-gates.md that allows it.
class SecretGate {
 public:
  enum class Reason : uint8_t {
    // The table checks itself, or a test checks it against the reference. Nothing that is
    // reached leaves the function that asked.
    kTableCheck,
  };
  static constexpr SecretPass grant(Reason) { return SecretPass(); }
};

// The decisions of the gate, as pure functions of plain facts. The lookup functions below
// call these and nothing else decides. They take the ranges and routes as arguments, so
// a test can put any row to them, also rows that no baked-in map happens to hold.
namespace map_rules {

// True when [addr, addr + nbytes) is not wholly inside the panel's memory.
constexpr bool outside_memory(uint32_t addr, uint32_t nbytes) {
  return static_cast<uint64_t>(addr) + (nbytes != 0 ? nbytes : 1) > kMapAddressSpace;
}

// True when any byte of [addr, addr + nbytes) lies in one of `ranges`, or the range is
// not wholly inside the panel's memory.
constexpr bool touches(const visonic_map::AddrRange *ranges, unsigned count, uint32_t addr, uint32_t nbytes) {
  if (outside_memory(addr, nbytes))
    return true;
  const uint32_t end = addr + (nbytes != 0 ? nbytes : 1);
  for (unsigned n = 0; n < count; ++n) {
    if (addr < ranges[n].end && ranges[n].start < end)
      return true;
  }
  return false;
}

// The gate for a raw address. With no map nothing is known, so nothing may leave.
constexpr bool secret_address(bool have_map, const visonic_map::AddrRange *ranges, unsigned count, uint32_t addr,
                              uint32_t nbytes) {
  return !have_map || map_gate_address(addr, nbytes) || touches(ranges, count, addr, nbytes);
}

// The gate for a setting. Any one of three is enough: the map flags its row, its bytes
// are on a gate constant, or its bytes lie in a sensitive range of the map. The flag and
// the ranges are both asked on every call: neither answer rests on the other.
constexpr bool secret_setting(uint8_t row_flags, const visonic_map::AddrRange *ranges, unsigned count, uint32_t addr,
                              uint32_t nbytes) {
  return (row_flags & visonic_map::kFlagSensitive) != 0 || map_gate_address(addr, nbytes) ||
         touches(ranges, count, addr, nbytes);
}

// What a setting's route depends on.
struct RouteFacts {
  bool secret = true;             // what secret_setting said
  bool whole_byte = false;        // type BYTE, 8 bits wide, no bit offset
  uint16_t row = 0;               // its row in the table
  uint8_t number = 0;             // device number, 0 for a setting of the panel itself
  bool trust_unverified = false;  // the caller takes an index that is not proven on a panel
};
// Which index route a setting has, if any: the place in `routes`, or -1 for "by memory".
// A secret never goes by index. Nor does anything through an index the gate lists, an
// index that is not proven (unless trusted), or a route of the wrong shape: a table for
// a panel setting, a single index for a device's.
constexpr int index_route(const RouteFacts &facts, const visonic_map::B0Route *routes, unsigned count) {
  if (facts.secret || !facts.whole_byte)
    return -1;
  for (unsigned n = 0; n < count; ++n) {
    const visonic_map::B0Route &route = routes[n];
    if (route.row != facts.row)
      continue;
    if ((route.flags & visonic_map::kB0Verified) == 0 && !facts.trust_unverified)
      return -1;
    if (map_gate_index(route.index))
      return -1;
    const bool table = (route.flags & visonic_map::kB0Table) != 0;
    if (table != (facts.number != 0))
      return -1;
    return static_cast<int>(n);
  }
  return -1;
}

}  // namespace map_rules

// The name of the map a panel needs, "pmax_<type>_<revision>": what to add to the YAML's
// map list when PanelMap::find says kNoMap. Zero-ended. Returns the length it has, or
// needs when `cap` is too small.
size_t map_name_text(unsigned panel_type, unsigned revision, char *out, size_t cap);

// ---------------------------------------------------------------- one setting

// Names one setting of one map. A small value: keep it on the stack, never store it across
// a firmware update. `id` is the position in that map version and is only good as a page
// cursor. Anything kept outside the firmware uses the key.
//
// It does not say where the setting is. The address and the index come from map_access,
// which is where the gate stands. A MapSetting that came out of a failed Result is not
// valid(): every question about it has a safe answer and it reads as a secret.
class MapSetting {
 public:
  constexpr MapSetting() = default;

  uint16_t id = 0;
  uint16_t key_number = 0;  // the number inside the key, when the key has one
  uint8_t number = 0;       // device number from 1, or 0 for a setting of the panel itself
  uint8_t position = 0;     // which of the device's settings this is

  bool valid() const { return row_ != nullptr; }
  MapType type() const { return row_ != nullptr ? static_cast<MapType>(row_->type) : MapType::kByte; }
  MapKind kind() const { return run_ != nullptr ? static_cast<MapKind>(run_->kind) : MapKind::kNone; }
  MapNamed named() const { return row_ != nullptr ? static_cast<MapNamed>(row_->named) : MapNamed::kNotNamed; }
  uint16_t bits() const { return row_ != nullptr ? static_cast<uint16_t>(row_->bits & 0x0FFF) : uint16_t{0}; }
  uint8_t bitoff() const { return row_ != nullptr ? static_cast<uint8_t>(row_->bits >> 12) : uint8_t{0}; }
  // Bytes of panel memory the setting touches.
  uint16_t nbytes() const {
    const unsigned n = (static_cast<unsigned>(bitoff()) + bits() + 7u) / 8u;
    return static_cast<uint16_t>(n != 0 ? n : 1);
  }
  // True when it shares its bytes with other settings.
  bool partial() const { return bitoff() != 0 || bits() % 8 != 0; }
  // What the map's own flag says. The gate is map_is_secret, which asks more than the flag.
  bool flagged_sensitive() const { return row_ == nullptr || (row_->flags & visonic_map::kFlagSensitive) != 0; }
  bool show() const { return row_ != nullptr && (row_->flags & visonic_map::kFlagShow) != 0; }
  // Part of a device record: only enrol and remove change it.
  bool record_field() const { return row_ != nullptr && (row_->flags & visonic_map::kFlagRecord) != 0; }
  // False for the types that are read only here (device id, phone, PIN, network address).
  bool writable_type() const;

 private:
  friend struct MapInternals;  // the lookup code in vc_map.cpp, and nothing else

  const visonic_map::Map *map_ = nullptr;
  const visonic_map::Row *row_ = nullptr;
  const visonic_map::Run *run_ = nullptr;
  uint16_t addr_ = 0;  // address of the first byte, for this device
};

// Which settings a page holds.
struct MapPageFilter {
  bool shown_only = false;  // leave out the settings the map hides
  bool no_secrets = true;   // leave out codes and other secrets. A list holds them only when asked
  bool one_device = false;  // only the settings of `kind` `number`; kNone means the panel's own
  MapKind kind = MapKind::kNone;
  uint8_t number = 0;
};

// ---------------------------------------------------------------- one baked-in map

class PanelMap {
 public:
  constexpr PanelMap() = default;

  // How many maps this build holds.
  static unsigned baked();
  // Map number `index` of the build. kNoMap past the end.
  static Result<PanelMap> at(unsigned index);
  // The map for a panel. kNoMap when this build was not given one for it.
  static Result<PanelMap> find(unsigned panel_type, unsigned revision);

  // False for a PanelMap that came out of a failed Result. Every lookup on it gives kNoMap
  // and its gate refuses everything.
  bool valid() const { return map_ != nullptr; }
  uint8_t panel_type() const;
  uint8_t revision() const;
  // Number of settings. Ids run from 0 to size() - 1.
  uint16_t size() const;

  Result<MapSetting> by_id(uint32_t id) const;
  // By key, as the reference does it: the first setting with that key. If there is none,
  // stray whitespace in the asked key, then in the map's keys, is ignored.
  Result<MapSetting> by_key(const char *key) const;
  // By build-time name. `number` is 0 for a panel setting, else the zone number.
  Result<MapSetting> by_name(MapNamed name, unsigned number) const;

  // One page of settings in id order. `*cursor` is where to start (0 for the first page)
  // and is moved past what was looked at. Returns how many were written to `out`. The
  // listing is finished when a call returns fewer than `cap`. A page costs the work of its
  // own settings only: nothing is built for the pages before or after it.
  size_t page(uint16_t *cursor, const MapPageFilter &filter, MapSetting *out, size_t cap) const;
  // The next setting of one device (`kind` kNone: of the panel). Start with *cursor = 0.
  // kNotFound at the end.
  Result<MapSetting> next_of_device(MapKind kind, unsigned number, uint16_t *cursor) const;

  // True when any byte of [addr, addr + nbytes) lies in one of this map's sensitive
  // ranges, or the range is not wholly inside panel memory. The map's own answer,
  // without the constants of the gate.
  bool is_sensitive(uint32_t addr, uint32_t nbytes) const;
  // The gate for a raw address: a sensitive range of the map, or a gate constant, or a
  // range that is not wholly inside panel memory (it runs past the top, or its address
  // or length does not fit 16 bits). With no map it is true for every address.
  bool is_secret_address(uint32_t addr, uint32_t nbytes) const;
  // The gate for a B0 index or table id: one the gate lists, one that is no index at
  // all, or one that this map routes to memory which holds a secret. With no map it is
  // true for every index.
  bool is_secret_index(uint32_t index) const;

  // Device classes. Null when the map does not know the class or the prefix.
  const visonic_map::RfClass *rf_class(MapKind kind, unsigned class_byte) const;
  const visonic_map::RfClass *rf_class_for_prefix(MapKind kind, unsigned prefix) const;

 private:
  explicit constexpr PanelMap(const visonic_map::Map *map) : map_(map) {}

  const visonic_map::Map *map_ = nullptr;
};

// ---------------------------------------------------------------- questions about a setting

// The gate for a setting: flagged in the map, inside a sensitive range, or on a gate
// constant (map_rules::secret_setting). A setting that is not valid() is a secret.
bool map_is_secret(const MapSetting &s);

// Both write a zero-ended text and return the length it has, or needs when `cap` is too small.
size_t map_key_text(const MapSetting &s, char *out, size_t cap);
size_t map_base_text(const MapSetting &s, char *out, size_t cap);

uint16_t map_option_count(const MapSetting &s);
// Option n in menu order. 0 when n is past the end.
uint16_t map_option_value(const MapSetting &s, unsigned n);
bool map_is_option(const MapSetting &s, uint64_t value);
// False when the setting has no number range.
bool map_range_of(const MapSetting &s, int32_t *low, int32_t *high);

// Conditions under which the setting applies (any one is enough, none means always).
uint16_t map_condition_count(const MapSetting &s);
// Condition n: the setting to ask and the value it must have. kNotFound when the map has
// no such setting, which means that condition can never hold. `*value` is set either way.
Result<MapSetting> map_condition(const MapSetting &s, unsigned n, uint16_t *value);

// How to reach a setting on the panel.
enum class MapRoute : uint8_t {
  kMemory,       // read or write `nbytes` at `addr`, inside a download session
  kIndexScalar,  // B0 index `index`, no session needed
  kIndexTable,   // B0 table `index`, element `element`, no session needed
};
struct MapAccess {
  MapRoute route = MapRoute::kMemory;
  uint16_t addr = 0;     // always set: where the setting lives in panel memory
  uint16_t nbytes = 0;   // always set
  uint16_t index = 0;    // the B0 index or table id, for the two index routes
  uint16_t element = 0;  // the table element: device number minus one
  // Address of the device class byte, for the device id setting. 0 when there is none.
  uint16_t rf_class_addr = 0;
  // One past the last byte.
  uint32_t end() const { return static_cast<uint32_t>(addr) + nbytes; }
};
// THE ONLY WAY to learn where a setting is: its address, or the index to use.
// Without a pass a secret gives kSecret. With one it gives the address, and a secret
// always goes by memory, never by index. kNotFound for a setting that is not valid().
// An index that the index file does not mark as proven on a real panel is used only when
// the caller says so with MapTrust::kAlsoUnproven.
enum class MapTrust : uint8_t { kProvenOnly, kAlsoUnproven };
Result<MapAccess> map_access(const MapSetting &s, MapTrust trust = MapTrust::kProvenOnly);
Result<MapAccess> map_access(const MapSetting &s, const SecretPass &pass, MapTrust trust = MapTrust::kProvenOnly);

#if VISONIC_MAP_HAS_TEXT
// Display text, in builds made with the full variant.
const char *map_label(const MapSetting &s);
// "" when n is past the end.
const char *map_option_label(const MapSetting &s, unsigned n);
// The menu path, its parts separated by visonic_map::kMarkPathPart. Same return rule as map_key_text.
size_t map_path_text(const MapSetting &s, char *out, size_t cap);
// Null when the map gives the class no name.
const char *map_rf_class_name(const visonic_map::RfClass &cls);
#endif

// ---------------------------------------------------------------- values

// What decode and encode need to know about a setting. It can be built by hand, which is
// how the vectors of the reference are run, or taken from a setting with map_shape().
struct MapShape {
  MapType type = MapType::kByte;
  uint16_t bits = 8;
  uint8_t bitoff = 0;
  bool has_min = false;
  bool has_max = false;
  int64_t min = 0;
  int64_t max = 0;
  const uint16_t *options = nullptr;  // the legal numbers, or null when the setting is free
  uint16_t option_count = 0;
  // The display text of each option, in the same positions as `options`: offsets into the
  // string pool of the build. Null when there is none: a shape built by hand, or a build
  // made with the lean variant. With it, a value given as text may be the name of an option.
  const visonic_map::StrRef *option_labels = nullptr;

  uint16_t nbytes() const {
    const unsigned n = (static_cast<unsigned>(bitoff) + bits + 7u) / 8u;
    return static_cast<uint16_t>(n != 0 ? n : 1);
  }
  bool partial() const { return bitoff != 0 || bits % 8 != 0; }
};
MapShape map_shape(const MapSetting &s);

// A decoded value. A number for BYTE, BITS, BYTES and RFID. Text for every other type.
struct MapDecoded {
  bool is_text = false;
  uint64_t number = 0;
  uint16_t text_len = 0;  // without the closing zero
};
// Turn the bytes of a setting into its value. `raw` must be exactly shape.nbytes() long.
// Text goes to `text`, zero-ended. A buffer of kMapTextBytes holds any hex or code text.
// A name that holds bytes outside ASCII needs three bytes for each of them.
Result<MapDecoded> map_decode(const MapShape &shape, ByteView raw, char *text, size_t text_cap);

// A value to write. A number, true or false, or text.
struct MapValue {
  enum class Kind : uint8_t { kInt, kBool, kText };
  Kind kind = Kind::kInt;
  int64_t number = 0;          // kInt, or 0 and 1 for kBool
  const char *text = nullptr;  // kText: zero-ended

  static MapValue of_int(int64_t value) { return MapValue{Kind::kInt, value, nullptr}; }
  static MapValue of_bool(bool value) { return MapValue{Kind::kBool, value ? 1 : 0, nullptr}; }
  static MapValue of_text(const char *value) { return MapValue{Kind::kText, 0, value}; }
};
// The bytes to write so that the setting holds `value`. Returns their count, which is
// shape.nbytes(). `current` is what those bytes hold now, or null when not known. It is
// required for a setting that shares its bytes with others: only its own bits change.
// A number may also come as text ("12", " 7 ", "+3", "0x10"). Text that is not a number
// is taken as the name of an option, by the rule of map_option_by_label, when the shape
// carries the option names. Text that looks like a number is always the number.
Result<uint16_t> map_encode(const MapShape &shape, const MapValue &value, const ByteView *current, uint8_t *out,
                            size_t cap);

// The number of the option that `label` names. The rule is the reference's: letter case
// and the amount of whitespace do not matter, and a menu number in front of the option's
// text may be left out ("Perimeter" finds "6. Perimeter"). kBadValue when no option has
// that name, when more than one has, and in a build without display text (the lean
// variant), where no option has a name. ASCII letters are folded. Any other byte must
// match as it is.
Result<uint16_t> map_option_by_label(const MapSetting &s, const char *label);

// May `value` be written to this setting? The order of the refusals is the reference's:
// a secret (unless a pass is shown), a device record field, then the value itself.
Status map_check_write(const MapSetting &s, const MapValue &value);
Status map_check_write(const MapSetting &s, const MapValue &value, const SecretPass &pass);
// map_check_write, then map_encode.
Result<uint16_t> map_encode_setting(const MapSetting &s, const MapValue &value, const ByteView *current, uint8_t *out,
                                    size_t cap);
Result<uint16_t> map_encode_setting(const MapSetting &s, const MapValue &value, const ByteView *current,
                                    const SecretPass &pass, uint8_t *out, size_t cap);
// kSecret for a code unless a pass is shown, then map_decode.
Result<MapDecoded> map_decode_setting(const MapSetting &s, ByteView raw, char *text, size_t text_cap);
Result<MapDecoded> map_decode_setting(const MapSetting &s, ByteView raw, const SecretPass &pass, char *text,
                                      size_t text_cap);

// ---------------------------------------------------------------- self-test

struct MapSelfTest {
  uint16_t maps = 0;
  uint32_t settings = 0;  // settings looked at
  uint32_t checks = 0;
  uint32_t failures = 0;
  uint32_t table_id = 0;  // visonic_map::kTableId of this build
};
// Checks the tables of this build against themselves: every map is found by its panel type
// and revision, ids, keys and devices agree with each other, the gate holds with and
// without a map. With `every_setting` each setting is looked up by id and by key, which
// takes a few hundred milliseconds on a host. Without it a handful per map are.
MapSelfTest map_self_test(bool every_setting);

}  // namespace vcore
