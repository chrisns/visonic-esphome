#pragma once
// The records the firmware keeps across restarts (four, and the mark that stands beside
// the login budget), and what it runs on when one of them is missing or damaged. Names, payloads and defaults: docs/design/options-and-state.md
// section 6 and docs/design/INDEX.md section 11. Storage rules: docs/design/core-contracts.md
// section 9.
//
// Nothing else is stored: no allow flag, no option, no code, no key, no panel id, no alarm
// state. Each record has one RecordId and one size, both fixed for life. A layout that
// needs another size takes a new RecordId.
//
// Every type here gives a value for every state a read can end in. The value alone is safe
// to act on, so code that forgets to look at the state still fails the right way:
//   zone_table    not known: every slot is shown, none is hidden (never "no zones")
//   msgid         not known: start from the YAML's cloud.start_id
//   baud          not known: try 9600 first, then 38400
//   login_budget  an empty bucket, unless the store proves a new device: no budget, no
//                 store_mark, and a sound first_boot marker written at first flash (see below)
//
// This header only holds the records. Who writes them, and when, belongs to the roles that
// own them (the master, the cloud role, the line scheduler) and comes with those roles.

#include <cstddef>
#include <cstdint>

#include "vc_result.h"
#include "vc_store.h"

namespace vcore {

// True for a boot that must show `Store reset`: the record was not read as a sound record
// of this version.
constexpr bool record_was_reset(Status state) { return state != Status::kOk; }

// ---------------------------------------------------------------- zone_table

inline constexpr size_t kZoneSlots = 64;  // the most zones a PowerMaster-30 has

// What a slot shows (docs/design/ha-surface.md section 3.2). The numbers are stored, so
// they are never changed or reused. 0 is "not enrolled", so that a record of zeros hides
// every slot only when somebody wrote it on purpose.
enum class ZoneShape : uint8_t {
  kNotEnrolled = 0,
  kContact = 1,
  kTrigger = 2,
  kContactTrigger = 3,
  kNone = 4,     // enrolled, and it has neither a state nor a trigger (a repeater)
  kUnknown = 5,  // enrolled, type not known
};

struct ZoneTableRecord {
  uint8_t slot[kZoneSlots];  // a ZoneShape for each slot, slot 1 first

  static constexpr RecordSpec kSpec{RecordId::kZoneTable, 1, kZoneSlots};
  // Blank, damaged or of another layout: nobody knows the zones. That is not "no zones".
  // Home Assistant deletes an entity that disappears, so every slot is shown until the
  // zone list has been read from the panel.
  static ZoneTableRecord fallback(Status) {
    ZoneTableRecord all{};
    for (size_t n = 0; n < kZoneSlots; n++)
      all.slot[n] = static_cast<uint8_t>(ZoneShape::kUnknown);
    return all;
  }

  // The shape of zone `zone` (from 1). A zone outside the table, or a stored number that
  // is no shape, reads as unknown: shown, never hidden.
  ZoneShape shape(unsigned zone) const {
    if (zone < 1 || zone > kZoneSlots)
      return ZoneShape::kUnknown;
    const uint8_t stored = slot[zone - 1];
    return stored <= static_cast<uint8_t>(ZoneShape::kUnknown) ? static_cast<ZoneShape>(stored) : ZoneShape::kUnknown;
  }
  bool shown(unsigned zone) const { return shape(zone) != ZoneShape::kNotEnrolled; }
  void set(unsigned zone, ZoneShape shape_now) {
    if (zone >= 1 && zone <= kZoneSlots)
      slot[zone - 1] = static_cast<uint8_t>(shape_now);
  }
};

// ---------------------------------------------------------------- msgid

struct MsgIdRecord {
  uint16_t mark;  // 1 to 9999. 0: no mark

  static constexpr RecordSpec kSpec{RecordId::kMsgId, 1, 2};
  static MsgIdRecord fallback(Status) { return MsgIdRecord{0}; }

  // The id to start from: the mark, or the YAML's cloud.start_id when there is no usable
  // mark (blank, damaged, or a number no message id can have).
  uint16_t first_id(uint16_t start_id) const { return mark >= 1 && mark <= 9999 ? mark : start_id; }
};

// ---------------------------------------------------------------- baud

struct BaudRecord {
  uint8_t code;  // 1: 9600. 2: 38400. Anything else: not known

  static constexpr RecordSpec kSpec{RecordId::kBaud, 1, 1};
  static BaudRecord fallback(Status) { return BaudRecord{0}; }

