#pragma once
// Time types. Contract: docs/design/core-contracts.md, "Clocks".

#include <cstdint>

namespace vcore {

// Monotonic milliseconds since the adapter's clock started. 64 bit: it does not wrap.
// Every interval, deadline and timeout in the core is one of these.
using ms_t = uint64_t;

// The calendar clock. It can be wrong or unset, and it can jump, so it never measures an
// interval. Check `valid` before using `unix_s`.
struct WallTime {
  int64_t unix_s = 0;
  bool valid = false;
  // fixm (review 2 F3): local time minus UTC, in seconds, at `unix_s`. The panel keeps local
  // time. The adapter takes it from the time zone of the `time:` component.
  int32_t local_offset_s = 0;
};

}  // namespace vcore
