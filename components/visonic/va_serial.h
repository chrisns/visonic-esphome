#pragma once
// The panel's serial line, as the core sees it (vcore::SerialPort), on each platform.
//
//   esp32  UartSerial over an ESPHome UART.
//   host   TcpSerial: a TCP connection to the mock panel on 127.0.0.1, because the stock
//          host UART cannot change baud. Framing: docs/design/core-contracts.md, "The host
//          panel link". It refuses any address that is not loopback before any socket call.
//          What the records mean to the far end is in docs/design/mock-panel.md, section
//          5.2, and this adapter follows it: a BAUD record says what rate THIS end's UART
//          is at. It does not move the panel, which changes rate only when it accepts the
//          set-baud command inside a DATA record. So set_baud() here is what it is on a
//          real UART: a change of our own rate, to be made after the panel has
//          acknowledged the command at the old rate. The two rates a panel has are the
//          only ones accepted, because the far end closes the link on any other.
//
// Both keep ONE rule for changing baud (vc_ports.h): the rate changes only when transmit
// is drained, set_baud() answers kBusy until then, and tx_idle() says when. They count the
// bit times of what was handed over in the same way, with vcore::TxWire.
//
// Both push received bytes into the Core from poll(), which the hub calls once per loop
// pass, before tick(). With -DVCORE_OBSERVER=1 neither has a transmit function.

#include "esphome/components/visonic_core/vc_bytes.h"
#include "esphome/components/visonic_core/vc_core.h"
#include "esphome/components/visonic_core/vc_ports.h"
#include "esphome/core/defines.h"

#ifdef USE_ESP32
#include "esphome/components/uart/uart.h"
#include "esphome/components/uart/uart_component_esp_idf.h"
#endif

namespace esphome::visonic {

// The most bytes one Core::on_bytes call carries.
static constexpr size_t SERIAL_CHUNK = 128;

#ifdef USE_ESP32

class UartSerial final : public vcore::SerialPort {
 public:
  void set_uart(uart::IDFUARTComponent *uart) { this->uart_ = uart; }
  uint32_t baud() const { return this->uart_ != nullptr ? this->uart_->get_baud_rate() : 0; }
  // robust: the most bytes ever found waiting in the driver's receive ring, and how many
  // passes found it at least 7/8 full. ESPHome installs the IDF driver with no event queue, so
  // an overflow drops bytes silently: this is the only warning there is.
  size_t rx_high_water() const { return this->rx_high_water_; }
  uint32_t rx_near_full() const { return this->rx_near_full_; }

  // Hand everything the UART driver has buffered to the core.
  void poll(vcore::Core &core, vcore::ms_t now);

  // The rule of vc_ports.h: kBusy while transmit is not drained. Then the rate changes in
  // place: the driver's receive ring is kept, and a byte that is arriving at that instant
  // is lost, which is why the caller changes rate at a quiet moment.
  vcore::Status set_baud(uint32_t baud) override;
  // Drained when the count of bit times says so (vcore::TxWire, as on host) AND the
  // driver agrees: nothing left in its transmit ring and the hardware shifter idle.
  bool tx_idle() override;
#if !VCORE_OBSERVER
  // Queues the bytes in the driver's transmit ring. kBusy when the ring has no room for
  // all of them, so the call never waits for the line.
  vcore::Status transmit(vcore::ByteView bytes) override;
#endif

 private:
  uart::IDFUARTComponent *uart_{nullptr};
  vcore::TxWire wire_;
  // What the driver reports as free when its transmit ring is empty. Learnt before the
  // first transmit, so that "ring empty" does not rest on a guess about its overhead.
  size_t tx_ring_free_when_empty_{0};
  bool tx_ring_measured_{false};
  size_t rx_high_water_{0};
  uint32_t rx_near_full_{0};
  bool rx_full_said_{false};  // this episode has had its log line; re-armed below half full
};

#endif  // USE_ESP32

#ifdef USE_HOST

// Where a test wants transmitted bytes to go instead of the socket (the host self-test).
class TxSink {
 public:
  virtual void on_tx(vcore::ByteView bytes) = 0;

