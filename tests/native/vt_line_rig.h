#pragma once
// A rig for the line scheduler's tests: the scheduler, a serial line that records every frame
// written, a store, a panel state the test sets, and one recording owner per role. Time is
// virtual milliseconds and moves only when the test moves it.

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "vc_line.h"
#include "vc_panel_state.h"
#include "vc_records.h"
#include "vt_stubs.h"

namespace vt {

class LineWire final : public vcore::SerialPort {
 public:
  static constexpr size_t kLog = 512;
  struct Sent {
    vcore::ms_t at;
    uint8_t len;
    uint8_t bytes[vcore::kLineFrameMax];
  };
  vcore::Status set_baud(uint32_t rate) override {
    if (!idle)
      return vcore::Status::kBusy;
    if (rate != baud) {
      baud = rate;
      rerates++;
      rerate_at = *now;
    }
    return vcore::Status::kOk;
  }
  bool tx_idle() override { return idle; }
#if !VCORE_OBSERVER
  vcore::Status transmit(vcore::ByteView bytes) override {
    if (count < kLog) {
      Sent &s = log[count];
      s.at = *now;
      s.len = static_cast<uint8_t>(bytes.size < sizeof(s.bytes) ? bytes.size : sizeof(s.bytes));
      std::memcpy(s.bytes, bytes.data, s.len);
    }
    count++;
    return vcore::Status::kOk;
  }
#endif
  // Frames written whose type byte is `type`, from index `from`.
  size_t of_type(uint8_t type, size_t from = 0) const {
    size_t n = 0;
    for (size_t i = from; i < count && i < kLog; i++)
      n += log[i].len > 1 && log[i].bytes[1] == type ? 1 : 0;
    return n;
  }
  const vcore::ms_t *now = nullptr;
  bool idle = true;
  uint32_t baud = 38400;
  uint32_t rerates = 0;
  vcore::ms_t rerate_at = 0;
  size_t count = 0;
  Sent log[kLog];
};

class LineOwnerLog final : public vcore::LineUser {
 public:
  static constexpr size_t kCap = 256;
  struct Entry {
    vcore::LineNoteKind kind;
    uint16_t ticket;
    vcore::Status status;
    vcore::ms_t at;
    uint8_t type;  // the frame's type byte, for replies
  };
  void on_line(const vcore::LineNote &note) override {
    if (count < kCap)
      log[count] = Entry{note.kind, note.ticket, note.status, *now, note.frame.size > 1 ? note.frame[1] : uint8_t{0}};
    count++;
  }
  // When the ticket first got a note of this kind, or -1.
  long long when(vcore::LineNoteKind kind, uint16_t ticket) const {
    for (size_t i = 0; i < count && i < kCap; i++)
      if (log[i].kind == kind && log[i].ticket == ticket)
        return static_cast<long long>(log[i].at);
    return -1;
  }
  bool has(vcore::LineNoteKind kind, uint16_t ticket, vcore::Status status) const {
    for (size_t i = 0; i < count && i < kCap; i++)
      if (log[i].kind == kind && log[i].ticket == ticket && log[i].status == status)
        return true;
    return false;
  }
  size_t count_kind(vcore::LineNoteKind kind) const {
    size_t n = 0;
    for (size_t i = 0; i < count && i < kCap; i++)
      n += log[i].kind == kind ? 1 : 0;
    return n;
  }
  const vcore::ms_t *now = nullptr;
  size_t count = 0;
  Entry log[kCap];
};

// Frames a test submits, one per request kind, with a checksum the reader accepts.
size_t line_frame(vcore::LineKind kind, uint8_t *out);
vcore::LineRequest line_request(vcore::LineKind kind, uint8_t *buf, bool expects_reply);
// Matchers.
bool match_nothing(const void *, vcore::ByteView);
bool match_a5(const void *, vcore::ByteView frame);
bool match_type(const void *ctx, vcore::ByteView frame);  // ctx points at the type byte

struct LineRig {
  LineRig();
  vcore::ms_t now = 100000;
  // The rig's master answers a request for the state with the panel's present one.
  bool auto_state = true;
  uint8_t raw_status = 0x00;
  size_t polls_seen = 0;
  LineWire wire;
  MemStore store;
  vcore::PanelState state;
  vcore::LineScheduler line{wire, store, state};
  LineOwnerLog master, cloud, config, image;

  // Move time on in steps of `step`, running the scheduler's tick.
  void run(vcore::ms_t until, vcore::ms_t step = 10);
  void run_for(vcore::ms_t ms, vcore::ms_t step = 10) { run(now + ms, step); }
  // A frame from the panel, whole, now.
  void panel(const uint8_t *bytes, size_t len);
  void panel_ack();
  void panel_status();  // an A5 04 status frame (wants an ACK)
  // A decoded panel state, now.
  void decode(uint8_t status, uint8_t flags = 0x01);
  vcore::Result<uint16_t> submit(vcore::LineKind kind, bool expects_reply = false);
  vcore::Result<uint16_t> submit_req(const vcore::LineRequest &request) { return line.submit(request, now); }
  LineOwnerLog &log_of(vcore::LineOwner owner);
  // Run until the mode asked for under `ticket` is granted, at most `limit` ms.
  bool granted(vcore::LineOwner holder, uint16_t ticket, vcore::ms_t limit = 3000);
};

}  // namespace vt
