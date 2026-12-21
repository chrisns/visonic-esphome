#pragma once
// Status and Result: how the core reports failure. There are no exceptions and no RTTI.
//
// Every Python `raise` in the code this is ported from becomes one Status value. A function
// that can fail returns a Status, or a Result<T> when it also has something to hand back.
// Contract: docs/design/core-contracts.md, "Error handling".

#include <cstdint>
#include <type_traits>

namespace vcore {

// One list for the whole core, so a Result stays one byte wider than its value.
// Rules for later packages: append only, never reuse or reorder, and add the name in
// vc_result.cpp (the switch there has no default, so a missing name fails the build).
enum class Status : uint8_t {
  kOk = 0,
  kTimeout,      // a wait ran out of time
  kCancelled,    // the caller gave the operation up
  kNoMemory,     // no coroutine frame was to be had
  kQueueFull,    // a fixed-capacity queue or table is full
  kOverflow,     // the bytes do not fit the buffer they were meant for
  kBadArgument,  // the caller broke the function's stated limits
  kBusy,         // the resource is in use: try again later
  kLinkDown,     // the transport cannot carry anything right now
  kRefused,      // a guard said no (a non-loopback address on host, observer mode, ...)
  kBlank,        // store: nothing was ever written under this key
  kCorrupt,      // store: the record is there and fails its own checks
  kOldVersion,   // store: a sound record of an earlier layout version
  kFailed,       // the other side reported an error that has no closer match
  kNoMap,        // settings: this build holds no map for the panel's type and revision
  kNotFound,     // settings: no setting, device or device class by that key, id or number
  kSecret,       // settings: a code or another secret. It is never read out, shown or logged
  kDeviceRecord, // settings: part of a device record. Enrol or remove the device instead
  kBadValue,     // settings: a value the map does not allow, or bytes of the wrong size
  kNotSupported, // settings: a type that cannot be decoded, or cannot be written
  kMalformed,    // codecs: bytes or text that do not parse as the frame or field they claim to be
  kNoDecrypt,    // codecs: an encrypted region that does not decrypt to a well formed one (wrong key, damage)
};

const char *status_name(Status status);

// A value or a failure, never both. `value` is only meaningful when ok().
template<typename T> struct [[nodiscard]] Result {
  static_assert(std::is_trivially_copyable_v<T>, "a Result carries small plain values only");

  Status status;
  T value;

  Result(Status failure) : status(failure), value() {}  // NOLINT: implicit, so `return Status::kTimeout;` reads well
  Result(T v) : status(Status::kOk), value(v) {}        // NOLINT: implicit, so `return count;` reads well

  bool ok() const { return status == Status::kOk; }
};

}  // namespace vcore
