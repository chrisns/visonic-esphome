#pragma once
// A model of the ESP-IDF UART driver as ESPHome installs it, for the panel UART adapter
// (components/visonic/va_serial_esp32.cpp, built here with USE_ESP32 against ./shim).
//
// The receive ring holds rx_ring bytes. What the panel sends while it is full is dropped, and
// nothing says so: ESPHome installs the driver with no event queue (uart_component_esp_idf.cpp,
// uart_driver_install(..., 0, nullptr, ...)), so the FIFO overflow event of the IDF goes
// nowhere. The adapter is the only place that can notice the ring filling up.
#include <cstddef>
#include <cstdint>

namespace uartfake {

void reset(size_t rx_ring, size_t tx_ring);
// The panel sends `n` bytes now. Returns how many fitted in the ring; the rest are lost.
size_t panel_sends(size_t n);
// The transmit ring drains by `n` bytes (the shifter sent them).
void tx_drain(size_t n);
void advance_us(int64_t us);
size_t rx_lost();
size_t tx_queued();

bool logged(const char *needle);
int count_logged(const char *needle);
void clear_log();
void print_log();

}  // namespace uartfake
