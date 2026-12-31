// Phase 3b: the active PowerLink master (the Phase 3b report).
//
// The parity walk: the trace walker drives the whole master (a Core with its PanelLink) over
// every committed scenario, at the levels of parity.md, with the exemption data of the traces
// (oracle_only, nc, regions). Then the rules that have no oracle, each against a small
// scripted panel: S3 before every login, the login cap, the ladder, the warm restart, the
// enrol limit, the clock write behind its flag, park, and that no code reaches a log.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#include "vc_command_desk.h"
#include "vc_config.h"
#include "vc_core.h"
#include "vc_master.h"
#include "vt.h"

// An observer build has no transmit function: there is no master to test.
#if !defined(VT_BAREMETAL) && !VCORE_OBSERVER

#include <dirent.h>

#include "vt_master.h"
#include "vt_panel_sim.h"
#include "vt_trace.h"

namespace {

vt::TraceWalker g_walker3b;
vt::TraceSerial g_serial3b;
vt::TraceReport g_report3b;
alignas(vt::MasterSubject) unsigned char g_master_mem[sizeof(vt::MasterSubject)];
vt::MasterSubject *g_master = nullptr;

bool walk_master(const char *path, vt::MasterFault fault, const vt::TraceOptions &options) {
  g_serial3b.reset();
  if (g_master != nullptr)
    g_master->~MasterSubject();
  g_master = new (g_master_mem) vt::MasterSubject(g_serial3b);
  g_master->fault = fault;
  if (std::strstr(path, "mo_17_") != nullptr)
    g_master->download_code[0] = g_master->download_code[1] = 0x11;  // the wrong code MO-17 gives the master
  g_report3b = vt::TraceReport();
  return g_walker3b.walk(path, *g_master, g_serial3b, options, &g_report3b);
}

bool walk_master_code(const char *path, uint8_t code) {
  g_serial3b.reset();
  if (g_master != nullptr)
    g_master->~MasterSubject();
  g_master = new (g_master_mem) vt::MasterSubject(g_serial3b);
  g_master->download_code[0] = g_master->download_code[1] = code;
  g_report3b = vt::TraceReport();
  vt::TraceOptions options;
  return g_walker3b.walk(path, *g_master, g_serial3b, options, &g_report3b);
}

int scenario_files(char (*names)[96], int cap) {
  int count = 0;
  DIR *dir = opendir("tests/scenarios");
  if (dir == nullptr)
    return 0;
  while (const dirent *entry = readdir(dir)) {
    const size_t len = std::strlen(entry->d_name);
    if (len < 10 || len >= 96 || std::strncmp(entry->d_name, "mo_", 3) != 0 || std::strcmp(entry->d_name + len - 6, ".jsonl") != 0 ||
        count >= cap)
      continue;
    std::snprintf(names[count++], 96, "tests/scenarios/%s", entry->d_name);
  }
  closedir(dir);
  for (int i = 1; i < count; i++)
    for (int j = i; j > 0 && std::strcmp(names[j - 1], names[j]) > 0; j--) {
      char t[96];
      std::memcpy(t, names[j], 96);
      std::memcpy(names[j], names[j - 1], 96);
      std::memcpy(names[j - 1], t, 96);
    }
  return count;
}

}  // namespace

