// fixh: the config-ha review's findings that need the engine behind the job table
// (the firmware's config-ha review F0, F3, F4, F6, F7 and the third item of F10). Each
// test is the review's experiment (X1 to X6) turned into checks. The engine runs against the
// panel double of the native suite (tests/native/vt_cfg_rig.h).
#include <cstdio>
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
using Marker = esphome::visonic::JobMarkerRecord;

namespace {

class Listener final : public esphome::visonic::JobListener {
 public:
  void on_job_done(uint32_t, JobOp, ErrorCode error) override {
    last = error;
    done++;
  }
  ErrorCode last = ErrorCode::kOk;
  int done = 0;
};

// The rig of test_cfg_jobs.cpp, with the automatic refresh on or off and either tick order.
struct Rig {
  vt::CfgRig cfg;
  CoreConfigEngine adapter{*cfg.engine};
  JobTable table;
  Listener listener;
  bool table_first = false;
  explicit Rig(bool auto_refresh = false) : cfg(auto_refresh) { table.configure(&adapter, &cfg.store, &listener, 41); }
  void pass() {
    cfg.now += 5;
    cfg.pass();
    if (table_first) {
      table.tick(cfg.now);
      adapter.tick(cfg.now);
    } else {
      adapter.tick(cfg.now);
      table.tick(cfg.now);
    }
  }
  JobTable::View run(uint32_t id, vcore::ms_t limit) {
    const vcore::ms_t until = cfg.now + limit;
    JobTable::View view = table.find(id);
    while (cfg.now < until && (view.state == JobState::kQueued || view.state == JobState::kRunning)) {
      pass();
      view = table.find(id);
    }
    return view;
  }
};

JobRequest job(JobOp op, const char *key, const char *value = "") {
  JobRequest r{};
  r.op = op;
  std::snprintf(r.key, sizeof(r.key), "%s", key);
  std::snprintf(r.value, sizeof(r.value), "%s", value);
  return r;
}

JobRequest enrol6() {
  JobRequest r{};
  r.op = JobOp::kEnrol;
  r.number = 6;
  std::snprintf(r.enrol_id, sizeof(r.enrol_id), "104-6329");
  std::snprintf(r.zone_type, sizeof(r.zone_type), "5");
  std::snprintf(r.location, sizeof(r.location), "4");
  std::snprintf(r.chime, sizeof(r.chime), "1");
  std::snprintf(r.partitions, sizeof(r.partitions), "1");
  return r;
}

uint8_t panel_byte(vt::CfgRig &cfg, vcore::MapNamed name, unsigned zone) {
  const vcore::Result<vcore::MapSetting> s = cfg.options.map.by_name(name, zone);
  if (!s.ok())
    return 0xFF;
  const vcore::Result<vcore::MapAccess> at = vcore::map_access(s.value);
  return at.ok() ? cfg.panel.mem[at.value.addr] : 0xFF;
}

}  // namespace

// F0 (X6): a person's job submitted while the engine's own refresh runs. In both tick orders
// the job runs within a minute, the automatic refresh is not started again and again, and
// the store is written a bounded number of times. The refresh that was given up runs again
// later, once.
VT_TEST(r2h_person_job_beside_the_automatic_refresh_in_both_tick_orders) {
  for (int order = 0; order < 2; order++) {
    alignas(Rig) static uint8_t storage[sizeof(Rig)];
    Rig &rig = *new (storage) Rig(true);
    rig.table_first = order == 1;
    const vcore::ms_t t0 = rig.cfg.now;
    while (!rig.cfg.engine->automatic() && rig.cfg.now - t0 < 300000)
      rig.pass();
    VT_CHECK(rig.cfg.engine->automatic());
    for (int i = 0; i < 200; i++)
      rig.pass();
    const uint32_t writes0 = rig.cfg.store.writes;
    const uint32_t autos0 = rig.cfg.engine->stats().auto_refreshes;
    const vcore::ms_t t1 = rig.cfg.now;
    const JobTable::Started st = rig.table.submit(job(JobOp::kSetSetting, "EE_KP_BEEPS_VOL_LEVEL", "2"), rig.cfg.now);
    const JobTable::View v = rig.run(st.id, 900000);
    const uint32_t autos = rig.cfg.engine->stats().auto_refreshes - autos0;
    const uint32_t writes = rig.cfg.store.writes - writes0;
    std::printf("r2h F0 order %d: job state %d error %d after %llu ms; automatic refreshes started %u; store writes %u\n", order,
                (int) v.state, (int) v.error, (unsigned long long) (rig.cfg.now - t1), autos, writes);
    VT_CHECK(v.state == JobState::kDone && v.error == ErrorCode::kOk);
    VT_CHECK(rig.cfg.now - t1 < 60000);
    VT_CHECK(autos == 0);
    VT_CHECK(writes <= 8);
    // The refresh that was given up runs again later: once, not in a loop.
    rig.cfg.engine->stats();
    const uint32_t autos1 = rig.cfg.engine->stats().auto_refreshes;
    const uint32_t writes1 = rig.cfg.store.writes;
    for (int i = 0; i < 400000 / 5; i++)
      rig.pass();
    const uint32_t later = rig.cfg.engine->stats().auto_refreshes - autos1;
    std::printf("r2h F0 order %d: automatic refreshes in the next 400 s %u, store writes %u\n", order, later,
                rig.cfg.store.writes - writes1);
    VT_CHECK(later == 1);
    VT_CHECK(rig.cfg.store.writes - writes1 <= 20);
    rig.~Rig();
  }
}

