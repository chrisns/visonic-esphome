// The config engine behind the Home Assistant job table (vh_cfg_engine.h, ha-surface.md 7.5):
// get_setting, set_setting, refresh_start, enrol_start and remove_start as jobs, their JSON
// results, the job_marker of a write, an early refusal, and a job cut at its deadline. The
// engine runs against the panel double of the native suite (tests/native/vt_cfg_rig.h).
#include <cstring>
#include <new>

#include "vh_cfg_engine.h"
#include "vh_jobs.h"
#include "vt.h"
#include "vt_cfg_rig.h"

using esphome::visonic::CoreConfigEngine;
using esphome::visonic::ErrorCode;
using esphome::visonic::JobOp;
using esphome::visonic::JobRequest;
using esphome::visonic::JobState;
using esphome::visonic::JobTable;

namespace {

class Listener final : public esphome::visonic::JobListener {
 public:
  void on_job_done(uint32_t id, JobOp, ErrorCode error) override {
    last_id = id;
    last_error = error;
    done++;
  }
  uint32_t last_id = 0;
  ErrorCode last_error = ErrorCode::kOk;
  int done = 0;
};

struct JobRig {
  vt::CfgRig cfg;
  CoreConfigEngine adapter{*cfg.engine};
  JobTable table;
  Listener listener;
  JobRig() { table.configure(&adapter, &cfg.store, &listener, 41); }
  void pass() {
    cfg.now += 5;
    cfg.pass();
    adapter.tick(cfg.now);
    table.tick(cfg.now);
  }
  JobTable::View run(const JobRequest &request, vcore::ms_t limit = 400000) {
    const JobTable::Started started = table.submit(request, cfg.now);
    VT_CHECK(started.error == ErrorCode::kOk);
    const vcore::ms_t until = cfg.now + limit;
    JobTable::View view = table.find(started.id);
    while (cfg.now < until && (view.state == JobState::kQueued || view.state == JobState::kRunning)) {
      pass();
      view = table.find(started.id);
    }
    return view;
  }
};

JobRequest job(JobOp op, const char *key, const char *value = "", int32_t number = 0) {
  JobRequest r{};
  r.op = op;
  std::snprintf(r.key, sizeof(r.key), "%s", key);
  std::snprintf(r.value, sizeof(r.value), "%s", value);
  r.number = number;
  return r;
}

bool holds_code(const char *text) {
  // The fixture download code in any spelling a result could carry it.
  return std::strstr(text, "5678") != nullptr || std::strstr(text, "\x56\x78") != nullptr || std::strstr(text, "22136") != nullptr;
}

}  // namespace

VT_TEST(p5_jobs_get_and_set_through_the_job_table) {
  alignas(JobRig) static uint8_t storage[sizeof(JobRig)];
  JobRig &rig = *new (storage) JobRig();
  rig.cfg.panel.poke(rig.cfg.panel.addr_of("EE_KP_BEEPS_VOL_LEVEL"), 0x01);
  JobTable::View got = rig.run(job(JobOp::kGetSetting, "EE_KP_BEEPS_VOL_LEVEL"));
  VT_CHECK(got.state == JobState::kDone && got.error == ErrorCode::kOk);
  VT_CHECK(std::strstr(got.result, "\"key\":\"EE_KP_BEEPS_VOL_LEVEL\"") != nullptr && std::strstr(got.result, "\"value\":1") != nullptr);
  JobTable::View set = rig.run(job(JobOp::kSetSetting, "EE_KP_BEEPS_VOL_LEVEL", "3"));
  VT_CHECK(set.state == JobState::kDone);
  VT_CHECK(std::strstr(set.result, "\"old\":1") != nullptr && std::strstr(set.result, "\"new\":3") != nullptr &&
           std::strstr(set.result, "\"verified\":true") != nullptr);
  std::printf("p5 jobs: get_setting %s\np5 jobs: set_setting %s\n", got.result, set.result);
  uint64_t v = 0;
  VT_CHECK(rig.adapter.known_value(rig.cfg.engine->outcome().setting_id, &v) && v == 3);
  VT_CHECK(!holds_code(got.result) && !holds_code(set.result));  // G-K18
  rig.~JobRig();
}

VT_TEST(p5_jobs_refusals_carry_the_engine_code) {
  alignas(JobRig) static uint8_t storage[sizeof(JobRig)];
  JobRig &rig = *new (storage) JobRig();
  JobTable::View secret = rig.run(job(JobOp::kSetSetting, "PP_DOWNLOAD_CODE", "1234"));
  VT_CHECK(secret.state == JobState::kError && secret.error == ErrorCode::kSensitive);
  JobTable::View unknown = rig.run(job(JobOp::kGetSetting, "NO_SUCH_KEY"));
  VT_CHECK(unknown.state == JobState::kError && unknown.error == ErrorCode::kUnknownKey);
  rig.cfg.raw_status = 0x04;
  rig.cfg.decode(0x04);  // armed
  JobTable::View armed = rig.run(job(JobOp::kSetSetting, "EE_KP_BEEPS_VOL_LEVEL", "2"));
  VT_CHECK(armed.state == JobState::kError && armed.error == ErrorCode::kNotDisarmed);
  // Nothing that changes the panel left: no login and no B0 write (the identity read may).
  for (size_t i = 0; i < rig.cfg.sent_count && i < vt::CfgRig::kWritten; i++)
    VT_CHECK(rig.cfg.sent[i].type != 0x09 && !(rig.cfg.sent[i].type == 0xB0 && rig.cfg.sent[i].sub == 0x00));
  rig.~JobRig();
}