// The traces the master does not pass today, each with the reason, which
// the Phase 3b report section 3 explains. The gate is that every other trace
// passes in full, that each of these still fails (so the list cannot hide a fix), and
// that the count printed below is the count in the report.
struct KnownGap {
  const char *trace;
  vt::Divergence kind;  // the divergence it must still show, so another cannot hide here
  const char *reason;
  // Integration (test review F2): the whole first divergence, pinned: kind, time, trace line,
  // frame and value. A gap whose first difference moves fails until it is pinned again.
  const char *pin;
};
// fixm (review 2, trace gaps): fourteen of the seventeen are closed, by a fix of the master
// or the walker, or by a region of the trace's exemption data (tools/oracle/scenarios.py,
// `no_oracle`) that names its design rule. These three stay: an exemption that closed them
// would weaken a judge of the walker itself (test_trace.cpp: the frame floor of
// trace_replay_passes_on_every_committed_scenario, or the state-lapse wrong master).
constexpr KnownGap kKnownGaps[] = {
    {"mo_14_", vt::Divergence::kState,
     "harness and B7: the replay runs with no boot state reads (D-3b-1), so after upstream's refused logins inside the gap the "
     "firmware still reads the panel as installer programming and defers its login (S3, boot-recovery.md B7), while upstream "
     "logs in; the state DOWNLOAD of upstream's refused logins is compared. Exempting the rest of the start drops the walker's "
     "frame floor",
     "MO-14: STATE at 10.045000 s (line 46): expected master mode=DOWNLOAD, got mode=STARTING"},
    {"mo_28_", vt::Divergence::kState,
     "control trace: with no download code the firmware runs in Standard mode by configuration and shows the state it read "
     "(parity.md D4); upstream walks codes and never decodes. Exempting the trace lets the walker's state-lapse wrong master "
     "pass it",
     "MO-28: STATE at 5.035000 s (line 15): expected master ha_state=unknown, got ha_state=disarmed"},
    {"mo_49_", vt::Divergence::kState, "as MO-14, after the kill (the firmware's stop now sends nothing, as upstream's kill)",
     "MO-49: STATE at 26.745000 s (line 176): expected master mode=DOWNLOAD, got mode=STARTING"},
};

const KnownGap *known_gap(const char *path) {
  for (const KnownGap &g : kKnownGaps)
    if (g.trace != nullptr && std::strstr(path, g.trace) != nullptr)
      return &g;
  return nullptr;
}

VT_TEST(phase3b_master_walks_every_scenario) {
  static char names[64][96];
  const int files = scenario_files(names, 64);
  const char *only = std::getenv("VT_TRACE");
  int passed = 0, walked = 0, gaps = 0;
  for (int i = 0; i < files; i++) {
    if (only != nullptr && std::strstr(names[i], only) == nullptr)
      continue;
    walked++;
    vt::TraceOptions options;
    const bool ok = walk_master(names[i], vt::MasterFault::kNone, options) && g_report3b.parity;
    const KnownGap *gap = known_gap(names[i]);
    if (ok)
      passed++;
    if (gap != nullptr) {
      gaps++;
      std::printf("     known gap %s: %s | %s\n", names[i] + 16, gap->reason, g_report3b.text);
      VT_CHECK(!ok);  // a gap that closed must leave the list
      VT_CHECK(g_report3b.kind == gap->kind);
      if (std::strcmp(g_report3b.text, gap->pin) != 0)
        std::printf("FAIL known gap %s moved: pinned \"%s\"\n", names[i] + 16, gap->pin);
      VT_CHECK(std::strcmp(g_report3b.text, gap->pin) == 0);
    } else if (!ok) {
      std::printf("FAIL master %s: %s\n", names[i], g_report3b.text);
      VT_CHECK(ok);
    }
  }
  std::printf("phase 3b parity: %d of %d traces in full, %d known gaps\n", passed, walked, gaps);
  VT_CHECK(walked > 0);
  if (only == nullptr)
    VT_CHECK(walked == 50 && passed + gaps == 50);
}

// The judge still bites with the master behind it: three wrong masters, each failing with
// the right diagnosis, and the gate check passing for the real one (parity.md section 10).
VT_TEST(phase3b_wrong_masters_fail_and_the_gates_hold) {
  vt::TraceOptions options;
  const char *arm = "tests/scenarios/mo_04_arm_away_exit_delay_disarm.jsonl";
  // A master with another download code in its build: the login differs.
  VT_CHECK(!walk_master_code(arm, 0x11) && g_report3b.kind == vt::Divergence::kContent);
  // A master that shows the boot's read at once: the decoded state differs from pyvisonic's.
  VT_CHECK(!walk_master("tests/scenarios/mo_12_master_restart_while_armed.jsonl", vt::MasterFault::kEarlyState, options) &&
           g_report3b.kind == vt::Divergence::kState);
  // Each gated command of the trace played with its gate off: the real master answers
  // gate_off and sends nothing of it; a master with no gate is caught.
  for (int k = 1; k <= 2; k++) {
    options.gate_off_command = k;
    VT_CHECK(walk_master(arm, vt::MasterFault::kNone, options) && g_report3b.gate_checked);
    VT_CHECK(!walk_master(arm, vt::MasterFault::kNoGate, options) && g_report3b.kind == vt::Divergence::kGate);
  }
}