// F0: a write job that the engine cannot take yet writes no job_marker on each try.
VT_TEST(r2h_a_queued_write_job_does_not_write_the_marker_on_every_pass) {
  alignas(Rig) static uint8_t storage[sizeof(Rig)];
  Rig &rig = *new (storage) Rig(false);
  // The engine is busy with an operation the table does not know: the table offers its job
  // on every pass and the engine says no.
  VT_CHECK(rig.cfg.start(vt::cfg_refresh("panel")).ok());
  const uint32_t writes0 = rig.cfg.store.writes;
  const JobTable::Started st = rig.table.submit(job(JobOp::kSetSetting, "EE_KP_BEEPS_VOL_LEVEL", "2"), rig.cfg.now);
  for (int i = 0; i < 2000 && rig.cfg.engine->running(); i++)
    rig.pass();
  const JobTable::View v = rig.table.find(st.id);
  std::printf("r2h F0: store writes while a write job waited %u passes: %u\n", 2000, rig.cfg.store.writes - writes0);
  VT_CHECK(v.state == JobState::kQueued || v.state == JobState::kRunning || v.state == JobState::kDone);
  VT_CHECK(rig.cfg.store.writes - writes0 <= 6);
  rig.~Rig();
}

// F4 (X5): an enrol while the panel reads installer for a long time after each session. Up
// to the S5 limit (30 s) the engine waits it out: the enrol and every step get through. One
// enrol frame, a login for every logout.
VT_TEST(r2h_enrol_waits_out_a_long_installer_settle) {
  for (vcore::ms_t settle : {18000ULL, 22000ULL, 25000ULL, 29000ULL}) {
    alignas(Rig) static uint8_t storage[sizeof(Rig)];
    Rig &rig = *new (storage) Rig(false);
    rig.cfg.panel.busy_after_session_ms = settle;
    const vcore::ms_t t0 = rig.cfg.now;
    const JobTable::Started st = rig.table.submit(enrol6(), rig.cfg.now);
    const JobTable::View v = rig.run(st.id, 400000);
    rig.cfg.run_for(40000, 20);
    const vcore::Loaded<Marker> marker = vcore::load<Marker>(rig.cfg.store);
    std::printf("r2h F4: settle %llu ms: %llu s, state %d error %d enrols %zu logins %zu logouts %zu result %s\n",
                (unsigned long long) settle, (unsigned long long) ((rig.cfg.now - t0) / 1000), (int) v.state, (int) v.error,
                rig.cfg.panel.count(vt::Asked::kEnrol), rig.cfg.sent_of(0x09), rig.cfg.sent_of(0x0F), v.result);
    VT_CHECK(v.state == JobState::kDone && v.error == ErrorCode::kOk);
    VT_CHECK(std::strstr(v.result, "\"complete\":true") != nullptr && std::strstr(v.result, "\"errors\":[]") != nullptr);
    VT_CHECK(panel_byte(rig.cfg, vcore::MapNamed::EE_ZONE_TYPE, 6) == 5);
    VT_CHECK(rig.cfg.panel.count(vt::Asked::kEnrol) == 1);
    VT_CHECK(rig.cfg.sent_of(0x09) == rig.cfg.sent_of(0x0F));
    VT_CHECK(marker.stored() && !marker.value.set());
    rig.~Rig();
  }
}

