// The model of lwIP's socket layer. See fake_lwip.h. Citations are to ESP-IDF 5.5.6's lwIP:
// sockets.c, api_lib.c, api_msg.c and dns.c under components/lwip/lwip/src.
#include "fake_lwip.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

#include "lwip/dns.h"
#include "lwip/sockets.h"

namespace lwipfake {
namespace {

enum class St : uint8_t { kNew, kSynSent, kEstablished, kDead };

struct Sock {
  bool used = false;
  bool nonblocking = false;
  St st = St::kNew;
  int pending_err = 0;     // netconn's pending_err, as an errno
  int dead_err = 0;        // what recv and send say once the pcb is gone
  bool err_told = false;   // the error message in the receive mailbox has been read once
  bool sendevent = false;  // select() says writable
  bool fin = false;        // the far end closed in good order
  uint32_t ip = 0;
  uint16_t port = 0;
  Peer peer;
  int countdown = 0;
  uint32_t taken = 0;  // bytes the far end has read
  std::deque<uint8_t> in_flight;
  std::deque<uint8_t> rx;
};

struct NameEntry {
  std::string name;
  uint32_t ip = 0;
  int after = 0;
  bool answers = false;
};

struct Lookup {
  std::string name;
  dns_found_callback found = nullptr;
  void *arg = nullptr;
  int countdown = 0;
  bool answers = false;
  uint32_t ip = 0;
};

struct Net {
  Sock sockets[kMaxSockets];
  struct PeerAt {
    uint32_t ip;
    uint16_t port;
    Peer peer;
  };
  std::vector<PeerAt> peers;
  std::vector<NameEntry> names;
  std::vector<Lookup> lookups;
  bool dns_server = true;
  bool dns_full = false;
  Faults faults;
  Seen seen;
  int lock_depth = 0;
};

Net &net() {
  static Net n;
  return n;
}
std::vector<std::string> &log_lines() {
  static std::vector<std::string> lines;
  return lines;
}

Sock *get(int fd) {
  const int i = fd - kSocketOffset;
  if (i < 0 || i >= kMaxSockets || !net().sockets[i].used)
    return nullptr;
  return &net().sockets[i];
}

// api_msg.c err_tcp: the pcb is gone, the error is pending, and select() is woken for read,
// write and error alike.
void kill(Sock &s, int error) {
  s.st = St::kDead;
  s.pending_err = error;
  s.dead_err = error;
  s.sendevent = true;
  s.in_flight.clear();
}

const Peer *peer_at(uint32_t ip, uint16_t port) {
  for (const auto &p : net().peers) {
    if (p.ip == ip && p.port == port)
      return &p.peer;
  }
  return nullptr;
}

}  // namespace

void reset() {
  Net &n = net();
  for (Sock &s : n.sockets)
    s = Sock{};
  n.peers.clear();
  n.names.clear();
  n.lookups.clear();
  n.dns_server = true;
  n.dns_full = false;
  n.faults = Faults{};
  n.seen = Seen{};
}

void set_peer(uint32_t ip, uint16_t port, const Peer &peer) {
  for (auto &p : net().peers) {
    if (p.ip == ip && p.port == port) {
      p.peer = peer;
      return;
    }
  }
  net().peers.push_back({ip, port, peer});
}

void set_name(const char *name, uint32_t ip, int after) {
  for (auto &e : net().names) {
    if (e.name == name) {
      e.ip = ip;
      e.after = after;
      e.answers = true;
      return;
    }
  }
  net().names.push_back({name, ip, after, true});
}

void answer_late(const char *name, uint32_t ip) {
  for (auto &l : net().lookups) {
    if (l.name == name) {
      l.answers = true;
      l.ip = ip;
      l.countdown = 0;
    }
  }
}

void set_dns_server(bool present) { net().dns_server = present; }
void set_dns_table_full(bool full) { net().dns_full = full; }
Faults &faults() { return net().faults; }
const Seen &seen() { return net().seen; }

void step() {
  Net &n = net();
  if (n.faults.abort_all != 0) {
    for (Sock &s : n.sockets) {
      if (s.used && s.st == St::kEstablished)
        kill(s, n.faults.abort_all);
    }
    n.faults.abort_all = 0;
  }
  for (Sock &s : n.sockets) {
    if (!s.used)
      continue;
    if (s.st == St::kSynSent) {
      if (s.peer.kind == PeerKind::kHang || s.countdown-- > 0)
        continue;
      if (s.peer.kind == PeerKind::kRefuse) {
        kill(s, ECONNRESET);  // an RST in SYN_SENT is ERR_RST (tcp_in.c), so ECONNRESET, not ECONNREFUSED
        continue;
      }
      s.st = St::kEstablished;
      s.sendevent = true;  // api_msg.c lwip_netconn_do_connected: NETCONN_EVT_SENDPLUS
      continue;
    }
    if (s.st != St::kEstablished || n.faults.route_down)
      continue;
    // The far end reads up to one segment per turn.
    size_t moved = 0;
    while (!s.in_flight.empty() && moved < 1460) {
      if (s.peer.kind == PeerKind::kSilent)
        break;
      const uint8_t b = s.in_flight.front();
      s.in_flight.pop_front();
      moved++;
      s.taken++;
      if (s.peer.kind == PeerKind::kEcho)
        s.rx.push_back(b);
      if ((s.peer.kind == PeerKind::kCloseAfter || s.peer.kind == PeerKind::kResetAfter) && s.taken >= s.peer.limit)
        break;
    }
    if (s.peer.kind == PeerKind::kCloseAfter && s.taken >= s.peer.limit)
      s.fin = true;
    if (s.peer.kind == PeerKind::kResetAfter && s.taken >= s.peer.limit)
      kill(s, ECONNRESET);
  }
  // dns.c: the answer, or the failure (NULL), is given to the callback on the tcpip thread.
  for (size_t i = 0; i < n.lookups.size();) {
    Lookup &l = n.lookups[i];
    if (!l.answers || l.countdown-- > 0) {
      i++;
      continue;
    }
    const Lookup done = l;
    n.lookups.erase(n.lookups.begin() + static_cast<long>(i));
    ip_addr_t address{htonl(done.ip)};
    done.found(done.name.c_str(), done.ip != 0 ? &address : nullptr, done.arg);
  }
}

void log_line(char level, const char *tag, const char *format, ...) {
  char text[512];
  va_list args;
  va_start(args, format);
  std::vsnprintf(text, sizeof(text), format, args);
  va_end(args);
  log_lines().push_back(std::string(1, level) + " [" + tag + "] " + text);
}
bool logged(const char *needle) {
  for (const auto &line : log_lines()) {
    if (line.find(needle) != std::string::npos)
      return true;
  }
  return false;
}
void clear_log() { log_lines().clear(); }
void print_log() {
  for (const auto &line : log_lines())
    std::printf("    log: %s\n", line.c_str());
}
void lock_taken() { net().lock_depth++; }
void lock_released() { net().lock_depth--; }

}  // namespace lwipfake

