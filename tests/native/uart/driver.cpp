// The panel UART adapter's esp32 code (va_serial_esp32.cpp) against a model of the IDF UART
// driver (fake_uart.h). The consumer is the core's stream self-test, which counts the bytes.
//
// What is checked: every byte waiting is handed over and read_array is never asked for more
// than is there (it would wait); a receive ring that fills up because the loop was late is
// said once per episode in the log and counted, before bytes are lost; a transmit that does
// not fit the transmit ring is kBusy, and the rate is not changed while our bytes are still
// going out.
//
// usage: driver            exit 0 when every check holds
#include <cstdio>

#include "fake_uart.h"
#include "va_serial.h"

namespace {

using esphome::visonic::UartSerial;
using vcore::Status;
namespace uf = uartfake;

int g_failures = 0;
int g_checks = 0;
int g_case_failures = 0;
const char *g_case = "";
#define EXPECT(cond) \
  do { \
    g_checks++; \
    if (!(cond)) { \
      g_failures++; \
      std::printf("FAIL [%s] %s:%d: %s\n", g_case, __FILE__, __LINE__, #cond); \
    } \
  } while (0)

vcore::ms_t g_now = 1000;
class SimClock final : public vcore::Clock {
 public:
  vcore::ms_t now_ms() override { return g_now; }
  vcore::WallTime wall() override { return vcore::WallTime{}; }
};
class NoRandom final : public vcore::Random {
 public:
  uint32_t next_u32() override { return 4; }
};
class NoStore final : public vcore::Store {
 public:
  Status read(uint32_t, uint8_t *, size_t) override { return Status::kBlank; }
  Status write(uint32_t, const uint8_t *, size_t) override { return Status::kOk; }
  Status sync() override { return Status::kOk; }
};
class NoLog final : public vcore::Log {
 public:
  void text(vcore::LogLevel, const char *) override {}
  void number(vcore::LogLevel, const char *, int64_t) override {}
  void frame(vcore::LogLevel, const char *, const vcore::RedactedFrame &) override {}
};
class NoHttps final : public vcore::HttpsJobs {
 public:
  Status submit(vcore::HttpsRequest &&, vcore::JobId) override { return Status::kLinkDown; }
};
class NoTcp final : public vcore::TcpClient {
 public:
  Status connect(const char *, uint16_t) override { return Status::kLinkDown; }
  vcore::Result<size_t> send(vcore::ByteView) override { return Status::kLinkDown; }
  void close() override {}
};

struct Bench {
  SimClock clock;
  NoRandom random;
  NoStore store;
  NoLog log;
  UartSerial serial;
  NoHttps https;
  NoTcp tcp;
  esphome::uart::IDFUARTComponent uart;
  vcore::Core core{vcore::Ports{clock, random, store, log, serial, https, tcp}};
  Bench() { serial.set_uart(&uart); }
  void pass() {
    serial.poll(core, g_now);
    core.tick(g_now);
    g_now += 10;
    uf::advance_us(10000);
  }
  uint32_t consumed() { return core.self_test().stream().bytes; }
};

Bench &bench() {
  static Bench b;
  return b;
}

void begin(const char *name) {
  g_case = name;
  g_case_failures = g_failures;
  uf::reset(2048, 512);
  uf::clear_log();
}
void end() {
  if (g_failures != g_case_failures) {
    uf::print_log();
  } else {
    std::printf("ok   uart_%s\n", g_case);
  }
}

}  // namespace

int main() {
  Bench &b = bench();
  b.core.self_test().begin_stream(128, false);

  // ---- 1. what waits is handed over, all of it, in one pass
  begin("every_waiting_byte_is_handed_over");
  {
    const uint32_t before = b.consumed();
    uf::panel_sends(300);
    b.pass();
    EXPECT(b.consumed() == before + 300);
    EXPECT(b.uart.available() == 0);
    EXPECT(!uf::logged("receive ring"));
  }
  end();

  // ---- 2. the loop was late and the ring is nearly full: said before bytes are lost, once
  // per episode, and counted each time.
  begin("a_ring_filling_up_is_said_before_bytes_are_lost");
  {
    uf::panel_sends(1900);  // 93 % of 2048
    EXPECT(uf::rx_lost() == 0);
    b.pass();
    EXPECT(uf::count_logged("receive ring") == 1);
    EXPECT(b.serial.rx_near_full() == 1);
    EXPECT(b.serial.rx_high_water() >= 1900);
    uf::panel_sends(1900);
    b.pass();
    EXPECT(uf::count_logged("receive ring") == 1);  // the same episode: no second line
    EXPECT(b.serial.rx_near_full() == 2);
    for (int i = 0; i < 5; i++) {  // the loop keeps up again
      uf::panel_sends(100);
      b.pass();
    }
    uf::panel_sends(2000);
    b.pass();
    EXPECT(uf::count_logged("receive ring") == 2);  // a new episode
    EXPECT(b.serial.rx_near_full() == 3);
  }
  end();

  // ---- 3. a transmit that does not fit the ring is kBusy and takes nothing
  begin("a_transmit_that_does_not_fit_is_busy");
  {
    uint8_t frame[400] = {0x0D};
    EXPECT(b.serial.transmit(vcore::ByteView(frame, 400)) == Status::kOk);
    EXPECT(b.serial.transmit(vcore::ByteView(frame, 200)) == Status::kBusy);
    EXPECT(uf::tx_queued() == 400);
  }
  end();

  // ---- 4. no rate change while our bytes are still going out
  begin("the_rate_waits_for_the_transmitter");
  {
    uint8_t frame[20] = {0x0D};
    EXPECT(b.serial.transmit(vcore::ByteView(frame, 20)) == Status::kOk);
    EXPECT(b.serial.set_baud(9600) == Status::kBusy);
    uf::tx_drain(20);
    uf::advance_us(500000);  // the bit times of everything handed over (case 3's 400 bytes too)
    EXPECT(b.serial.set_baud(9600) == Status::kOk);
    EXPECT(b.uart.get_baud_rate() == 9600);
  }
  end();

  std::printf("uart driver: %d checks, %d failures: %s\n", g_checks, g_failures, g_failures == 0 ? "PASS" : "FAIL");
  return g_failures == 0 ? 0 : 1;
}