// ---------------------------------------------------------------------------- the rules with no oracle

namespace {

using vcore::ms_t;

// The firmware as the adapter builds it, against the scripted panel, on virtual time. A
// boot is a new Core over the same store; a kill is the Core gone with no park and the
// store's unsynced writes lost.
struct SimRig {
  vt::VirtualClock clock;
  vt::SeqRandom random;
  vt::MemStore store;
  vt::RecordingLog log;
  vt::ScriptedHttps https{clock};
  vt::ScriptedTcp tcp{clock};
  vt::PanelSim sim;
  alignas(vcore::Core) unsigned char mem[sizeof(vcore::Core)];
  vcore::Core *core = nullptr;
  vcore::MasterConfig cfg;

  SimRig() {
    (void) vcore::mark_first_boot(store);
    cfg.have_download_code = cfg.have_user_code = true;
    cfg.download_code[0] = 0x56;
    cfg.download_code[1] = 0x78;
    cfg.user_code[0] = 0x12;
    cfg.user_code[1] = 0x34;
    (void) vcore::save(store, vcore::BaudRecord::of(38400));
  }
  ~SimRig() {
    if (core != nullptr)
      core->~Core();
  }
  void boot() {
    if (core != nullptr)
      core->~Core();
    clock.now = static_cast<ms_t>(sim.now());
    core = new (mem) vcore::Core(vcore::Ports{clock, random, store, log, sim, https, tcp});
    core->link().attach_master(cfg, clock.now);
  }
  void kill() {
    core->~Core();
    core = nullptr;
    store.crash();
  }
  void run_for(int64_t ms) { sim.run(*core, clock, sim.now() + ms); }
  // Run until `done` or the limit; true when it came.
  template <typename F>
  bool run_until(F done, int64_t limit_ms) {
    const int64_t end = sim.now() + limit_ms;
    while (sim.now() < end) {
      if (done())
        return true;
      sim.run(*core, clock, sim.now() + 5);
    }
    return done();
  }
  vcore::PanelMaster &master() { return core->link().master; }
  const vcore::PanelState &state() { return core->link().state; }
};

SimRig *fresh_rig() {
  alignas(SimRig) static unsigned char mem[sizeof(SimRig)];
  static SimRig *rig = nullptr;
  if (rig != nullptr)
    rig->~SimRig();
  rig = new (mem) SimRig();
  return rig;
}

bool mode_is(SimRig &r, vcore::MasterMode m) { return r.state().mode() == m; }

}  // namespace

// BR-01 in the firmware's own settings: the boot reads the state (B4, B6 polls answered),
// waits the gap after its EXIT, logs in twice in one stay, downloads, enrols, PowerLink.
VT_TEST(phase3b_br01_clean_boot_reaches_powerlink_with_the_firmware_settings) {
  SimRig &r = *fresh_rig();
  r.boot();
  VT_CHECK(r.run_until([&] { return mode_is(r, vcore::MasterMode::kPowerlink) && r.master().startup_success(); }, 60000));
  VT_CHECK(r.sim.logins == 2 && r.sim.logins_in_gap == 0 && r.sim.logins_while_armed == 0 && r.sim.logins_other_code == 0);
  VT_CHECK(r.sim.exits >= 2 && !r.sim.session && r.sim.enrols == 1);
  VT_CHECK(r.master().download_done() && !r.master().code_mismatch());
  VT_CHECK(r.state().zone_count() > 0);
  // The first login came no sooner than 10 s after the boot EXIT (R-29).
  VT_CHECK(r.sim.session_opened_ms >= 10000);
}

// F1, F2, F4, F5: the panel's own type from its 3C decides the AB checksum, ENROL and the
// zone count (pyvisonic pmPanelConfig). A PowerMaster-30 keeps the alternate checksum.
VT_TEST(phase3b_type8_ab_frames_carry_the_alternate_checksum) {
  SimRig &r = *fresh_rig();
  r.boot();
  VT_CHECK(r.run_until([&] { return mode_is(r, vcore::MasterMode::kPowerlink); }, 60000));
  VT_CHECK(r.master().panel_type() == 8 && !r.master().panel_type_refused());
  VT_CHECK(r.sim.ab_alt > 0 && r.sim.ab_plain == 0 && r.sim.enrols == 1);
}

