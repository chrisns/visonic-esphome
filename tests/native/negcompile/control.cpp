// The allowed forms of everything the neg_*.cpp probes get wrong. This file must compile.
#include "vc_coro.h"
#include "vc_log.h"
#include "vc_map.h"
#include "vc_ports.h"
#include "vc_store.h"

namespace {

using namespace vcore;

struct Big {
  uint8_t bytes[64];
};

struct Flags {
  uint8_t on;
  static constexpr RecordSpec kSpec{RecordId::kSelfTest, 1, 1};
  static Flags fallback(Status) { return Flags{0}; }
};

Task<uint32_t> child(uint32_t value, const Big *big) { co_return value + big->bytes[0]; }

class Owner : public CoroOwner {
 public:
  // A member coroutine: the reference to its own object is the one reference allowed.
  Root run(const Big *big, uint32_t *out) {
    Result<uint32_t> got = co_await child(1, big);  // a Task is awaited in the statement that makes it
    Result<uint32_t> signalled = co_await event_.wait(10);
    *out = got.value + signalled.value;
  }

 private:
  Event<uint32_t> event_;
};

void logs(Log &log, ByteView raw) { log.frame(LogLevel::kInfo, "rx", Redactor::length_only(raw.size)); }

#if !VCORE_OBSERVER
Status sends(SerialPort &serial, ByteView bytes) { return serial.transmit(bytes); }
#endif

Loaded<Flags> loads(Store &store) { return load<Flags>(store); }

HttpsRequest moves(HttpsRequest &&request) { return std::move(request); }

}  // namespace

// The settings table: the address through the gate, and a secret only with a pass that
// SecretGate handed out for a stated reason.
Status where(const MapSetting &setting) { return map_access(setting).status; }
Status where_a_secret_is(const MapSetting &setting, ByteView raw, char *text) {
  const SecretPass pass = SecretGate::grant(SecretGate::Reason::kTableCheck);
  if (!map_decode_setting(setting, raw, pass, text, 8).ok())
    return Status::kFailed;
  return map_access(setting, pass, MapTrust::kAlsoUnproven).status;
}

int main() {
  (void) &logs;
  (void) &where;
  (void) &where_a_secret_is;
  (void) &loads;
  (void) &moves;
#if !VCORE_OBSERVER
  (void) &sends;
#endif
  Owner owner;
  Big big{};
  uint32_t out = 0;
  Root root = owner.run(&big, &out);
  return root ? 0 : 1;
}
