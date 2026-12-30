#include "hm_net.h"

#include <cerrno>

#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace vhome {

static constexpr int kSendSeconds = 5;

bool NetLoop::add(ByteServer &server, uint16_t port) {
  if (count_ == 2 || running_)
    return false;
  ports_[count_].server = &server;
  ports_[count_++].number = port;
  return true;
}

bool NetLoop::start(uint32_t address) {
  if (running_)
    return true;
  running_ = true;
  for (size_t i = 0; i < count_; i++) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    const int one = 1;
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_port = htons(ports_[i].number);
    at.sin_addr.s_addr = address;
    ports_[i].listener = fd;
    if (fd < 0 || ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) != 0 ||
        ::bind(fd, reinterpret_cast<sockaddr *>(&at), sizeof(at)) != 0 || ::listen(fd, 4) != 0 ||
        ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL, 0) | O_NONBLOCK) < 0) {
      this->stop();
      return false;
    }
  }
  return true;
}

void NetLoop::close_(Port &port, size_t place) {
  Socket &socket = port.sockets[place];
  if (socket.fd < 0)
    return;
  port.server->closed(place);
  ::close(socket.fd);
  socket.fd = -1;
}

void NetLoop::stop() {
  for (size_t i = 0; i < count_; i++) {
    for (size_t place = 0; place < kMaxClients; place++)
      this->close_(ports_[i], place);
    if (ports_[i].listener >= 0)
      ::close(ports_[i].listener);
    ports_[i].listener = -1;
  }
  running_ = false;
}

size_t NetLoop::clients(size_t server) const {
  size_t n = 0;
  for (const Socket &socket : ports_[server].sockets)
    n += socket.fd >= 0 ? 1U : 0U;
  return n;
}

bool NetLoop::Socket::send(const uint8_t *data, size_t length) {
#ifdef MSG_NOSIGNAL
  constexpr int flags = MSG_NOSIGNAL;
#else
  constexpr int flags = 0;
#endif
  while (length > 0) {
    const auto n = ::send(fd, data, length, flags);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      return false;  // SO_SNDTIMEO ran out, or the peer is gone
    data += n;
    length -= static_cast<size_t>(n);
  }
  return true;
}

void NetLoop::accept_(Port &port, uint64_t now) {
  const int fd = ::accept(port.listener, nullptr, nullptr);
  if (fd < 0)
    return;
  size_t place = 0;
  while (place < port.server->max_clients() && port.sockets[place].fd >= 0)
    place++;
  if (place >= port.server->max_clients()) {
    ::close(fd);
    return;
  }
  timeval limit{};
  limit.tv_sec = kSendSeconds;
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
#ifdef SO_NOSIGPIPE
  (void) ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
  port.sockets[place].fd = fd;
  port.server->opened(place, port.sockets[place], now);
}

void NetLoop::run_once(uint64_t (*clock)(), uint32_t wait_ms) {
  if (!running_)
    return;
  fd_set readable;
  FD_ZERO(&readable);
  int top = -1;
  auto watch = [&](int fd) {
    if (fd < 0)
      return;
    FD_SET(fd, &readable);
    top = fd > top ? fd : top;
  };
  for (size_t i = 0; i < count_; i++) {
    watch(ports_[i].listener);
    for (const Socket &socket : ports_[i].sockets)
      watch(socket.fd);
  }
  timeval wait{};
  wait.tv_sec = static_cast<decltype(wait.tv_sec)>(wait_ms / 1000);
  wait.tv_usec = static_cast<decltype(wait.tv_usec)>(wait_ms % 1000 * 1000);
  const int ready = ::select(top + 1, &readable, nullptr, nullptr, &wait);
  for (size_t i = 0; i < count_; i++) {
    Port &port = ports_[i];
    if (ready > 0) {
      for (size_t place = 0; place < kMaxClients; place++) {
        const int fd = port.sockets[place].fd;
        if (fd < 0 || !FD_ISSET(fd, &readable))
          continue;
        uint8_t data[1100];
        const auto n = ::recv(fd, data, sizeof(data), 0);
        if (n <= 0 || !port.server->received(place, data, static_cast<size_t>(n), clock()))
          this->close_(port, place);
      }
      if (FD_ISSET(port.listener, &readable))
        this->accept_(port, clock());
    }
    const uint64_t now = clock();
    port.server->poll(now);
    for (size_t place = 0; place < kMaxClients; place++) {
      if (port.sockets[place].fd >= 0 && port.server->finished(place, now))
        this->close_(port, place);
    }
  }
}

}  // namespace vhome
