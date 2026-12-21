// The master's restart wait (boot-recovery.md rows R8 and R20). The wait keeps upstream's
// silence on the wire, but the panel's status frames are still decoded and published: Home
// Assistant keeps a true alarm state for the 90 s. Config, enrol and download stay refused.
#include <cstdio>
#include <cstring>
#include <new>

#include "vc_cfg_engine.h"
#include "vc_command_desk.h"
#include "vc_config.h"
#include "vc_core.h"
#include "vc_master.h"
#include "vt.h"

#if !defined(VT_BAREMETAL) && !VCORE_OBSERVER

#include "vt_line_rig.h"
#include "vt_panel_sim.h"

namespace {
using vcore::ms_t;

struct WaitRig {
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
  WaitRig() {
    (void) vcore::mark_first_boot(store);
    cfg.have_download_code = cfg.have_user_code = true;
    cfg.download_code[0] = 0x56;
    cfg.download_code[1] = 0x78;
    cfg.user_code[0] = 0x12;
    cfg.user_code[1] = 0x34;
    (void) vcore::save(store, vcore::BaudRecord::of(38400));
  }
  ~WaitRig() {
    if (core != nullptr)
      core->~Core();
  }
  void boot() {
    clock.now = static_cast<ms_t>(sim.now());
    core = new (mem) vcore::Core(vcore::Ports{clock, random, store, log, sim, https, tcp});
    core->link().attach_master(cfg, clock.now);
  }
  template <typename F>
  bool run_until(F done, int64_t limit_ms) {
    const int64_t end = sim.now() + limit_ms;
    while (sim.now() < end) {
      if (done())
        return true;
      run_for(5);
    }
    return done();
  }
  void run_for(int64_t ms) {
    sim.run(*core, clock, sim.now() + ms);
    core->link().model.refresh(clock.now);
  }
  vcore::PanelMaster &master() { return core->link().master; }
  const vcore::PanelState &state() { return core->link().state; }
  const vcore::PanelView &view() { return core->link().model.view(); }
  bool waiting() { return master().step() == vcore::MasterStep::kRestartWait; }

  // PowerLink, armed away, then five checksum faults (R20) with the
  // panel still talking: the restart wait.
  bool armed_into_the_wait() {
    boot();
    if (!run_until([&] { return state().mode() == vcore::MasterMode::kPowerlink && master().startup_success(); }, 90000))
      return false;
    if (master().command(vcore::Command::kArmAway, vcore::Origin::kHaAction, 0, 0, clock.now) != vcore::MasterResult::kSuccess)
      return false;
    if (!run_until([&] { return sim.arms == 1; }, 3000))
      return false;
    run_for(5000);
    if (view().word != vcore::PanelWord::kArmedAway) {
      std::printf("restart wait rig: word %d after the arm\n", (int) view().word);
      return false;
    }
    static const uint8_t kBad[] = {0x0D, 0xA5, 0x00, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43, 0x55, 0x0A};
    for (int i = 0; i < 5 && !waiting(); i++) {
      sim.say(vcore::ByteView(kBad, sizeof(kBad)), sim.now() + 5);
      run_for(2000);
    }
    return waiting();
  }
};

WaitRig *wait_rig_new() {
  alignas(WaitRig) static unsigned char mem[sizeof(WaitRig)];
  static WaitRig *rig = nullptr;
  if (rig != nullptr)
    rig->~WaitRig();
  rig = new (mem) WaitRig();
  return rig;
}

}  // namespace

