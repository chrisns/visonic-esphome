// Mirrors the reference tree's settings map loader.
#include "vc_map.h"

#include <initializer_list>

namespace vcore {

namespace vm = visonic_map;

static_assert(vm::kFormatVersion == 1, "vc_map.cpp reads table format 1");
static_assert(vm::kMaxNameBytes < kMapNameBytes, "a key, base key or menu path would not fit kMapNameBytes");
static_assert(vm::kMaxSettingBytes <= kMapMaxBytes, "a setting is wider than kMapMaxBytes");

namespace {

// Whitespace as the reference's Python counts it, for the ASCII range.
bool is_space(char c) { return c == ' ' || (c >= '\t' && c <= '\r') || (c >= 0x1c && c <= 0x1f); }
bool is_digit(char c) { return c >= '0' && c <= '9'; }

int hex_value(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

// ---- walking the runs of a map

const vm::Run &run_at(const vm::Map &map, unsigned n) { return vm::kRuns[vm::kRunRefs[map.first_run + n]]; }
uint32_t size_of(const vm::Run &run) { return static_cast<uint32_t>(run.devices) * run.rows; }
const vm::Row &row_at(const vm::Run &run, unsigned position) { return vm::kRows[vm::kRefs[run.first_ref + position]]; }

}  // namespace

// The one friend of MapSetting. Everything in this file that needs what a MapSetting
// keeps to itself goes through here, so the address has one way out: map_access.
struct MapInternals {
  static MapSetting make(const vm::Map &map, const vm::Run &run, uint32_t first_id, unsigned device, unsigned position) {
    const vm::Row &row = row_at(run, position);
    MapSetting s;
    s.map_ = &map;
    s.row_ = &row;
    s.run_ = &run;
    s.id = static_cast<uint16_t>(first_id + device * run.rows + position);
    s.addr_ = static_cast<uint16_t>(row.addr + device * row.stride);
    s.key_number = static_cast<uint16_t>(row.key_start + device * row.key_step);
    s.number = run.kind == 0 ? uint8_t{0} : static_cast<uint8_t>(run.first_number + device);
    s.position = static_cast<uint8_t>(position);
    return s;
  }
  // Only for a setting that is valid().
  static const vm::Map &map(const MapSetting &s) { return *s.map_; }
  static const vm::Row &row(const MapSetting &s) { return *s.row_; }
  static uint16_t addr(const MapSetting &s) { return s.addr_; }
};

namespace {

MapSetting make(const vm::Map &map, const vm::Run &run, uint32_t first_id, unsigned device, unsigned position) {
  return MapInternals::make(map, run, first_id, device, position);
}
const vm::Row &row_of(const MapSetting &s) { return MapInternals::row(s); }
const vm::Map &map_of(const MapSetting &s) { return MapInternals::map(s); }
uint16_t addr_of(const MapSetting &s) { return MapInternals::addr(s); }
const vm::AddrRange *ranges_of(const vm::Map &map) { return &vm::kSensitiveRanges[map.first_sensitive]; }

// ---- text

// Writes into a caller buffer and keeps counting when it is full.
struct Writer {
  char *out;
  size_t cap;
  size_t used = 0;

  void put(char c) {
    if (used + 1 < cap)
      out[used] = c;
    ++used;
  }
  void put_number(uint32_t value) {
    char digits[10];
    unsigned n = 0;
    do {
      digits[n++] = static_cast<char>('0' + value % 10);
      value /= 10;
    } while (value != 0);
    while (n != 0)
      put(digits[--n]);
  }
  size_t finish() {
    if (cap != 0)
      out[used < cap ? used : cap - 1] = '\0';
    return used;
  }
};

// One text holds a key and its base key. Marks say which characters belong to one side
// only and where the number goes. This walks the text and gives one side's characters.
struct Side {
  const char *at;
  bool want_key;
  bool hidden = false;  // inside the part that belongs to the other side

