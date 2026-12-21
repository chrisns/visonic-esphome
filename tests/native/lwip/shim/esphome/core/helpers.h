#pragma once
// Stand-in for the one thing va_tcp.cpp takes from ESPHome's helpers.h on esp32: the lwIP core
// lock. The model counts how often it is held, and checks that a name lookup is started under it.
namespace lwipfake {
void lock_taken();
void lock_released();
}
namespace esphome {
class LwIPLock {
 public:
  LwIPLock() { ::lwipfake::lock_taken(); }
  ~LwIPLock() { ::lwipfake::lock_released(); }
  LwIPLock(const LwIPLock &) = delete;
  LwIPLock &operator=(const LwIPLock &) = delete;
};
}  // namespace esphome
