#pragma once
// The small adapters: clock, random numbers and the log, over ESPHome.

#include "esphome/components/visonic_core/vc_ports.h"

namespace esphome::visonic {

class EspClock final : public vcore::Clock {
 public:
  // ESPHome's 64-bit millisecond clock: time since boot, never wraps, never steps.
  vcore::ms_t now_ms() override;
  // The system clock, which an ESPHome time platform sets. Valid once it reads a date
  // that a clock with no source cannot show (it starts in 1970).
  vcore::WallTime wall() override;
};

class EspRandom final : public vcore::Random {
 public:
  uint32_t next_u32() override;
};

// Core log lines go to ESPHome's logger under the tag "visonic.core".
class EspLog final : public vcore::Log {
 public:
  void text(vcore::LogLevel level, const char *message) override;
  void number(vcore::LogLevel level, const char *what, int64_t value) override;
  void frame(vcore::LogLevel level, const char *what, const vcore::RedactedFrame &frame) override;
};

}  // namespace esphome::visonic
