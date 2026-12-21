// robust: failure modes that real hardware meets and the table did not name (docs/design/
// robustness.md section 3). The rows are in tests/failure_modes/table.json:
//
//   reset_mid_arm       the ESP32 resets with an arm on its way to the panel
//   panel_power_cycle   the panel loses power for minutes, then comes back
//
// Each runs the integrated Core against the scripted panel (vt_panel_sim.h), as the fm_ tests
// of test_fixt.cpp do. The rows about the network (Wi-Fi drop, DNS, a cloud that moved, no free
// socket) are about the TCP adapter and live in tests/native/lwip.
#include <cstdio>
#include <new>

#include "vc_core.h"
#include "vc_master.h"
#include "vc_records.h"
#include "vt.h"
#include "vt_panel_sim.h"
#include "vt_stubs.h"

#if !defined(VT_BAREMETAL) && !VCORE_OBSERVER

namespace {

using vcore::ms_t;

// The panel is the Core's serial port. A reset is the Core gone with no park and the store's
// unsynced writes lost, then a new Core on the same store.
struct RobustRig {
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

  RobustRig() {
    (void) vcore::mark_first_boot(store);
    cfg.have_download_code = cfg.have_user_code = true;
    cfg.download_code[0] = 0x56;
    cfg.download_code[1] = 0x78;
    cfg.user_code[0] = 0x12;
    cfg.user_code[1] = 0x34;
    (void) vcore::save(store, vcore::BaudRecord::of(38400));
  }
  ~RobustRig() {
    if (core != nullptr)
      core->~Core();
  }
  void boot() {
    clock.now = static_cast<ms_t>(sim.now());
    core = new (mem) vcore::Core(vcore::Ports{clock, random, store, log, sim, https, tcp});
    core->link().attach_master(cfg, clock.now);
  }
  void reset_and_boot() {
    core->~Core();
    core = nullptr;
    store.crash();
    boot();
  }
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
  void run_for(int64_t ms) { sim.run(*core, clock, sim.now() + ms); }
  vcore::PanelMaster &master() { return core->link().master; }
  const vcore::PanelState &state() { return core->link().state; }
  bool settled() { return state().mode() == vcore::MasterMode::kPowerlink && master().download_done(); }
};

RobustRig *fresh_rig() {
  alignas(RobustRig) static unsigned char mem[sizeof(RobustRig)];
  static RobustRig *rig = nullptr;
  if (rig != nullptr)
    rig->~RobustRig();
  rig = new (mem) RobustRig();
  return rig;
}

}  // namespace

// reset_mid_arm: the ESP32 resets right after the arm went out, before the panel's status
// came back. The command lived in RAM: the new boot must not send it again, and must show the
// panel's own state (armed), read from the panel, not a guess from before the reset.
VT_TEST(fm_reset_mid_arm_the_arm_is_not_sent_twice_and_the_panels_state_is_shown) {
  RobustRig &r = *fresh_rig();
  r.boot();
  VT_CHECK(r.run_until([&] { return r.settled(); }, 180000));
  VT_CHECK(r.state().status() == vcore::PartitionStatus::kDisarmed);
  VT_CHECK(r.master().command(vcore::Command::kArmAway, vcore::Origin::kHaAction, 0, 0, r.clock.now) ==
           vcore::MasterResult::kSuccess);
  VT_CHECK(r.run_until([&] { return r.sim.arms == 1; }, 10000));
  r.reset_and_boot();  // the panel has the arm; the Core never heard the answer
  VT_CHECK(r.run_until([&] { return r.state().mode() != vcore::MasterMode::kStarting && r.state().up(); }, 180000));
  r.run_for(120000);
  VT_CHECK(r.sim.arms == 1);       // not sent again
  VT_CHECK(r.sim.disarms == 0);    // and nothing undone either
  VT_CHECK(r.state().status() == vcore::PartitionStatus::kArmedAway);
  VT_CHECK(r.sim.logins_while_armed == 0);  // no download login into an armed panel
  std::printf("     reset mid arm: after the boot the model shows status %u, mode %u; the panel heard %d arm(s)\n",
              (unsigned) r.state().status(), (unsigned) r.state().mode(), r.sim.arms);
}