using lwipfake::St;
using lwipfake::Sock;

// ---------------------------------------------------------------------------- the socket calls
// Defined here for this program only: the adapter's calls bind to these, not to the host's.

extern "C" {

// sockets.c alloc_socket: no free slot is ENFILE.
int socket(int domain, int type, int) {
  if (domain != AF_INET || type != SOCK_STREAM) {
    errno = EINVAL;
    return -1;
  }
  auto &n = lwipfake::net();
  for (int i = 0; i < lwipfake::kMaxSockets; i++) {
    if (!n.sockets[i].used) {
      n.sockets[i] = Sock{};
      n.sockets[i].used = true;
      n.seen.open_sockets++;
      return i + lwipfake::kSocketOffset;
    }
  }
  errno = ENFILE;
  return -1;
}

int close(int fd) {
  Sock *s = lwipfake::get(fd);
  if (s == nullptr) {
    errno = EBADF;
    return -1;
  }
  *s = Sock{};
  lwipfake::net().seen.open_sockets--;
  return 0;
}

// sockets.c lwip_fcntl: F_GETFL gives O_NONBLOCK and the access mode; F_SETFL takes
// O_NONBLOCK alone (the access mode bits are ignored) and refuses anything else with ENOSYS.
int fcntl(int fd, int cmd, ...) {
  va_list args;
  va_start(args, cmd);
  const int val = va_arg(args, int);
  va_end(args);
  Sock *s = lwipfake::get(fd);
  if (s == nullptr) {
    errno = EBADF;
    return -1;
  }
  auto &f = lwipfake::faults();
  if (cmd == F_GETFL) {
    if (f.getfl_fails) {
      errno = EBADF;
      return -1;
    }
    return O_RDWR | (s->nonblocking ? O_NONBLOCK : 0);
  }
  if (cmd == F_SETFL) {
    const int rest = val & ~(O_RDONLY | O_WRONLY | O_RDWR);
    if (f.setfl_fails || (rest & ~O_NONBLOCK) != 0) {
      errno = ENOSYS;
      return -1;
    }
    s->nonblocking = (rest & O_NONBLOCK) != 0;
    return 0;
  }
  errno = ENOSYS;
  return -1;
}

int setsockopt(int fd, int, int, const void *, socklen_t) {
  if (lwipfake::get(fd) == nullptr) {
    errno = EBADF;
    return -1;
  }
  return 0;
}

// api_lib.c netconn_err: SO_ERROR reads the pending error and clears it.
int getsockopt(int fd, int level, int option, void *value, socklen_t *size) {
  Sock *s = lwipfake::get(fd);
  if (s == nullptr) {
    errno = EBADF;
    return -1;
  }
  if (level != SOL_SOCKET || option != SO_ERROR || *size < sizeof(int)) {
    errno = ENOPROTOOPT;
    return -1;
  }
  *static_cast<int *>(value) = s->pending_err;
  s->pending_err = 0;
  if (lwipfake::faults().reset_after_soerror && s->st == St::kSynSent) {
    lwipfake::faults().reset_after_soerror = false;
    lwipfake::kill(*s, ECONNRESET);
  }
  return 0;
}

// sockets.c lwip_connect, api_msg.c lwip_netconn_do_connect: a non-blocking connect starts and
// gives EINPROGRESS; with no route tcp_connect fails at once with ERR_RTE (EHOSTUNREACH).
int connect(int fd, const struct sockaddr *address, socklen_t) {
  Sock *s = lwipfake::get(fd);
  if (s == nullptr) {
    errno = EBADF;
    return -1;
  }
  auto &n = lwipfake::net();
  if (s->st != St::kNew) {
    errno = s->st == St::kSynSent ? EALREADY : EISCONN;
    return -1;
  }
  const auto *in = reinterpret_cast<const sockaddr_in *>(address);
  s->ip = ntohl(in->sin_addr.s_addr);
  s->port = ntohs(in->sin_port);
  n.seen.dials++;
  n.seen.last_dial_ip = s->ip;
  if (n.faults.route_down) {
    errno = EHOSTUNREACH;
    return -1;
  }
  const lwipfake::Peer *peer = lwipfake::peer_at(s->ip, s->port);
  s->peer = peer != nullptr ? *peer : lwipfake::Peer{lwipfake::PeerKind::kRefuse, 1, 0, 0};
  s->countdown = s->peer.answer_after;
  s->st = St::kSynSent;
  if (!s->nonblocking) {
    // A blocking connect holds the caller until the far end answers, or until lwIP gives up
    // after its SYN retries (tens of seconds). The loop thread would stand still meanwhile.
    n.seen.blocking_calls++;
    errno = ETIMEDOUT;
    lwipfake::kill(*s, ETIMEDOUT);
    return -1;
  }
  errno = EINPROGRESS;
  return -1;
}

// api_msg.c lwip_netconn_do_getaddr: the remote address is known from the moment the connect
// starts (SYN_SENT), and ERR_CONN (ENOTCONN) once the pcb is gone.
int getpeername(int fd, struct sockaddr *name, socklen_t *size) {
  Sock *s = lwipfake::get(fd);
  if (s == nullptr) {
    errno = EBADF;
    return -1;
  }
  if (s->st == St::kNew || s->st == St::kDead) {
    errno = ENOTCONN;
    return -1;
  }
  sockaddr_in peer{};
  peer.sin_family = AF_INET;
  peer.sin_port = htons(s->port);
  peer.sin_addr.s_addr = htonl(s->ip);
  std::memcpy(name, &peer, *size < sizeof(peer) ? *size : sizeof(peer));
  *size = sizeof(peer);
  return 0;
}

// sockets.c lwip_send, api_msg.c lwip_netconn_do_write and do_writemore: a write while the
// connect is still out is ERR_INPROGRESS; a non-blocking write takes what fits, and nothing
// fitting is EWOULDBLOCK (ERR_MEM is turned into that); no route is ERR_RTE.
ssize_t send(int fd, const void *data, size_t size, int) {
  Sock *s = lwipfake::get(fd);
  if (s == nullptr) {
    errno = EBADF;
    return -1;
  }
  if (s->st == St::kSynSent) {
    errno = EINPROGRESS;
    return -1;
  }
  if (s->st == St::kDead) {
    errno = s->dead_err != 0 ? s->dead_err : ENOTCONN;
    return -1;
  }
  if (s->st != St::kEstablished) {
    errno = ENOTCONN;
    return -1;
  }
  if (lwipfake::faults().route_down) {
    errno = EHOSTUNREACH;
    return -1;
  }
  const size_t room = s->peer.window > s->in_flight.size() ? s->peer.window - s->in_flight.size() : 0;
  if (room == 0) {
    errno = EWOULDBLOCK;
    return -1;
  }
  const size_t take = size < room ? size : room;
  const auto *bytes = static_cast<const uint8_t *>(data);
  s->in_flight.insert(s->in_flight.end(), bytes, bytes + take);
  return static_cast<ssize_t>(take);
}

// sockets.c lwip_recv_tcp, api_lib.c netconn_recv_data: before the connect is done the board
// gave ENOTCONN (19 Dec 2026); data first, then 0 after a FIN; after an error the error once
// (from the receive mailbox), then ENOTCONN.
ssize_t recv(int fd, void *out, size_t size, int) {
  Sock *s = lwipfake::get(fd);
  if (s == nullptr) {
    errno = EBADF;
    return -1;
  }
  if (!s->nonblocking)
    lwipfake::net().seen.blocking_calls++;
  if (s->st == St::kNew || s->st == St::kSynSent) {
    errno = ENOTCONN;
    return -1;
  }
  if (!s->rx.empty()) {
    size_t n = 0;
    auto *bytes = static_cast<uint8_t *>(out);
    while (n < size && !s->rx.empty()) {
      bytes[n++] = s->rx.front();
      s->rx.pop_front();
    }
    return static_cast<ssize_t>(n);
  }
  if (s->st == St::kDead) {
    errno = s->err_told ? ENOTCONN : s->dead_err;
    s->err_told = true;
    return -1;
  }
  if (s->fin)
    return 0;
  errno = EWOULDBLOCK;
  return -1;
}

}  // extern "C"