// A status change from the panel in the restart wait reaches the published state. Before
// 21 Dec 2026 the master dropped every frame for the 90 s and the view kept "armed away".
VT_TEST(restart_wait_a_status_change_reaches_the_published_state) {
  WaitRig &r = *wait_rig_new();
  VT_CHECK(r.armed_into_the_wait());
  r.run_for(10000);
  VT_CHECK(r.waiting());
  const uint32_t written = r.core->link().line.stats().written;
  r.sim.status = 0x00;  // disarmed at the keypad
  r.sim.status_flags = 0x01;
  r.sim.say_status(r.sim.now() + 5);
  r.run_for(1000);
  std::printf("restart wait: word %d after a keypad disarm, step %s\n", (int) r.view().word, vcore::master_step_name(r.master().step()));
  VT_CHECK(r.waiting());
  VT_CHECK(r.view().word == vcore::PanelWord::kDisarmed);
  VT_CHECK(r.view().ready_known && r.view().ready);
  // The wait's own mode stays: the frame was read as PowerLink, the master is still stopped.
  VT_CHECK(r.state().mode() == vcore::MasterMode::kStopped);
  VT_CHECK(r.view().mode == vcore::PanelMode::kProblem);
  // And back to armed, from a B0 24 this time.
  r.sim.status = 0x05;
  r.sim.status_flags = 0x00;
  r.sim.say_status(r.sim.now() + 5);
  r.run_for(1000);
  VT_CHECK(r.view().word == vcore::PanelWord::kArmedAway);
  // Nothing was written: the wait keeps upstream's silence (no ACK, no bypass request after
  // the disarm, no keep-alive answer).
  static const uint8_t kAlive[] = {0x0D, 0xAB, 0x03, 0x00, 0x1E, 0x00, 0x31, 0x2E, 0x31, 0x35, 0x00, 0x00, 0x43, 0x2B, 0x0A};
  r.sim.say(vcore::ByteView(kAlive, sizeof(kAlive)), r.sim.now() + 5);
  r.run_for(2000);
  std::printf("restart wait: written %u before, %u after\n", (unsigned) written, (unsigned) r.core->link().line.stats().written);
  VT_CHECK(r.core->link().line.stats().written == written);
  VT_CHECK(r.waiting());
}

// PowerLink's reading of the status flags holds in the wait: the alarm bit 0x80 of an armed
// panel does not set the siren (py_partition_state.py:472-481 acts on it outside PowerLink only).
VT_TEST(restart_wait_after_powerlink_keeps_powerlinks_reading_of_the_alarm_bit) {
  WaitRig &r = *wait_rig_new();
  VT_CHECK(r.armed_into_the_wait());
  r.sim.status = 0x05;
  r.sim.status_flags = 0x80;
  r.sim.say_status(r.sim.now() + 5);
  r.run_for(1000);
  VT_CHECK(r.waiting());
  VT_CHECK(r.view().word == vcore::PanelWord::kArmedAway);
  VT_CHECK(!r.view().siren);
}

// The panel link stays up while frames arrive: the time of the last valid frame moves in the
// wait, so the quiet-panel detector finds a recent frame when the wait ends, and through the
// restart that follows. Sampled every millisecond across the end of the wait; the detector is
// modelled as the surface runs it (frozen in the wait, else line up and a recent frame).
VT_TEST(restart_wait_frames_keep_the_link_through_the_wait_and_the_restart) {
  WaitRig &r = *wait_rig_new();
  VT_CHECK(r.armed_into_the_wait());
  bool on = true;
  int64_t worst = 0, off_in_wait = 0, stale_in_wait = 0, off_after = 0, unknown_after = 0, next_status = 0;
  bool back = false;
  const int64_t end = r.sim.now() + 200000;
  while (r.sim.now() < end && !back) {
    if (r.sim.now() >= next_status) {
      r.sim.say_status(r.sim.now() + 1);
      next_status = r.sim.now() + 5000;
    }
    r.run_for(1);
    const vcore::PanelView &v = r.view();
    const int64_t age = static_cast<int64_t>(r.clock.now - v.last_frame_ms);
    const bool recent = v.have_frame && age < 60000;
    if (!v.quiet_frozen)
      on = v.line_up && recent;
    if (r.waiting()) {
      worst = age > worst ? age : worst;
      off_in_wait += on ? 0 : 1;
      stale_in_wait += recent ? 0 : 1;
    } else {
      off_after += on ? 0 : 1;
      unknown_after += v.word == vcore::PanelWord::kArmedAway ? 0 : 1;
    }
    back = r.state().mode() == vcore::MasterMode::kPowerlink;
  }
  std::printf("restart wait: oldest frame in the wait %lld ms, link off in the wait %lld ms; from the restart to PowerLink: link off %lld ms, "
              "word not armed %lld ms\n",
              (long long) worst, (long long) off_in_wait, (long long) off_after, (long long) unknown_after);
  VT_CHECK(back);
  VT_CHECK(worst <= 5100);
  VT_CHECK(stale_in_wait == 0);
  VT_CHECK(off_in_wait == 0);
  // The restart itself forgets the state (pyvisonic's new protocol object) until the probe is
  // answered: the line reads down for that round trip, about 0.2 s here. Before 21 Dec 2026 the
  // link stayed off until the first frame the start decoded, a further 0.25 s on this rig, and
  // after a wait with no decoded frame, until one was.
  VT_CHECK(off_after < 300);
}

