#pragma once
// The sockets of the HomeKit server: one listener, one select() loop, plain BSD calls, so
// the same file runs on lwIP and on a desktop. It binds to one address when it is given one:
// on a board with a modem that is the Wi-Fi address, so nothing here is ever reachable, or
// ever sends, over the mobile network.

#include <cstddef>
#include <cstdint>

#include "hm_server.h"

namespace vhome {

class HapNet {
 public:
  explicit HapNet(HapServer &server) : server_(server) {}
  ~HapNet() { this->stop(); }
  // `address`: IPv4 in network order, 0 for any. False: no socket, or the port is taken.
  bool start(uint32_t address, uint16_t port);
  void stop();
  bool running() const { return listener_ >= 0; }
  // Waits at most `wait_ms` for something to do, does it, and polls the server.
  void run_once(uint64_t now, uint32_t wait_ms);
  size_t clients() const;

 private:
  class Socket final : public Wire {
   public:
    bool send(const uint8_t *data, size_t length) override;
    int fd = -1;
    Connection *connection = nullptr;
  };
  void close_(Socket &socket);

  HapServer &server_;
  int listener_ = -1;
  Socket sockets_[kConnections];
  uint64_t polled_ = 0;
};

}  // namespace vhome