// Outside the extern "C" block: it takes the linkage of the SDK's own declaration.
// sockets.c lwip_select: writable when sendevent is set (connected, or broken), readable when
// data, a close or an error is waiting.
int select(int nfds, fd_set *readable, fd_set *writable, fd_set *errors, struct timeval *) {
  auto &n = lwipfake::net();
  if (nfds > lwipfake::kFdSetSize) {
    n.seen.fd_set_overflow++;  // newlib's fd_set holds 64 descriptors
    errno = EINVAL;
    return -1;
  }
  int ready = 0;
  fd_set r, w;
  FD_ZERO(&r);
  FD_ZERO(&w);
  for (int fd = 0; fd < nfds; fd++) {
    const bool asked_r = readable != nullptr && FD_ISSET(fd, readable);
    const bool asked_w = writable != nullptr && FD_ISSET(fd, writable);
    if (!asked_r && !asked_w)
      continue;
    Sock *s = lwipfake::get(fd);
    if (s == nullptr) {
      errno = EBADF;
      return -1;
    }
    if (asked_r && (!s->rx.empty() || s->fin || s->st == St::kDead)) {
      FD_SET(fd, &r);
      ready++;
    }
    if (asked_w && s->sendevent) {
      FD_SET(fd, &w);
      ready++;
    }
  }
  if (readable != nullptr)
    *readable = r;
  if (writable != nullptr)
    *writable = w;
  if (errors != nullptr)
    FD_ZERO(errors);
  return ready;
}

