// vtap: a passive two-wire serial tap for the bench capture. See bench/README.md.
//
// The component never transmits on a tap pin. Each tap pin is configured as an input with
// no pull resistor and is read by two independent paths:
//   1. a hardware UART (receive side only), with its own interrupt handler, and
//   2. an MCPWM capture channel that latches a timer on every edge.
// Everything received is sent to the Mac as a binary record stream (vtap_wire.h).
#pragma once

#include "esphome/core/component.h"

#ifdef USE_ESP32

namespace esphome {
namespace vtap {

class VtapComponent : public Component {
 public:
  void set_tap_pins(uint8_t a, uint8_t b) {
    this->tap_pin_[0] = a;
    this->tap_pin_[1] = b;
  }
  void set_output_baud(uint32_t baud) { this->output_baud_ = baud; }
  void set_initial_baud(uint32_t baud) { this->initial_baud_ = baud; }
  void set_test_pins(uint8_t a, uint8_t b) {
    this->test_pin_[0] = a;
    this->test_pin_[1] = b;
  }

  void setup() override;
  float get_setup_priority() const override { return setup_priority::HARDWARE; }

 protected:
  uint8_t tap_pin_[2]{0xFF, 0xFF};
  uint8_t test_pin_[2]{0xFF, 0xFF};
  uint32_t output_baud_{921600};
  uint32_t initial_baud_{9600};
};

}  // namespace vtap
}  // namespace esphome

#endif  // USE_ESP32
