// The TCP client adapter's esp32 code against a model of lwIP (fake_lwip.h).
//
// What is built: components/visonic/va_tcp.cpp with USE_ESP32, so its name lookup and its
// lwIP socket handling run here, against the real core, under AddressSanitizer and UBSan. The
// consumer is the core's echo run, as in tests/native/tcp. Time is simulated: one loop pass is
// 10 ms, and the model's tcpip thread takes one turn before each pass.
//
// Each check is about a way lwIP differs from the host's sockets, or about a failure the
// board meets in real life (Wi-Fi drop, DNS failure, a cloud whose address changed, socket
// exhaustion). The reason a link ended must be in the log.
//
// usage: driver            exit 0 when every check holds
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "fake_lwip.h"
#include "va_tcp.h"

namespace {

using esphome::visonic::TcpLink;
using vcore::SelfTest;
using vcore::Status;
namespace lf = lwipfake;

int g_failures = 0;
int g_checks = 0;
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

constexpr uint32_t ip4(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
  return (uint32_t{a} << 24) | (uint32_t{b} << 16) | (uint32_t{c} << 8) | d;
}
constexpr uint32_t kCloudA = ip4(192, 0, 2, 10);
constexpr uint32_t kCloudB = ip4(198, 51, 100, 20);
constexpr uint16_t kPort = 5001;

struct Bench {
  SimClock clock;
  NoRandom random;
  NoStore store;
  NoLog log;
  NoSerial serial;
  NoHttps https;
  TcpLink link;
  vcore::Core core{vcore::Ports{clock, random, store, log, serial, https, link}};

  void pass() {
    lf::step();
    this->link.poll(this->core, g_now);
    this->core.tick(g_now);
    g_now += 10;
  }
  // Passes for `ms` of simulated time, or until the echo run has ended and the link is idle.
  void run(unsigned ms, bool until_ended = true) {
    const vcore::ms_t end = g_now + ms;
    while (g_now < end) {
      this->pass();
      const SelfTest::EchoState state = this->core.self_test().echo_state();
      if (until_ended && (state == SelfTest::EchoState::kDone || state == SelfTest::EchoState::kFailed) && this->link.idle())
        return;
    }
  }
  SelfTest &test() { return this->core.self_test(); }
  bool done() { return this->test().echo_state() == SelfTest::EchoState::kDone && this->test().echo().mismatched == 0; }
  bool failed() { return this->test().echo_state() == SelfTest::EchoState::kFailed; }
  // A whole echo run against `host`, which must work.
  bool echo_works(const char *host, uint32_t bytes = 3000) {
    if (this->test().start_echo(host, kPort, bytes) != Status::kOk)
      return false;
    this->run(20000);
    return this->done() && this->test().echo().received == bytes;
  }
};

Bench &bench() {
  static Bench b;
  return b;
}

// A fresh model, the adapter's connect timeout back at its default, and an empty log.
int g_case_failures = 0;
void begin(const char *name) {
  g_case = name;
  g_case_failures = g_failures;
  lf::reset();
  lf::clear_log();
  bench().link.set_connect_timeout(TcpLink::CONNECT_TIMEOUT_MS);
  lf::set_peer(kCloudA, kPort, lf::Peer{});
  lf::set_peer(kCloudB, kPort, lf::Peer{});
  lf::set_name("cloud.test", kCloudA, 2);
}
void end() {
  // Whatever happened, nothing is left open and select() never saw a descriptor past newlib's fd_set.
  EXPECT(lf::seen().open_sockets == 0 || bench().link.connected());
  EXPECT(lf::seen().fd_set_overflow == 0);
  EXPECT(lf::seen().lookups_unlocked == 0);
  if (g_failures != g_case_failures) {
    lf::print_log();
  } else {
    // The line tests/failure_modes/check.py reads, as the native suite prints it.
    std::printf("ok   lwip_%s\n", g_case);
  }
}

}  // namespace

