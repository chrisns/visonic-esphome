#pragma once
// The rig: a Core wired to the test doubles, and a model of the adapter's loop on
// virtual time. No test sleeps.

#include "vc_core.h"
#include "vt.h"
#include "vt_stubs.h"

namespace vt {

class Rig {
 public:
  static constexpr uint32_t kLoopMs = 16;     // ESPHome's loop interval
  static constexpr size_t kReadChunk = 128;   // what one on_bytes call carries at most
  static constexpr ms_t kStart = 1000;

  Rig();
  Rig(const Rig &) = delete;
  Rig &operator=(const Rig &) = delete;

  VirtualClock clock;
  SeqRandom random;
  MemStore store;
  RecordingLog log;
  ScriptedSerial serial;
  ScriptedHttps https;
  ScriptedTcp tcp;
  Core core;

  // One pass of the adapter's loop at the clock's time: input first (serial bytes, then
  // TCP events, then HTTPS completions), then tick.
  void pass();
  // Jump to the next instant at which anything is due and do one pass there. False when
  // nothing is pending anywhere.
  bool step();
  // Step until nothing is pending. Fails a check if that takes too many steps.
  void run();
  // Loop passes at the fixed cadence until the clock reaches `until`.
  void run_cadence(ms_t until);
  // The loop is stuck for `ms`: time passes and nobody reads or ticks.
  void block(uint32_t ms) { clock.now += ms; }
  static void block_cb(void *self, uint32_t ms) { static_cast<Rig *>(self)->block(ms); }
  // When the next thing is due. False when nothing is pending.
  bool next_time(ms_t *out) const;

  // A test's own hook for transmitted bytes (to script an echo, to time an ack). It must
  // not call into the core.
  void set_on_tx(ScriptedSerial::Tap tap, void *ctx) {
    on_tx_ = tap;
    on_tx_ctx_ = ctx;
  }

  uint32_t passes = 0;
  uint32_t max_bytes_per_pass = 0;
  uint32_t sent_while_idle = 0;  // transmits made with no operation in hand

 private:
  static void tapped(void *self, ms_t at, ByteView bytes);

  ScriptedSerial::Tap on_tx_ = nullptr;
  void *on_tx_ctx_ = nullptr;
};

// What must hold whenever a rig has come to rest, whatever happened on the way.
void check_at_rest(Rig &rig);

}  // namespace vt
