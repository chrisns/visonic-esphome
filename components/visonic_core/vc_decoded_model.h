#pragma once
// DecodedPanelModel: the PanelModel of vc_panel_model.h (Phase 6), served from the Phase 3a
// decode. It reads the PanelState and the decoder and writes nothing to either.
//
// Phase 3a has no transmit side: submit() refuses every command with `not_ready`, as the
// stand-in does, until the master of Phase 3b takes the line. What the decode cannot say yet
// (limited-mode reason, code checks, the cloud, the capture queue) keeps the stand-in's value.
// docs/design/panel-state-interface.md section 7 maps each field. In this phase only the
// test glue (tests/native/vt_observer.cpp) calls refresh() and take(); the master of 3b and
// the adapter will, once the roles are in Core.

#include <cstddef>
#include <cstdint>

#include "vc_decode.h"
#include "vc_panel_model.h"
#include "vc_panel_state.h"
#include "vc_time.h"

namespace vcore {

class PanelMaster;    // vc_master.h
class LineScheduler;  // vc_line.h

// Integration: what the capture shelf called the file the decoder has just kept, so that the
// capture event Home Assistant gets names the file the shelf serves (vc_cloud_side.h).
struct CaptureName {
  uint32_t capture_id = 0;
  uint8_t index = 0;   // Home Assistant's index, 0 when the shelf was full
  uint8_t count = 0;   // the declared count, 0 until known
  CaptureOrigin origin = CaptureOrigin::kPanel;
  bool resend = false; // a resend of a file already offered: no second event
  bool last = false;   // the panel marked it the last file of the capture
};
class CaptureNamer {
 public:
  // The name of the next file the decoder kept, in the order it kept them (one per camera
  // event of the zone). False: nothing named.
  virtual bool take_name(uint8_t zone, CaptureName *out) = 0;

 protected:
  ~CaptureNamer() = default;
};

// What a PowerMaster zone's device type byte is: pyvisonic's pmZoneMaster (py_sensor_metadata.py).
// A type that is not in it is kUnknown. The reference guesses from the low four bits there, with
// a table made for PowerMax: a door guessed to be a motion sensor would never be shown open.
SensorKind sensor_kind_of(uint8_t device_type);

class DecodedPanelModel final : public PanelModel {
 public:
  DecodedPanelModel(const PanelState &state, const PanelDecoder &decoder, bool observer)
      : state_(state), decoder_(decoder), observer_(observer) {}

  // Recompute the view from the decoded state. Call once per loop pass, after Core::tick.
  void refresh(ms_t now);
  // Move the decoder's events into the model's queue, translated. Call with each frame
  // handled, before anything else drains the PanelState's ring.
  void take(const DecodeEvent &event);

  const PanelView &view() const override { return view_; }
  ZoneView zone(unsigned zone) const override;
  const ZoneTableRecord &zone_list() const override { return list_; }
  bool next_event(PanelEvent &out) override;
  Ticket submit(const CommandRequest &request, CommandDone done, Outcome *refused) override;
  bool request_state(ms_t now) override;
  // The master writes a capture request at once and queues none; the panel queues a second
  // capture itself. A request whose command ended well was sent (camera, 19 Dec 2026).
  CaptureQueued capture_queued(Ticket) const override { return CaptureQueued::kSent; }
  bool zone_label(unsigned zone, char *out, size_t cap) const override { return decoder_.zone_label(zone, out, cap); }
  bool exit_delay_s(uint16_t *out) const override { return decoder_.exit_delay_s(out); }
  bool zone_entry_delay_s(unsigned zone, uint16_t *out) const override { return decoder_.zone_entry_delay_s(zone, out); }

  size_t events_dropped() const { return dropped_; }
  // S7 origin tagging: the cloud side tells of a cloud command written to the panel, so that
  // the surface can say who=cloud (kCloudCommand).
  void note_cloud_command(Command command, uint8_t zone);

  // Phase 3b: the master that takes commands and says what only it knows (limited mode, the
  // code check, the hold). Without one, every command is refused `not_ready` as in 3a.
  void attach_master(PanelMaster *master) { master_ = master; }
  void set_capture_namer(CaptureNamer *namer) { namer_ = namer; }  // integration
  // haent: the cloud side's verdict (CloudSide::feed). refresh() keeps it: it starts from the
  // last view. Without a cloud side the fields keep their defaults, off.
  void set_cloud(bool link, CloudStage stage) {
    view_.cloud_link = link;
    view_.cloud = stage;
  }
  // Integration (review 2, config F1): while a session or the master's download of our own
  // holds the line, the view says own_session, so that the surface keeps the value it showed
  // (vh_rules.cpp) instead of `unknown`, and an arm still reaches the desk to wait out S5.
  void attach_line(const LineScheduler *line) { line_ = line; }

 private:
  static constexpr size_t kQueue = 64;
  void push(const PanelEvent &event);

  const PanelState &state_;
  const PanelDecoder &decoder_;
  bool observer_;
  PanelView view_{};
  ZoneTableRecord list_ = ZoneTableRecord::fallback(Status::kBlank);
  PanelEvent queue_[kQueue];
  size_t head_ = 0, count_ = 0, dropped_ = 0;
  uint32_t capture_id_ = 0;
  uint8_t capture_files_ = 0;
  // Only resends came since the capture last ended: the panel sending its files again (camera,
  // 19 Dec 2026). A last file among them does not end the capture a second time.
  bool resent_since_end_ = false;
  PanelMaster *master_ = nullptr;
  CaptureNamer *namer_ = nullptr;
  const LineScheduler *line_ = nullptr;
};

}  // namespace vcore