  // '\0' at the end, kMarkNumber for the number slot, else a character.
  char next() {
    for (;;) {
      const char c = *at;
      if (c == '\0')
        return '\0';
      ++at;
      if (c == vm::kMarkKeyOpen) {
        hidden = !want_key;
      } else if (c == vm::kMarkBaseOpen) {
        hidden = want_key;
      } else if (c == vm::kMarkKeyClose || c == vm::kMarkBaseClose) {
        hidden = false;
      } else if (!hidden) {
        return c;
      }
    }
  }
};

size_t expand(const MapSetting &s, bool want_key, char *out, size_t cap) {
  Side side{&vm::kStrings[row_of(s).key], want_key};
  Writer w{out, cap};
  for (char c = side.next(); c != '\0'; c = side.next()) {
    if (c == vm::kMarkNumber) {
      w.put_number(s.key_number);
    } else {
      w.put(c);
    }
  }
  return w.finish();
}

// Does `asked` spell the key of this template? On a match *number is the number read from
// the slot (only set when the template has one).
bool match_key(const char *tmpl, const char *asked, bool skip_asked, bool skip_key, uint32_t *number) {
  Side side{tmpl, true};
  const char *p = asked;
  for (;;) {
    char c = side.next();
    while (skip_key && c != '\0' && c != vm::kMarkNumber && is_space(c))
      c = side.next();
    while (skip_asked && is_space(*p))
      ++p;
    if (c == '\0')
      return *p == '\0';
    if (c == vm::kMarkNumber) {
      uint32_t value = 0;
      unsigned digits = 0;
      char first = '\0';
      for (;;) {
        while (skip_asked && is_space(*p))
          ++p;
        if (!is_digit(*p))
          break;
        if (digits == 0)
          first = *p;
        if (++digits > 6)
          return false;
        value = value * 10 + static_cast<uint32_t>(*p - '0');
        ++p;
      }
      if (digits == 0 || (digits > 1 && first == '0'))
        return false;  // "007" is not "7"
      *number = value;
      continue;
    }
    if (*p != c)
      return false;
    ++p;
  }
}

bool find_key(const vm::Map &map, const char *key, bool skip_asked, bool skip_key, MapSetting *out) {
  uint32_t first_id = 0;
  for (unsigned r = 0; r < map.runs; ++r) {
    const vm::Run &run = run_at(map, r);
    bool found = false;
    unsigned best_device = 0;
    unsigned best_position = 0;
    uint32_t best_id = 0;
    for (unsigned position = 0; position < run.rows; ++position) {
      const vm::Row &row = row_at(run, position);
      uint32_t number = 0;
      if (!match_key(&vm::kStrings[row.key], key, skip_asked, skip_key, &number))
        continue;
      unsigned device = 0;
      if ((row.flags & vm::kFlagNumbered) != 0) {
        if (number < row.key_start || row.key_step == 0)
          continue;
        const uint32_t steps = number - row.key_start;
        if (steps % row.key_step != 0 || steps / row.key_step >= run.devices)
          continue;
        device = steps / row.key_step;
      }
      const uint32_t id = first_id + device * run.rows + position;
      if (!found || id < best_id) {
        found = true;
        best_id = id;
        best_device = device;
        best_position = position;
      }
    }
    if (found) {
      *out = make(map, run, first_id, best_device, best_position);
      return true;  // runs are in id order, so nothing later can come first
    }
    first_id += size_of(run);
  }
  return false;
}

bool in_ranges(const vm::Map &map, uint32_t addr, uint32_t nbytes) {
  return map_rules::touches(ranges_of(map), map.sensitive, addr, nbytes);
}

bool passes(const MapSetting &s, const MapPageFilter &filter) {
  if (filter.shown_only && !s.show())
    return false;
  if (filter.no_secrets && map_is_secret(s))
    return false;
  return true;
}

// ---- values

// Bit `index` of a little-endian byte string.
bool get_bit(const uint8_t *bytes, unsigned index) { return ((bytes[index / 8] >> (index % 8)) & 1u) != 0; }
void set_bit(uint8_t *bytes, unsigned index, bool on) {
  const uint8_t mask = static_cast<uint8_t>(1u << (index % 8));
  if (on) {
    bytes[index / 8] = static_cast<uint8_t>(bytes[index / 8] | mask);
  } else {
    bytes[index / 8] = static_cast<uint8_t>(bytes[index / 8] & static_cast<uint8_t>(~mask));
  }
}

bool is_int_type(MapType type) {
  return type == MapType::kByte || type == MapType::kBits || type == MapType::kBytes || type == MapType::kRfid;
}

bool known_type(MapType type) { return static_cast<uint8_t>(type) < vm::kTypeCount; }

// The types the reference refuses to write: their layout on a real panel is not proven,
// or (the device id) they are set by enrolment only.
bool read_only_type(MapType type) {
  return type == MapType::kRfid || type == MapType::kPhone || type == MapType::kPin || type == MapType::kIpString;
}

const char *skip_spaces(const char *p) {
  while (is_space(*p))
    ++p;
  return p;
}

// The end of `p` without its trailing whitespace.
const char *trimmed_end(const char *p) {
  const char *end = p;
  while (*end != '\0')
    ++end;
  while (end > p && is_space(end[-1]))
    --end;
  return end;
}

enum class Parsed : uint8_t { kNumber, kNotANumber, kTooLarge };

// A number written as text: optional sign, then decimal digits or 0x and hex digits, with
// whitespace allowed around it.
Parsed parse_int(const char *text, int64_t *out) {
  const char *p = skip_spaces(text);
  const char *end = trimmed_end(p);
  bool negative = false;
  if (p < end && (*p == '+' || *p == '-')) {
    negative = *p == '-';
    ++p;
  }
  unsigned base = 10;
  if (end - p >= 2 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
    base = 16;
    p += 2;
  }
  if (p == end)
    return Parsed::kNotANumber;
  uint64_t magnitude = 0;
  bool too_large = false;
  for (; p < end; ++p) {
    const int digit = base == 16 ? hex_value(*p) : (is_digit(*p) ? *p - '0' : -1);
    if (digit < 0)
      return Parsed::kNotANumber;
    if (magnitude > (static_cast<uint64_t>(INT64_MAX) - static_cast<uint64_t>(digit)) / base)
      too_large = true;
    else
      magnitude = magnitude * base + static_cast<uint64_t>(digit);
  }
  if (too_large)
    return Parsed::kTooLarge;
  *out = negative ? -static_cast<int64_t>(magnitude) : static_cast<int64_t>(magnitude);
  return Parsed::kNumber;
}

// ---- option names

#if VISONIC_MAP_HAS_TEXT
char fold(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

// Are two texts the same label? Letter case does not count, whitespace at either end does
// not count, and any run of whitespace inside counts as one space.
bool same_label(const char *a, const char *b) {
  a = skip_spaces(a);
  b = skip_spaces(b);
  for (;;) {
    const bool gap_a = is_space(*a);
    const bool gap_b = is_space(*b);
    if (gap_a || gap_b) {
      // A gap in one text is a gap, or the end, in the other.
      a = skip_spaces(a);
      b = skip_spaces(b);
      if (*a == '\0' || *b == '\0')
        return *a == '\0' && *b == '\0';
      if (!gap_a || !gap_b)
        return false;
      continue;
    }
    if (*a == '\0' || *b == '\0')
      return *a == '\0' && *b == '\0';
    if (fold(*a) != fold(*b))
      return false;
    ++a;
    ++b;
  }
}

// An option's text without the menu number in front of it: "6. Perimeter" and
// "12.Non-Alarm" lose theirs, "7.2V" does not. Returns the text itself when there is none.
const char *without_ordinal(const char *text) {
  const char *p = skip_spaces(text);
  if (!is_digit(*p))
    return text;
  while (is_digit(*p))
    ++p;
  p = skip_spaces(p);
  if (*p != '.')
    return text;
  ++p;
  if (is_space(*p))
    return skip_spaces(p);
  // No space after the dot: a number only if what follows is there and is not a digit.
  return *p != '\0' && !is_digit(*p) ? p : text;
}

#endif  // VISONIC_MAP_HAS_TEXT

// The option of `shape` that `label` names. The whole texts are tried first. Only when
// none fits are they tried without their menu numbers. One hit is the answer. None, or
// more than one, is refused.
Result<uint16_t> option_by_label(const MapShape &shape, const char *label) {
#if VISONIC_MAP_HAS_TEXT
  if (shape.option_labels == nullptr || label == nullptr)
    return Status::kBadValue;
  for (int pass = 0; pass < 2; ++pass) {
    unsigned hits = 0;
    uint16_t found = 0;
    for (unsigned n = 0; n < shape.option_count; ++n) {
      const char *text = &vm::kStrings[shape.option_labels[n]];
      if (same_label(pass == 0 ? text : without_ordinal(text), label)) {
        ++hits;
        found = shape.options[n];
      }
    }
    if (hits == 1)
      return found;
    if (hits > 1)
      return Status::kBadValue;  // the name fits more than one option
  }
#else
  (void) shape;
  (void) label;
#endif
  return Status::kBadValue;
}

bool in_options(const MapShape &shape, uint64_t value) {
  for (unsigned n = 0; n < shape.option_count; ++n) {
    if (shape.options[n] == value)
      return true;
  }
  return false;
}

Status check_range(const MapShape &shape, int64_t value) {
  if (shape.has_min && value < shape.min)
    return Status::kBadValue;
  if (shape.has_max && value > shape.max)
    return Status::kBadValue;
  return Status::kOk;
}

// The number a value stands for, for BYTE, BITS and BYTES.
Result<uint64_t> to_number(const MapShape &shape, const MapValue &value) {
  int64_t number = 0;
  switch (value.kind) {
    case MapValue::Kind::kBool: {
      // True and false only for an on/off setting, never as 1 and 0 of a wider choice.
      bool on_off = shape.bits == 1;
      if (!on_off && shape.option_count != 0) {
        on_off = true;
        for (unsigned n = 0; n < shape.option_count; ++n)
          on_off = on_off && shape.options[n] <= 1;
      }
      if (!on_off)
        return Status::kBadValue;
      number = value.number != 0 ? 1 : 0;
      break;
    }
    case MapValue::Kind::kInt:
      number = value.number;
      break;
    case MapValue::Kind::kText: {
      if (value.text == nullptr)
        return Status::kBadValue;
      const Parsed parsed = parse_int(value.text, &number);
      if (parsed == Parsed::kTooLarge)
        return Status::kBadValue;
      if (parsed == Parsed::kNotANumber) {
        // Not a number, so it is the name of an option or it is nothing.
        const Result<uint16_t> named = option_by_label(shape, value.text);
        if (!named.ok())
          return named.status;
        number = named.value;
      }
      break;
    }
  }
  if (number < 0)
    return Status::kBadValue;
  const uint64_t wide = static_cast<uint64_t>(number);
  if (shape.bits < 64 && (wide >> shape.bits) != 0)
    return Status::kBadValue;
  if (shape.option_count != 0) {
    if (!in_options(shape, wide))
      return Status::kBadValue;
  } else if (check_range(shape, number) != Status::kOk) {
    return Status::kBadValue;
  }
  return wide;
}

// "HH:MM" with one or two digits each side and whitespace allowed anywhere around them.
bool parse_time(const char *text, uint8_t *hour, uint8_t *minute) {
  const char *p = skip_spaces(text);
  unsigned parts[2] = {0, 0};
  for (unsigned part = 0; part < 2; ++part) {
    unsigned digits = 0;
    while (is_digit(*p) && digits < 2) {
      parts[part] = parts[part] * 10 + static_cast<unsigned>(*p - '0');
      ++p;
      ++digits;
    }
    if (digits == 0)
      return false;
    p = skip_spaces(p);
    if (part == 0) {
      if (*p != ':')
        return false;
      p = skip_spaces(p + 1);
    }
  }
  if (*p != '\0' || parts[0] > 23 || parts[1] > 59)
    return false;
  *hour = static_cast<uint8_t>(parts[0]);
  *minute = static_cast<uint8_t>(parts[1]);
  return true;
}

}  // namespace

bool MapSetting::writable_type() const { return known_type(type()) && !read_only_type(type()); }

// ---------------------------------------------------------------- finding

size_t map_name_text(unsigned panel_type, unsigned revision, char *out, size_t cap) {
  Writer w{out, cap};
  for (const char *p = "pmax_"; *p != '\0'; ++p)
    w.put(*p);
  w.put_number(panel_type);
  w.put('_');
  w.put_number(revision);
  return w.finish();
}

unsigned PanelMap::baked() { return vm::kMapsCount; }

Result<PanelMap> PanelMap::at(unsigned index) {
  if (index >= vm::kMapsCount)
    return Status::kNoMap;
  return PanelMap(&vm::kMaps[index]);
}

Result<PanelMap> PanelMap::find(unsigned panel_type, unsigned revision) {
  for (uint32_t n = 0; n < vm::kMapsCount; ++n) {
    if (vm::kMaps[n].panel_type == panel_type && vm::kMaps[n].revision == revision)
      return PanelMap(&vm::kMaps[n]);
  }
  return Status::kNoMap;
}

uint8_t PanelMap::panel_type() const { return map_ != nullptr ? map_->panel_type : uint8_t{0}; }
uint8_t PanelMap::revision() const { return map_ != nullptr ? map_->revision : uint8_t{0}; }
uint16_t PanelMap::size() const { return map_ != nullptr ? map_->settings : uint16_t{0}; }

Result<MapSetting> PanelMap::by_id(uint32_t id) const {
  if (map_ == nullptr)
    return Status::kNoMap;
  if (id >= map_->settings)
    return Status::kNotFound;
  uint32_t first_id = 0;
  for (unsigned r = 0; r < map_->runs; ++r) {
    const vm::Run &run = run_at(*map_, r);
    const uint32_t offset = id - first_id;
    if (offset < size_of(run))
      return make(*map_, run, first_id, offset / run.rows, offset % run.rows);
    first_id += size_of(run);
  }
  return Status::kNotFound;
}

Result<MapSetting> PanelMap::by_key(const char *key) const {
  if (map_ == nullptr)
    return Status::kNoMap;
  if (key == nullptr)
    return Status::kNotFound;
  MapSetting found;
  if (find_key(*map_, key, false, false, &found)     // exactly as asked
      || find_key(*map_, key, true, false, &found)   // the asked key without its whitespace
      || find_key(*map_, key, true, true, &found))   // and the map's keys without theirs
    return found;
  return Status::kNotFound;
}

Result<MapSetting> PanelMap::by_name(MapNamed name, unsigned number) const {
  if (map_ == nullptr)
    return Status::kNoMap;
  if (name == MapNamed::kNotNamed)
    return Status::kNotFound;
  uint32_t first_id = 0;
  for (unsigned r = 0; r < map_->runs; first_id += size_of(run_at(*map_, r)), ++r) {
    const vm::Run &run = run_at(*map_, r);
    unsigned device = 0;
    if (number == 0) {
      if (run.kind != 0)
        continue;
    } else {
      if (run.kind != static_cast<uint8_t>(MapKind::kZone))
        continue;
      if (number < run.first_number || number - run.first_number >= run.devices)
        continue;
      device = number - run.first_number;
    }
    for (unsigned position = 0; position < run.rows; ++position) {
      if (row_at(run, position).named == static_cast<uint8_t>(name))
        return make(*map_, run, first_id, device, position);
    }
  }
  return Status::kNotFound;
}

size_t PanelMap::page(uint16_t *cursor, const MapPageFilter &filter, MapSetting *out, size_t cap) const {
  if (map_ == nullptr || cursor == nullptr || out == nullptr || cap == 0)
    return 0;
  size_t count = 0;
  uint32_t id = *cursor;
  uint32_t first_id = 0;
  for (unsigned r = 0; r < map_->runs && count < cap; ++r) {
    const vm::Run &run = run_at(*map_, r);
    const uint32_t size = size_of(run);
    if (id >= first_id + size) {
      first_id += size;
      continue;
    }
    uint32_t offset = id > first_id ? id - first_id : 0;
    if (filter.one_device) {
      // A run that is not this device's kind, or does not reach its number, is passed
      // over whole. Inside a run the walk goes straight to the device and ends after it.
      const bool has_device = run.kind == static_cast<uint8_t>(filter.kind) &&
                              (run.kind == 0 ? filter.number == 0
                                             : filter.number >= run.first_number &&
                                                   static_cast<unsigned>(filter.number - run.first_number) < run.devices);
      if (!has_device) {
        offset = size;
      } else if (run.kind != 0) {
        const uint32_t start = static_cast<uint32_t>(filter.number - run.first_number) * run.rows;
        if (offset < start)
          offset = start;
        if (offset >= start + run.rows)
          offset = size;
      }
    }
    for (; offset < size && count < cap; ++offset) {
      if (filter.one_device && run.kind != 0 &&
          offset / run.rows != static_cast<uint32_t>(filter.number - run.first_number)) {
        offset = size;
        break;
      }
      const MapSetting s = make(*map_, run, first_id, offset / run.rows, offset % run.rows);
      if (passes(s, filter))
        out[count++] = s;
    }
    id = first_id + offset;
    first_id += size;
  }
  if (id > map_->settings)
    id = map_->settings;
  *cursor = static_cast<uint16_t>(id);
  return count;
}

Result<MapSetting> PanelMap::next_of_device(MapKind kind, unsigned number, uint16_t *cursor) const {
  if (map_ == nullptr)
    return Status::kNoMap;
  if (cursor == nullptr || number > 255 || (kind == MapKind::kNone) != (number == 0))
    return Status::kNotFound;
  MapPageFilter filter;
  filter.no_secrets = false;  // a device's own list names every one of its settings
  filter.one_device = true;
  filter.kind = kind;
  filter.number = static_cast<uint8_t>(number);
  MapSetting found;
  if (page(cursor, filter, &found, 1) == 1)
    return found;
  return Status::kNotFound;
}

// ---------------------------------------------------------------- the gate

bool PanelMap::is_sensitive(uint32_t addr, uint32_t nbytes) const {
  return map_ != nullptr && in_ranges(*map_, addr, nbytes);
}

bool PanelMap::is_secret_address(uint32_t addr, uint32_t nbytes) const {
  if (map_ == nullptr)
    return true;  // nothing is known about this panel's memory, so nothing may leave
  return map_rules::secret_address(true, ranges_of(*map_), map_->sensitive, addr, nbytes);
}

bool PanelMap::is_secret_index(uint32_t index) const {
  if (map_ == nullptr || map_gate_index(index))
    return true;
  // An index the gate does not list, which this map sends to memory that holds a secret.
  // The generator refuses to write such a route. This is the same question asked again.
  const vm::B0Route *routes = &vm::kB0Routes[map_->first_b0];
  for (unsigned n = 0; n < map_->b0; ++n) {
    if (routes[n].index != index)
      continue;
    uint32_t first_id = 0;
    for (unsigned r = 0; r < map_->runs; first_id += size_of(run_at(*map_, r)), ++r) {
      const vm::Run &run = run_at(*map_, r);
      for (unsigned position = 0; position < run.rows; ++position) {
        if (vm::kRefs[run.first_ref + position] != routes[n].row)
          continue;
        for (unsigned device = 0; device < run.devices; ++device) {
          if (map_is_secret(make(*map_, run, first_id, device, position)))
            return true;
        }
      }
    }
  }
  return false;
}

bool map_is_secret(const MapSetting &s) {
  if (!s.valid())
    return true;  // a setting that names nothing is given nothing
  const vm::Map &map = map_of(s);
  return map_rules::secret_setting(row_of(s).flags, ranges_of(map), map.sensitive, addr_of(s), s.nbytes());
}

// ---------------------------------------------------------------- device classes

const vm::RfClass *PanelMap::rf_class(MapKind kind, unsigned class_byte) const {
  if (map_ == nullptr)
    return nullptr;
  const vm::RfClass *classes = &vm::kRfClasses[map_->first_rf];
  for (unsigned n = 0; n < map_->rf; ++n) {
    if (classes[n].kind == static_cast<uint8_t>(kind) && classes[n].cls == class_byte)
      return &classes[n];
  }
  return nullptr;
}

const vm::RfClass *PanelMap::rf_class_for_prefix(MapKind kind, unsigned prefix) const {
  if (map_ == nullptr || prefix > 999)
    return nullptr;
  const vm::RfClass *classes = &vm::kRfClasses[map_->first_rf];
  for (unsigned n = 0; n < map_->rf; ++n) {
    if (classes[n].kind == static_cast<uint8_t>(kind) && classes[n].prefix == prefix)
      return &classes[n];
  }
  return nullptr;
}

// ---------------------------------------------------------------- about a setting

size_t map_key_text(const MapSetting &s, char *out, size_t cap) {
  return s.valid() ? expand(s, true, out, cap) : Writer{out, cap}.finish();
}
size_t map_base_text(const MapSetting &s, char *out, size_t cap) {
  return s.valid() ? expand(s, false, out, cap) : Writer{out, cap}.finish();
}

uint16_t map_option_count(const MapSetting &s) {
  return !s.valid() || row_of(s).options == vm::kNone ? uint16_t{0} : vm::kOptionValues[row_of(s).options];
}

uint16_t map_option_value(const MapSetting &s, unsigned n) {
  return n < map_option_count(s) ? vm::kOptionValues[row_of(s).options + 1 + n] : uint16_t{0};
}

bool map_is_option(const MapSetting &s, uint64_t value) {
  const unsigned count = map_option_count(s);
  for (unsigned n = 0; n < count; ++n) {
    if (map_option_value(s, n) == value)
      return true;
  }
  return false;
}

bool map_range_of(const MapSetting &s, int32_t *low, int32_t *high) {
  if (!s.valid() || row_of(s).range == 0xFF)
    return false;
  *low = vm::kRanges[row_of(s).range].low;
  *high = vm::kRanges[row_of(s).range].high;
  return true;
}

uint16_t map_condition_count(const MapSetting &s) {
  return !s.valid() || row_of(s).show_if == vm::kNone ? uint16_t{0} : vm::kConditions[row_of(s).show_if];
}

Result<MapSetting> map_condition(const MapSetting &s, unsigned n, uint16_t *value) {
  *value = 0;
  if (n >= map_condition_count(s))
    return Status::kNotFound;
  const uint16_t ref = vm::kConditions[row_of(s).show_if + 1 + 2 * n];
  *value = vm::kConditions[row_of(s).show_if + 2 + 2 * n];
  if (ref == vm::kNone)
    return Status::kNotFound;
  const vm::Map &map = map_of(s);
  uint32_t first_id = 0;
  if ((ref & vm::kRefRelative) != 0) {
    // A setting of the same device, by its position among the device's settings.
    const uint32_t id = static_cast<uint32_t>(s.id) - s.position + (ref & 0x7FFFu);
    for (unsigned r = 0; r < map.runs; ++r) {
      const vm::Run &run = run_at(map, r);
      if (id - first_id < size_of(run))
        return make(map, run, first_id, (id - first_id) / run.rows, (id - first_id) % run.rows);
      first_id += size_of(run);
    }
    return Status::kNotFound;
  }
  // A panel setting, named by its row: the first place the map lists that row.
  for (unsigned r = 0; r < map.runs; first_id += size_of(run_at(map, r)), ++r) {
    const vm::Run &run = run_at(map, r);
    if (run.kind != 0)
      continue;
    for (unsigned position = 0; position < run.rows; ++position) {
      if (vm::kRefs[run.first_ref + position] == ref)
        return make(map, run, first_id, 0, position);
    }
  }
  return Status::kNotFound;
}

namespace {

// Where a setting is. `may_reach_secret` is true only on the path that was shown a pass.
Result<MapAccess> access_of(const MapSetting &s, bool may_reach_secret, MapTrust trust) {
  if (!s.valid())
    return Status::kNotFound;
  const bool secret = map_is_secret(s);
  if (secret && !may_reach_secret)
    return Status::kSecret;
  const vm::Map &map = map_of(s);
  const vm::Row &row = row_of(s);
  MapAccess access;
  access.addr = addr_of(s);
  access.nbytes = s.nbytes();
  access.rf_class_addr = row.rf_class != 0 ? static_cast<uint16_t>(access.addr + row.rf_class) : uint16_t{0};
  map_rules::RouteFacts facts;
  facts.secret = secret;
  facts.whole_byte = s.type() == MapType::kByte && s.bits() == 8 && s.bitoff() == 0;
  facts.row = static_cast<uint16_t>(&row - vm::kRows);
  facts.number = s.number;
  facts.trust_unverified = trust == MapTrust::kAlsoUnproven;
  const vm::B0Route *routes = &vm::kB0Routes[map.first_b0];
  const int n = map_rules::index_route(facts, routes, map.b0);
  if (n >= 0) {
    const bool table = (routes[n].flags & vm::kB0Table) != 0;
    access.route = table ? MapRoute::kIndexTable : MapRoute::kIndexScalar;
    access.index = routes[n].index;
    access.element = table ? static_cast<uint16_t>(s.number - 1) : uint16_t{0};
  }
  return access;
}

}  // namespace

Result<MapAccess> map_access(const MapSetting &s, MapTrust trust) { return access_of(s, false, trust); }
Result<MapAccess> map_access(const MapSetting &s, const SecretPass &, MapTrust trust) { return access_of(s, true, trust); }

#if VISONIC_MAP_HAS_TEXT

const char *map_label(const MapSetting &s) { return s.valid() ? &vm::kStrings[row_of(s).label] : ""; }

const char *map_option_label(const MapSetting &s, unsigned n) {
  return n < map_option_count(s) ? &vm::kStrings[vm::kOptionLabels[row_of(s).options + 1 + n]] : "";
}

size_t map_path_text(const MapSetting &s, char *out, size_t cap) {
  Writer w{out, cap};
  if (!s.valid())
    return w.finish();
  for (const char *p = &vm::kStrings[row_of(s).path]; *p != '\0'; ++p) {
    if (*p == vm::kMarkNumber) {
      w.put_number(s.number);
    } else {
      w.put(*p);
    }
  }
  return w.finish();
}

const char *map_rf_class_name(const vm::RfClass &cls) { return cls.name != 0 ? &vm::kStrings[cls.name] : nullptr; }

#endif  // VISONIC_MAP_HAS_TEXT

// ---------------------------------------------------------------- values

MapShape map_shape(const MapSetting &s) {
  MapShape shape;
  shape.type = s.type();
  shape.bits = s.bits();
  shape.bitoff = s.bitoff();
  int32_t low = 0;
  int32_t high = 0;
  if (map_range_of(s, &low, &high)) {
    shape.has_min = true;
    shape.has_max = true;
    shape.min = low;
    shape.max = high;
  }
  shape.option_count = map_option_count(s);
  shape.options = shape.option_count != 0 ? &vm::kOptionValues[row_of(s).options + 1] : nullptr;
#if VISONIC_MAP_HAS_TEXT
  shape.option_labels = shape.option_count != 0 ? &vm::kOptionLabels[row_of(s).options + 1] : nullptr;
#endif
  return shape;
}

Result<MapDecoded> map_decode(const MapShape &shape, ByteView raw, char *text, size_t text_cap) {
  // The size is checked first, whatever the type, as the reference does.
  if (raw.size != shape.nbytes() || raw.size > kMapMaxBytes + 1)
    return Status::kBadValue;
  MapDecoded decoded;
  Writer w{text, text != nullptr ? text_cap : 0};
  static const char kHex[] = "0123456789abcdef";
  switch (shape.type) {
    case MapType::kByte:
    case MapType::kBits:
    case MapType::kBytes:
    case MapType::kRfid: {
      if (shape.bits > 64)
        return Status::kNotSupported;
      // The field inside the little-endian number that its bytes form.
      uint64_t number = 0;
      for (unsigned bit = 0; bit < shape.bits; ++bit) {
        if (get_bit(raw.data, shape.bitoff + bit))
          number |= uint64_t{1} << bit;
      }
      decoded.number = number;
      return decoded;
    }
    case MapType::kTime: {
      if (raw.size != 2 || shape.partial())
        return Status::kNotSupported;
      // Two plain bytes, hour then minute. Not range checked: it reports what is there.
      for (unsigned part = 0; part < 2; ++part) {
        if (part == 1)
          w.put(':');
        if (raw[part] < 10)
          w.put('0');
        w.put_number(raw[part]);
      }
      break;
    }
    case MapType::kString: {
      // ASCII, padded with zero bytes. An erased field is all 0xFF. Cut at the first zero,
      // then at the first 0xFF before it.
      size_t length = raw.size;
      for (const uint8_t stop : {uint8_t{0x00}, uint8_t{0xFF}}) {
        for (size_t n = 0; n < length; ++n) {
          if (raw[n] == stop) {
            length = n;
            break;
          }
        }
      }
      while (length > 0 && raw[length - 1] < 0x80 && is_space(static_cast<char>(raw[length - 1])))
        --length;
      for (size_t n = 0; n < length; ++n) {
        if (raw[n] < 0x80) {
          w.put(static_cast<char>(raw[n]));
        } else {
          // Not ASCII: the replacement character, as UTF-8.
          w.put(static_cast<char>(0xEF));
          w.put(static_cast<char>(0xBF));
          w.put(static_cast<char>(0xBD));
        }
      }
      break;
    }
    case MapType::kCode:
    case MapType::kCodeHex:
    case MapType::kAccount:
    case MapType::kPin:
    case MapType::kPhone:
      // The digits in reading order, two per byte.
      for (size_t n = 0; n < raw.size; ++n) {
        w.put(kHex[raw[n] >> 4]);
        w.put(kHex[raw[n] & 0x0F]);
      }
      break;
    case MapType::kIpString: {
      // Six bytes read as twelve decimal digits in four groups. Anything else stays hex.
      bool dotted = raw.size == 6;
      for (size_t n = 0; n < raw.size; ++n)
        dotted = dotted && (raw[n] >> 4) < 10 && (raw[n] & 0x0F) < 10;
      for (size_t n = 0; n < raw.size; ++n) {
        if (dotted && n % 3 == 0 && n != 0)
          w.put('.');
        w.put(kHex[raw[n] >> 4]);
        if (dotted && n % 3 == 1)
          w.put('.');
        w.put(kHex[raw[n] & 0x0F]);
      }
      break;
    }
  }
  if (!known_type(shape.type))
    return Status::kNotSupported;
  decoded.is_text = true;
  if (w.used + 1 > w.cap)
    return Status::kOverflow;
  w.finish();
  decoded.text_len = static_cast<uint16_t>(w.used);
  return decoded;
}

Result<uint16_t> map_encode(const MapShape &shape, const MapValue &value, const ByteView *current, uint8_t *out,
                            size_t cap) {
  const MapType type = shape.type;
  if (!known_type(type) || read_only_type(type))
    return Status::kNotSupported;
  const uint16_t nbytes = shape.nbytes();
  if (current != nullptr && current->size != nbytes)
    return Status::kBadValue;
  if (nbytes > kMapMaxBytes + 1)
    return Status::kNotSupported;

  if (is_int_type(type)) {
    if (shape.bits > 64)
      return Status::kNotSupported;
    const Result<uint64_t> number = to_number(shape, value);
    if (!number.ok())
      return number.status;
    if (shape.partial() && current == nullptr)
      return Status::kBadValue;  // the neighbours' bits are not known
    if (out == nullptr || cap < nbytes)
      return Status::kOverflow;
    for (unsigned n = 0; n < nbytes; ++n)
      out[n] = shape.partial() ? (*current)[n] : uint8_t{0};
    for (unsigned bit = 0; bit < shape.bits; ++bit)
      set_bit(out, shape.bitoff + bit, ((number.value >> bit) & 1u) != 0);
    return nbytes;
  }

  if (shape.partial())
    return Status::kNotSupported;
  if (out == nullptr || cap < nbytes)
    return Status::kOverflow;
  const char *text = value.kind == MapValue::Kind::kText ? value.text : nullptr;

  if (type == MapType::kTime) {
    if (nbytes != 2)
      return Status::kNotSupported;
    if (text == nullptr || !parse_time(text, &out[0], &out[1]))
      return Status::kBadValue;
    return nbytes;
  }

  if (type == MapType::kString) {
    if (text == nullptr)
      return Status::kBadValue;
    // One zero byte always stays at the end: whether the panel needs it is not known.
    size_t length = 0;
    for (; text[length] != '\0'; ++length) {
      const unsigned char c = static_cast<unsigned char>(text[length]);
      if (c < 0x20 || c > 0x7E || length + 1 > static_cast<size_t>(nbytes) - 1)
        return Status::kBadValue;
      out[length] = c;
    }
    for (size_t n = length; n < nbytes; ++n)
      out[n] = 0;
    return nbytes;
  }

  // CODE, CODE_HEX and ACCOUNT: digits in reading order, two per byte.
  const size_t width = static_cast<size_t>(nbytes) * 2;
  char digits[2 * (kMapMaxBytes + 1)];
  if (type == MapType::kCode && value.kind == MapValue::Kind::kInt) {
    if (value.number < 0)
      return Status::kBadValue;
    // The number in decimal, with zeros in front up to the width.
    uint64_t rest = static_cast<uint64_t>(value.number);
    for (size_t n = width; n > 0; --n) {
      digits[n - 1] = static_cast<char>('0' + rest % 10);
      rest /= 10;
    }
    if (rest != 0)
      return Status::kBadValue;
  } else {
    if (text == nullptr)
      return Status::kBadValue;  // true and false are not codes
    const char *p = skip_spaces(text);
    const char *end = trimmed_end(p);
    if (static_cast<size_t>(end - p) != width)
      return Status::kBadValue;
    for (size_t n = 0; n < width; ++n) {
      const bool fits = type == MapType::kCode ? is_digit(p[n]) : hex_value(p[n]) >= 0;
      if (!fits)
        return Status::kBadValue;
      digits[n] = p[n];
    }
  }
  if (type == MapType::kCode && (shape.has_min || shape.has_max)) {
    // The digits as one number, for the range. More than 18 digits is past any limit.
    int64_t number = 0;
    bool huge = false;
    for (size_t n = 0; n < width; ++n) {
      if (number > (INT64_MAX - 9) / 10)
        huge = true;
      else
        number = number * 10 + (digits[n] - '0');
    }
    if (huge ? shape.has_max : check_range(shape, number) != Status::kOk)
      return Status::kBadValue;
  }
  for (size_t n = 0; n < nbytes; ++n)
    out[n] = static_cast<uint8_t>(hex_value(digits[2 * n]) * 16 + hex_value(digits[2 * n + 1]));
  return nbytes;
}

Result<uint16_t> map_option_by_label(const MapSetting &s, const char *label) {
  return option_by_label(map_shape(s), label);
}

namespace {

Status check_write(const MapSetting &s, const MapValue &value, bool may_reach_secret) {
  if (!s.valid())
    return Status::kNotFound;
  if (!may_reach_secret && map_is_secret(s))
    return Status::kSecret;
  if (s.record_field())
    return Status::kDeviceRecord;
  // The value rules are those of encode. The bytes there now do not matter for them.
  uint8_t scratch[kMapMaxBytes + 1];
  const uint8_t zeros[kMapMaxBytes + 1] = {};
  const uint16_t nbytes = s.nbytes();
  if (nbytes > sizeof(scratch))
    return Status::kNotSupported;
  const ByteView current(zeros, nbytes);
  return map_encode(map_shape(s), value, &current, scratch, sizeof(scratch)).status;
}

Result<uint16_t> encode_setting(const MapSetting &s, const MapValue &value, const ByteView *current,
                                bool may_reach_secret, uint8_t *out, size_t cap) {
  if (!s.valid())
    return Status::kNotFound;
  if (!may_reach_secret && map_is_secret(s))
    return Status::kSecret;
  if (s.record_field())
    return Status::kDeviceRecord;
  return map_encode(map_shape(s), value, current, out, cap);
}

Result<MapDecoded> decode_setting(const MapSetting &s, ByteView raw, bool may_reach_secret, char *text,
                                  size_t text_cap) {
  if (!s.valid())
    return Status::kNotFound;
  if (!may_reach_secret && map_is_secret(s))
    return Status::kSecret;
  return map_decode(map_shape(s), raw, text, text_cap);
}

}  // namespace

Status map_check_write(const MapSetting &s, const MapValue &value) { return check_write(s, value, false); }
Status map_check_write(const MapSetting &s, const MapValue &value, const SecretPass &) {
  return check_write(s, value, true);
}

Result<uint16_t> map_encode_setting(const MapSetting &s, const MapValue &value, const ByteView *current, uint8_t *out,
                                    size_t cap) {
  return encode_setting(s, value, current, false, out, cap);
}
Result<uint16_t> map_encode_setting(const MapSetting &s, const MapValue &value, const ByteView *current,
                                    const SecretPass &, uint8_t *out, size_t cap) {
  return encode_setting(s, value, current, true, out, cap);
}

Result<MapDecoded> map_decode_setting(const MapSetting &s, ByteView raw, char *text, size_t text_cap) {
  return decode_setting(s, raw, false, text, text_cap);
}
Result<MapDecoded> map_decode_setting(const MapSetting &s, ByteView raw, const SecretPass &, char *text,
                                      size_t text_cap) {
  return decode_setting(s, raw, true, text, text_cap);
}

// ---------------------------------------------------------------- self-test

namespace {

struct Tally {
  MapSelfTest result;
  void check(bool ok) {
    result.checks++;
    if (!ok)
      result.failures++;
  }
};

bool same_text(const char *a, const char *b) {
  while (*a != '\0' && *a == *b) {
    ++a;
    ++b;
  }
  return *a == *b;
}

#if VISONIC_MAP_HAS_TEXT
// A display text lies inside the string pool and ends there.
bool text_in_pool(const char *text) {
  if (text < vm::kStrings || text >= vm::kStrings + vm::kStringsSize)
    return false;
  while (text < vm::kStrings + vm::kStringsSize && *text != '\0')
    ++text;
  return text < vm::kStrings + vm::kStringsSize;
}
#endif

void test_setting(Tally &tally, const PanelMap &map, uint32_t id) {
  const Result<MapSetting> found = map.by_id(id);
  tally.check(found.ok() && found.value.id == id);
  if (!found.ok())
    return;
  const MapSetting &s = found.value;
  tally.result.settings++;
  // Its key leads back to it, or to an earlier setting with the same key.
  char key[kMapNameBytes];
  char other[kMapNameBytes];
  const size_t length = map_key_text(s, key, sizeof(key));
  tally.check(length > 0 && length < sizeof(key));
  const Result<MapSetting> again = map.by_key(key);
  tally.check(again.ok() && again.value.id <= s.id);
  if (again.ok()) {
    map_key_text(again.value, other, sizeof(other));
    tally.check(same_text(key, other));
  }
  tally.check(map_base_text(s, other, sizeof(other)) > 0);
  // The gate: a flagged setting is refused, and so is its address.
  const SecretPass pass = SecretGate::grant(SecretGate::Reason::kTableCheck);
  const Result<MapAccess> where = map_access(s, pass);
  tally.check(where.ok() && where.value.nbytes == s.nbytes());
  if (s.flagged_sensitive())
    tally.check(map_is_secret(s) && where.ok() && map.is_secret_address(where.value.addr, where.value.nbytes));
  tally.check(map_access(s).ok() == !map_is_secret(s));
  // Whatever the route, it never names an index the gate lists, and a secret has none.
  if (where.ok() && where.value.route != MapRoute::kMemory)
    tally.check(!map_is_secret(s) && !map.is_secret_index(where.value.index));
  tally.check((s.kind() == MapKind::kNone) == (s.number == 0));
  // A write is refused for a secret before its value is looked at, and bytes of the
  // right size decode unless the type has no decoder for that shape.
  tally.check((map_check_write(s, MapValue::of_int(0)) == Status::kSecret) == map_is_secret(s));
  const uint8_t zeros[kMapMaxBytes + 1] = {};
  char text[kMapTextBytes];
  const Status decoded = map_decode_setting(s, ByteView(zeros, s.nbytes()), pass, text, sizeof(text)).status;
  tally.check(decoded == Status::kOk || decoded == Status::kNotSupported);
  int32_t low = 0;
  int32_t high = 0;
  if (map_range_of(s, &low, &high))
    tally.check(low <= high);
  // A condition asks a setting of this map, or one the map does not have.
  uint16_t value = 0;
  for (unsigned n = 0; n < map_condition_count(s); ++n) {
    const Result<MapSetting> asked = map_condition(s, n, &value);
    tally.check(asked.ok() ? asked.value.id < map.size() : asked.status == Status::kNotFound);
  }
  // The device class byte of a device id leads to a class table of that kind, if the map has one.
  if (where.ok() && where.value.rf_class_addr != 0) {
    for (unsigned cls = 0; cls < 4; ++cls) {
      const vm::RfClass *known = map.rf_class(s.kind(), cls);
      if (known == nullptr)
        continue;
      tally.check(known->prefix == vm::kNone || map.rf_class_for_prefix(s.kind(), known->prefix) != nullptr);
#if VISONIC_MAP_HAS_TEXT
      const char *name = map_rf_class_name(*known);
      tally.check(name == nullptr || text_in_pool(name));
#endif
    }
  }
#if VISONIC_MAP_HAS_TEXT
  tally.check(text_in_pool(map_label(s)) && map_path_text(s, other, sizeof(other)) < sizeof(other));
  for (unsigned n = 0; n < map_option_count(s); ++n)
    tally.check(text_in_pool(map_option_label(s, n)));
#endif
}

}  // namespace

MapSelfTest map_self_test(bool every_setting) {
  Tally tally;
  tally.result.table_id = vm::kTableId;
  // The gate's constants hold with no map in hand.
  const PanelMap none;
  tally.check(map_gate_address(vm::kDownloadCodeAddr, vm::kDownloadCodeBytes));
  tally.check(!map_gate_address(static_cast<uint32_t>(vm::kDownloadCodeAddr) + vm::kDownloadCodeBytes, 1));
  tally.check(map_gate_index(vm::kGateIndexes[0]) && !map_gate_index(0));
  tally.check(none.is_secret_address(0, 1) && none.is_secret_index(0) && !none.valid());
  // An address that does not fit panel memory, or a range that runs past its top.
  tally.check(map_gate_address(kMapAddressSpace + vm::kDownloadCodeAddr, 1) && map_gate_address(0xFFF0, 0x220));
  tally.check(map_gate_index(0x10000u + vm::kGateIndexes[0]));
  // A setting that names nothing is a secret, has no address and decodes to nothing.
  const MapSetting nothing;
  tally.check(!nothing.valid() && map_is_secret(nothing) && map_access(nothing).status == Status::kNotFound);
  tally.check(none.by_id(0).status == Status::kNoMap && none.by_key("X").status == Status::kNoMap);
  tally.check(PanelMap::at(PanelMap::baked()).status == Status::kNoMap);

  for (unsigned index = 0; index < PanelMap::baked(); ++index) {
    const Result<PanelMap> at = PanelMap::at(index);
    tally.check(at.ok());
    if (!at.ok())
      continue;
    const PanelMap map = at.value;
    tally.result.maps++;
    const Result<PanelMap> found = PanelMap::find(map.panel_type(), map.revision());
    tally.check(found.ok() && found.value.size() == map.size() && map.size() > 0);
    tally.check(map.is_secret_address(vm::kDownloadCodeAddr, 1));
    tally.check(map.is_secret_address(kMapAddressSpace, 1) && map.is_secret_address(0xFFFF, 2));
    tally.check(map.is_secret_index(vm::kGateIndexes[0]));
    tally.check(map.by_id(map.size()).status == Status::kNotFound);

    // Paging covers every id once, in order.
    uint16_t cursor = 0;
    uint32_t walked = 0;
    MapSetting page[8];
    MapPageFilter everything;
    everything.no_secrets = false;
    for (size_t got = map.page(&cursor, everything, page, 8); got != 0; got = map.page(&cursor, everything, page, 8)) {
      for (size_t n = 0; n < got; ++n)
        tally.check(static_cast<size_t>(page[n].id) == walked + n);
      walked += static_cast<uint32_t>(got);
    }
    tally.check(walked == map.size() && cursor == map.size());

    if (every_setting) {
      for (uint32_t id = 0; id < map.size(); ++id)
        test_setting(tally, map, id);
    } else {
      const uint32_t last = map.size() > 0 ? map.size() - 1u : 0;
      for (const uint32_t id : {uint32_t{0}, last / 3, last / 2, last})
        test_setting(tally, map, id);
    }
    tally.check(map.rf_class_for_prefix(MapKind::kZone, 1000) == nullptr);
  }
  return tally.result;
}

}  // namespace vcore