// A PowerMaster-360R (type 16): the ordinary checksum on every AB frame (INIT, keep-alive,
// restore), no ENROL of the master's own, ever, and Standard Plus.
VT_TEST(phase3b_type16_plain_checksum_and_no_enrol) {
  SimRig &r = *fresh_rig();
  r.sim.panel_type = 16;  // the build still says PowerMaster-30: the 3C decides
  r.boot();
  r.run_for(30 * 60000);
  VT_CHECK(r.master().panel_type() == 16 && !r.master().panel_type_refused());
  VT_CHECK(r.master().download_done());
  VT_CHECK(r.sim.enrols == 0 && r.master().enrol_attempts() == 0);
  VT_CHECK(mode_is(r, vcore::MasterMode::kStandardPlus));
  // Standard Plus polls, so it has no idle keep-alive to send; the panel's own keep-alive
  // makes the master answer with I'm alive and RESTORE, both with the ordinary checksum.
  r.sim.say_keepalive(r.sim.now() + 10);
  r.run_for(3000);
  VT_CHECK(r.sim.ab_plain >= 2 && r.sim.ab_alt == 0);
}

// A PowerMax (type 3, out of scope): refused on its 3C. No block read, no ENROL, no AB frame,
// no second login, read-only Standard mode with its reason, and no new start hours later.
VT_TEST(phase3b_powermax_type_is_refused_before_any_download) {
  SimRig &r = *fresh_rig();
  r.sim.panel_type = 3;
  r.boot();
  r.run_for(5 * 60000);
  VT_CHECK(r.master().panel_type_refused() && r.master().panel_type() == 3);
  VT_CHECK(r.sim.logins == 1 && r.sim.blocks_asked == 0 && r.sim.enrols == 0);
  VT_CHECK(r.sim.ab_alt == 0 && r.sim.ab_plain == 0);
  VT_CHECK(r.master().limited_reason() == vcore::LimitedReason::kUnsupportedPanel);
  VT_CHECK(mode_is(r, vcore::MasterMode::kStandard) && !r.sim.session);
  VT_CHECK(r.master().command(vcore::Command::kArmAway, vcore::Origin::kHaAction, 0, 0, r.clock.now) != vcore::MasterResult::kSuccess);
  VT_CHECK(r.master().command(vcore::Command::kDisarm, vcore::Origin::kHaAction, 0, 0, r.clock.now) != vcore::MasterResult::kSuccess);
  r.run_for(26LL * 3600 * 1000);
  VT_CHECK(r.sim.arms == 0 && r.sim.disarms == 0);
  VT_CHECK(r.sim.logins == 1 && r.sim.blocks_asked == 0 && r.sim.enrols == 0);
}

// A PowerMaster-10 (type 7): 30 zones, the alternate checksum. The MO-03 image enrols nothing
// past zone 30, so this does not prove the cap on its own (it passes without it); it pins the
// type 7 walk to PowerLink and that no zone past 30 appears.
VT_TEST(phase3b_type7_has_thirty_zones) {
  SimRig &r = *fresh_rig();
  r.sim.panel_type = 7;  // the build says PowerMaster-30: the 3C decides
  r.boot();
  VT_CHECK(r.run_until([&] { return mode_is(r, vcore::MasterMode::kPowerlink); }, 60000));
  for (uint8_t z = 31; z <= vcore::kPanelZones; z++)
    VT_CHECK(r.state().zone(z) == nullptr);
  VT_CHECK(r.sim.ab_alt > 0 && r.sim.ab_plain == 0);
}

