// The TCP client adapter against real sockets.
//
// What is built: the adapter's own source, components/visonic/va_tcp.cpp, as a host build
// compiles it, against the real core, under AddressSanitizer and UBSan. ESPHome itself is
// replaced by the small headers in ../tsan/shim. This file is the loop thread: it polls the
// adapter and ticks the core as the hub's loop() does. The far end is echo_server.py on
// 127.0.0.1, with one port per behaviour. The consumer is the core's echo run.
//
// What is checked:
//   * the local-only guard: an address that is not loopback, and any name, is refused
//     before a socket is made;
//   * an echo of 200,000 bytes comes back whole and in order;
//   * back-pressure: with a far end that is not reading, sends are cut short, nothing is
//     lost or sent twice, and the run finishes when the far end reads again;
//   * an orderly close and a reset from the far end each end in one closed event;
//   * a refused connect and a connect that is never answered (the connect timeout) each
//     end in one closed event, the second at its time;
//   * a close of our own is silent: no event follows it;
//   * after every one of these, the next connect works (reconnect);
//   * no loop pass ever waited for the far end: the longest pass is reported and bounded.
//
// usage: driver <echo> <slow> <close> <reset> <hang> <dead>   (the ports of echo_server.py)
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>

#include "va_tcp.h"

namespace {

using esphome::visonic::TcpLink;
using vcore::SelfTest;
using vcore::Status;

int g_failures = 0;
int g_checks = 0;
#define EXPECT(cond) \
  do { \
    g_checks++; \
    if (!(cond)) { \
      g_failures++; \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } \
  } while (0)

int64_t now_us() {
  static const auto start = std::chrono::steady_clock::now();
  return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
}

class QuietClock final : public vcore::Clock {
 public:
  vcore::ms_t now_ms() override { return static_cast<vcore::ms_t>(now_us() / 1000); }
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
class NoSerial final : public vcore::SerialPort {
 public:
  Status set_baud(uint32_t) override { return Status::kOk; }
#if !VCORE_OBSERVER
  Status transmit(vcore::ByteView) override { return Status::kLinkDown; }
#endif
};
class NoHttps final : public vcore::HttpsJobs {
 public:
  Status submit(vcore::HttpsRequest &&, vcore::JobId) override { return Status::kLinkDown; }
};

struct Bench {
  QuietClock clock;
  NoRandom random;
  NoStore store;
  NoLog log;
  NoSerial serial;
  NoHttps https;
  TcpLink link;
  vcore::Core core{vcore::Ports{clock, random, store, log, serial, https, link}};
  int64_t longest_pass_us = 0;

