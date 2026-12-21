#include "va_serial.h"

#ifdef USE_ESP32

#include <driver/uart.h>
#include <esp_timer.h>

#include "esphome/core/log.h"

namespace esphome::visonic {

static const char *const TAG = "visonic.serial";

void UartSerial::poll(vcore::Core &core, vcore::ms_t now) {
  if (this->uart_ == nullptr)
    return;
  if (!this->tx_ring_measured_) {
    // Nothing has been sent yet: this is what an empty transmit ring reports.
    this->tx_ring_free_when_empty_ = this->uart_->available_for_write();
    this->tx_ring_measured_ = true;
  }
  // Ask once how much is waiting and read exactly that: read_array never has to wait.
  // What arrives while we read is taken in the next loop pass.
  size_t waiting = this->uart_->available();
  // robust: the receive ring filling up. The IDF driver drops what does not fit and, with no
  // event queue, tells nobody; the panel's frames then fail their checksums (R20). A ring 7/8
  // full means the loop was late: one line per episode, re-armed when the ring is below half.
  const size_t ring = this->uart_->get_rx_buffer_size();
  if (waiting > this->rx_high_water_)
    this->rx_high_water_ = waiting;
  if (ring != 0 && waiting * 8 >= ring * 7) {
    this->rx_near_full_++;
    if (!this->rx_full_said_) {
      this->rx_full_said_ = true;
      ESP_LOGW(TAG, "panel UART receive ring %u of %u bytes full: the loop was late, bytes may be lost",
               (unsigned) waiting, (unsigned) ring);
    }
  } else if (waiting * 2 < ring) {
    this->rx_full_said_ = false;
  }
  uint8_t chunk[SERIAL_CHUNK];
  while (waiting > 0) {
    const size_t count = waiting < sizeof(chunk) ? waiting : sizeof(chunk);
    if (!this->uart_->read_array(chunk, count))
      break;
    core.on_bytes(vcore::Dir::kFromPanel, vcore::ByteView(chunk, count), now);
    waiting -= count;
  }
}

// Never run on a device. The rule is the one of vc_ports.h, and the count of bit times is
// the same code as on host. What only hardware can show is whether the driver's own answer
// (ring empty, shifter idle) ever disagrees with that count.
bool UartSerial::tx_idle() {
  if (this->uart_ == nullptr)
    return true;  // no line, so nothing on it
  if (!this->wire_.idle(static_cast<uint64_t>(esp_timer_get_time())))
    return false;
  if (this->tx_ring_measured_ && this->uart_->available_for_write() < this->tx_ring_free_when_empty_)
    return false;  // the driver still holds bytes of ours
  // Zero ticks: this asks, it does not wait. ESP_OK only when the transmitter is idle.
  return uart_wait_tx_done(static_cast<uart_port_t>(this->uart_->get_hw_serial_number()), 0) == ESP_OK;
}

vcore::Status UartSerial::set_baud(uint32_t baud) {
  if (this->uart_ == nullptr || baud == 0)
    return vcore::Status::kBadArgument;
  if (this->uart_->get_baud_rate() == baud)
    return vcore::Status::kOk;
  if (!this->tx_idle())
    return vcore::Status::kBusy;  // a frame of ours is still going out: reconfiguring now would cut it
  this->uart_->set_baud_rate(baud);
  if (this->uart_->apply_settings_live() != ESP_OK) {
    ESP_LOGE(TAG, "could not change the panel UART to %u baud", (unsigned) baud);
    return vcore::Status::kFailed;
  }
  ESP_LOGI(TAG, "panel UART now at %u baud", (unsigned) baud);
  return vcore::Status::kOk;
}

#if !VCORE_OBSERVER
vcore::Status UartSerial::transmit(vcore::ByteView bytes) {
  if (this->uart_ == nullptr)
    return vcore::Status::kLinkDown;
  if (bytes.empty())
    return vcore::Status::kOk;
  // The build requires a transmit ring on this UART (tx_buffer_size), so a write that
  // fits the free space is a copy and returns at once.
  if (this->uart_->available_for_write() < bytes.size)
    return vcore::Status::kBusy;
  this->wire_.add(static_cast<uint64_t>(esp_timer_get_time()), bytes.size, this->uart_->get_baud_rate());
  this->uart_->write_array(bytes.data, bytes.size);
  return vcore::Status::kOk;
}
#endif

}  // namespace esphome::visonic

#endif  // USE_ESP32
