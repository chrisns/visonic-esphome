#pragma once
// Stand-in for ESPHome's IDFUARTComponent in the UART model build: the calls
// va_serial_esp32.cpp makes, answered by the model of fake_uart.cpp, with the IDF driver's
// behaviour: a receive ring of rx_buffer_size bytes that drops what does not fit (no event
// queue: ESPHome installs the driver without one), and a transmit ring.
#include <cstddef>
#include <cstdint>

#include "driver/uart.h"

namespace esphome::uart {

class IDFUARTComponent {
 public:
  size_t available();
  bool read_array(uint8_t *data, size_t len);
  size_t available_for_write();
  void write_array(const uint8_t *data, size_t len);
  uint32_t get_baud_rate() const;
  void set_baud_rate(uint32_t baud);
  esp_err_t apply_settings_live();
  uint8_t get_hw_serial_number() { return 1; }
  size_t get_rx_buffer_size();
};

}  // namespace esphome::uart
