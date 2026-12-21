#pragma once
// A model of lwIP's socket layer, as ESP-IDF 5.5 builds it, for the TCP client adapter.
//
// The adapter (components/visonic/va_tcp.cpp) is compiled with USE_ESP32 against the headers
// of ./shim, so the code that runs on the board runs here. The functions it calls (socket,
// connect, send, recv, select, getsockopt, setsockopt, getpeername, fcntl, close and
// dns_gethostbyname_addrtype) are defined by fake_lwip.cpp for this one program, with
// lwIP's behaviour where it is not the host's. Each one cites the lwIP source it follows
// (~/Library/Caches/esphome/idf/frameworks/5.5.6/components/lwip/lwip/src).
//
// There is no network. The far end of each connection is a Peer of this file, and the
// "tcpip thread" is step(): the test calls it between loop passes, and that is where
// connects are answered, bytes echoed, connections broken and name lookups answered.
#include <cstddef>
#include <cstdint>

namespace lwipfake {

// sdkconfig of the esp32 builds: CONFIG_LWIP_MAX_SOCKETS=12. newlib's FD_SETSIZE is 64 and
// lwipopts.h puts the sockets at the top: LWIP_SOCKET_OFFSET = FD_SETSIZE - MAX_SOCKETS.
constexpr int kMaxSockets = 12;
constexpr int kFdSetSize = 64;
constexpr int kSocketOffset = kFdSetSize - kMaxSockets;

enum class PeerKind : uint8_t {
  kEcho,        // answers the connect, sends back what it gets
  kRefuse,      // answers the SYN with a reset
  kHang,        // never answers the SYN
  kCloseAfter,  // takes `limit` bytes, then closes in good order (FIN)
  kResetAfter,  // takes `limit` bytes, then resets
  kSilent,      // answers the connect, reads nothing (the send window fills)
};

struct Peer {
  PeerKind kind = PeerKind::kEcho;
  int answer_after = 3;  // steps before the SYN-ACK (or the reset) comes back
  uint32_t limit = 0;
  size_t window = 2048;  // what our side may have unacknowledged (lwIP's TCP_SND_BUF, roughly)
};

// Forget every socket, peer, name and fault. The log is kept.
void reset();
// The peer at ip (host order) and port. A dial to an address with no peer is refused.
void set_peer(uint32_t ip, uint16_t port, const Peer &peer);
// One turn of the tcpip thread.
void step();

// ---- names
// `name` resolves to `ip` (host order) after `after` steps; ip 0: the lookup fails (lwIP
// calls back with NULL). A name with no entry is never answered until answer_late().
void set_name(const char *name, uint32_t ip, int after);
// The lookup of `name` that is still out is answered now, with `ip` (0: failed).
void answer_late(const char *name, uint32_t ip);
// lwIP refuses a lookup with ERR_VAL while no DNS server is set (dns.c,
// dns_gethostbyname_addrtype_n): the state between a Wi-Fi drop and the next DHCP lease.
void set_dns_server(bool present);
// lwIP's table of lookups in progress is full: dns_enqueue gives ERR_MEM.
void set_dns_table_full(bool full);

// ---- faults
struct Faults {
  bool getfl_fails = false;  // fcntl(F_GETFL) gives -1 (EBADF)
  bool setfl_fails = false;  // fcntl(F_SETFL) gives -1 (ENOSYS), the socket stays blocking
  bool route_down = false;   // no route: connect and send give EHOSTUNREACH (ERR_RTE)
  // The far end's reset lands between the adapter's SO_ERROR read and its select(): the
  // race of a connect that fails while it is being looked at.
  bool reset_after_soerror = false;
  // Break every established connection now with this errno (ECONNABORTED: lwIP aborts the
  // connections of an address that went away, tcp_netif_ip_addr_changed).
  int abort_all = 0;
};
Faults &faults();

struct Seen {
  uint32_t blocking_calls = 0;  // a connect or a recv on a socket that is not non-blocking: the loop would wait
  uint32_t dials = 0;
  uint32_t last_dial_ip = 0;     // host order
  uint32_t lookups = 0;
  uint32_t lookups_unlocked = 0;  // started without the core lock held
  uint32_t open_sockets = 0;
  uint32_t fd_set_overflow = 0;   // select() asked about a descriptor at or past FD_SETSIZE
};
const Seen &seen();

// ---- the adapter's log
bool logged(const char *needle);  // a line since clear_log() holds `needle`
void clear_log();
void print_log();

}  // namespace lwipfake
