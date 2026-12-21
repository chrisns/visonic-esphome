#pragma once
// The job table behind the configuration actions (ha-surface.md 7.5): every action that uses
// the config engine is a job, because one read can take longer than the API's 30 s.
//
//   * 4 entries (T-H07, kJobTableCap). One job runs at a time; the others wait their turn.
//     A new job when no entry is free is refused with `queue_full`.
//   * An identical job (same operation, same arguments) that is queued or running is not
//     queued again: the caller gets the id of the one that exists.
//   * A finished job's result stays until 4 newer jobs have replaced it, and for at least
//     1 minute (kJobResultKeepMs). An entry is reused only when both are true. fixh (F6):
//     the review measured four quick failures holding the table for ten minutes; a minute is
//     ample for a caller that polls job_status. An error with no result gives way at once
//     when a new job needs the room: its caller already had the error.
//   * Ids start from a random number at each boot, so a stale id matches nothing.
//   * Each job has its own deadline: 60 s for one read, 300 s for a change, a refresh,
//     an enrol or a remove (T-M01, T-M02). At the deadline it is cancelled: `timeout`.
//   * A job that writes to the panel leaves the store record `job_marker` while it runs. A
//     boot that finds it says `ha_action:<op>:interrupted`.
//
// The config engine is Phase 5. It implements ConfigEngine below. Portable: no ESPHome include.

#include <cstddef>
#include <cstdint>

#include "esphome/components/visonic_core/vc_cfg_engine.h"
#include "esphome/components/visonic_core/vc_map.h"
#include "esphome/components/visonic_core/vc_store.h"
#include "esphome/components/visonic_core/vc_time.h"
#include "vh_text.h"

namespace esphome::visonic {

enum class JobOp : uint8_t { kGetSetting = 0, kSetSetting, kRefresh, kEnrol, kRemove };
const char *job_op_text(JobOp op);
// The action name that starts it, as `Last command` shows it.
const char *job_action_text(JobOp op);
bool job_writes(JobOp op);

struct JobRequest {
  JobOp op = JobOp::kGetSetting;
  char key[vcore::kCfgKeyBytes] = {};  // get_setting, set_setting: the map key. refresh: the scope. remove: the kind
  char value[vcore::kCfgValueBytes] = {};  // set_setting: the value as text
  int32_t number = 0;    // enrol: the zone. remove: the device number
  char enrol_id[12] = {};
  char zone_type[24] = {};
  char location[24] = {};
  char chime[16] = {};
  char partitions[12] = {};
};
bool same_request(const JobRequest &a, const JobRequest &b);

enum class JobState : uint8_t { kFree = 0, kQueued, kRunning, kDone, kError };
const char *job_state_text(JobState state);

class JobTable;

// What the config engine (Phase 5) does for the table.
class ConfigEngine {
 public:
  // Start job `id`. False: the engine cannot take a job now; it stays queued and is offered
  // again on the next tick. When it ends the engine calls JobTable::finish exactly once.
  virtual bool start(uint32_t id, const JobRequest &request, JobTable &table) = 0;
  // The job's deadline passed: stop it. The engine does not call finish for it afterwards.
  virtual void cancel(uint32_t id) = 0;
  // 0 to 100.
  virtual uint8_t progress(uint32_t id) const = 0;
  // The map that fits the panel (kNoMap when none does), for `get_settings`.
  virtual vcore::Result<vcore::PanelMap> panel_map() const = 0;
  // A value the engine has read so far. `get_settings` never talks to the panel.
  virtual bool known_value(uint16_t setting_id, uint64_t *value) const = 0;
  // The device class of a zone (ZoneState::device_type), 0 when not known: the show_if rule
  // of the per-device settings (vc_zone_params.h). An engine that knows no zones says 0.
  virtual uint8_t zone_class(unsigned zone) const {
    (void) zone;
    return 0;
  }
  // fixh (F4): job `id` passes its deadline and is about to be cancelled. True, with a JSON
  // object in `out`, when it may already have changed the panel: the result says so.
  virtual bool cut_result(uint32_t id, char *out, size_t cap) {
    (void) id;
    (void) out;
    (void) cap;
    return false;
  }

