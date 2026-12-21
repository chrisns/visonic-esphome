#pragma once
// Records: what the core keeps across restarts, on top of the raw Store.
// Contract: docs/design/core-contracts.md, "Storage".
//
// A stored record is  magic(1) version(1) length(1) payload(size) crc16(2, low byte first).
// The checksum covers the key as well, so a record copied under another key does not pass.

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

#include "vc_bytes.h"
#include "vc_ports.h"
#include "vc_result.h"

namespace vcore {

// Every record the firmware stores. Append only: a value is a storage key for the life
// of the product and is never reused for something else.
enum class RecordId : uint8_t {
  kSelfTest = 1,     // a boot counter, written only in the host self-test
  kZoneTable = 2,    // `zone_table`: per slot, enrolled or not, and the shape. 64 bytes
  kMsgId = 3,        // `msgid`: the cloud message id mark. 2 bytes
  kBaud = 4,         // `baud`: the rate that last worked on the panel line. 1 byte
  kLoginBudget = 5,  // `login_budget`: the token count. 1 byte
  kStoreMark = 6,    // `store_mark`: written once, after the first login budget. 1 byte
  // 7 is `job_marker`, designed and not built (docs/design/options-and-state.md section 6)
  kFirstBoot = 8,    // `first_boot`: written at first flash, never by the firmware. 1 byte
};

inline constexpr size_t kRecordOverhead = 5;
inline constexpr size_t kMaxRecordPayload = Store::kMaxBytes - kRecordOverhead;  // 250

struct RecordSpec {
  RecordId id;
  uint8_t version;  // layout version, from 1. Raise it when the meaning of the bytes changes
  uint8_t size;     // payload bytes. Fixed for the life of the id: a new size needs a new id
};

// The key a record is stored under. Fixed, and unrelated to any entity name.
constexpr uint32_t store_key(RecordId id) { return 0x56434F00u | static_cast<uint32_t>(id); }

// Read a record into `out` (spec.size bytes).
//   kOk          a sound record of this version
//   kBlank       nothing stored
//   kCorrupt     stored and not sound, or of a version newer than `spec.version`
//   kOldVersion  sound, of an older version. `out` holds its payload and `*version` says which
// `version` may be nullptr.
Status load_record(Store &store, const RecordSpec &spec, uint8_t *out, uint8_t *version);

// Write a record and sync. kOk means it is durable.
Status save_record(Store &store, const RecordSpec &spec, const uint8_t *payload);

// A record type: a plain struct with no padding, a spec, and a stated default.
// `fallback(why)` is what the firmware runs on when there is no usable record. `why` is
// kBlank, kCorrupt or kOldVersion, so a type can answer "unknown" where "empty" would be wrong.
template<typename R>
concept StoreRecord = std::is_trivially_copyable_v<R> && std::has_unique_object_representations_v<R> &&
                      sizeof(R) <= kMaxRecordPayload && requires(Status why) {
                        { R::kSpec } -> std::convertible_to<RecordSpec>;
                        { R::fallback(why) } -> std::same_as<R>;
                      };

template<typename R> struct Loaded {
  R value;       // the stored record, or the type's fallback
  Status state;  // kOk, kBlank, kCorrupt or kOldVersion
  bool stored() const { return state == Status::kOk; }
};

template<StoreRecord R> Loaded<R> load(Store &store) {
  static_assert(R::kSpec.size == sizeof(R), "the spec's size is the size of the struct");
  uint8_t bytes[sizeof(R)];
  const Status state = load_record(store, R::kSpec, bytes, nullptr);
  if (state != Status::kOk)
    return Loaded<R>{R::fallback(state), state};
  Loaded<R> out{R::fallback(Status::kBlank), Status::kOk};
  std::memcpy(&out.value, bytes, sizeof(R));
  return out;
}

template<StoreRecord R> Status save(Store &store, const R &record) {
  static_assert(R::kSpec.size == sizeof(R), "the spec's size is the size of the struct");
  uint8_t bytes[sizeof(R)];
  std::memcpy(bytes, &record, sizeof(R));
  return save_record(store, R::kSpec, bytes);
}

// CRC-16/CCITT-FALSE (polynomial 0x1021, start 0xFFFF), continued from `crc`.
uint16_t crc16(ByteView bytes, uint16_t crc = 0xFFFF);

}  // namespace vcore
