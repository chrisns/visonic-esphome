#include "hm_net.h"

#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace vhome {

static constexpr uint32_t kPollMs = 250;
static constexpr int kSendSeconds = 5;
// A connection that has proved nothing gets this long. One that has may be quiet for hours:
// Home keeps them open, and TCP keep-alive finds the dead ones.
static constexpr uint64_t kUnprovenMs = 150000;

bool HapNet::start(uint32_t address, uint16_t port) {
  if (listener_ >= 0)
    return true;
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0)
    return false;
  const int one = 1;
  (void) ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  sockaddr_in at{};
  at.sin_family = AF_INET;
  at.sin_port = htons(port);
  at.sin_addr.s_addr = address;
  if (::bind(fd, reinterpret_cast<sockaddr *>(&at), sizeof(at)) != 0 || ::listen(fd, 4) != 0 ||
      ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL, 0) | O_NONBLOCK) < 0) {
    ::close(fd);
    return false;
  }
  listener_ = fd;
  return true;
}

void HapNet::close_(Socket &socket) {
  if (socket.fd < 0)
    return;
  if (socket.connection != nullptr)
    server_.closed(*socket.connection);
  ::close(socket.fd);
  socket.fd = -1;
  socket.connection = nullptr;
}

void HapNet::stop() {
  for (Socket &socket : sockets_)
    this->close_(socket);
  if (listener_ >= 0)
    ::close(listener_);
  listener_ = -1;
}

size_t HapNet::clients() const {
  size_t n = 0;
  for (const Socket &socket : sockets_)
    n += socket.fd >= 0 ? 1U : 0U;
  return n;
}

bool HapNet::Socket::send(const uint8_t *data, size_t length) {
  while (length > 0) {
#ifdef MSG_NOSIGNAL
    const auto n = ::send(fd, data, length, MSG_NOSIGNAL);
#else
    const auto n = ::send(fd, data, length, 0);
#endif
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      return false;  // SO_SNDTIMEO ran out, or the peer is gone
    data += n;
    length -= static_cast<size_t>(n);
  }
  return true;
}

void HapNet::run_once(uint64_t now, uint32_t wait_ms) {
  if (listener_ < 0)
    return;
  fd_set readable;
  FD_ZERO(&readable);
  FD_SET(listener_, &readable);
  int top = listener_;
  for (const Socket &socket : sockets_) {
    if (socket.fd < 0)
      continue;
    FD_SET(socket.fd, &readable);
    top = socket.fd > top ? socket.fd : top;
  }
  timeval wait{};
  wait.tv_sec = static_cast<decltype(wait.tv_sec)>(wait_ms / 1000);
  wait.tv_usec = static_cast<decltype(wait.tv_usec)>(wait_ms % 1000 * 1000);
  const int ready = ::select(top + 1, &readable, nullptr, nullptr, &wait);
  if (ready > 0) {
    for (Socket &socket : sockets_) {
      if (socket.fd < 0 || !FD_ISSET(socket.fd, &readable))
        continue;
      uint8_t data[1100];
      const auto n = ::recv(socket.fd, data, sizeof(data), 0);
      if (n <= 0 || !server_.receive(*socket.connection, data, static_cast<size_t>(n), now))
        this->close_(socket);
    }
    if (FD_ISSET(listener_, &readable)) {
      const int fd = ::accept(listener_, nullptr, nullptr);
      if (fd >= 0) {
        Socket *place = nullptr;
        for (Socket &socket : sockets_) {
          if (socket.fd < 0 && place == nullptr)
            place = &socket;
        }
        if (place == nullptr) {
          ::close(fd);
        } else {
          const timeval limit{kSendSeconds, 0};
          const int one = 1;
          (void) ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL, 0) & ~O_NONBLOCK);
          (void) ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit));
          (void) ::setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
          (void) ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#ifdef TCP_KEEPIDLE
          const int idle = 60, gap = 15, tries = 4;
          (void) ::setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
          (void) ::setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &gap, sizeof(gap));
          (void) ::setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &tries, sizeof(tries));
#endif
#if defined(SO_NOSIGPIPE)
          (void) ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
          place->fd = fd;
          place->connection = server_.accept(*place, now);
          if (place->connection == nullptr)
            this->close_(*place);
        }
      }
    }
  }
  if (now - polled_ >= kPollMs) {
    polled_ = now;
    server_.poll(now);
  }
  for (Socket &socket : sockets_) {
    if (socket.fd >= 0 && (server_.doomed(*socket.connection) ||
                           (!socket.connection->secure() && now - socket.connection->last_heard() > kUnprovenMs)))
      this->close_(socket);
  }
}

}  // namespace vhome
