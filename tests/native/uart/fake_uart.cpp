// The model of fake_uart.h.
#include "fake_uart.h"

#include <cstdarg>
#include <cstdio>
#include <deque>
#include <string>
#include <vector>

#include "driver/uart.h"
#include "esp_timer.h"
#include "esphome/components/uart/uart_component_esp_idf.h"

namespace uartfake {
namespace {
struct Model {
  size_t rx_ring = 2048;
  size_t tx_ring = 512;
  std::deque<uint8_t> rx;
  size_t lost = 0;
  size_t tx = 0;
  uint32_t baud = 38400;
  int64_t now_us = 1000000;
  uint8_t next = 0;
};
Model &m() {
  static Model model;
  return model;
}
std::vector<std::string> &lines() {
  static std::vector<std::string> l;
  return l;
}
}  // namespace

void reset(size_t rx_ring, size_t tx_ring) {
  m() = Model{};
  m().rx_ring = rx_ring;
  m().tx_ring = tx_ring;
}
size_t panel_sends(size_t n) {
  size_t fitted = 0;
  for (size_t i = 0; i < n; i++) {
    if (m().rx.size() >= m().rx_ring) {
      m().lost++;
      continue;
    }
    m().rx.push_back(m().next++);
    fitted++;
  }
  return fitted;
}
void tx_drain(size_t n) { m().tx = n >= m().tx ? 0 : m().tx - n; }
void advance_us(int64_t us) { m().now_us += us; }
size_t rx_lost() { return m().lost; }
size_t tx_queued() { return m().tx; }

void log_line(char level, const char *tag, const char *format, ...) {
  char text[512];
  va_list args;
  va_start(args, format);
  std::vsnprintf(text, sizeof(text), format, args);
  va_end(args);
  lines().push_back(std::string(1, level) + " [" + tag + "] " + text);
}
bool logged(const char *needle) { return count_logged(needle) > 0; }
int count_logged(const char *needle) {
  int n = 0;
  for (const auto &line : lines())
    n += line.find(needle) != std::string::npos ? 1 : 0;
  return n;
}
void clear_log() { lines().clear(); }
void print_log() {
  for (const auto &line : lines())
    std::printf("    log: %s\n", line.c_str());
}

}  // namespace uartfake

int64_t esp_timer_get_time() { return uartfake::m().now_us; }
esp_err_t uart_wait_tx_done(uart_port_t, TickType_t) { return uartfake::m().tx == 0 ? ESP_OK : ESP_ERR_TIMEOUT; }

namespace esphome::uart {
size_t IDFUARTComponent::available() { return uartfake::m().rx.size(); }
bool IDFUARTComponent::read_array(uint8_t *data, size_t len) {
  if (len > uartfake::m().rx.size())
    return false;  // the real one would wait up to 20 ms here: the adapter must never ask for more
  for (size_t i = 0; i < len; i++) {
    data[i] = uartfake::m().rx.front();
    uartfake::m().rx.pop_front();
  }
  return true;
}
size_t IDFUARTComponent::available_for_write() { return uartfake::m().tx_ring - uartfake::m().tx; }
void IDFUARTComponent::write_array(const uint8_t *, size_t len) { uartfake::m().tx += len; }
uint32_t IDFUARTComponent::get_baud_rate() const { return uartfake::m().baud; }
void IDFUARTComponent::set_baud_rate(uint32_t baud) { uartfake::m().baud = baud; }
esp_err_t IDFUARTComponent::apply_settings_live() { return ESP_OK; }
size_t IDFUARTComponent::get_rx_buffer_size() { return uartfake::m().rx_ring; }
}  // namespace esphome::uart
