#pragma once
// The config engine (vcore::CfgEngine, Phase 5) behind the job table of the Home Assistant
// actions (ha-surface.md 7.5): get_setting, set_setting, refresh_start, enrol_start and
// remove_start run as jobs, one at a time, and their results are the JSON objects of the
// table in 7.5. get_settings reads what the engine has read so far and never talks to the
// panel. Portable: no ESPHome include.
//
// Wiring (once the line scheduler and the master are in the Core, Phase 3b): build one
// vcore::CfgEngine beside the scheduler, wrap it here, and hand this to
// Surface::set_config_engine() in place of the fake panel. Call tick() on every loop pass.

#include <cstdint>

#include "esphome/components/visonic_core/vc_cfg_engine.h"
#include "vh_jobs.h"
#include "vh_text.h"

namespace esphome::visonic {

// The action's error code for an engine outcome (ha-surface.md 7.3).
ErrorCode error_of(vcore::CfgCode code);

// The JSON result of a finished job, into `out` (at most `cap` bytes, zero-ended). The
// result never holds a code: the engine has none to give (G-K18). fixh (F7): false, and `out`
// empty, when it does not fit; never a silent "{}".
bool cfg_result_json(const vcore::CfgOutcome &outcome, const vcore::PanelMap &map, char *out, size_t cap);

// A JobRequest as the engine takes it. The texts are copied as they are; the engine checks them.
vcore::CfgRequest cfg_request_of(const JobRequest &request);

class CoreConfigEngine final : public ConfigEngine {
 public:
  explicit CoreConfigEngine(vcore::CfgEngine &engine) : engine_(engine) {}

  // ConfigEngine
  bool start(uint32_t id, const JobRequest &request, JobTable &table) override;
  void cancel(uint32_t id) override;
  uint8_t progress(uint32_t id) const override;
  vcore::Result<vcore::PanelMap> panel_map() const override;
  bool known_value(uint16_t setting_id, uint64_t *value) const override;
  bool cut_result(uint32_t id, char *out, size_t cap) override;
  uint8_t zone_class(unsigned zone) const override {
    const vcore::ZoneState *z = engine_.state().zone(zone);
    return z != nullptr ? z->device_type : uint8_t{0};
  }

  // Every loop pass: the time for the job table, and the engine's own refresh (T-M08).
  void tick(vcore::ms_t now);

 private:
  static void done(void *self, vcore::Ticket ticket, vcore::Status status);
  void finish_(ErrorCode code);

  vcore::CfgEngine &engine_;
  JobTable *table_ = nullptr;
  uint32_t job_ = 0;
  vcore::ms_t now_ = 0;
  bool refused_pending_ = false;
  bool waiting_ = false;  // fixh (F0): a job of the table waits for the engine: no automatic refresh now
  ErrorCode refused_ = ErrorCode::kOk;
};

}  // namespace esphome::visonic