 protected:
  ~ConfigEngine() = default;
};

// The `job_marker` store record (options-and-state.md section 6): RecordId 7, designed in
// Phase 1 and built here. vc_store.h only names it in a comment, so the id is spelt out.
struct JobMarkerRecord {
  uint8_t op;      // JobOp + 1. 0: no marker
  uint8_t kind;    // the kind of device: 'Z' zone, or the first letter of the remove kind, 'P' panel
  uint8_t number;  // the device number
  uint8_t state;   // 1: a job ran

  static constexpr vcore::RecordSpec kSpec{static_cast<vcore::RecordId>(7), 1, 4};
  static JobMarkerRecord fallback(vcore::Status) { return JobMarkerRecord{0, 0, 0, 0}; }
  bool set() const { return op != 0 && state != 0; }
};
static_assert(vcore::StoreRecord<JobMarkerRecord>);
// The marker a write job leaves while it runs. fixh (F10): also what says whether a later job
// is on the same target (kind and number) as an interrupted one.
JobMarkerRecord job_marker_of(const JobRequest &request);

class JobListener {
 public:
  virtual void on_job_done(uint32_t id, JobOp op, ErrorCode error) = 0;

 protected:
  ~JobListener() = default;
};

class JobTable {
 public:
  static constexpr size_t kCap = 4;
  static constexpr vcore::ms_t kKeepMs = 60000;  // fixh (F6): T-H07, was 10 minutes
  static constexpr vcore::ms_t kOpDeadlineMs = 60000;
  static constexpr vcore::ms_t kLongDeadlineMs = 300000;
  // fixh (F7): the largest result is a refresh with all 64 zones in both lists (about 460
  // bytes); 256 held only about 56. A result that still does not fit ends the job in error.
  static constexpr size_t kResultBytes = 512;

  void configure(ConfigEngine *engine, vcore::Store *store, JobListener *listener, uint32_t first_id);

  struct Started {
    ErrorCode error;  // kOk, or kQueueFull, or kInternal without an engine
    uint32_t id;
    JobState state;
  };
  Started submit(const JobRequest &request, vcore::ms_t now);
  // Runs the next queued job when none runs, and ends a job at its deadline.
  void tick(vcore::ms_t now);
  // The engine reports the end of job `id`. `result_json` is a JSON object, or empty.
  void finish(uint32_t id, ErrorCode error, const char *result_json, vcore::ms_t now);
  // fixh (F7): the result room of running job `id` (kResultBytes), for an engine that writes
  // its result there before finish(). Null when the job is not running. Saves a second buffer.
  char *result_room(uint32_t id);

  struct View {
    bool found;
    uint32_t id;
    JobOp op;
    JobState state;
    uint8_t progress;
    ErrorCode error;
    const char *result;  // JSON object text, may be ""
  };
  View find(uint32_t id) const;
  // The request of job `id`, while its entry is held. fixh (F10).
  bool request_of(uint32_t id, JobRequest *out) const;
  bool running() const;
  size_t used() const;

 private:
  struct Entry {
    uint32_t id = 0;
    JobState state = JobState::kFree;
    JobRequest request{};
    vcore::ms_t queued_ms = 0;
    vcore::ms_t started_ms = 0;
    vcore::ms_t done_ms = 0;
    uint32_t seq = 0;  // order of submission, for "4 newer jobs"
    ErrorCode error = ErrorCode::kOk;
    char result[kResultBytes] = {};
  };
  Entry *entry_(uint32_t id);
  const Entry *entry_(uint32_t id) const;
  Entry *free_entry_(vcore::ms_t now);
  void end_(Entry &entry, ErrorCode error, const char *result, vcore::ms_t now);
  void mark_(const Entry &entry, bool running);

  ConfigEngine *engine_ = nullptr;
  vcore::Store *store_ = nullptr;
  JobListener *listener_ = nullptr;
  uint32_t next_id_ = 1;
  uint32_t seq_ = 0;
  Entry entries_[kCap]{};
};

}  // namespace esphome::visonic