// BR-06: armed at boot. Zero logins, limited mode with its reason, the state published, a
// disarm with the build's code works with no login, and the start-up download follows.
VT_TEST(phase3b_br06_armed_at_boot_no_login_and_a_disarm_works) {
  SimRig &r = *fresh_rig();
  r.sim.status = 0x05;
  r.boot();
  r.run_for(60000);
  VT_CHECK(r.sim.logins == 0);
  VT_CHECK(r.master().limited_decided() && r.master().limited_reason() == vcore::LimitedReason::kNotDisarmed);
  VT_CHECK(mode_is(r, vcore::MasterMode::kStandard) && r.state().status() == vcore::PartitionStatus::kArmedAway);
  // Bypass waits for the download (G-H03); a disarm goes with the build's user code.
  VT_CHECK(r.master().command(vcore::Command::kBypassOn, vcore::Origin::kHaAction, 1, 0, r.clock.now) != vcore::MasterResult::kSuccess);
  VT_CHECK(r.master().command(vcore::Command::kDisarm, vcore::Origin::kHaAction, 0, 0, r.clock.now) == vcore::MasterResult::kSuccess);
  VT_CHECK(r.run_until([&] { return r.sim.disarms == 1; }, 2000));
  VT_CHECK(r.sim.logins == 0);
  // Disarmed now: the start runs (B5 to B10) and ends in PowerLink.
  VT_CHECK(r.run_until([&] { return mode_is(r, vcore::MasterMode::kPowerlink); }, 90000));
  VT_CHECK(r.sim.logins == 2 && r.sim.logins_while_armed == 0 && r.sim.logins_in_gap == 0);
}

// G-H03 end to end: the desk, the master, the line and a panel whose last state is old. The
// panel is asked, answers, and only then hears the bypass.
VT_TEST(phase3b_a_bypass_on_an_old_state_goes_after_a_fresh_one) {
  SimRig &r = *fresh_rig();
  r.boot();
  VT_CHECK(r.run_until([&] { return mode_is(r, vcore::MasterMode::kPowerlink) && r.master().startup_success(); }, 60000));
  vcore::DecodedPanelModel &model = r.core->link().model;
  vcore::CommandFlags flags;
  flags.ha_bypass = true;
  vcore::CommandDesk desk(model, flags);
  uint8_t zone = 1;
  while (zone < vcore::kPanelZones && r.state().zone(zone) == nullptr)
    zone++;
  const auto turn = [&] {
    model.refresh(r.clock.now);
    desk.tick(r.clock.now);
  };
  VT_CHECK(r.run_until([&] { turn(); return model.view().disarmed_idle_stale; }, 120000));
  vcore::Outcome refused = vcore::Outcome::kOk;
  const vcore::ms_t asked = r.clock.now;
  VT_CHECK(desk.submit(vcore::CommandRequest{vcore::Origin::kHaAction, vcore::Command::kBypassOn, zone, 0}, vcore::CommandDone{},
                       &refused) != 0);
  VT_CHECK(r.sim.bypasses == 0);
  VT_CHECK(r.run_until([&] { turn(); return r.sim.bypasses == 1 && desk.pending() == 0; }, 5000));
  VT_CHECK(r.state().state_at() >= asked);
  // Armed at the keypad, and the master has not heard: the fresh state refuses it.
  VT_CHECK(r.run_until([&] { turn(); return model.view().disarmed_idle_stale; }, 120000));
  r.sim.status = 0x05;
  VT_CHECK(desk.submit(vcore::CommandRequest{vcore::Origin::kHaAction, vcore::Command::kBypassOff, zone, 0}, vcore::CommandDone{},
                       &refused) != 0);
  VT_CHECK(r.run_until([&] { turn(); return desk.pending() == 0; }, 10000));
  VT_CHECK(r.sim.bypasses == 1 && model.view().word == vcore::PanelWord::kArmedAway);
}

// The same with a cloud command: the master refuses it, the cloud role sends its own (S7).
VT_TEST(phase3b_s7_a_cloud_origin_never_rides_on_the_masters_frame) {
  SimRig &r = *fresh_rig();
  r.boot();
  VT_CHECK(r.run_until([&] { return mode_is(r, vcore::MasterMode::kPowerlink); }, 60000));
  VT_CHECK(r.master().command(vcore::Command::kArmAway, vcore::Origin::kCloud, 0, 0, r.clock.now) != vcore::MasterResult::kSuccess);
  r.run_for(2000);
  VT_CHECK(r.sim.arms == 0);
  VT_CHECK(r.master().command(vcore::Command::kArmAway, vcore::Origin::kHaAction, 0, 0, r.clock.now) == vcore::MasterResult::kSuccess);
  VT_CHECK(r.run_until([&] { return r.sim.arms == 1; }, 2000));
}

