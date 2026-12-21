#pragma once
// The glue between the trace walker and the Phase 3a observer: a TraceSubject that hears both
// directions of the tapped line through a vcore::TapObserver and shows what its PanelState
// holds, in the words of the trace (docs/design/trace-format.md section 4.2).
//
// One quirk of the oracle's harness is copied here and not in the core: when pyvisonic drops
// its zone objects without the harness writing a `gone` line (a stop, a restart), the trace
// keeps the last line of each zone. The glue then shows the last values the zone had.
//
// Native builds only.

#include <cstddef>
#include <cstdint>

#include "vc_decode.h"
#include "vc_decoded_model.h"
#include "vc_panel_state.h"
#include "vc_tap.h"
#include "vt_trace.h"

#if !defined(VT_BAREMETAL)

namespace vt {

// A planted fault, for the stand-ins that must fail (parity.md section 10).
enum class ObserverFault : uint8_t {
  kNone,
  kStaleImage,  // keeps showing the first picture of each zone
  kNoEvents,    // decodes the state and raises no event
  kWrites,      // an observer that writes the master's frames back (non-observer builds only)
};

class ObserverSubject final : public TraceSubject {
 public:
  explicit ObserverSubject(TraceSerial &serial) : serial_(serial) {}

  ObserverFault fault = ObserverFault::kNone;

  void start(us_t now, uint32_t saved_baud, bool download_code_given) override;
  void stop(us_t now) override;
  void on_frame(us_t now, vcore::ByteView bytes) override;
  void on_master_frame(us_t now, vcore::ByteView bytes) override;
  void tick(us_t now) override;
  bool next_wake(us_t *out) override;
  bool state(const char *kind, int zone, const char *key, char *out, size_t cap) override;
  bool next_event(char *out, size_t cap) override;

  const vcore::PanelState &panel() const { return state_; }
  // The Phase 6 interface, served from the same decode: every event the walker takes is also
  // given to it.
  vcore::DecodedPanelModel &model() { return model_; }

 private:
  void remember();

  TraceSerial &serial_;
  vcore::PanelState state_;
  vcore::CaptureArena arena_;
  vcore::PanelDecoder decoder_{state_, arena_};
  vcore::TapObserver tap_{state_, decoder_, serial_};
  vcore::DecodedPanelModel model_{state_, decoder_, true};
  uint8_t first_sha_[vcore::kPanelZones][8] = {};
  bool first_have_[vcore::kPanelZones] = {};
  // The last values each zone showed (see the file comment).
  vcore::ZoneState shown_[vcore::kPanelZones];
  bool ever_[vcore::kPanelZones] = {};
};

}  // namespace vt

#endif  // !VT_BAREMETAL