 protected:
  ~TxSink() = default;
};

// A test that wants to see received bytes as well as the core does (the host self-test).
// It is called from poll(), before the core gets the same bytes, and must not call the core.
class RxTap {
 public:
  virtual void on_rx(vcore::ByteView bytes) = 0;

 protected:
  ~RxTap() = default;
};

class TcpSerial final : public vcore::SerialPort {
 public:
  static constexpr uint8_t RECORD_DATA = 0x01;
  static constexpr uint8_t RECORD_BAUD = 0x02;
  // Text from the far end that says why it is about to close the link. Logged, never acted on.
  static constexpr uint8_t RECORD_NOTE = 0x7E;
  static constexpr size_t MAX_PAYLOAD = 1024;
  static constexpr uint32_t RETRY_MS = 500;
  // The two rates a panel has. set_baud refuses any other.
  static constexpr uint32_t BAUD_LOW = 9600;
  static constexpr uint32_t BAUD_HIGH = 38400;

  struct Stats {
    uint32_t socket_calls = 0;  // socket() calls made. Stays 0 for a refused address
    uint32_t connects = 0;
    uint32_t disconnects = 0;
    uint32_t rx_bytes = 0;
    uint32_t tx_bytes = 0;
    uint32_t protocol_errors = 0;
    uint32_t baud_records = 0;  // BAUD records queued: one per connect and one per accepted set_baud
    uint32_t baud_refused = 0;  // set_baud calls that got kBusy: transmit was not drained
    uint32_t notes = 0;         // NOTE records received
    bool refused = false;  // the configured address is not loopback
  };

  // `address` must outlive this object (it is a string literal from the generated code).
  void configure(const char *address, uint16_t port);
  bool configured() const { return this->address_ != nullptr; }
  bool connected() const { return this->state_ == State::UP; }
  const char *address() const { return this->address_ != nullptr ? this->address_ : ""; }
  uint16_t port() const { return this->port_; }
  const Stats &stats() const { return this->stats_; }

  // Send transmits to `sink` and never open the socket. For the self-test only.
  void divert_to(TxSink *sink) { this->sink_ = sink; }
  // Show received bytes to `tap` too. For the self-test only.
  void tap_rx(RxTap *tap) { this->tap_ = tap; }
  uint32_t baud() const { return this->baud_; }

  // Connect or reconnect, flush what waits to be sent, and push received bytes to the core.
  void poll(vcore::Core &core, vcore::ms_t now);
  // Send what the core queued during this loop pass. The hub calls it after tick().
  void flush(vcore::ms_t now) { this->flush_(now); }

  // The rule of vc_ports.h: kBusy while transmit is not drained.
  vcore::Status set_baud(uint32_t baud) override;
  // Drained when every record has gone to the socket and the bit times of what was
  // handed over have passed (vcore::TxWire, as on the ESP32): a host UART has no wire,
  // so the time a real one would need is counted.
  bool tx_idle() override;
#if !VCORE_OBSERVER
  vcore::Status transmit(vcore::ByteView bytes) override;
#endif

 private:
  enum class State : uint8_t { IDLE, CONNECTING, UP, REFUSED };
  static uint64_t now_us_();

  void open_(vcore::ms_t now);
  void close_(vcore::ms_t now);
  void on_connected_();
  bool queue_record_(uint8_t type, vcore::ByteView payload);
  bool queue_baud_();
  void flush_(vcore::ms_t now);
  void receive_(vcore::Core &core, vcore::ms_t now);
  bool parse_(vcore::Core &core, vcore::ms_t now, const uint8_t *data, size_t len);

  const char *address_{nullptr};
  uint16_t port_{0};
  TxSink *sink_{nullptr};
  RxTap *tap_{nullptr};
  State state_{State::IDLE};
  int fd_{-1};
  vcore::ms_t next_try_{0};
  uint32_t baud_{9600};
  Stats stats_;

  // Receive: where we are in the current record.
  uint8_t header_[3]{};
  uint8_t header_have_{0};
  uint8_t record_type_{0};
  uint16_t record_left_{0};
  char note_[96]{};  // the start of a NOTE record, for the log
  uint8_t note_len_{0};

  // Transmit: whole records that the socket has not taken yet.
  vcore::ByteBuf<2048> out_;
  vcore::TxWire wire_;
};

#endif  // USE_HOST

}  // namespace esphome::visonic
