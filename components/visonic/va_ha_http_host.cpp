// The capture endpoint on host: a small listener on 127.0.0.1 only, run from the loop
// thread, that calls the same decision class as the ESP32 server (ha-surface.md 9.1: the
// host has no esp_http_server). Plain POSIX sockets, non-blocking.
#include "va_ha.h"

#if defined(USE_VISONIC_HA) && defined(USE_HOST)

#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace esphome::visonic {

static const char *const TAG = "visonic.capture";

namespace {

struct HostServer {
  int listener = -1;
  int client = -1;
  char buffer[1536];
  size_t length = 0;
};
HostServer server;

const char *reason_of(int status) {
  switch (status) {
    case 200:
      return "OK";
    case 401:
      return "Unauthorized";
    case 404:
      return "Not Found";
    case 405:
      return "Method Not Allowed";
    case 503:
      return "Service Unavailable";
    default:
      return "Error";
  }
}

// False when the client is gone or did not take the bytes within about a second.
bool send_all(int fd, const void *data, size_t length) {
  const auto *at = static_cast<const uint8_t *>(data);
  int spins = 0;
  while (length > 0 && spins < 2000) {
    const ssize_t sent = ::send(fd, at, length, 0);
    if (sent > 0) {
      at += sent;
      length -= static_cast<size_t>(sent);
    } else if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      spins++;
      ::usleep(500);
    } else {
      return false;
    }
  }
  return length == 0;
}

// `sized` false: no Content-Length, the body ends when the connection closes (the dump).
void send_head(int fd, int status, const char *type, uint32_t length, bool retry, bool sized = true) {
  char head[320];
  char size_line[40] = "";
  if (sized)
    std::snprintf(size_line, sizeof(size_line), "Content-Length: %u\r\n", static_cast<unsigned>(length));
  const int made = std::snprintf(head, sizeof(head),
                                 "HTTP/1.1 %d %s\r\nContent-Type: %s\r\n%s"
                                 "Cache-Control: no-store\r\nConnection: close\r\n%s%s\r\n",
                                 status, reason_of(status), type, size_line, retry ? "Retry-After: 1\r\n" : "",
                                 sized ? "" : "Content-Disposition: attachment; filename=\"visonic-dump.txt\"\r\n");
  if (made > 0)
    send_all(fd, head, static_cast<size_t>(made));
}

void close_client() {
  if (server.client >= 0)
    ::close(server.client);
  server.client = -1;
  server.length = 0;
}

// The value of a header, case-insensitive name. Empty when it is not there.
size_t header_value(const char *request, const char *name, char *out, size_t cap) {
  const size_t name_len = std::strlen(name);
  const char *line = std::strstr(request, "\r\n");
  while (line != nullptr && line[2] != '\r') {
    line += 2;
    if (strncasecmp(line, name, name_len) == 0 && line[name_len] == ':') {
      const char *value = line + name_len + 1;
      while (*value == ' ')
        value++;
      const char *end = std::strstr(value, "\r\n");
      size_t len = end != nullptr ? static_cast<size_t>(end - value) : std::strlen(value);
      if (len >= cap)
        len = cap - 1;
      std::memcpy(out, value, len);
      out[len] = '\0';
      return len;
    }
    line = std::strstr(line, "\r\n");
  }
  out[0] = '\0';
  return 0;
}

}  // namespace

void HaSurface::endpoint_loop_(vcore::ms_t now) {
  if (!options_.endpoint_enabled || endpoint_port_ == 0)
    return;
  if (!endpoint_started_) {
    endpoint_started_ = true;
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
      return;
    const int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(endpoint_port_);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // loopback, never "any"
    if (::bind(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0 || ::listen(fd, 4) != 0) {
      ESP_LOGE(TAG, "capture endpoint: cannot listen on 127.0.0.1:%u", (unsigned) endpoint_port_);
      ::close(fd);
      return;
    }
    ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    server.listener = fd;
    ESP_LOGI(TAG, "capture endpoint (host test listener) on 127.0.0.1:%u", (unsigned) endpoint_port_);
  }
  if (server.listener < 0)
    return;

  // New clients. One at a time: another gets 503 and Retry-After.
  while (true) {
    const int fd = ::accept(server.listener, nullptr, nullptr);
    if (fd < 0)
      break;
    ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    if (server.client >= 0 || !endpoint_.accept(now)) {
      send_head(fd, 503, "text/plain", 0, true);
      ::close(fd);
      continue;
    }
    server.client = fd;
    server.length = 0;
  }
  if (server.client < 0)
    return;

  const ssize_t got = ::recv(server.client, server.buffer + server.length, sizeof(server.buffer) - 1 - server.length, 0);
  if (got > 0)
    server.length += static_cast<size_t>(got);
  server.buffer[server.length] = '\0';
  if (got == 0 || std::strstr(server.buffer, "\r\n\r\n") == nullptr) {
    if (got == 0 || endpoint_.read_expired(now) || server.length >= sizeof(server.buffer) - 1) {
      if (got != 0)
        endpoint_.count_read_timeout();
      endpoint_.end(now);
      close_client();
    }
    return;
  }

  char method[8] = "";
  char path[64] = "";
  std::sscanf(server.buffer, "%7s %63s", method, path);
  char token[80];
  const size_t token_len = header_value(server.buffer, "X-Capture-Token", token, sizeof(token));
  const CaptureEndpoint::Reply reply = endpoint_.decide(method, path, token, token_len, now);
  std::memset(token, 0, sizeof(token));
  std::memset(server.buffer, 0, sizeof(server.buffer));
  send_head(server.client, reply.status, reply.content_type, reply.length, false, !reply.dump);
  // The body is sent in this loop pass, so the clock is read again for every chunk: a pass's
  // own `now` would never reach the serve limit, and a slow client could hold the loop for
  // about a second a chunk without end. Each chunk's send gives up after about a second.
  const auto clock = [] { return static_cast<vcore::ms_t>(millis_64()); };
  if (reply.status == 200 && reply.dump) {
    char chunk[512];
    serve_dump(endpoint_, chunk, sizeof(chunk), clock,
               [](const char *data, size_t n) { return send_all(server.client, data, n); });
  } else if (reply.status == 200) {
    const uint8_t *data = nullptr;
    bool cut = false;
    size_t chunk = 0;
    while ((chunk = endpoint_.next_chunk(&data, clock(), &cut)) > 0) {
      if (!send_all(server.client, data, chunk))
        break;
    }
  }
  endpoint_.end(clock());
  close_client();
}

}  // namespace esphome::visonic

#endif  // USE_VISONIC_HA && USE_HOST