// BR-09 and G-N07: every login denied. Exactly kStartLoginFailLimit logins, all with the
// build's one code, never another; Standard with the fault and Code mismatch on; no login
// for the next 23 h.
VT_TEST(phase3b_br09_denied_logins_stop_at_the_limit_and_never_guess) {
  SimRig &r = *fresh_rig();
  r.sim.deny_logins = true;
  r.boot();
  r.run_for(5 * 60000);
  VT_CHECK(r.sim.logins == static_cast<int>(vcore::kStartLoginFailLimit));
  VT_CHECK(r.sim.logins_other_code == 0 && r.sim.logins_in_gap == 0);
  VT_CHECK(r.master().limited_reason() == vcore::LimitedReason::kDenied && r.master().code_mismatch());
  VT_CHECK(r.master().code_doubt() == vcore::CodeDoubt::kDownloadCode);
  VT_CHECK(mode_is(r, vcore::MasterMode::kStandard));
  r.run_for(23LL * 3600 * 1000);
  VT_CHECK(r.sim.logins == static_cast<int>(vcore::kStartLoginFailLimit));
}

// BR-29: every download stalls. kStartLoginMax logins, then Standard with download_failed;
// none for the next hour; then one start; arm and disarm work throughout.
VT_TEST(phase3b_br29_a_failing_download_ends_at_the_login_cap_and_waits_an_hour) {
  SimRig &r = *fresh_rig();
  r.sim.answer_blocks = false;
  r.boot();
  r.run_for(5 * 60000);
  VT_CHECK(r.sim.logins == static_cast<int>(vcore::kStartLoginMax));
  VT_CHECK(r.sim.logins_in_gap == 0);
  VT_CHECK(r.master().limited_reason() == vcore::LimitedReason::kDownloadFailed);
  VT_CHECK(r.master().command(vcore::Command::kArmAway, vcore::Origin::kHaAction, 0, 0, r.clock.now) == vcore::MasterResult::kSuccess);
  VT_CHECK(r.run_until([&] { return r.sim.arms == 1; }, 3000));
  VT_CHECK(r.master().command(vcore::Command::kDisarm, vcore::Origin::kHaAction, 0, 0, r.clock.now) == vcore::MasterResult::kSuccess);
  VT_CHECK(r.run_until([&] { return r.sim.disarms == 1; }, 3000));
  r.run_for(50 * 60000);
  VT_CHECK(r.sim.logins == static_cast<int>(vcore::kStartLoginMax));  // nothing inside the hour
  r.run_for(15 * 60000);
  VT_CHECK(r.sim.logins > static_cast<int>(vcore::kStartLoginMax) && r.sim.logins <= 2 * static_cast<int>(vcore::kStartLoginMax));
  VT_CHECK(r.core->link().line.tokens() >= 30 - 2 * vcore::kStartLoginMax - 1);
}

// BR-10: the panel never sends its keep-alive after ENROL. kEnrolMaxAttempts cycles, then
// Standard Plus and STARTUP_SUCCESS; a late keep-alive makes it PowerLink.
VT_TEST(phase3b_br10_the_enrol_limit_is_real) {
  SimRig &r = *fresh_rig();
  r.sim.keepalive_after_enrol = false;
  r.boot();
  VT_CHECK(r.run_until([&] { return r.master().enrol_attempts() >= vcore::kEnrolMaxAttempts && mode_is(r, vcore::MasterMode::kStandardPlus) &&
                                    r.master().startup_success(); },
                       20 * 60000));
  VT_CHECK(r.master().enrol_attempts() <= vcore::kEnrolMaxAttempts + 1);
  r.sim.say_keepalive(r.sim.now() + 10);
  VT_CHECK(r.run_until([&] { return mode_is(r, vcore::MasterMode::kPowerlink); }, 3000));
}

