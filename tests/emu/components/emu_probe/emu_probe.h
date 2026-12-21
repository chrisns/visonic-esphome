#pragma once

#include "esphome/core/component.h"

namespace esphome::emu_probe {

// See __init__.py. Runs on the loop task like every component; its loop() is called once per
// pass of the main loop, so the time between two calls is the time the loop stood still.
class EmuProbe : public Component {
 public:
  void set_report_every(uint32_t ms) { this->report_every_ms_ = ms; }
  void set_settle(uint32_t ms) { this->settle_ms_ = ms; }
  void set_wall_clock(uint32_t unix_s) { this->wall_clock_s_ = unix_s; }
  void setup() override;
  void loop() override;
  // Early, so that it reports during the boot hold too (the visonic hub holds setup for up to
  // 20 s until the first panel state; components set up before it keep running).
  float get_setup_priority() const override { return setup_priority::BUS; }

 protected:
  void report_();

  uint32_t report_every_ms_{5000};
  uint32_t settle_ms_{20000};
  uint32_t last_us_{0};
  uint32_t last_report_ms_{0};
  uint32_t max_gap_us_{0};          // since boot
  uint32_t max_gap_settled_us_{0};  // since settle_ms_ after boot
  uint32_t passes_{0};
  uint32_t reports_{0};
  uint32_t wall_clock_s_{0};  // 0: leave the system clock alone
};

}  // namespace esphome::emu_probe
