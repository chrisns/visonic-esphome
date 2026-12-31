#pragma once
// A stand-in panel model for tests: the Phase 6b contract test (a host build with
// `fake_panel: true`) and the native tests of the surface. It is NOT a panel emulation and
// not an oracle. It keeps the state the surface reads, takes commands the way the master
// will (a ticket now, the result later), and holds two capture slots with test pictures.
// The test drives it through set_* calls (the host build exposes them as test actions).
//
// Compiled only with USE_VISONIC_FAKE_PANEL, which a device build never defines.
#ifdef USE_VISONIC_FAKE_PANEL

#include <cstddef>
#include <cstdint>
#include <cstdio>

#include "esphome/components/visonic_core/vc_panel_model.h"
#include "vh_jobs.h"

namespace esphome::visonic {

class FakePanel final : public vcore::PanelModel, public vcore::CaptureFiles, public ConfigEngine {
 public:
  // ---- PanelModel
  const vcore::PanelView &view() const override { return view_; }
  vcore::ZoneView zone(unsigned zone) const override;
  const vcore::ZoneTableRecord &zone_list() const override { return list_; }
  bool next_event(vcore::PanelEvent &out) override;
  vcore::Ticket submit(const vcore::CommandRequest &request, vcore::CommandDone done, vcore::Outcome *refused) override;
  vcore::CaptureQueued capture_queued(vcore::Ticket ticket) const override;
  // Answers at once: an old state becomes a fresh one.
  bool request_state(vcore::ms_t) override {
    if (view_.disarmed_idle_stale)
      view_.disarmed_idle_fresh = true;
    view_.disarmed_idle_stale = false;
    return true;
  }
  // What a start-up download would have read. Nothing until a test sets it.
  bool zone_label(unsigned zone, char *out, size_t cap) const override {
    if (out != nullptr && cap != 0)
      out[0] = '\0';
    if (zone < 1 || zone > 64 || labels_[zone][0] == '\0' || out == nullptr || cap == 0)
      return false;
    std::snprintf(out, cap, "%s", labels_[zone]);
    return true;
  }
  bool exit_delay_s(uint16_t *out) const override {
    if (dl_exit_s_ < 0)
      return false;
    *out = static_cast<uint16_t>(dl_exit_s_);
    return true;
  }
  bool zone_entry_delay_s(unsigned zone, uint16_t *out) const override {
    const int s = (zone >= 1 && zone <= 64 && delay2_[zone]) ? dl_entry2_s_ : dl_entry1_s_;
    if (s < 0)
      return false;
    *out = static_cast<uint16_t>(s);
    return true;
  }

  // ---- CaptureFiles
  size_t list(vcore::CaptureFile *out, size_t cap) const override;
  bool pin(uint32_t capture_id, uint8_t index, vcore::ms_t until, vcore::CaptureFile *out) override;
  void unpin(uint32_t capture_id, uint8_t index, bool complete) override;
  bool peek(uint32_t capture_id, uint8_t index, vcore::CaptureFile *out) const override;

  // ---- ConfigEngine
  bool start(uint32_t id, const JobRequest &request, JobTable &table) override;
  void cancel(uint32_t id) override;
  uint8_t progress(uint32_t id) const override;
  vcore::Result<vcore::PanelMap> panel_map() const override;
  bool known_value(uint16_t setting_id, uint64_t *value) const override;
  uint8_t zone_class(unsigned zone) const override { return zone >= 1 && zone <= 64 ? zone_class_[zone - 1] : 0; }
  // A zone's device class (the map's EE_ZONE_SUBTYPE byte) for the per-device settings.
  void set_zone_class(unsigned zone, uint8_t cls) {
    if (zone >= 1 && zone <= 64)
      zone_class_[zone - 1] = cls;
  }

