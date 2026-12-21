#pragma once
// PanelLink: Phase 3b, everything that lives on the panel's UART, as one member of the Core
// (vc_core.h): the decoded state, the capture arena, the decoder, the line scheduler, the
// master and the panel model the Home Assistant surface reads. The Core feeds it the bytes
// from the panel and its tick; the adapter configures the master with the build's codes and
// starts it.
//
// Order of the members is the order of construction: each refers only to the ones above it.

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"
#include "vc_capture_arena.h"
#include "vc_decode.h"
#include "vc_decoded_model.h"
#include "vc_line.h"
#include "vc_master.h"
#include "vc_panel_state.h"
#include "vc_ports.h"
#include "vc_time.h"

namespace vcore {

class PanelLink {
 public:
  PanelLink(SerialPort &serial, Store &store, Clock &clock)
      : line(serial, store, state), master(line, state, decoder, serial, store, clock) {
    line.set_user(LineOwner::kMaster, &master);
    model.attach_master(&master);
    model.attach_line(&line);  // integration: own_session
  }
  PanelLink(const PanelLink &) = delete;
  PanelLink &operator=(const PanelLink &) = delete;

  // The adapter: the build's codes and flags, then the start (boot-recovery.md B1 to B3).
  void attach_master(const MasterConfig &config, ms_t now, uint32_t stored_baud = 0) {
    master.configure(config);
    master.start(now, stored_baud);
  }

  // Nothing runs on the line until the adapter has started the master: a build that does
  // not start it (the self-tests, an observer) neither reads nor writes through the link.
  void on_bytes(ByteView bytes, ms_t now) {
    if (!master.started())
      return;
    line.on_bytes(bytes, now);
    drain();
  }
  void tick(ms_t now) {
    if (!master.started())
      return;
    decoder.tick(now);
    master.tick(now);
    line.tick(now);
    master.tick(now);  // what the scheduler's notes made due in this pass
    drain();
    model.refresh(now);
  }
  bool next_wake(ms_t *out) const;
  // The shutdown and OTA hook (boot-recovery.md section 7): P1 to P4 and P6.
  void park(ms_t now) {
    master.park(now);
    arena.clear();
  }

  // The test glue reads the decoded events itself (the trace walker compares them one by
  // one), so it turns the hand-over to the model off.
  bool feed_model = true;

  PanelState state;
  CaptureArena arena;
  PanelDecoder decoder{state, arena};
  LineScheduler line;
  PanelMaster master;
  DecodedPanelModel model{state, decoder, kObserver};

 private:
  void drain() {
    if (!feed_model)
      return;
    DecodeEvent ev;
    while (state.next_event(&ev))
      model.take(ev);
  }
};

inline bool PanelLink::next_wake(ms_t *out) const {
  if (!master.started())
    return false;
  ms_t best = 0;
  bool any = false;
  ms_t at = 0;
  if (master.next_wake(&at)) {
    best = at;
    any = true;
  }
  if (line.next_wake(&at) && (!any || at < best)) {
    best = at;
    any = true;
  }
  const PartitionState &p = state.partition();
  for (const ms_t t : {p.alarm_timer_at, p.intruder_timer_at}) {
    if (t != 0 && (!any || t < best)) {
      best = t;
      any = true;
    }
  }
  if (any)
    *out = best;
  return any;
}

}  // namespace vcore
