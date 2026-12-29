#pragma once
// vcore::TcpClient: one outbound TCP connection that never blocks the loop.
//
//   host   POSIX sockets. Only a dotted address in 127.0.0.0/8 is dialled: anything else is
//          refused before any socket call (vcore::is_loopback_ipv4), names included.
//   esp32  lwIP sockets. A host name is looked up without waiting (the lookup answers on the
//          network thread and is taken up in poll()). Compiled and linked, never run.
//
// The shape is the same on both: connect() starts and returns, poll() does the rest once
// per loop pass and hands the core what happened through Core::on_tcp.
//
//   connect   kOk: an event follows, kConnected or kClosed, in a later poll() and never
//             inside connect(). A connect that is not answered within the connect timeout
//             is given up and reported as kClosed. kBusy while a connection is open or
//             being made. kRefused for an address this build may not dial.
//   send      takes what the socket has room for and says how much: that is the
//             back-pressure. 0 is "full now, try again next pass", not an error.
//             kLinkDown when there is no connection.
//   close     ours: at once, final and silent. No event follows it, and nothing that the
//             old connection still had on its way is delivered.
//   peer      an orderly close and a reset both end in one kClosed event, after the bytes
//             that arrived before it. After any close, connect() works again.

#include "esphome/components/visonic_core/vc_core.h"
#include "esphome/components/visonic_core/vc_ports.h"
#include "esphome/core/defines.h"

#ifdef USE_VISONIC_LTE
#include "va_lte.h"
#endif

#if defined(USE_HOST) || defined(USE_ESP32)

#ifdef USE_ESP32
#include <atomic>
#endif

namespace esphome::visonic {

class TcpLink final : public vcore::TcpClient {
 public:
  static constexpr uint32_t CONNECT_TIMEOUT_MS = 10000;
  // What one loop pass reads at most, in pieces of at most CHUNK. The rest stays in the socket.
  static constexpr size_t CHUNK = 256;
  static constexpr int READS_PER_PASS = 8;

  struct Stats {
    uint32_t socket_calls = 0;      // socket() calls made. Stays as it is for a refused address
    uint32_t refused = 0;           // connect() calls refused because of the address
    uint32_t connected = 0;         // connections that came up
    uint32_t connect_failed = 0;    // connects the far end refused, or that failed some other way
    uint32_t connect_timeouts = 0;  // connects given up because nobody answered in time
    uint32_t closed_by_peer = 0;    // orderly closes from the far end
    uint32_t resets = 0;            // connections that broke: a reset, or an error on send or receive
    uint32_t closed_by_us = 0;
    uint32_t tx_bytes = 0;
    uint32_t rx_bytes = 0;
    uint32_t short_sends = 0;       // sends that took fewer bytes than offered
    uint32_t no_socket = 0;         // robust: socket() failed (every lwIP socket taken), or the socket could not be set up
    uint32_t name_failures = 0;     // robust: the name lookup could not start, failed, or was not answered in time
  };

  // robust: why the last connection, or the last attempt at one, ended. Logged as
  // "link ended: <name> (errno N)" when it is not our own close, at WARN when it differs
  // from the reason before it and at DEBUG when it repeats.
  enum class End : uint8_t {
    kNone,
    kNoSocket,         // socket() failed: ENFILE when every lwIP socket is taken
    kSocketSetup,      // the socket could not be made non-blocking: it is never dialled
    kNameUnavailable,  // the lookup could not start (no DNS server, lwIP's table full)
    kNameFailed,       // the lookup answered "not found", or timed out inside lwIP
    kNameTimeout,      // the lookup was not answered within the connect timeout
    kRefused,          // the far end refused the connect (lwIP: ECONNRESET in SYN_SENT)
    kNoRoute,          // EHOSTUNREACH or ENETUNREACH: the network is gone (Wi-Fi down)
    kConnectFailed,    // any other connect failure
    kConnectTimeout,   // nobody answered the connect
    kPeerClosed,       // the far end closed in good order
    kReset,            // the far end reset the connection
    kAborted,          // lwIP aborted it (ECONNABORTED: the board's address changed, retries ran out)
    kIoFailed,         // a send or receive failed some other way
  };
  static const char *end_name(End end);

  void set_connect_timeout(uint32_t ms) { this->connect_timeout_ms_ = ms; }
  bool connected() const { return this->state_ == State::UP; }
  bool idle() const { return this->state_ == State::DOWN && !this->closed_event_; }
  const Stats &stats() const { return this->stats_; }
#ifdef USE_VISONIC_LTE
  // Every connection is then made on the network the LteLink names, and on no other.
  void set_lte(LteLink *lte) { this->lte_ = lte; }
#endif
  End last_end() const { return this->last_end_; }
  int last_errno() const { return this->last_errno_; }

  vcore::Status connect(const char *host, uint16_t port) override;
  vcore::Result<size_t> send(vcore::ByteView bytes) override;
  void close() override;

  // Loop thread, once per loop pass, before Core::tick: connect progress, received bytes,
  // and the end of a connection, each handed to the core as an event.
  void poll(vcore::Core &core, vcore::ms_t now);

 private:
  enum class State : uint8_t { DOWN, RESOLVING, CONNECTING, UP };

  vcore::Status open_(uint32_t ipv4_network_order);
  void drop_();              // close the socket, keep the counters
  void lost_(End why, int error);  // the connection ended and it was not our doing: owe the core a kClosed
  void ended_(End why, int error);  // say why, and remember it
  static End io_end_(int error);    // what a failed send or receive means

  State state_{State::DOWN};
  int fd_{-1};
  uint16_t port_{0};
  uint32_t connect_timeout_ms_{CONNECT_TIMEOUT_MS};
  bool started_{false};       // connect() ran since the last poll: the timeout counts from that poll
  bool up_event_{false};      // the connect succeeded at once: owe the core a kConnected
  bool closed_event_{false};  // owe the core a kClosed
  vcore::ms_t connect_deadline_{0};
  vcore::ms_t last_now_{0};  // the time of the last poll(): connect() is not given one
  Stats stats_;
#ifdef USE_VISONIC_LTE
  LteLink *lte_{nullptr};
  Route route_;  // of the connection being made or open
#endif
  End last_end_{End::kNone};
  int last_errno_{0};

#ifdef USE_ESP32
  // The name lookup answers on the network thread. It writes the address, then the state.
  static void resolved_(const char *name, const void *address, void *self);
  std::atomic<uint8_t> lookup_{0};  // 0 none, 1 waiting, 2 found, 3 failed, 4 given up and still out
  static constexpr uint8_t LOOKUP_ABANDONED = 4;
  std::atomic<uint32_t> lookup_ipv4_{0};
  // robust: when the lookup that is still out was given up, and whether a wait of minutes
  // for it has been said in the log. lwIP calls back on every path (dns.c: dns_check_entry
  // after its retries, dns_clear_cache), so a wait that long is a fault worth a line.
  static constexpr uint32_t LOOKUP_OUT_TOO_LONG_MS = 120000;
  vcore::ms_t abandoned_at_{0};
  bool abandoned_reported_{false};
#endif
};

}  // namespace esphome::visonic

#endif  // USE_HOST || USE_ESP32