// F4: past the S5 limit the read-back never gets through. The enrol may be in the panel, so
// the job does not end a plain `busy` with no result: `verify_failed`, a result that names
// the zone with complete false, and restart_required. The enrol is never sent twice.
VT_TEST(r2h_enrol_whose_outcome_is_unknown_is_reported_as_such) {
  alignas(Rig) static uint8_t storage[sizeof(Rig)];
  Rig &rig = *new (storage) Rig(false);
  const JobTable::Started st = rig.table.submit(enrol6(), rig.cfg.now);
  // The panel takes the enrol, then reads installer for ten minutes after that session.
  while (rig.cfg.panel.count(vt::Asked::kEnrol) == 0 && rig.table.find(st.id).state == JobState::kRunning)
    rig.pass();
  rig.cfg.panel.busy_after_session_ms = 600000;
  const JobTable::View v = rig.run(st.id, 400000);
  std::printf("r2h F4: settle 600 s: state %d error %d enrols %zu result %s\n", (int) v.state, (int) v.error,
              rig.cfg.panel.count(vt::Asked::kEnrol), v.result);
  VT_CHECK(v.state == JobState::kError);
  VT_CHECK(v.error == ErrorCode::kVerifyFailed || v.error == ErrorCode::kTimeout);
  VT_CHECK(v.error != ErrorCode::kBusy);
  VT_CHECK(std::strstr(v.result, "\"zone\":6") != nullptr && std::strstr(v.result, "\"complete\":false") != nullptr &&
           std::strstr(v.result, "\"restart_required\":true") != nullptr);
  VT_CHECK(rig.cfg.panel.count(vt::Asked::kEnrol) == 1);
  rig.cfg.run_for(40000, 20);
  VT_CHECK(rig.cfg.sent_of(0x09) == rig.cfg.sent_of(0x0F));
  rig.~Rig();
}

// F4, the same for remove: a delete that went out and could not be read back ends
// verify_failed with the device it removed named, and restart_required.
VT_TEST(r2h_remove_whose_outcome_is_unknown_is_reported_as_such) {
  alignas(Rig) static uint8_t storage[sizeof(Rig)];
  Rig &rig = *new (storage) Rig(false);
  const uint16_t at = rig.cfg.panel.record_addr(vcore::MapKind::kZone, 6);
  const uint8_t rec[10] = {0x41, 0x18, 0x2D, 0, 0, 0, 0x97, 0x2B, 0x02, 0xEA};
  for (uint16_t i = 0; i < 10; i++)
    rig.cfg.panel.poke(static_cast<uint16_t>(at + i), rec[i]);
  JobRequest remove{};
  remove.op = JobOp::kRemove;
  remove.number = 6;
  std::snprintf(remove.key, sizeof(remove.key), "zone");
  const JobTable::Started st = rig.table.submit(remove, rig.cfg.now);
  while (rig.cfg.panel.count(vt::Asked::kDelete) == 0 && rig.table.find(st.id).state == JobState::kRunning)
    rig.pass();
  rig.cfg.panel.busy_after_session_ms = 600000;
  const JobTable::View v = rig.run(st.id, 400000);
  std::printf("r2h F4: remove, settle 600 s: state %d error %d deletes %zu result %s\n", (int) v.state, (int) v.error,
              rig.cfg.panel.count(vt::Asked::kDelete), v.result);
  VT_CHECK(v.state == JobState::kError && v.error == ErrorCode::kVerifyFailed);
  VT_CHECK(std::strstr(v.result, "\"kind\":\"zone\"") != nullptr && std::strstr(v.result, "\"removed\":{") != nullptr &&
           std::strstr(v.result, "\"restart_required\":true") != nullptr);
  VT_CHECK(rig.cfg.panel.count(vt::Asked::kDelete) == 1);
  rig.~Rig();
}

