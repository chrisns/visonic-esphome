#pragma once
// The sockets of the two servers (Apple Home, and the board's own page): one select() loop,
// plain BSD calls, so the same file runs on lwIP and on a desktop. It binds to one address
// when it is given one: on a board with a modem that is the Wi-Fi address, so nothing here is
// ever reachable, or ever sends, over the mobile network.

#include <cstddef>
#include <cstdint>

namespace vhome {

class Wire {
 public:
  // All of it, or false: the connection is then closed.
  virtual bool send(const uint8_t *data, size_t length) = 0;

 protected:
  ~Wire() = default;
};

inline constexpr size_t kMaxClients = 8;

// A server without its sockets. A client has a place, 0 to max_clients() - 1.
class ByteServer {
 public:
  virtual size_t max_clients() const = 0;
  virtual void opened(size_t place, Wire &wire, uint64_t now) = 0;
  virtual bool received(size_t place, const uint8_t *data, size_t length, uint64_t now) = 0;  // false: close it
  virtual void closed(size_t place) = 0;
  virtual bool finished(size_t place, uint64_t now) const = 0;  // true: close it
  virtual void poll(uint64_t now) = 0;

 protected:
  ~ByteServer() = default;
};

class NetLoop {
 public:
  ~NetLoop() { this->stop(); }
  // At most two servers. Before start().
  bool add(ByteServer &server, uint16_t port);
  // `address`: IPv4 in network order, 0 for any. False: no socket, or a port is taken.
  bool start(uint32_t address);
  void stop();
  bool running() const { return running_; }
  // Waits at most `wait_ms` for something to do, does it, and polls the servers.
  void run_once(uint64_t (*clock)(), uint32_t wait_ms);
  size_t clients(size_t server) const;

 private:
  class Socket final : public Wire {
   public:
    bool send(const uint8_t *data, size_t length) override;
    int fd = -1;
  };
  struct Port {
    ByteServer *server = nullptr;
    uint16_t number = 0;
    int listener = -1;
    Socket sockets[kMaxClients];
  };
  void close_(Port &port, size_t place);
  void accept_(Port &port, uint64_t now);

  Port ports_[2];
  size_t count_ = 0;
  bool running_ = false;
};

}  // namespace vhome