// The same reset a moment earlier: the arm was accepted by the master but not yet on the wire.
// It is gone with the RAM. It must not appear after the boot, and the model shows disarmed.
VT_TEST(fm_reset_mid_arm_a_queued_arm_dies_with_the_ram) {
  RobustRig &r = *fresh_rig();
  r.boot();
  VT_CHECK(r.run_until([&] { return r.settled(); }, 180000));
  VT_CHECK(r.master().command(vcore::Command::kArmAway, vcore::Origin::kHaAction, 0, 0, r.clock.now) ==
           vcore::MasterResult::kSuccess);
  VT_CHECK(r.sim.arms == 0);  // nothing on the wire inside the call
  r.reset_and_boot();
  VT_CHECK(r.run_until([&] { return r.state().mode() != vcore::MasterMode::kStarting && r.state().up(); }, 180000));
  r.run_for(120000);
  VT_CHECK(r.sim.arms == 0);
  VT_CHECK(r.state().status() == vcore::PartitionStatus::kDisarmed);
}

// panel_power_cycle: the panel loses power for three minutes in PowerLink, then comes back.
// The master must notice (it leaves PowerLink), must not flood the dead line, must make no
// more logins than a boot makes, and must be back in PowerLink after the power returns, by its restart rule
// (boot-recovery.md R8: 100 ticks to notice, then the restart delay of 90 s and the probe).
VT_TEST(fm_panel_power_cycle_the_master_notices_waits_quietly_and_comes_back) {
  RobustRig &r = *fresh_rig();
  r.boot();
  VT_CHECK(r.run_until([&] { return r.settled(); }, 180000));
  const int logins_before = r.sim.logins;
  r.sim.powered = false;
  const int64_t off_at = r.sim.now();
  VT_CHECK(r.run_until([&] { return r.state().mode() != vcore::MasterMode::kPowerlink; }, 150000));
  const int64_t noticed_ms = r.sim.now() - off_at;
  r.run_for(180000 - (r.sim.now() - off_at));
  const int frames_off = r.sim.frames_while_off;
  r.sim.powered = true;
  const int64_t on_at = r.sim.now();
  VT_CHECK(r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink && r.state().up(); }, 400000));
  const int64_t back_ms = r.sim.now() - on_at;
  std::printf("     panel power cycle: PowerLink left %lld ms after the power went, %d frames sent to the dead panel in 180 s, "
              "back in PowerLink %lld ms after it returned, %d login(s)\n",
              (long long) noticed_ms, frames_off, (long long) back_ms, r.sim.logins - logins_before);
  VT_CHECK(noticed_ms <= 110000);  // R8: 100 ticks with no keep-alive
  VT_CHECK(frames_off <= 30);      // probes at the restart delay, not a flood
  VT_CHECK(back_ms <= 200000);     // the next probe after the restart delay finds it
  // A start of the master logs in as a boot does (the scripted panel counts each 24 frame:
  // a boot makes two). No more than that: no retry storm against a panel that was away.
  VT_CHECK(logins_before > 0 && r.sim.logins - logins_before <= logins_before);
  VT_CHECK(r.sim.logins_wrong_code == 0 && r.sim.logins_in_gap == 0);
}

#endif

// ---------------------------------------------------------------------------- diagnostics

#include "vt_cloud_rig.h"

#if !defined(VT_BAREMETAL) && !VCORE_OBSERVER

// robust: the log says why the cloud session ended in words, not only as a number. On the
// QEMU run of 19 Dec 2026 the only line was "cloud: disconnected, reason: 1".
VT_TEST(robust_a_cloud_disconnect_is_logged_with_its_reason_by_name) {
  static const uint8_t kStatusRead[] = {0x0D, 0xA2, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43, 0x12, 0x0A};
  static const uint8_t kHangup[] = {0x0D, 0xAD, 0x0A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43, 0x05, 0x0A};
  static const uint8_t kA5[] = {0x0D, 0xA5, 0x00, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43, 0x12, 0x0A};
  static const uint8_t kAck[] = {0x0D, 0x02, 0x43, 0xBA, 0x0A};
  vt::CloudRig &r = vt::cloud_rig(vcore::CloudFlags());
  VT_CHECK(r.connect());
  r.peer.request(vcore::ByteView(kStatusRead, sizeof(kStatusRead)));
  r.run_for(100);
  r.panel(kAck, sizeof(kAck));
  r.panel(kA5, sizeof(kA5));
  r.run_for(1500);
  r.peer.request(vcore::ByteView(kHangup, sizeof(kHangup)));
  r.run_for(200);
  VT_CHECK(!r.link.up());
  VT_CHECK(r.log.holds("cloud: disconnected (disconnect requested by cloud)"));
}

#endif