// dns.c dns_gethostbyname_addrtype_n: an address in octet notation, or a name in the cache,
// is ERR_OK at once; no DNS server is ERR_VAL; a full table is ERR_MEM; otherwise ERR_INPROGRESS
// and the callback later, on the tcpip thread, with the address or NULL.
err_t dns_gethostbyname_addrtype(const char *hostname, ip_addr_t *addr, dns_found_callback found, void *arg, uint8_t) {
  auto &n = lwipfake::net();
  n.seen.lookups++;
  if (n.lock_depth <= 0)
    n.seen.lookups_unlocked++;
  if (hostname == nullptr || found == nullptr)
    return ERR_ARG;
  in_addr literal{};
  if (inet_pton(AF_INET, hostname, &literal) == 1) {
    addr->addr = literal.s_addr;
    return ERR_OK;
  }
  if (!n.dns_server)
    return ERR_VAL;
  if (n.dns_full)
    return ERR_MEM;
  lwipfake::Lookup lookup;
  lookup.name = hostname;
  lookup.found = found;
  lookup.arg = arg;
  for (const auto &e : n.names) {
    if (e.name == hostname) {
      lookup.answers = e.answers;
      lookup.ip = e.ip;
      lookup.countdown = e.after;
    }
  }
  n.lookups.push_back(lookup);
  return ERR_INPROGRESS;
}
