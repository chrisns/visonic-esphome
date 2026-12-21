#pragma once
// A rig for the cloud role and the cloud link (Phase 4): the line scheduler's rig, a scripted
// cloud on the far end of the TCP session, the link and the role, all on virtual time.
//
// The cloud peer parses every byte the link sends into frames and keeps them, and builds the
// cloud's own frames as the strict mock cloud does (account 0, the panel id, the next id on
// the shared counter).

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "vc_cloud_frame.h"
#include "vc_cloud_link.h"
#include "vc_cloud_role.h"
#include "vc_timers.h"
#include "vt_line_rig.h"
#include "vt_stubs.h"

namespace vt {

// A log that keeps everything it is given as text, so that a test can scan the whole sink for
// a code or the panel id (G-C19). Frames are kept as their RedactedFrame renders them.
class ScanLog final : public vcore::Log {
 public:
  static constexpr size_t kCap = 24576;
  void text(vcore::LogLevel, const char *message) override { put(message); }
  void number(vcore::LogLevel, const char *what, int64_t value) override;
  void frame(vcore::LogLevel, const char *what, const vcore::RedactedFrame &frame) override;
  // True when `needle` (text) appears anywhere in what was logged.
  bool holds(const char *needle) const;
  size_t size = 0;
  char buf[kCap] = {};

 private:
  void put(const char *text);
};

class CloudPeer final : public vcore::TcpClient, private vcore::FrameSink {
 public:
  static constexpr size_t kFrames = 160;
  struct Got {
    char type[12];
    uint16_t id;
    uint16_t len;
    uint8_t payload[vcore::kPanelMaxFrame];
  };

  vcore::Status connect(const char *host, uint16_t port) override;
  vcore::Result<size_t> send(vcore::ByteView bytes) override;
  void close() override;

  // The link that this peer talks to.
  vcore::CloudLink *link = nullptr;
  // DC-09: with a cipher the peer seals what it sends and opens what it gets, stamped at
  // `wall_s` (seconds since 1970).
  vcore::AesCbc *cipher = nullptr;
  int64_t wall_s = 0;
  SeqRandom pad{0x5eed};
  // The bytes of the last frame the peer sent, for a playback.
  uint8_t last_raw[1024] = {};
  size_t last_raw_len = 0;
  const vcore::ms_t *now = nullptr;
  bool refuse = false;        // connect() fails at once
  size_t window = 1 << 20;    // bytes send() takes per call
  uint32_t connects = 0;
  uint32_t closes = 0;
  bool open = false;
  bool connecting = false;
  uint16_t last_id = 0;       // the shared counter as the cloud sees it

  // ---- the cloud's side
  void accept();       // the connect succeeds
  void hang_up_tcp();  // the far end closes
  // A frame from the cloud. `id` 0: the next id. Returns the id used.
  uint16_t send_frame(const char *type, vcore::ByteView payload, uint16_t id = 0);
  uint16_t request(vcore::ByteView payload, uint16_t id = 0) { return send_frame("VIS-BBA", payload, id); }
  void ack(uint16_t id);  // VIS-ACK of one of the link's frames
  void raw(vcore::ByteView bytes);

  // ---- what the link sent
  size_t count = 0;
  Got got[kFrames];
  size_t count_type(const char *type, size_t from = 0) const;
  size_t acks_for(uint16_t id) const;  // VIS-ACK frames the link sent with this id
  long first_bba_from(size_t from) const;
  // VIS-BBA frames the link sent whose payload's class is `cls`.
  size_t bba_class(uint8_t cls, size_t from = 0) const;
  // Acknowledge every VIS-BBA of the link that is not yet acknowledged, as the mock does.
  void ack_all();

 private:
  void on_frame(vcore::ByteView frame) override;
  uint8_t rx_[4096] = {};
  vcore::CloudReader reader_{rx_, sizeof(rx_), sizeof(rx_)};
  size_t acked_index_ = 0;
};

struct CloudRig {
  explicit CloudRig(const vcore::CloudFlags &flags);
  LineRig line;
  vcore::Timers clock;
  ScanLog log;
  SeqRandom random;
  MemStore store;
  CloudPeer peer;
  vcore::CloudLink link{peer, store, random, log};
  vcore::CloudRole role{line.line, link, log, clock};
  vcore::CloudLinkConfig cfg;
  bool auto_ack = true;     // the cloud acknowledges the link's frames as they come
  bool auto_accept = true;  // a dial is answered at once

  vcore::ms_t now() const { return line.now; }
  // Start the link and bring the session up: hello sent and acknowledged.
  bool connect();
  // Move time on in steps, ticking the scheduler, the role and the link.
  void run_for(vcore::ms_t ms, vcore::ms_t step = 10);
  void panel(const uint8_t *bytes, size_t len) {
    clock.advance(line.now);
    line.panel(bytes, len);
  }
  // Frames written to the panel whose type is `type`.
  size_t wire_type(uint8_t type) const { return line.wire.of_type(type); }
};

// A rig that is fresh for each test (static storage: it is large).
CloudRig &cloud_rig(const vcore::CloudFlags &flags);
// Panel frames with a valid checksum: 0D, body, checksum, 0A.
size_t panel_frame(const uint8_t *body, size_t len, uint8_t *out);

}  // namespace vt