// The clock write: off by default whatever the panel's clock says; on, it needs a trusted
// wall clock, is written after three readings out by more than 3 s, and is a download-class
// write (its own login, after S3 and the gap).
VT_TEST(phase3b_time_sync_is_off_by_default_and_needs_a_trusted_clock) {
  for (int variant = 0; variant < 3; variant++) {
    SimRig &r = *fresh_rig();
    r.sim.clock_s = 1773480413 - 3600;  // the panel is an hour slow
    r.clock.wall_time.valid = variant != 2;
    r.clock.wall_time.unix_s = 1773480413;
    r.cfg.time_sync = variant != 0;
    r.boot();
    VT_CHECK(r.run_until([&] { return mode_is(r, vcore::MasterMode::kPowerlink); }, 60000));
    r.run_for(10 * 60000);
    if (variant == 1) {
      VT_CHECK(r.sim.time_writes == 1);
      VT_CHECK(r.sim.logins == 3 && r.sim.logins_in_gap == 0 && r.sim.logins_while_armed == 0);
    } else {
      VT_CHECK(r.sim.time_writes == 0 && r.sim.logins == 2);
    }
  }
}

// Park (boot-recovery.md section 7) in the middle of the start-up download: the EXIT is
// written, nothing new starts, the arena is zero, no session is left open.
VT_TEST(phase3b_park_inside_the_download_leaves_no_session) {
  SimRig &r = *fresh_rig();
  r.boot();
  VT_CHECK(r.run_until([&] { return r.sim.session && r.sim.logins == 2; }, 60000));
  r.run_for(300);
  r.core->link().arena.slot[0][0] = 0x5A;
  r.core->park(r.clock.now);
  const int heard = r.sim.frames_heard;
  r.run_for(3000);
  VT_CHECK(!r.sim.session && r.master().parked());
  VT_CHECK(r.sim.frames_heard - heard <= 4);  // the EXIT and acknowledgements, nothing more
  r.run_for(60000);
  VT_CHECK(r.sim.logins == 2 && r.sim.frames_heard - heard <= 4);
  VT_CHECK(r.core->link().arena.slot[0][0] == 0);
  VT_CHECK(r.master().command(vcore::Command::kArmAway, vcore::Origin::kHaAction, 0, 0, r.clock.now) == vcore::MasterResult::kParked);
}

// The kill tests the plan names for Phase 3 (boot-recovery.md BR-15, BR-16, BR-13, and
// BR-11 for a session), in process: the firmware is gone with no park and its unsynced store
// writes lost, then boots again over the same store. Every time the panel ends with no open
// session, the next login keeps the gap from the boot EXIT, and nothing is replayed.
VT_TEST(phase3b_kill_at_login_mid_command_and_mid_enrol) {
  // At the login: the 24 written, the 3C not yet read.
  {
    SimRig &r = *fresh_rig();
    r.boot();
    VT_CHECK(r.run_until([&] { return r.sim.logins == 1; }, 60000));
    r.kill();
    VT_CHECK(r.sim.session);  // the panel is left in a session
    r.boot();
    VT_CHECK(r.run_until([&] { return mode_is(r, vcore::MasterMode::kPowerlink); }, 60000));
    VT_CHECK(!r.sim.session && r.sim.logins == 3 && r.sim.logins_in_gap == 0);
    VT_CHECK(r.core->link().line.tokens() < 30);  // the budget shows the logins of both boots
  }
  // Mid enrol: ENROL written, the panel's keep-alive not yet seen.
  {
    SimRig &r = *fresh_rig();
    r.boot();
    VT_CHECK(r.run_until([&] { return r.sim.enrols == 1; }, 60000));
    r.kill();
    r.boot();
    VT_CHECK(r.run_until([&] { return mode_is(r, vcore::MasterMode::kPowerlink); }, 60000));
    VT_CHECK(!r.sim.session && r.sim.logins_in_gap == 0 && r.sim.logins == 4);
  }
  // Mid command (BR-16): an arm written, its result not read. No arm after the restart.
  {
    SimRig &r = *fresh_rig();
    r.boot();
    VT_CHECK(r.run_until([&] { return mode_is(r, vcore::MasterMode::kPowerlink) && r.master().startup_success(); }, 60000));
    VT_CHECK(r.master().command(vcore::Command::kArmAway, vcore::Origin::kHaAction, 0, 0, r.clock.now) == vcore::MasterResult::kSuccess);
    VT_CHECK(r.run_until([&] { return r.sim.arms == 1; }, 2000));
    r.kill();
    r.boot();
    r.run_for(60000);
    VT_CHECK(r.sim.arms == 1 && r.sim.logins == 2 && !r.sim.session);  // armed now: no login (S3), no arm replayed
    VT_CHECK(r.state().status() == vcore::PartitionStatus::kArmedAway);
  }
}