// Config is still refused in the wait, though the decoded state is fresh and disarmed: the
// S3 gate of the scheduler, the grant of a config session and the desk's bypass rule.
VT_TEST(restart_wait_refuses_config_with_a_fresh_disarmed_state) {
  WaitRig &r = *wait_rig_new();
  VT_CHECK(r.armed_into_the_wait());
  r.sim.status = 0x00;
  r.sim.status_flags = 0x01;
  r.sim.say_status(r.sim.now() + 5);
  r.run_for(500);
  VT_CHECK(r.waiting());
  VT_CHECK(r.view().word == vcore::PanelWord::kDisarmed);
  vcore::LineScheduler &line = r.core->link().line;
  const ms_t now = r.clock.now;
  // A session-less config read and write (G-K01).
  static uint8_t buf[vcore::kLineFrameMax];
  vcore::LineRequest rd = vt::line_request(vcore::LineKind::kGRd, buf, true);
  VT_CHECK(!line.submit(rd, now).ok());
  vcore::LineRequest wr = vt::line_request(vcore::LineKind::kGWr, buf, true);
  VT_CHECK(!line.submit(wr, now).ok());
  // The config engine's own gate (G-K01c): not connected.
  VT_CHECK(vcore::cfg_check_safe(r.state(), true, now) == vcore::CfgCode::kNotReady);
  VT_CHECK(vcore::cfg_check_safe(r.state(), false, now) == vcore::CfgCode::kNotReady);
  // A config session is refused in the wait, and no login is written.
  const int logins = r.sim.logins;
  const vcore::Result<uint16_t> session = line.request_session(vcore::LineOwner::kConfig, vcore::LoginSpender::kAuto, now);
  std::printf("restart wait: config session asked in the wait: status %d\n", (int) session.status);
  r.sim.say_status(r.sim.now() + 5);
  r.run_for(3000);
  VT_CHECK(r.waiting());
  VT_CHECK(!line.session_held());
  VT_CHECK(r.sim.logins == logins);
  // The desk: the view says not safe for a session, and a bypass is refused as before.
  VT_CHECK(!r.view().line_up);
  VT_CHECK(!r.view().disarmed_idle_fresh);
  vcore::CommandFlags flags;
  flags.ha_arm = flags.ha_disarm = flags.ha_bypass = true;
  vcore::CommandRequest req;
  req.origin = vcore::Origin::kHaAction;
  req.command = vcore::Command::kBypassOn;
  req.zone = 1;
  VT_CHECK(vcore::judge_command(req, flags, r.view()) != vcore::Outcome::kOk);
  // An arm still counts as a change from armed (G-N24): the state is not vouched for.
  VT_CHECK(vcore::counts_as_armed(r.view()));
  // No session ever opened for that ask while the wait lasted.
  bool held_in_wait = false;
  while (r.waiting()) {
    held_in_wait = held_in_wait || line.session_held();
    r.sim.say_status(r.sim.now() + 5);
    r.run_for(1000);
  }
  VT_CHECK(!held_in_wait);
  VT_CHECK(r.sim.logins == logins);
  // The positive control: the same requests and gates pass once the master runs again with
  // a fresh disarmed state. The refusals above were the wait's, not the requests'.
  VT_CHECK(r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink; }, 120000));
  r.run_for(20000);
  r.sim.say_status(r.sim.now() + 5);
  r.run_for(200);
  VT_CHECK(vcore::cfg_check_safe(r.state(), false, r.clock.now) == vcore::CfgCode::kOk);
  VT_CHECK(line.submit(vt::line_request(vcore::LineKind::kGRd, buf, true), r.clock.now).ok());
  VT_CHECK(r.view().line_up);
  VT_CHECK(r.view().disarmed_idle_fresh);
}

#endif
