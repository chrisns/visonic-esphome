#include "va_tcp.h"

#if defined(USE_HOST) || defined(USE_ESP32)

#include <cerrno>

#include "esphome/core/log.h"

#ifdef USE_HOST
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#ifdef USE_ESP32
#include <lwip/dns.h>
#include <lwip/ip_addr.h>
#include <lwip/sockets.h>

#include "esphome/core/helpers.h"

// robust: the name lookup is started under LwIPLock, which takes the tcpip core lock. Without
// core locking LwIPLock does nothing, and dns_gethostbyname_addrtype would run on the loop
// thread while lwIP's own thread works on the same table. Every esp32 build has it on today
// (sdkconfig CONFIG_LWIP_TCPIP_CORE_LOCKING=y); a configuration that turns it off fails here.
#if !LWIP_TCPIP_CORE_LOCKING
#error "va_tcp.cpp needs CONFIG_LWIP_TCPIP_CORE_LOCKING: its name lookup relies on the core lock"
#endif
#endif

namespace esphome::visonic {

static const char *const TAG = "visonic.tcp";

#ifdef MSG_NOSIGNAL
static constexpr int SEND_FLAGS = MSG_NOSIGNAL;
#else
static constexpr int SEND_FLAGS = 0;
#endif

static bool would_block(int error) { return error == EAGAIN || error == EWOULDBLOCK || error == EINTR; }

const char *TcpLink::end_name(End end) {
  switch (end) {
    case End::kNone:
      return "none";
    case End::kNoSocket:
      return "no socket free";
    case End::kSocketSetup:
      return "socket setup failed";
    case End::kNameUnavailable:
      return "name lookup not possible";
    case End::kNameFailed:
      return "name lookup failed";
    case End::kNameTimeout:
      return "name lookup timeout";
    case End::kRefused:
      return "connect refused";
    case End::kNoRoute:
      return "no route";
    case End::kConnectFailed:
      return "connect failed";
    case End::kConnectTimeout:
      return "connect timeout";
    case End::kPeerClosed:
      return "closed by the far end";
    case End::kReset:
      return "reset";
    case End::kAborted:
      return "aborted";
    case End::kIoFailed:
      return "send or receive failed";
  }
  return "?";
}

// robust: one line for every end that was not our own close. A reason that repeats (a cloud
// that stays away, redialled with backoff) goes to DEBUG, so the log is not filled with it.
void TcpLink::ended_(End why, int error) {
#ifdef USE_VISONIC_LTE
  if (this->lte_ != nullptr && this->route_.lte &&
      (why == End::kRefused || why == End::kConnectFailed || why == End::kConnectTimeout))
    this->lte_->address_failed(this->route_.address);
#endif
  if (why != this->last_end_) {
    ESP_LOGW(TAG, "link ended: %s (errno %d)", end_name(why), error);
  } else {
    ESP_LOGD(TAG, "link ended: %s (errno %d)", end_name(why), error);
  }
  this->last_end_ = why;
  this->last_errno_ = error;
}

TcpLink::End TcpLink::io_end_(int error) {
  switch (error) {
    case ECONNRESET:
    case EPIPE:
      return End::kReset;
    case ECONNABORTED:
    case ETIMEDOUT:
      return End::kAborted;
    case EHOSTUNREACH:
    case ENETUNREACH:
    case ENETDOWN:
      return End::kNoRoute;
    default:
      return End::kIoFailed;
  }
}

// ---------------------------------------------------------------------------- connect

vcore::Status TcpLink::connect(const char *host, uint16_t port) {
  if (host == nullptr || host[0] == '\0' || port == 0)
    return vcore::Status::kBadArgument;
  if (this->state_ != State::DOWN || this->closed_event_)
    return vcore::Status::kBusy;  // one connection, and the end of the last one has not been told yet
  this->port_ = port;
#ifdef USE_HOST
  // The local-only guard. It comes before socket(): a build or a test that names any other
  // address, or any name at all, never creates a socket.
  if (!vcore::is_loopback_ipv4(host)) {
    this->stats_.refused++;
    ESP_LOGE(TAG, "REFUSED: '%s' is not a loopback address. No socket was opened.", host);
    return vcore::Status::kRefused;
  }
  in_addr address{};
  if (inet_pton(AF_INET, host, &address) != 1)
    return vcore::Status::kBadArgument;
  return this->open_(address.s_addr);
#endif
#ifdef USE_ESP32
#ifdef USE_VISONIC_LTE
  if (this->lte_ != nullptr) {
    this->route_ = this->lte_->route();
    if (this->route_.interface[0] == '\0') {
      this->ended_(End::kNoRoute, 0);
      return vcore::Status::kLinkDown;
    }
    if (this->route_.lte) {
      if (this->route_.address == 0) {
        this->stats_.name_failures++;
        this->ended_(End::kNameUnavailable, 0);
        return vcore::Status::kLinkDown;
      }
      return this->open_(htonl(this->route_.address));
    }
  }
#endif
  // A name lookup that was given up is still out until lwIP calls back, and its answer
  // carries nothing that says which lookup it belongs to. So no new lookup starts before
  // the old one has come home: its late answer cannot be taken for the new one's.
  if (this->lookup_.load() == LOOKUP_ABANDONED) {
    if (!this->abandoned_reported_ && this->last_now_ - this->abandoned_at_ >= LOOKUP_OUT_TOO_LONG_MS) {
      this->abandoned_reported_ = true;
      ESP_LOGE(TAG, "a name lookup given up %u s ago has not come home: no new connection until lwIP answers it",
               (unsigned) ((this->last_now_ - this->abandoned_at_) / 1000));
    }
    return vcore::Status::kBusy;
  }
  this->abandoned_reported_ = false;
  ip_addr_t found{};
  this->lookup_.store(1);
  err_t err;
  {
    LwIPLock lock;
    err = dns_gethostbyname_addrtype(
        host, &found,
        [](const char *name, const ip_addr_t *address, void *self) { TcpLink::resolved_(name, address, self); }, this,
        LWIP_DNS_ADDRTYPE_IPV4);
  }
  if (err == ERR_OK) {  // a literal address, or a name lwIP already knows
    this->lookup_.store(0);
    return this->open_(ip_addr_get_ip4_u32(&found));
  }
  if (err != ERR_INPROGRESS) {
    this->lookup_.store(0);
    if (err == ERR_ARG)
      return vcore::Status::kBadArgument;
    // robust: ERR_VAL is "no DNS server" (between a Wi-Fi drop and the next lease) and ERR_MEM
    // is lwIP's table of lookups full. Both are the network, not the argument.
    this->stats_.name_failures++;
    this->ended_(End::kNameUnavailable, static_cast<int>(err));
    return vcore::Status::kLinkDown;
  }
  this->state_ = State::RESOLVING;
  this->started_ = true;
  return vcore::Status::kOk;
#endif
}

#ifdef USE_ESP32
// On the network thread. The address first, then the state that tells poll() to read it.
void TcpLink::resolved_(const char *, const void *address, void *self) {
  auto *link = static_cast<TcpLink *>(self);
  if (link->lookup_.load() == LOOKUP_ABANDONED) {
    link->lookup_.store(0);  // the answer to a lookup that was given up: dropped, and a new one may start
    return;
  }
  if (link->lookup_.load() != 1)
    return;  // nobody is waiting for this answer any more
  const auto *found = static_cast<const ip_addr_t *>(address);
  if (found == nullptr) {
    link->lookup_.store(3);
    return;
  }
  link->lookup_ipv4_.store(ip_addr_get_ip4_u32(found));
  link->lookup_.store(2);
}
#endif

// Make the socket and start the connect. Nothing here waits, and nothing here calls the core.
vcore::Status TcpLink::open_(uint32_t ipv4_network_order) {
  this->stats_.socket_calls++;
  this->fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
  if (this->fd_ < 0) {
    // robust: ENFILE on lwIP when every socket is taken (CONFIG_LWIP_MAX_SOCKETS).
    this->fd_ = -1;
    this->stats_.no_socket++;
    this->ended_(End::kNoSocket, errno);
    return vcore::Status::kLinkDown;
  }
  // robust: a socket that is not non-blocking is never dialled. Its connect would hold the
  // loop thread until lwIP gives up the SYN (tens of seconds), and the panel line with it.
  // F_GETFL's -1 is not passed on: -1 | O_NONBLOCK is a flag set lwIP refuses (ENOSYS).
  const int flags = ::fcntl(this->fd_, F_GETFL, 0);
  if (flags < 0 || ::fcntl(this->fd_, F_SETFL, flags | O_NONBLOCK) != 0) {
    const int error = errno;
    ESP_LOGE(TAG, "could not make the socket non-blocking (errno %d): not dialled", error);
    ::close(this->fd_);
    this->fd_ = -1;
    this->stats_.no_socket++;
    this->ended_(End::kSocketSetup, error);
    return vcore::Status::kLinkDown;
  }
#ifdef USE_VISONIC_LTE
  if (this->lte_ != nullptr && !LteLink::bind_to(this->fd_, this->route_.interface)) {
    // The network went away since. Never dialled on whatever else is there.
    const int error = errno;
    ::close(this->fd_);
    this->fd_ = -1;
    this->ended_(End::kNoRoute, error);
    return vcore::Status::kLinkDown;
  }
#endif
  int on = 1;
  ::setsockopt(this->fd_, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
#ifdef SO_NOSIGPIPE
  ::setsockopt(this->fd_, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
  sockaddr_in peer{};
  peer.sin_family = AF_INET;
  peer.sin_port = htons(this->port_);
  peer.sin_addr.s_addr = ipv4_network_order;
  const int rc = ::connect(this->fd_, reinterpret_cast<const sockaddr *>(&peer), sizeof(peer));
  if (rc != 0 && errno != EINPROGRESS) {
    // Known at once. It is still told as an event, in the next poll(), like every other
    // end of a connect: a request never completes inside the call that makes it.
    const int error = errno;
    this->drop_();
    this->stats_.connect_failed++;
    const End why = io_end_(error);
    this->ended_(why == End::kNoRoute ? why : error == ECONNREFUSED ? End::kRefused : End::kConnectFailed, error);
    this->closed_event_ = true;
    return vcore::Status::kOk;
  }
  this->state_ = rc == 0 ? State::UP : State::CONNECTING;
  this->up_event_ = rc == 0;
  this->started_ = true;
  return vcore::Status::kOk;
}

// ---------------------------------------------------------------------------- send, close

vcore::Result<size_t> TcpLink::send(vcore::ByteView bytes) {
  if (this->state_ != State::UP || this->up_event_)
    return vcore::Status::kLinkDown;  // not up, or up and the core has not been told yet
  if (bytes.empty())
    return size_t{0};
  const ssize_t sent = ::send(this->fd_, bytes.data, bytes.size, SEND_FLAGS);
  if (sent < 0) {
    if (would_block(errno)) {
      this->stats_.short_sends++;
      return size_t{0};  // full: nothing was taken, nothing is lost
    }
    this->lost_(io_end_(errno), errno);  // the kClosed event follows in the next poll()
    return vcore::Status::kLinkDown;
  }
  this->stats_.tx_bytes += static_cast<uint32_t>(sent);
  if (static_cast<size_t>(sent) < bytes.size)
    this->stats_.short_sends++;
  return static_cast<size_t>(sent);
}

void TcpLink::drop_() {
  if (this->fd_ >= 0)
    ::close(this->fd_);
  this->fd_ = -1;
  this->state_ = State::DOWN;
  this->up_event_ = false;
  this->started_ = false;
#ifdef USE_ESP32
  // A lookup that is still out stays marked as given up until its answer comes: connect()
  // refuses to start another before then. Anything else is forgotten.
  uint8_t seen = 1;
  if (this->lookup_.compare_exchange_strong(seen, LOOKUP_ABANDONED)) {
    this->abandoned_at_ = this->last_now_;
  } else if (seen != LOOKUP_ABANDONED) {
    this->lookup_.store(0);
  }
#endif
}

void TcpLink::lost_(End why, int error) {
  if (why != End::kPeerClosed)
    this->stats_.resets++;
  else
    this->stats_.closed_by_peer++;
  this->ended_(why, error);
  this->drop_();
  this->closed_event_ = true;
}

void TcpLink::close() {
  if (this->state_ != State::DOWN)
    this->stats_.closed_by_us++;
  this->drop_();
  // Ours: no event follows, not even one that was already owed for this connection.
  this->closed_event_ = false;
}

// ---------------------------------------------------------------------------- poll

void TcpLink::poll(vcore::Core &core, vcore::ms_t now) {
  this->last_now_ = now;
  if (this->started_) {
    this->started_ = false;
    this->connect_deadline_ = now + this->connect_timeout_ms_;
  }
  if (this->closed_event_) {
    this->closed_event_ = false;
    core.on_tcp(vcore::TcpEvent::kClosed, vcore::ByteView(), now);
    return;  // the core may have started the next connect: it is looked at in the next pass
  }
#ifdef USE_ESP32
  if (this->state_ == State::RESOLVING) {
    const uint8_t lookup = this->lookup_.load();
    if (lookup == 2) {
      this->lookup_.store(0);
      const vcore::ms_t deadline = this->connect_deadline_;
      if (this->open_(this->lookup_ipv4_.load()) != vcore::Status::kOk) {
        this->drop_();  // open_ said why
        this->stats_.connect_failed++;
        this->closed_event_ = true;
      }
      this->started_ = false;
      this->connect_deadline_ = deadline;  // one timeout covers the lookup and the connect
    } else if (lookup == 3 || now >= this->connect_deadline_) {
      (lookup == 3 ? this->stats_.connect_failed : this->stats_.connect_timeouts)++;
      this->stats_.name_failures++;
      this->ended_(lookup == 3 ? End::kNameFailed : End::kNameTimeout, 0);
      this->drop_();
      this->closed_event_ = true;
    }
    return;
  }
#endif
  if (this->state_ == State::CONNECTING) {
    // A non-blocking connect is finished when the socket has a verdict in SO_ERROR and a peer.
    int error = 0;
    socklen_t size = sizeof(error);
    sockaddr_in peer{};
    socklen_t peer_size = sizeof(peer);
    if (::getsockopt(this->fd_, SOL_SOCKET, SO_ERROR, &error, &size) != 0 || error != 0) {
      // lwIP: SO_ERROR is read once and cleared (api_lib.c netconn_err). A refused connect
      // shows as ECONNRESET there (an RST in SYN_SENT is ERR_RST), ECONNREFUSED on the host.
      if (error == 0)
        error = errno;
      this->stats_.connect_failed++;
      const End why = io_end_(error);
      this->ended_(why == End::kNoRoute                               ? why
                   : error == ECONNRESET || error == ECONNREFUSED ? End::kRefused
                                                                  : End::kConnectFailed,
                   error);
      this->drop_();
      core.on_tcp(vcore::TcpEvent::kClosed, vcore::ByteView(), now);
      return;
    }
    // lwIP fills in the peer address when connect() starts, so getpeername alone cannot tell
    // a connect in progress from a finished one there (on the board the first recv() then
    // failed with ENOTCONN and the link reset the cloud's SYN-ACK). Only a writable socket
    // with no SO_ERROR is connected. Zero timeout: this never waits.
    fd_set writable;
    FD_ZERO(&writable);
    FD_SET(this->fd_, &writable);
    timeval no_wait{0, 0};
    const bool can_write = ::select(this->fd_ + 1, nullptr, &writable, nullptr, &no_wait) > 0 &&
                           FD_ISSET(this->fd_, &writable);
    if (can_write && ::getpeername(this->fd_, reinterpret_cast<sockaddr *>(&peer), &peer_size) == 0) {
      this->state_ = State::UP;
      this->up_event_ = true;
    } else if (now >= this->connect_deadline_) {
      // Nobody answered. Give the connect up: a link that hangs here would never come back.
      this->stats_.connect_timeouts++;
      this->drop_();
      ESP_LOGW(TAG, "connect to port %u not answered in %u ms: given up", (unsigned) this->port_,
               (unsigned) this->connect_timeout_ms_);
      this->ended_(End::kConnectTimeout, 0);
      core.on_tcp(vcore::TcpEvent::kClosed, vcore::ByteView(), now);
      return;
    } else {
      return;
    }
  }
  if (this->state_ != State::UP)
    return;
  if (this->up_event_) {
    this->up_event_ = false;
    this->stats_.connected++;
    core.on_tcp(vcore::TcpEvent::kConnected, vcore::ByteView(), now);
  }
  // A bounded amount per pass. The core may close the link from inside an event, so the
  // state is looked at again before every read.
  uint8_t chunk[CHUNK];
  // It may also close and connect again, and a connect that succeeds at once owes the core
  // a kConnected first: no byte of the new connection is read in this pass then.
  for (int round = 0; round < READS_PER_PASS && this->state_ == State::UP && !this->up_event_; round++) {
    const ssize_t got = ::recv(this->fd_, chunk, sizeof(chunk), 0);
    if (got > 0) {
      this->stats_.rx_bytes += static_cast<uint32_t>(got);
      core.on_tcp(vcore::TcpEvent::kData, vcore::ByteView(chunk, static_cast<size_t>(got)), now);
      continue;
    }
    if (got < 0 && would_block(errno))
      return;
    // 0 is the far end closing in good order, after everything it sent has been read.
    // Anything else is a broken connection.
    const int error = got == 0 ? 0 : errno;
    this->lost_(got == 0 ? End::kPeerClosed : io_end_(error), error);
    this->closed_event_ = false;
    core.on_tcp(vcore::TcpEvent::kClosed, vcore::ByteView(), now);
    return;
  }
}

}  // namespace esphome::visonic

#endif  // USE_HOST || USE_ESP32