int main() {
  Bench &b = bench();
  const uint32_t a_text_ip = htonl(kCloudA);
  char a_text[INET_ADDRSTRLEN];
  inet_ntop(AF_INET, &a_text_ip, a_text, sizeof(a_text));

  // ---- 1. lwIP knows the peer's address from the moment the connect starts (getpeername
  // succeeds in SYN_SENT), and recv then fails with ENOTCONN. The link must wait for the
  // socket to be writable: no kConnected before the SYN-ACK (a bug the first live install showed, 19 Dec 2026).
  begin("connect_waits_for_the_syn_ack");
  lf::set_peer(kCloudA, kPort, lf::Peer{lf::PeerKind::kEcho, 6, 0, 2048});
  {
    const uint32_t connected_before = b.test().echo().connected;
    EXPECT(b.test().start_echo(a_text, kPort, 5000) == Status::kOk);
    b.run(40, false);  // four passes: the SYN-ACK has not come
    EXPECT(b.test().echo().connected == connected_before);
    EXPECT(b.test().echo_state() == SelfTest::EchoState::kConnecting);
    b.run(20000);
    EXPECT(b.done() && b.test().echo().received == 5000);
    EXPECT(b.link.stats().resets == 0);
    EXPECT(lf::seen().blocking_calls == 0);
  }
  end();

  // ---- 2. a name: looked up without waiting, under the core lock, then dialled.
  begin("a_name_is_looked_up_then_dialled");
  EXPECT(b.echo_works("cloud.test"));
  EXPECT(lf::seen().last_dial_ip == kCloudA && lf::seen().lookups == 1);
  end();

  // ---- 3. the cloud's address changes: every connect looks the name up again.
  begin("a_new_address_is_dialled_after_the_cloud_moves");
  EXPECT(b.echo_works("cloud.test"));
  EXPECT(lf::seen().last_dial_ip == kCloudA);
  lf::set_name("cloud.test", kCloudB, 2);
  lf::set_peer(kCloudA, kPort, lf::Peer{lf::PeerKind::kHang, 0, 0, 0});  // the old address is dead
  EXPECT(b.echo_works("cloud.test"));
  EXPECT(lf::seen().last_dial_ip == kCloudB);
  end();

  // ---- 4. a refused connect. lwIP reports an RST in SYN_SENT as ECONNRESET, marks the
  // socket writable, and SO_ERROR holds the error once. Never a kConnected.
  begin("a_refused_connect_is_never_connected");
  lf::set_peer(kCloudA, kPort, lf::Peer{lf::PeerKind::kRefuse, 2, 0, 0});
  {
    const uint32_t connected_before = b.test().echo().connected;
    const uint32_t failed_before = b.link.stats().connect_failed;
    EXPECT(b.test().start_echo(a_text, kPort, 100) == Status::kOk);
    b.run(5000);
    EXPECT(b.failed() && b.test().echo().connected == connected_before);
    EXPECT(b.link.stats().connect_failed == failed_before + 1);
    EXPECT(lf::logged("link ended: connect refused"));
  }
  end();

  // ---- 5. the reset lands between the SO_ERROR read and select(): writable, and the peer
  // address gone. Still never a kConnected, and the next pass sees the failure.
  begin("a_reset_while_the_connect_is_looked_at");
  lf::faults().reset_after_soerror = true;
  lf::set_peer(kCloudA, kPort, lf::Peer{lf::PeerKind::kEcho, 50, 0, 2048});
  {
    const uint32_t connected_before = b.test().echo().connected;
    EXPECT(b.test().start_echo(a_text, kPort, 100) == Status::kOk);
    b.run(5000);
    EXPECT(b.failed() && b.test().echo().connected == connected_before);
    EXPECT(lf::logged("link ended: connect refused"));
  }
  end();

  // ---- 6. a connect nobody answers: given up at the connect timeout, with its reason.
  begin("an_unanswered_connect_is_given_up_on_time");
  lf::set_peer(kCloudA, kPort, lf::Peer{lf::PeerKind::kHang, 0, 0, 0});
  b.link.set_connect_timeout(3000);
  {
    const vcore::ms_t started = g_now;
    EXPECT(b.test().start_echo(a_text, kPort, 100) == Status::kOk);
    b.run(20000);
    EXPECT(b.failed());
    EXPECT(g_now - started >= 3000 && g_now - started < 3200);
    EXPECT(lf::logged("link ended: connect timeout"));
  }
  end();

  // ---- 7. O_NONBLOCK does not take (lwIP's F_SETFL refuses anything but O_NONBLOCK with
  // ENOSYS). A blocking connect would hold the loop for lwIP's whole SYN timeout: the
  // adapter must notice and give the socket up instead of dialling.
  begin("a_socket_that_stays_blocking_is_never_dialled");
  lf::faults().setfl_fails = true;
  {
    EXPECT(b.test().start_echo(a_text, kPort, 100) != Status::kOk || (b.run(3000), b.failed()));
    EXPECT(lf::seen().blocking_calls == 0);
    EXPECT(lf::seen().dials == 0);
    EXPECT(lf::logged("could not make the socket non-blocking"));
    lf::faults().setfl_fails = false;
    b.run(100, false);
    EXPECT(b.echo_works(a_text));
  }
  end();

  // ---- 8. F_GETFL fails: -1 | O_NONBLOCK is not a flag set F_SETFL takes. Same rule.
  begin("a_failed_f_getfl_is_not_passed_on");
  lf::faults().getfl_fails = true;
  {
    EXPECT(b.test().start_echo(a_text, kPort, 100) != Status::kOk || (b.run(3000), b.failed()));
    EXPECT(lf::seen().blocking_calls == 0 && lf::seen().dials == 0);
    lf::faults().getfl_fails = false;
    b.run(100, false);
    EXPECT(b.echo_works(a_text));
  }
  end();

  // ---- 9. every lwIP socket is taken (CONFIG_LWIP_MAX_SOCKETS: an API client flood, the web
  // server, the HTTPS worker). socket() gives ENFILE: the connect fails at once, says so,
  // and works again once a socket is free.
  begin("no_free_socket_is_said_and_recovered_from");
  {
    int held[lf::kMaxSockets];
    for (int &fd : held)
      fd = ::socket(AF_INET, SOCK_STREAM, 0);
    EXPECT(held[lf::kMaxSockets - 1] >= 0);
    EXPECT(b.test().start_echo(a_text, kPort, 100) == Status::kLinkDown);
    EXPECT(lf::logged("no socket free"));
    for (const int fd : held)
      ::close(fd);
    b.run(100, false);
    EXPECT(b.echo_works(a_text));
  }
  end();

  // ---- 10. no DNS server (between a Wi-Fi drop and the next lease): lwIP refuses the lookup
  // with ERR_VAL. That is the network being down, not a bad argument.
  begin("no_dns_server_is_a_link_down");
  lf::set_dns_server(false);
  {
    EXPECT(b.test().start_echo("cloud.test", kPort, 100) == Status::kLinkDown);
    EXPECT(lf::logged("name lookup not possible"));
    lf::set_dns_server(true);
    EXPECT(b.echo_works("cloud.test"));
  }
  end();

  // ---- 11. lwIP's table of lookups is full (ERR_MEM): also the network, not the argument.
  begin("a_full_dns_table_is_a_link_down");
  lf::set_dns_table_full(true);
  {
    EXPECT(b.test().start_echo("cloud.test", kPort, 100) == Status::kLinkDown);
    EXPECT(lf::logged("name lookup not possible"));
    lf::set_dns_table_full(false);
    EXPECT(b.echo_works("cloud.test"));
  }
  end();

  // ---- 12. the lookup fails (lwIP calls back with NULL): one kClosed, with its reason.
  begin("a_failed_lookup_ends_with_its_reason");
  lf::set_name("cloud.test", 0, 3);
  {
    EXPECT(b.test().start_echo("cloud.test", kPort, 100) == Status::kOk);
    b.run(5000);
    EXPECT(b.failed() && lf::seen().dials == 0);
    EXPECT(lf::logged("link ended: name lookup failed"));
  }
  end();

  // ---- 13. a lookup that is not answered within the connect timeout is given up. Its late
  // answer must not be taken for a later lookup's, so no new lookup starts until it has come
  // home; one that stays out for minutes is said in the log. Then all works again.
  begin("an_unanswered_lookup_is_given_up_and_said");
  b.link.set_connect_timeout(2000);
  {
    EXPECT(b.test().start_echo("never.test", kPort, 100) == Status::kOk);
    b.run(10000);
    EXPECT(b.failed());
    EXPECT(lf::logged("link ended: name lookup timeout"));
    EXPECT(b.test().start_echo("cloud.test", kPort, 100) == Status::kBusy);
    b.run(130000, false);
    EXPECT(b.test().start_echo("cloud.test", kPort, 100) == Status::kBusy);
    EXPECT(lf::logged("name lookup given up"));
    lf::answer_late("never.test", kCloudB);
    b.run(100, false);
    EXPECT(lf::seen().dials == 0);  // the late answer is dropped, not dialled
    EXPECT(b.echo_works("cloud.test"));
    EXPECT(lf::seen().last_dial_ip == kCloudA);
  }
  end();

  // ---- 14. Wi-Fi drops mid-session: no route. lwIP fails the send with EHOSTUNREACH
  // (ERR_RTE). A connect meanwhile fails at once, and is told in the next pass. When the
  // route is back, the next connect works.
  begin("a_wifi_drop_ends_the_session_with_no_route_and_it_comes_back");
  lf::set_peer(kCloudA, kPort, lf::Peer{lf::PeerKind::kSilent, 2, 0, 4096});
  {
    EXPECT(b.test().start_echo(a_text, kPort, 200000) == Status::kOk);
    b.run(200, false);
    EXPECT(b.test().echo_state() == SelfTest::EchoState::kRunning);
    lf::faults().route_down = true;
    b.run(2000);
    EXPECT(b.failed());
    EXPECT(lf::logged("link ended: no route"));
    lf::clear_log();
    const uint32_t events_before = b.core.stats().tcp_events;
    EXPECT(b.test().start_echo(a_text, kPort, 100) == Status::kOk);
    EXPECT(b.core.stats().tcp_events == events_before);  // nothing inside the call
    b.run(1000);
    EXPECT(b.failed());
    EXPECT(lf::logged("link ended: no route"));
    lf::faults().route_down = false;
    lf::set_peer(kCloudA, kPort, lf::Peer{});
    EXPECT(b.echo_works(a_text));
  }
  end();

  // ---- 15. the board's address changed (a new DHCP lease): lwIP aborts the connections of
  // the old address (ECONNABORTED).
  begin("an_aborted_session_says_so");
  lf::set_peer(kCloudA, kPort, lf::Peer{lf::PeerKind::kSilent, 2, 0, 4096});
  {
    EXPECT(b.test().start_echo(a_text, kPort, 200000) == Status::kOk);
    b.run(200, false);
    lf::faults().abort_all = ECONNABORTED;
    b.run(2000);
    EXPECT(b.failed());
    EXPECT(lf::logged("link ended: aborted"));
    lf::set_peer(kCloudA, kPort, lf::Peer{});
    EXPECT(b.echo_works(a_text));
  }
  end();

  // ---- 16. the far end closes, or resets, mid-run: each said with its own reason.
  begin("a_close_and_a_reset_by_the_far_end_are_told_apart");
  lf::set_peer(kCloudA, kPort, lf::Peer{lf::PeerKind::kCloseAfter, 2, 1000, 4096});
  {
    EXPECT(b.test().start_echo(a_text, kPort, 1000) == Status::kOk);
    b.run(5000);
    EXPECT(b.failed() && lf::logged("link ended: closed by the far end"));
    lf::clear_log();
    lf::set_peer(kCloudA, kPort, lf::Peer{lf::PeerKind::kResetAfter, 2, 1000, 4096});
    EXPECT(b.test().start_echo(a_text, kPort, 5000) == Status::kOk);
    b.run(5000);
    EXPECT(b.failed() && lf::logged("link ended: reset"));
    lf::set_peer(kCloudA, kPort, lf::Peer{});
    EXPECT(b.echo_works(a_text));
  }
  end();

  // ---- 17. back-pressure: lwIP takes part of a send. Nothing lost, nothing twice.
  begin("partial_sends_lose_nothing");
  lf::set_peer(kCloudA, kPort, lf::Peer{lf::PeerKind::kEcho, 2, 0, 700});
  EXPECT(b.echo_works(a_text, 60000));
  EXPECT(b.link.stats().short_sends > 0);
  end();

  EXPECT(b.core.stats().reentered == 0);
  std::printf("lwip driver: %d checks, %d failures: %s\n", g_checks, g_failures, g_failures == 0 ? "PASS" : "FAIL");
  return g_failures == 0 ? 0 : 1;
}