  static constexpr uint32_t kLow = 9600;
  static constexpr uint32_t kHigh = 38400;
  static BaudRecord of(uint32_t baud) { return BaudRecord{static_cast<uint8_t>(baud == kLow ? 1 : baud == kHigh ? 2 : 0)}; }
  bool known() const { return code == 1 || code == 2; }
  // The rate to try first, and the one to try after it. Not known: 9600, then 38400.
  uint32_t first() const { return code == 2 ? kHigh : kLow; }
  uint32_t second() const { return code == 2 ? kLow : kHigh; }
};

// ---------------------------------------------------------------- login_budget, its mark and the first-boot marker

// The budget must tell a new device (a full bucket) from one that lost its record (an
// empty one, gate G-N17). The record alone cannot: the ESP32's store drops a damaged
// record, and a store that cannot be opened, or that ESPHome erased because it could not
// open it, reads as never written. So "nothing there" is never taken as "new". A full
// bucket needs positive proof, kept in two more records:
//
//   store_mark   written once, after the first budget record has become durable, never again
//   first_boot   written fresh by the first-flash step, never by the firmware, which only
//                spends it after the first budget and the mark (FirstBootRecord).
//                On host that is tools/first_boot.py on the preference file before the
//                first run. On the ESP32 it is an NVS image flashed with the factory
//                binary, designed and not built: until it is, a new ESP32 starts empty and
//                has its first token after one refill step
//
//   budget sound                                   its value
//   budget damaged or another layout               empty
//   budget missing, store_mark there (any state)   LOST: empty. The store held a budget
//   budget missing, no mark, first_boot sound      a new device: full
//   budget missing, no mark, no sound first_boot   UNKNOWN: empty. A store erased whole, a
//                                                  store that cannot be opened, or a device
//                                                  nobody marked at its first flash
//
// What is left: a reset after the first budget was synced and before the marker was
// spent, followed by the loss of the budget and the mark, reads as new once more. That is
// only reachable from the first-flash state, inside the first save.
//
// Use load_login_budget and save_login_budget and nothing else. Read by itself, with
// load<LoginBudgetRecord>, the record has no "full": every fallback is an empty bucket.

struct LoginBudgetRecord {
  uint8_t tokens;  // tokens left, or kFull

  static constexpr uint8_t kFull = 0xFF;  // as many as the bucket holds, whatever its size in this build
  static constexpr RecordSpec kSpec{RecordId::kLoginBudget, 1, 1};
  // Whatever the reason there is no sound record: an empty bucket. Only load_login_budget,
  // which has asked the mark and the first-boot marker, can say that a device is new.
  static LoginBudgetRecord fallback(Status) { return LoginBudgetRecord{0}; }

  // Tokens left in a bucket that holds `cap`.
  uint8_t left(uint8_t cap) const { return tokens > cap ? cap : tokens; }
};

struct StoreMarkRecord {
  uint8_t written;  // always kWritten. What counts is that the record is there

  static constexpr uint8_t kWritten = 0x5A;
  static constexpr RecordSpec kSpec{RecordId::kStoreMark, 1, 1};
  static StoreMarkRecord fallback(Status) { return StoreMarkRecord{0}; }
};

// The first-boot marker. Only a sound record holding kFresh counts. The firmware never
// writes kFresh, so no boot of the firmware can make a store look new. It writes kSpent
// once, after the first budget and the mark are durable.
struct FirstBootRecord {
  uint8_t value;

  static constexpr uint8_t kFresh = 0xF1;
  static constexpr uint8_t kSpent = 0x00;  // written by save_login_budget once the mark is durable
  static constexpr RecordSpec kSpec{RecordId::kFirstBoot, 1, 1};
  static FirstBootRecord fallback(Status) { return FirstBootRecord{0}; }
  bool fresh() const { return value == kFresh; }
};

// The budget as the table above reads it. `state` is kOk for a sound record, kBlank for a
// device the store proves new (the value is a full bucket), and kCorrupt or kOldVersion
// for everything else (the value is an empty bucket). A lost or unknown record is kCorrupt.
inline Loaded<LoginBudgetRecord> load_login_budget(Store &store) {
  const Loaded<LoginBudgetRecord> budget = load<LoginBudgetRecord>(store);
  if (budget.state != Status::kBlank)
    return budget;  // sound, or there and unusable: the fallback is already empty
  if (load<StoreMarkRecord>(store).state != Status::kBlank)
    return Loaded<LoginBudgetRecord>{LoginBudgetRecord{0}, Status::kCorrupt};  // it was written once, and is gone
  const Loaded<FirstBootRecord> first = load<FirstBootRecord>(store);
  if (!first.stored() || !first.value.fresh())
    return Loaded<LoginBudgetRecord>{LoginBudgetRecord{0}, Status::kCorrupt};  // nothing proves a new device
  return Loaded<LoginBudgetRecord>{LoginBudgetRecord{LoginBudgetRecord::kFull}, Status::kBlank};
}

// What the first-flash step writes. The firmware never calls this: the native tests do,
// as the host tool and the factory image will.
inline Status mark_first_boot(Store &store) { return save(store, FirstBootRecord{FirstBootRecord::kFresh}); }

// Write the budget, and after the first one the mark, and then spend the first-boot
// marker. kOk means the budget is durable, the mark is there and the marker no longer says
// fresh. Each step is synced before the next, so a mark never stands beside a budget that
// was not written, and the marker is spent only once the mark is durable. Spending the
// marker can only make the store look less new, never more.
inline Status save_login_budget(Store &store, LoginBudgetRecord record) {
  const Status saved = save(store, record);
  if (saved != Status::kOk)
    return saved;
  if (load<StoreMarkRecord>(store).state != Status::kOk) {
    const Status marked = save(store, StoreMarkRecord{StoreMarkRecord::kWritten});
    if (marked != Status::kOk)
      return marked;
  }
  const Loaded<FirstBootRecord> first = load<FirstBootRecord>(store);
  if (first.stored() && first.value.fresh())
    return save(store, FirstBootRecord{FirstBootRecord::kSpent});
  return Status::kOk;
}

static_assert(StoreRecord<ZoneTableRecord> && StoreRecord<MsgIdRecord> && StoreRecord<BaudRecord> &&
              StoreRecord<LoginBudgetRecord> && StoreRecord<StoreMarkRecord> && StoreRecord<FirstBootRecord>);

}  // namespace vcore