  // One loop pass, in the hub's order: input, then tick.
  void pass() {
    const int64_t before = now_us();
    const vcore::ms_t now = static_cast<vcore::ms_t>(before / 1000);
    this->link.poll(this->core, now);
    this->core.tick(now);
    const int64_t took = now_us() - before;
    if (took > this->longest_pass_us)
      this->longest_pass_us = took;
  }
  // Loop passes for `ms`, or until the echo run has ended.
  void run(unsigned ms, bool until_ended) {
    const int64_t end = now_us() + static_cast<int64_t>(ms) * 1000;
    while (now_us() < end) {
      this->pass();
      const SelfTest::EchoState state = this->core.self_test().echo_state();
      if (until_ended && (state == SelfTest::EchoState::kDone || state == SelfTest::EchoState::kFailed) &&
          this->link.idle())
        return;
      std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
  }
  // A whole echo run on the plain echo port must work: the proof that the client can
  // connect again after whatever came before.
  void reconnects(uint16_t echo_port, const char *after) {
    const uint32_t before = this->link.stats().connected;
    const Status started = this->core.self_test().start_echo("127.0.0.1", echo_port, 5000);
    this->run(5000, true);
    const bool good = started == Status::kOk && this->core.self_test().echo_state() == SelfTest::EchoState::kDone &&
                      this->core.self_test().echo().received == 5000 && this->core.self_test().echo().mismatched == 0 &&
                      this->link.stats().connected == before + 1;
    g_checks++;
    if (!good) {
      g_failures++;
      std::printf("FAIL no reconnect after %s\n", after);
    }
  }
};

}  // namespace

int main(int argc, char **argv) {
  if (argc != 7) {
    std::printf("usage: driver <echo> <slow> <close> <reset> <hang> <dead>\n");
    return 2;
  }
  const auto port = [argv](int n) { return static_cast<uint16_t>(std::atoi(argv[n])); };
  const uint16_t echo_port = port(1), slow_port = port(2), close_port = port(3), reset_port = port(4), hang_port = port(5),
                 dead_port = port(6);
  static Bench bench;
  SelfTest &test = bench.core.self_test();
  TcpLink &link = bench.link;
  const char *const kLoopback = "127.0.0.1";

  // ---- the local-only guard
  EXPECT(test.start_echo("192.0.2.1", echo_port, 10) == Status::kRefused);
  EXPECT(test.start_echo("localhost", echo_port, 10) == Status::kRefused);
  EXPECT(test.start_echo("127.0.0.1.example", echo_port, 10) == Status::kRefused);
  EXPECT(test.start_echo("0.0.0.0", echo_port, 10) == Status::kRefused);
  EXPECT(link.stats().refused == 4 && link.stats().socket_calls == 0 && link.idle());
  EXPECT(link.connect(nullptr, echo_port) == Status::kBadArgument && link.connect(kLoopback, 0) == Status::kBadArgument);
  const uint8_t one[1] = {1};
  EXPECT(link.send(vcore::ByteView(one, 1)).status == Status::kLinkDown);  // no link yet
  bench.run(20, false);
  EXPECT(bench.core.stats().tcp_events == 0);  // a refused connect is told by its status, not by an event

  // ---- echo
  EXPECT(test.start_echo(kLoopback, echo_port, 200000) == Status::kOk);
  EXPECT(test.echo_state() == SelfTest::EchoState::kConnecting && bench.core.stats().tcp_events == 0);  // nothing inside the call
  EXPECT(link.connect(kLoopback, echo_port) == Status::kBusy);  // one connection
  bench.run(10000, true);
  EXPECT(test.echo_state() == SelfTest::EchoState::kDone && test.echo().last == Status::kOk);
  EXPECT(test.echo().sent == 200000 && test.echo().received == 200000 && test.echo().mismatched == 0);
  EXPECT(link.stats().connected == 1 && link.stats().tx_bytes == 200000 && link.stats().rx_bytes == 200000);
  EXPECT(link.stats().closed_by_us == 1 && test.echo().closed == 0 && link.idle());
  std::printf("  echo: 200000 bytes out and back, %u short sends\n", (unsigned) test.echo().short_sends);

  // ---- back-pressure: the far end reads nothing for a second
  EXPECT(test.start_echo(kLoopback, slow_port, 1500000) == Status::kOk);
  bench.run(250, false);
  const uint32_t sent_while_stalled = test.echo().sent;
  const uint32_t short_while_stalled = test.echo().short_sends;
  // The socket took what it had room for and then no more. The run is alive and waiting.
  EXPECT(test.echo_state() == SelfTest::EchoState::kRunning && sent_while_stalled > 0 && sent_while_stalled < 1500000);
  EXPECT(short_while_stalled > 0 && link.stats().short_sends > 0 && test.echo().received == 0);
  bench.run(20000, true);
  EXPECT(test.echo_state() == SelfTest::EchoState::kDone && test.echo().sent == 1500000);
  EXPECT(test.echo().received == 1500000 && test.echo().mismatched == 0);  // nothing lost, nothing twice, in order
  std::printf("  back-pressure: %u of 1500000 bytes taken while the far end did not read, %u sends cut short, then all echoed\n",
              (unsigned) sent_while_stalled, (unsigned) test.echo().short_sends);

  // ---- the far end closes in good order
  uint32_t closed_before = test.echo().closed;
  // Exactly the 1000 bytes the far end reads before it closes: every byte of ours has gone
  // and we are waiting for the echo when the end of the stream arrives.
  EXPECT(test.start_echo(kLoopback, close_port, 1000) == Status::kOk);
  bench.run(5000, true);
  EXPECT(test.echo_state() == SelfTest::EchoState::kFailed && test.echo().last == Status::kLinkDown);
  EXPECT(test.echo().closed == closed_before + 1 && link.idle() && test.echo().sent == 1000 && test.echo().received == 0);
  EXPECT(link.stats().closed_by_peer == 1 && link.stats().resets == 0);
  bench.reconnects(echo_port, "an orderly close");

  // ---- the far end resets the connection
  closed_before = test.echo().closed;
  const uint32_t ended_before = link.stats().closed_by_peer + link.stats().resets;
  EXPECT(test.start_echo(kLoopback, reset_port, 50000) == Status::kOk);
  bench.run(5000, true);
  EXPECT(test.echo_state() == SelfTest::EchoState::kFailed && test.echo().last == Status::kLinkDown);
  EXPECT(test.echo().closed == closed_before + 1 && link.idle());
  EXPECT(link.stats().closed_by_peer + link.stats().resets == ended_before + 1 && link.stats().resets == 1);
  bench.reconnects(echo_port, "a reset");

  // ---- a connect that is refused
  closed_before = test.echo().closed;
  EXPECT(test.start_echo(kLoopback, dead_port, 10) == Status::kOk);  // the call cannot know yet
  bench.run(3000, true);
  EXPECT(test.echo_state() == SelfTest::EchoState::kFailed && test.echo().last == Status::kLinkDown);
  EXPECT(test.echo().closed == closed_before + 1 && link.stats().connect_failed == 1 && test.echo().sent == 0);
  bench.reconnects(echo_port, "a refused connect");

  // ---- a connect that is never answered: the connect timeout
  closed_before = test.echo().closed;
  link.set_connect_timeout(300);
  const int64_t hang_started = now_us();
  EXPECT(test.start_echo(kLoopback, hang_port, 10) == Status::kOk);
  bench.run(150, false);
  EXPECT(test.echo_state() == SelfTest::EchoState::kConnecting && test.echo().closed == closed_before);  // still trying
  bench.run(5000, true);
  const int64_t hang_ms = (now_us() - hang_started) / 1000;
  EXPECT(test.echo_state() == SelfTest::EchoState::kFailed && test.echo().last == Status::kLinkDown);
  EXPECT(test.echo().closed == closed_before + 1 && link.stats().connect_timeouts == 1 && link.idle());
  EXPECT(hang_ms >= 290 && hang_ms < 1500);  // at its time, not at once and not never
  if (link.stats().connect_timeouts != 1)
    std::printf("  NOTE a connect to a bound port that does not listen did not hang on this system "
                "(connect_failed is %u): the connect timeout was not exercised\n", (unsigned) link.stats().connect_failed);
  std::printf("  connect timeout: given up after %d ms (limit 300)\n", (int) hang_ms);
  link.set_connect_timeout(TcpLink::CONNECT_TIMEOUT_MS);
  bench.reconnects(echo_port, "a connect that was never answered");

  // ---- a close of our own, in the middle of a run, with bytes still on their way
  EXPECT(test.start_echo(kLoopback, slow_port, 400000) == Status::kOk);
  bench.run(100, false);
  EXPECT(test.echo_state() == SelfTest::EchoState::kRunning && link.connected());
  const uint32_t events_before = bench.core.stats().tcp_events;
  const uint32_t closes_before = link.stats().closed_by_us;
  test.stop_echo();
  EXPECT(link.idle() && link.stats().closed_by_us == closes_before + 1);
  bench.run(1400, false);  // the far end wakes up and echoes into a connection that is gone
  EXPECT(bench.core.stats().tcp_events == events_before);  // silent: not one event after our close
  bench.reconnects(echo_port, "a close of our own");

  // ---- a close of our own while the connect is still being made
  const uint32_t events_then = bench.core.stats().tcp_events;
  EXPECT(test.start_echo(kLoopback, hang_port, 10) == Status::kOk);
  bench.run(50, false);
  test.stop_echo();
  bench.run(100, false);
  EXPECT(bench.core.stats().tcp_events == events_then && link.idle());
  bench.reconnects(echo_port, "a connect that we gave up");

  // ---- the loop never waited, whatever the far end did
  EXPECT(bench.core.stats().reentered == 0 && bench.core.stats().over_budget == 0);
  // A pass that waited for the far end would have taken the 300 ms of the unanswered
  // connect or the second of the slow peer. The limit sits well under both and well over
  // what a busy machine adds to a pass under the sanitizers.
  EXPECT(bench.longest_pass_us < 100000);
  std::printf("  longest loop pass %lld us (limit 100000); %u connections made, %u closed by us, %u by the far end, %u broken, "
              "%u refused or failed, %u never answered\n",
              (long long) bench.longest_pass_us, (unsigned) link.stats().connected, (unsigned) link.stats().closed_by_us,
              (unsigned) link.stats().closed_by_peer, (unsigned) link.stats().resets, (unsigned) link.stats().connect_failed,
              (unsigned) link.stats().connect_timeouts);
  std::printf("tcp driver: %d checks, %d failures: %s\n", g_checks, g_failures, g_failures == 0 ? "PASS" : "FAIL");
  return g_failures == 0 ? 0 : 1;
}