// F4: the same when every answer after the enrol frame is lost.
VT_TEST(r2h_enrol_whose_answers_are_lost_after_the_enrol_says_so) {
  alignas(Rig) static uint8_t storage[sizeof(Rig)];
  Rig &rig = *new (storage) Rig(false);
  const JobTable::Started st = rig.table.submit(enrol6(), rig.cfg.now);
  // Run until the enrol frame has reached the panel, then make every later answer vanish.
  while (rig.cfg.panel.count(vt::Asked::kEnrol) == 0 && rig.table.find(st.id).state == JobState::kRunning)
    rig.pass();
  rig.cfg.panel.drop_login_replies = 100000;
  rig.cfg.panel.drop_b0_replies = 100000;
  const JobTable::View v = rig.run(st.id, 400000);
  std::printf("r2h F4: cut after the enrol: state %d error %d result %s\n", (int) v.state, (int) v.error, v.result);
  VT_CHECK(v.state == JobState::kError && v.error != ErrorCode::kBusy);
  VT_CHECK(std::strstr(v.result, "\"zone\":6") != nullptr && std::strstr(v.result, "\"complete\":false") != nullptr &&
           std::strstr(v.result, "\"restart_required\":true") != nullptr);
  rig.~Rig();
}

// F4 and F10: a job cut at its deadline after it handed the panel a change keeps the result
// the engine gives for it. An engine double that never finishes.
namespace {
class Stuck final : public esphome::visonic::ConfigEngine {
 public:
  bool start(uint32_t id, const JobRequest &, JobTable &) override {
    job = id;
    return true;
  }
  void cancel(uint32_t id) override { cancelled = id; }
  uint8_t progress(uint32_t) const override { return 50; }
  vcore::Result<vcore::PanelMap> panel_map() const override { return vcore::PanelMap::at(0); }
  bool known_value(uint16_t, uint64_t *) const override { return false; }
  bool cut_result(uint32_t id, char *out, size_t cap) override {
    if (id != job || !wrote)
      return false;
    std::snprintf(out, cap, "{\"zone\":6,\"complete\":false,\"restart_required\":true}");
    return true;
  }
  uint32_t job = 0;
  uint32_t cancelled = 0;
  bool wrote = true;
};
}  // namespace

VT_TEST(r2h_a_job_cut_at_its_deadline_keeps_what_it_tried) {
  for (int wrote = 0; wrote < 2; wrote++) {
    Stuck engine;
    engine.wrote = wrote == 1;
    vt::MemStore store;
    Listener listener;
    JobTable table;
    table.configure(&engine, &store, &listener, 9);
    const JobTable::Started st = table.submit(enrol6(), 1000);
    VT_CHECK(st.error == ErrorCode::kOk && table.find(st.id).state == JobState::kRunning);
    table.tick(1000 + JobTable::kLongDeadlineMs);
    const JobTable::View v = table.find(st.id);
    VT_CHECK(v.state == JobState::kError && v.error == ErrorCode::kTimeout && engine.cancelled == st.id);
    if (wrote == 1)
      VT_CHECK(std::strcmp(v.result, "{\"zone\":6,\"complete\":false,\"restart_required\":true}") == 0);
    else
      VT_CHECK(v.result[0] == '\0');
  }
}

// F10, third item: a set_setting whose write was acknowledged and whose read-back never
// came is not a silent `timeout`: its result says what was written.
VT_TEST(r2h_set_cut_after_its_write_says_what_was_written) {
  alignas(Rig) static uint8_t storage[sizeof(Rig)];
  Rig &rig = *new (storage) Rig(false);
  const JobTable::Started st = rig.table.submit(job(JobOp::kSetSetting, "EE_KP_BEEPS_VOL_LEVEL", "3"), rig.cfg.now);
  while (rig.cfg.panel.count(vt::Asked::kIndexWrite) == 0 && rig.table.find(st.id).state == JobState::kRunning)
    rig.pass();
  rig.cfg.panel.drop_b0_replies = 100000;
  const JobTable::View v = rig.run(st.id, 400000);
  std::printf("r2h F10: set cut after its write: state %d error %d result %s\n", (int) v.state, (int) v.error, v.result);
  VT_CHECK(v.state == JobState::kError);
  VT_CHECK(std::strstr(v.result, "\"new\":3") != nullptr && std::strstr(v.result, "\"verified\":false") != nullptr);
  rig.~Rig();
}