// S6: neither code reaches the store, and the master writes nothing to the log.
VT_TEST(phase3b_s6_no_code_in_the_store_or_the_log) {
  SimRig &r = *fresh_rig();
  r.boot();
  VT_CHECK(r.run_until([&] { return mode_is(r, vcore::MasterMode::kPowerlink); }, 60000));
  VT_CHECK(r.log.lines[0] + r.log.lines[1] + r.log.lines[2] + r.log.lines[3] == 0);
  for (uint32_t key = 0; key < 64; key++) {
    uint8_t buf[vcore::Store::kMaxBytes];
    for (size_t len = 1; len <= 32; len++) {
      if (r.store.read(key, buf, len) != vcore::Status::kOk)
        continue;
      for (size_t i = 0; i + 1 < len; i++) {
        VT_CHECK(!(buf[i] == 0x56 && buf[i + 1] == 0x78));
        VT_CHECK(!(buf[i] == 0x12 && buf[i + 1] == 0x34));
      }
    }
  }
}


// The login budget (line-scheduler.md 8, BR-18's rule): every login frame takes a token,
// and a start begins only with kLoginReserveUser tokens. With one token: no login, `no_token`.
VT_TEST(phase3b_every_login_takes_a_token_and_a_start_needs_two) {
  {
    SimRig &r = *fresh_rig();
    r.boot();
    VT_CHECK(r.run_until([&] { return mode_is(r, vcore::MasterMode::kPowerlink); }, 60000));
    VT_CHECK(r.sim.logins == 2 && r.core->link().line.tokens() == vcore::kLoginBudgetCap - 2);
  }
  {
    SimRig &r = *fresh_rig();
    VT_CHECK(vcore::save_login_budget(r.store, vcore::LoginBudgetRecord{1}) == vcore::Status::kOk);
    r.boot();
    r.run_for(60000);
    VT_CHECK(r.sim.logins == 0 && r.master().limited_reason() == vcore::LimitedReason::kNoToken);
  }
}

// The way Home Assistant commands: the desk (gate, S7) to the model to the master, and the
// result comes back once, later: ok when the panel acknowledges, denied when it says 08.
VT_TEST(phase3b_a_command_through_the_desk_completes_once) {
  struct Done {
    int calls = 0;
    vcore::Outcome last = vcore::Outcome::kInternal;
    static void fn(void *ctx, vcore::Ticket, vcore::Outcome outcome) {
      auto *d = static_cast<Done *>(ctx);
      d->calls++;
      d->last = outcome;
    }
  };
  SimRig &r = *fresh_rig();
  r.boot();
  VT_CHECK(r.run_until([&] { return mode_is(r, vcore::MasterMode::kPowerlink) && r.master().startup_success(); }, 60000));
  vcore::CommandFlags flags;
  flags.ha_arm = flags.ha_disarm = true;
  vcore::PanelLink &link = r.core->link();
  link.model.refresh(r.clock.now);
  vcore::CommandDesk desk(link.model, flags);
  Done done;
  vcore::CommandRequest req;
  req.origin = vcore::Origin::kHaEntity;
  req.command = vcore::Command::kArmAway;
  vcore::Outcome refused = vcore::Outcome::kOk;
  const vcore::Ticket t = desk.submit(req, vcore::CommandDone{&Done::fn, &done}, &refused);
  VT_CHECK(t != 0 && done.calls == 0);  // never inside the call
  VT_CHECK(r.run_until([&] { return done.calls == 1; }, 3000));
  VT_CHECK(done.last == vcore::Outcome::kOk && r.sim.arms == 1);
  // The bypass flag is off: refused at the desk, nothing written.
  req.command = vcore::Command::kBypassOn;
  req.zone = 1;
  VT_CHECK(desk.submit(req, vcore::CommandDone{&Done::fn, &done}, &refused) == 0 && refused == vcore::Outcome::kGateOff);
}

#endif  // !VT_BAREMETAL && !VCORE_OBSERVER
