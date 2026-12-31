#pragma once
// The HomeKit accessory server without its sockets: bytes in, bytes out, for up to
// kConnections controllers. The socket loop (hm_net.cpp) and the tests drive it.
//
// One thread only. It never touches the panel: it reads snapshots and hands over commands
// through HomeHost.

#include <cstddef>
#include <cstdint>

#include "hm_accessory.h"
#include "hm_home.h"
#include "hm_http.h"
#include "hm_net.h"
#include "hm_pairing.h"

namespace vhome {

// The camera part (hm_camera.h). `zone` is 1 to 64.
class CameraService {
 public:
  // The base64 TLV of a readable camera characteristic. False: no such value.
  virtual bool read(uint8_t zone, Field field, const void *owner, char *out, size_t cap) = 0;
  virtual bool write(uint8_t zone, Field field, const void *owner, const char *base64) = 0;
  virtual int streaming(uint8_t zone) = 0;  // 0 free, 1 in use
  virtual void closed(const void *owner) = 0;

 protected:
  ~CameraService() = default;
};

inline constexpr size_t kConnections = kMaxClients;  // 8, the least HomeKit asks for
inline constexpr size_t kFrameBytes = 1024;
inline constexpr size_t kUnprovenBytes = 2048;

class HapServer;

class Connection {
 public:
  Connection() : in_(32768) {}
  bool open() const { return wire_ != nullptr; }

 private:
  friend class HapServer;
  Wire *wire_ = nullptr;
  Session session_;
  Buffer in_;                          // what was received, in the clear
  uint8_t frame_[2 + kFrameBytes + kTagBytes];  // an encrypted frame that is not whole yet
  size_t frame_len_ = 0;
  uint16_t wants_[kAccessories] = {};         // the fields this controller subscribed to
  int8_t knows_[kAccessories][kFields] = {};  // what it was last told
  uint64_t heard_ = 0;
  uint64_t prepared_pid_ = 0, prepared_until_ = 0;
};

class HapServer final : public ByteServer, private TlvValues {
 public:
  HapServer(PairingManager &pairing, HomeHost &host, const AccessoryInfo &info) : pairing_(pairing), host_(host), info_(info) {}
  void set_camera(CameraService *camera) { camera_ = camera; }

  size_t max_clients() const override { return kConnections; }
  void opened(size_t place, Wire &wire, uint64_t now) override;
  bool received(size_t place, const uint8_t *data, size_t length, uint64_t now) override;
  void closed(size_t place) override;
  // Its pairing was removed, a send failed, or it has proved nothing for too long.
  bool finished(size_t place, uint64_t now) const override;
  // Takes a new snapshot a few times a second and tells every controller what changed.
  void poll(uint64_t now) override;
  // Every controller is gone, and its connections with it.
  void forget_all() {
    pairing_.forget_all();
    for (size_t i = 0; i < kConnections; i++)
      doomed_[i] = connections_[i].open();
  }
  // The accessory's Identify was pressed.
  bool take_identify() {
    const bool was = identify_;
    identify_ = false;
    return was;
  }

 private:
  class Out;
  const char *tlv_value(size_t index, Field field) override;
  bool decrypt_(Connection &c, const uint8_t *data, size_t length);
  bool raw_send_(Connection &c, const char *data, size_t length);
  bool handle_(Connection &c, Request &request, uint64_t now);
  bool reply_(Connection &c, int status, const char *type, const void *body, size_t length, const char *protocol = "HTTP/1.1");
  bool reply_status_(Connection &c, int http, int status);
  bool accessories_(Connection &c);
  bool read_chars_(Connection &c, const Request &request);
  bool write_chars_(Connection &c, const Request &request, uint64_t now);
  bool prepare_(Connection &c, const Request &request, uint64_t now);
  bool picture_(Connection &c, const Request &request);
  int read_status_(const Connection &c, size_t index, const CharDef &def);
  void value_(JsonWriter &json, const Connection &c, size_t index, const CharDef &def);
  int number_(size_t index, Field field);

  PairingManager &pairing_;
  HomeHost &host_;
  AccessoryInfo info_;
  CameraService *camera_ = nullptr;
  HomeState state_;
  Connection connections_[kConnections];
  bool doomed_[kConnections] = {};
  uint64_t polled_ = 0;
  bool identify_ = false;
  char text_[1536];  // one JSON string, one camera value, or one pairing answer
};

}  // namespace vhome