  // ---- the test's controls
  // Called once per loop pass before the surface. Completes commands, runs the exit delay,
  // keeps frames arriving while the panel "talks".
  void tick(vcore::ms_t now);
  // The panel answers: the line is up with this state. `list_read`: the start-up download
  // ran and read this zone list.
  void come_up(vcore::PanelWord word, bool list_read);
  // The panel stops talking: frames stop. `verdict`: the master gives the line up at once.
  void go_quiet(bool verdict);
  void set_word(vcore::PanelWord word);
  void set_siren(bool on) { view_.siren = on; }
  void set_own_session(bool on) { view_.own_session = on; }
  void set_hold(vcore::LineHold hold) { view_.hold = hold; }
  void set_zone(unsigned zone, vcore::SensorKind kind, bool enrolled);
  void set_zone_open(unsigned zone, bool open);
  void set_zone_flag(unsigned zone, const char *flag, bool value);
  void trigger(unsigned zone);
  void panel_event(uint8_t event_code, uint8_t name_code);
  // The cloud side's note that a cloud arm, disarm or capture request reached the panel.
  void cloud_command(vcore::Command command, uint8_t zone = 0);
  // The next command is answered with access denied.
  void deny_next() { deny_next_ = true; }
  // The next command is never answered.
  void swallow_next() { swallow_next_ = true; }
  // The boot decides not to log in (the panel was armed): every slot is shown.
  void boot_no_login() { view_.boot_no_login = true; }
  // A capture of `files` pictures from `zone`, one file each `period_ms`.
  void start_capture(uint8_t zone, uint8_t files, vcore::CaptureOrigin origin);
  void set_exit_delay(vcore::ms_t ms) { exit_ms_ = ms; }
  // The download's zone text and delays (-1: not delivered).
  void set_zone_label(unsigned zone, const char *label) {
    if (zone >= 1 && zone <= 64)
      std::snprintf(labels_[zone], sizeof(labels_[zone]), "%s", label);
  }
  void set_download_delays(int exit_s, int entry1_s, int entry2_s) {
    dl_exit_s_ = exit_s;
    dl_entry1_s_ = entry1_s;
    dl_entry2_s_ = entry2_s;
  }
  void set_zone_delay2(unsigned zone, bool on) {
    if (zone >= 1 && zone <= 64)
      delay2_[zone] = on;
  }
  void set_job_ms(vcore::ms_t ms) { job_ms_ = ms; }
  vcore::PanelView &edit() { return view_; }
  vcore::ZoneTableRecord &edit_list() { return list_; }

  struct Sent {
    vcore::CommandRequest request;
    vcore::ms_t at;
  };
  // What reached the "line", oldest first.
  size_t sent_count() const { return sent_count_; }
  const Sent &sent(size_t n) const { return sent_[n % kSentLog]; }
  uint32_t jobs_started() const { return jobs_started_; }

 private:
  uint8_t zone_class_[64] = {};
  char labels_[65][40] = {};
  bool delay2_[65] = {};
  int dl_exit_s_ = -1, dl_entry1_s_ = -1, dl_entry2_s_ = -1;
  static constexpr size_t kEvents = 32;
  static constexpr size_t kSentLog = 64;
  static constexpr size_t kInHand = 8;
  struct InHand {
    vcore::Ticket ticket = 0;
    vcore::CommandRequest request{};
    vcore::CommandDone done{};
    vcore::ms_t due = 0;
    bool deny = false;
    bool swallow = false;
    vcore::CaptureQueued queued = vcore::CaptureQueued::kSent;
  };
  struct Slot {
    bool held = false;
    uint32_t capture_id = 0;
    uint8_t index = 0;
    uint8_t zone = 0;
    vcore::CaptureOrigin origin = vcore::CaptureOrigin::kPanel;
    vcore::ms_t pinned_until = 0;
    bool fetched = false;
  };
  void push_(const vcore::PanelEvent &event);
  void apply_(const vcore::CommandRequest &request);
  void capture_step_(vcore::ms_t now);

  vcore::PanelView view_{};
  vcore::ZoneView zones_[vcore::kZoneSlots]{};
  vcore::ZoneTableRecord list_{};  // nothing enrolled until the test says so
  vcore::PanelEvent events_[kEvents]{};
  size_t head_ = 0;
  size_t count_ = 0;
  InHand in_hand_[kInHand]{};
  vcore::Ticket next_ticket_ = 1;
  Sent sent_[kSentLog]{};
  size_t sent_count_ = 0;
  bool talking_ = false;
  bool deny_next_ = false;
  bool swallow_next_ = false;
  vcore::ms_t now_ = 0;
  vcore::ms_t exit_ms_ = 1500;
  vcore::PanelWord after_exit_ = vcore::PanelWord::kDisarmed;
  vcore::ms_t exit_due_ = 0;
  // Captures.
  Slot slots_[2]{};
  uint32_t capture_counter_ = 0;
  uint32_t capture_id_ = 0;
  uint8_t capture_zone_ = 0;
  uint8_t capture_files_ = 0;
  uint8_t capture_sent_ = 0;
  vcore::CaptureOrigin capture_origin_ = vcore::CaptureOrigin::kPanel;
  vcore::ms_t capture_next_ = 0;
  // Jobs.
  struct Job {
    uint32_t id = 0;
    JobRequest request{};
    vcore::ms_t due = 0;
    vcore::ms_t started = 0;
  } job_{};
  JobTable *table_ = nullptr;
  vcore::ms_t job_ms_ = 300;
  uint32_t jobs_started_ = 0;
  struct Known {
    bool set = false;
    uint16_t id = 0;
    uint64_t value = 0;
  };
  Known known_[16]{};
  void know_(uint16_t id, uint64_t value);
};

}  // namespace esphome::visonic

#endif  // USE_VISONIC_FAKE_PANEL