VT_TEST(p5_jobs_refresh_enrol_remove_and_the_job_marker) {
  alignas(JobRig) static uint8_t storage[sizeof(JobRig)];
  JobRig &rig = *new (storage) JobRig();
  JobTable::View refresh = rig.run(job(JobOp::kRefresh, "core"));
  VT_CHECK(refresh.state == JobState::kDone && std::strstr(refresh.result, "\"scope\":\"core\"") != nullptr &&
           std::strstr(refresh.result, "\"settings_read\":192") != nullptr);
  JobRequest enrol = job(JobOp::kEnrol, "", "", 6);
  std::snprintf(enrol.enrol_id, sizeof(enrol.enrol_id), "104-6329");
  std::snprintf(enrol.zone_type, sizeof(enrol.zone_type), "5");
  const JobTable::Started started = rig.table.submit(enrol, rig.cfg.now);
  rig.pass();
  // A job that writes leaves the job_marker while it runs (options-and-state.md section 6).
  using Marker = esphome::visonic::JobMarkerRecord;
  vcore::Loaded<Marker> marker = vcore::load<Marker>(rig.cfg.store);
  VT_CHECK(marker.stored() && marker.value.set() && marker.value.number == 6);
  JobTable::View view = rig.table.find(started.id);
  while (view.state == JobState::kQueued || view.state == JobState::kRunning) {
    rig.pass();
    view = rig.table.find(started.id);
  }
  VT_CHECK(view.state == JobState::kDone && std::strstr(view.result, "\"complete\":true") != nullptr &&
           std::strstr(view.result, "\"enrol_id\":\"104-6329\"") != nullptr);
  marker = vcore::load<Marker>(rig.cfg.store);
  VT_CHECK(marker.stored() && !marker.value.set());
  JobRequest remove = job(JobOp::kRemove, "zone", "", 6);
  JobTable::View removed = rig.run(remove);
  VT_CHECK(removed.state == JobState::kDone && std::strstr(removed.result, "\"enrol_id\":\"104-6329\"") != nullptr &&
           std::strstr(removed.result, "\"zone_type\":5") != nullptr);
  std::printf("p5 jobs: refresh_start %s\np5 jobs: enrol_start %s\np5 jobs: remove_start %s\n", refresh.result, view.result,
              removed.result);
  VT_CHECK(!holds_code(view.result) && !holds_code(removed.result));
  rig.~JobRig();
}

// A job that passes its deadline is cancelled: the engine lets the line go, one logout for
// the login, and the next job runs.
VT_TEST(p5_jobs_deadline_cancels_the_engine_cleanly) {
  alignas(JobRig) static uint8_t storage[sizeof(JobRig)];
  JobRig &rig = *new (storage) JobRig();
  rig.cfg.panel.drop_login_replies = 1000;  // every attempt fails, slowly
  JobTable::View get = rig.run(job(JobOp::kGetSetting, "EE_MIC_AGC_ENABLE"), 70000);
  VT_CHECK(get.state == JobState::kError && (get.error == ErrorCode::kTimeout || get.error == ErrorCode::kBusy));
  rig.cfg.run_for(15000, 20);
  VT_CHECK(!rig.cfg.engine->running() && !rig.cfg.line.session_held() && rig.cfg.sent_of(0x09) == rig.cfg.sent_of(0x0F));
  rig.cfg.panel.drop_login_replies = 0;
  JobTable::View again = rig.run(job(JobOp::kGetSetting, "EE_MIC_AGC_ENABLE"));
  VT_CHECK(again.state == JobState::kDone);
  rig.~JobRig();
}

// Gate G-K12: with config.enabled off no engine is built and none is handed to the table
// (va_ha.cpp sets one only when the option is on). Every config job is then refused at
// submit and nothing reaches the panel.
VT_TEST(gate_k12_config_actions_refuse_when_off) {
  alignas(JobRig) static uint8_t storage[sizeof(JobRig)];
  JobRig &rig = *new (storage) JobRig();
  JobTable off;
  off.configure(nullptr, &rig.cfg.store, &rig.listener, 7);
  const JobOp ops[] = {JobOp::kGetSetting, JobOp::kSetSetting, JobOp::kRefresh, JobOp::kEnrol, JobOp::kRemove};
  for (JobOp op : ops) {
    const JobTable::Started started = off.submit(job(op, "EE_KP_BEEPS_VOL_LEVEL", "1", 5), rig.cfg.now);
    VT_CHECK(started.error != ErrorCode::kOk && started.id == 0);
  }
  rig.cfg.run_for(2000);
  VT_CHECK(rig.cfg.sent_count == 0);
  rig.~JobRig();
}