// F3 (X2): a loop of refresh_start panel for two hours. People's jobs have their own share
// of the login budget: the bucket never falls to where the cloud and the automatic refresh
// are locked out, and the panel is put into installer programming a bounded number of times.
VT_TEST(r2h_person_jobs_keep_to_their_share_of_the_login_budget) {
  alignas(Rig) static uint8_t storage[sizeof(Rig)];
  Rig &rig = *new (storage) Rig(false);
  const vcore::ms_t start = rig.cfg.now;
  uint8_t lowest = rig.cfg.line.tokens();
  int jobs = 0;
  vcore::ms_t below = 0;
  while (rig.cfg.now - start < 2 * 3600000ULL) {
    if (!rig.table.running()) {
      if (rig.table.submit(job(JobOp::kRefresh, "panel"), rig.cfg.now).error == ErrorCode::kOk)
        jobs++;
    }
    rig.pass();
    const uint8_t t = rig.cfg.line.tokens();
    if (t < lowest)
      lowest = t;
    if (t < vcore::kLoginReserveAuto + 1)
      below += 5;
  }
  std::printf("r2h F3: tokens lowest %u; jobs %d; panel sessions %u in 2 h; logins %zu; below %u tokens for %llu s\n", lowest,
              jobs, rig.cfg.panel.sessions, rig.cfg.sent_of(0x09), (unsigned) (vcore::kLoginReserveAuto + 1),
              (unsigned long long) (below / 1000));
  VT_CHECK(below == 0);
  VT_CHECK(lowest > vcore::kLoginReserveAuto + 1);
  VT_CHECK(rig.cfg.panel.sessions <= 2 * (vcore::kConfigUserLoginsPerHour + vcore::kConfigSessionReadsPerJob + 2));
  rig.~Rig();
}

// F6 (X3): four cheap jobs that fail at once do not lock the job table for ten minutes.
VT_TEST(r2h_four_failed_jobs_do_not_lock_the_table) {
  alignas(Rig) static uint8_t storage[sizeof(Rig)];
  Rig &rig = *new (storage) Rig(false);
  const char *keys[4] = {"NOPE_1", "NOPE_2", "NOPE_3", "NOPE_4"};
  for (const char *k : keys) {
    (void) rig.table.submit(job(JobOp::kGetSetting, k), rig.cfg.now);
    for (int i = 0; i < 10; i++)
      rig.pass();
  }
  const vcore::ms_t t0 = rig.cfg.now;
  vcore::ms_t refused_for = 0;
  for (;;) {
    const JobTable::Started s = rig.table.submit(job(JobOp::kGetSetting, "EE_KP_BEEPS_VOL_LEVEL"), rig.cfg.now);
    if (s.error != ErrorCode::kQueueFull)
      break;
    refused_for = rig.cfg.now - t0;
    rig.cfg.now += 1000;
  }
  std::printf("r2h F6: after 4 failed jobs a new one is refused queue_full for %llu s\n",
              (unsigned long long) (refused_for / 1000));
  VT_CHECK(refused_for == 0);
  VT_CHECK(JobTable::kKeepMs <= 60000);
  rig.~Rig();
}

// F7 (X1): the refresh result with every zone enrolled fits, and so does the largest enrol
// result. A result that does not fit is an error, never an empty object.
VT_TEST(r2h_the_largest_results_fit_the_job_table) {
  const vcore::Result<vcore::PanelMap> map = vcore::PanelMap::at(0);
  VT_CHECK(map.ok());
  vcore::CfgOutcome o{};
  o.op = vcore::CfgOp::kRefresh;
  o.scope = vcore::CfgScope::kZone;
  o.zone = 64;
  o.settings_read = 65535;
  o.zones_enrolled = ~uint64_t{0};
  o.zones_pre_enrolled = ~uint64_t{0};
  o.more = true;
  char out[JobTable::kResultBytes];
  VT_CHECK(esphome::visonic::cfg_result_json(o, map.value, out, sizeof(out)));
  std::printf("r2h F7: refresh with 64 zones: %zu bytes\n", std::strlen(out));
  VT_CHECK(std::strstr(out, "64]") != nullptr);
  vcore::CfgOutcome e{};
  e.op = vcore::CfgOp::kEnrol;
  e.zone = 64;
  std::snprintf(e.enrol_text, sizeof(e.enrol_text), "104-6329");
  e.step_failed = 0x1F;
  for (vcore::CfgCode &c : e.step_code)
    c = vcore::CfgCode::kVerifyFailed;
  VT_CHECK(esphome::visonic::cfg_result_json(e, map.value, out, sizeof(out)));
  std::printf("r2h F7: enrol with every step failed: %zu bytes\n", std::strlen(out));
  // Too small a buffer is said, not hidden behind "{}".
  char small[64];
  VT_CHECK(!esphome::visonic::cfg_result_json(o, map.value, small, sizeof(small)));
}
