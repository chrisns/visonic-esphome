// Fixes from the integration's second review (master), each with the experiment that showed
// the fault, made a test. The reviewer's rig is kept as it was.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#include "vc_command_desk.h"
#include "vc_config.h"
#include "vc_core.h"
#include "vc_master.h"
#include "vt.h"

#if !defined(VT_BAREMETAL) && !VCORE_OBSERVER

#include "vt_line_rig.h"
#include "vt_trace.h"
#include "vt_panel_sim.h"

namespace {
using vcore::ms_t;

struct Rig2 {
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
  Rig2() {
    (void) vcore::mark_first_boot(store);
    cfg.have_download_code = cfg.have_user_code = true;
    cfg.download_code[0] = 0x56;
    cfg.download_code[1] = 0x78;
    cfg.user_code[0] = 0x12;
    cfg.user_code[1] = 0x34;
    (void) vcore::save(store, vcore::BaudRecord::of(38400));
  }
  ~Rig2() {
    if (core != nullptr)
      core->~Core();
  }
  void boot() {
    clock.now = static_cast<ms_t>(sim.now());
    core = new (mem) vcore::Core(vcore::Ports{clock, random, store, log, sim, https, tcp});
    core->link().attach_master(cfg, clock.now);
  }
  void step1() { sim.run(*core, clock, sim.now() + 1); }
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
};

Rig2 *rig_new() {
  alignas(Rig2) static unsigned char mem[sizeof(Rig2)];
  static Rig2 *rig = nullptr;
  if (rig != nullptr)
    rig->~Rig2();
  rig = new (mem) Rig2();
  return rig;
}

struct Done {
  int calls = 0;
  vcore::Outcome last = vcore::Outcome::kInternal;
  static void fn(void *ctx, vcore::Ticket, vcore::Outcome outcome) {
    auto *d = static_cast<Done *>(ctx);
    d->calls++;
    d->last = outcome;
  }
};

}  // namespace

// R1: a command queued (not yet written) when report_problem runs is cancelled silently:
// the master's cmd_waiting_ is never cleared and every later command is refused busy.
// Fixed: every cancelled command completes its ticket (PanelMaster::clear_queue).
VT_TEST(review2_lost_command_locks_out_commands) {
  int64_t x = -1;
  {
    Rig2 &r = *rig_new();
    r.boot();
    VT_CHECK(r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink && r.master().startup_success(); }, 90000));
    r.run_for(5000);
    r.sim.baud = 9600;  // the panel goes deaf and mute
    const int64_t end = r.sim.now() + 400000;
    while (r.sim.now() < end && r.master().step() != vcore::MasterStep::kRestartWait)
      r.step1();
    x = r.sim.now();
    std::printf("review2 R1: dry run, restart wait at %lld\n", (long long) x);
  }
  VT_CHECK(x > 0);
  Rig2 &r = *rig_new();
  r.boot();
  VT_CHECK(r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink && r.master().startup_success(); }, 90000));
  r.run_for(5000);
  r.sim.baud = 9600;
  while (r.sim.now() < x - 1)
    r.step1();
  VT_CHECK(r.master().step() != vcore::MasterStep::kRestartWait);
  Done done;
  vcore::CommandRequest req;
  req.origin = vcore::Origin::kHaAction;
  req.command = vcore::Command::kDisarm;
  vcore::Outcome refused = vcore::Outcome::kOk;
  const vcore::Ticket t = r.master().submit_command(req, vcore::CommandDone{&Done::fn, &done}, &refused);
  std::printf("review2 R1: submitted ticket %u refused %d\n", (unsigned) t, (int) refused);
  r.step1();
  std::printf("review2 R1: step after the pass %s\n", vcore::master_step_name(r.master().step()));
  r.sim.baud = 38400;  // the panel is back
  VT_CHECK(r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink; }, 400000));
  r.run_for(10000);
  std::printf("review2 R1: done calls %d (outcome %d)\n", done.calls, (int) done.last);
  Done d2;
  refused = vcore::Outcome::kOk;
  const vcore::Ticket t2 = r.master().submit_command(req, vcore::CommandDone{&Done::fn, &d2}, &refused);
  std::printf("review2 R1: later command ticket %u refused %d (busy=%d)\n", (unsigned) t2, (int) refused, (int) vcore::Outcome::kBusy);
  VT_CHECK(t2 != 0);
  VT_CHECK(done.calls == 1);
  VT_CHECK(done.last == vcore::Outcome::kNotReady);
}



// ---------------------------------------------------------------------------- fixm: F2 to F5
// The reviewer's experiments R2 to R5 (the firmware's master review), each made a test.

// F2: a clock write that is due when a start begins must not swallow the start's grant
// failure. Armed at boot (limited mode), the panel clock an hour out with time_sync on, a
// disarm starts the start, and the panel is armed again at the keypad before the grant.
VT_TEST(review2_time_wanted_swallows_grant_failure) {
  int stuck = 0, tried = 0;
  for (int offset = 30; offset < 62; offset += 2) {
    Rig2 &r = *rig_new();
    r.sim.status = 0x05;
    r.sim.clock_s = 1773480413 - 3600;
    r.clock.wall_time.valid = true;
    r.clock.wall_time.unix_s = 1773480413;
    r.cfg.time_sync = true;
    r.boot();
    r.run_for(60000 + offset * 1000);
    if (r.master().limited_reason() != vcore::LimitedReason::kNotDisarmed)
      continue;
    (void) r.master().command(vcore::Command::kDisarm, vcore::Origin::kHaAction, 0, 0, r.clock.now);
    if (!r.run_until([&] { return r.master().step() == vcore::MasterStep::kWaitDetails; }, 10000))
      continue;
    tried++;
    r.sim.status = 0x02;  // armed again at the keypad before the grant
    r.sim.say_status(r.sim.now() + 5);
    r.run_for(120000);
    if (r.master().step() == vcore::MasterStep::kWaitDetails && r.state().mode() == vcore::MasterMode::kStarting) {
      stuck++;
      std::printf("review2 R2: offset %d stuck in wait_details, disarm -> %s\n", offset,
                  vcore::master_result_name(r.master().command(vcore::Command::kDisarm, vcore::Origin::kHaAction, 0, 0, r.clock.now)));
    }
  }
  std::printf("review2 R2: %d of %d runs stuck in wait_details\n", stuck, tried);
  VT_CHECK(tried >= 10);
  VT_CHECK(stuck == 0);
}

// F2's control: the same with time sync off never sticks.
VT_TEST(review2_time_off_control) {
  int stuck = 0, tried = 0;
  for (int offset = 30; offset < 62; offset += 2) {
    Rig2 &r = *rig_new();
    r.sim.status = 0x05;
    r.sim.clock_s = 1773480413 - 3600;
    r.clock.wall_time.valid = true;
    r.clock.wall_time.unix_s = 1773480413;
    r.boot();
    r.run_for(60000 + offset * 1000);
    (void) r.master().command(vcore::Command::kDisarm, vcore::Origin::kHaAction, 0, 0, r.clock.now);
    if (!r.run_until([&] { return r.master().step() == vcore::MasterStep::kWaitDetails; }, 10000))
      continue;
    tried++;
    r.sim.status = 0x02;
    r.sim.say_status(r.sim.now() + 5);
    r.run_for(120000);
    if (r.master().step() == vcore::MasterStep::kWaitDetails)
      stuck++;
  }
  std::printf("review2 R2b: control %d of %d stuck\n", stuck, tried);
  VT_CHECK(tried >= 10);
  VT_CHECK(stuck == 0);
}

// F3: a panel clock that does not stay set (the panel ignores 46 F8, or another party sets
// it back). The clock writes must be bounded: no more than a few in an hour, and the start
// reserve of the login bucket is kept.
VT_TEST(review2_time_write_does_not_stick) {
  Rig2 &r = *rig_new();
  const int64_t panel = 1773480413 - 3600;
  r.sim.clock_s = panel;
  r.clock.wall_time.valid = true;
  r.clock.wall_time.unix_s = 1773480413;
  r.cfg.time_sync = true;
  r.boot();
  VT_CHECK(r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink && r.master().startup_success(); }, 90000));
  const int l0 = r.sim.logins;
  unsigned min_tokens = 1000;
  for (int i = 0; i < 3600 * 10; i++) {
    r.run_for(100);
    r.sim.clock_s = panel;  // set back at once
    const unsigned tk = r.core->link().line.tokens();
    if (tk < min_tokens)
      min_tokens = tk;
  }
  std::printf("review2 R3: in one hour %d clock-write logins, %d time writes, tokens at least %u\n", r.sim.logins - l0, r.sim.time_writes,
              min_tokens);
  VT_CHECK(r.sim.time_writes >= 1);  // the write was tried
  VT_CHECK(r.sim.logins - l0 <= 2);
  VT_CHECK(min_tokens >= vcore::kLoginReserveUser);
}

// F4: a command right after a capture request whose AD reply has not come gets its own
// outcome, not the capture's.
VT_TEST(review2_command_bound_to_capture_ticket) {
  Rig2 &r = *rig_new();
  r.boot();
  VT_CHECK(r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink && r.master().startup_success(); }, 90000));
  r.run_for(3000);
  uint8_t zone = 0;
  for (uint8_t z = 1; z <= 64 && zone == 0; z++)
    if (r.state().zone(z) != nullptr)
      zone = z;
  VT_CHECK(zone != 0);
  Done cap, arm;
  vcore::CommandRequest req;
  req.origin = vcore::Origin::kHaAction;
  req.command = vcore::Command::kCaptureRequest;
  req.zone = zone;
  req.frames = 1;
  vcore::Outcome refused = vcore::Outcome::kOk;
  VT_CHECK(r.master().submit_command(req, vcore::CommandDone{&Done::fn, &cap}, &refused) != 0);
  VT_CHECK(r.run_until([&] { return cap.calls == 1; }, 3000));
  req.command = vcore::Command::kArmAway;
  req.zone = 0;
  VT_CHECK(r.master().submit_command(req, vcore::CommandDone{&Done::fn, &arm}, &refused) != 0);
  const int64_t at = r.sim.now();
  // The arm waits behind the capture's slot until the AD reply or its 5 s timeout: the
  // capture is a Home Assistant command, and a second one is DEFER behind the first, one at a
  // time (line-scheduler.md section 11, matrix A, row M-CMD). That wait is the design and is
  // not judged here. What F4 fixed: the arm's outcome is its own, done after the panel has
  // heard it and acknowledged it, ok, not the capture's timeout.
  int64_t heard_at = -1;
  VT_CHECK(r.run_until([&] {
    if (heard_at < 0 && r.sim.arms == 1)
      heard_at = r.sim.now();
    return arm.calls == 1;
  }, 10000));
  std::printf("review2 R4: arm heard after %lld ms, done after %lld ms, outcome %d\n", (long long) (heard_at - at),
              (long long) (r.sim.now() - at), (int) arm.last);
  VT_CHECK(arm.last == vcore::Outcome::kOk);
  VT_CHECK(heard_at >= 0 && r.sim.now() >= heard_at && r.sim.now() - heard_at < 1000);
  VT_CHECK(r.sim.arms == 1);
  VT_CHECK(cap.calls == 1);
}

// F5: the fault ladder's waits hold across a master restart (R9, the panel silent 240 s).
VT_TEST(review2_fault_survives_restart) {
  for (int variant = 0; variant < 2; variant++) {
    Rig2 &r = *rig_new();
    if (variant == 0)
      r.sim.deny_logins = true;
    else
      r.sim.answer_blocks = false;
    r.boot();
    const vcore::LimitedReason want = variant == 0 ? vcore::LimitedReason::kDenied : vcore::LimitedReason::kDownloadFailed;
    VT_CHECK(r.run_until([&] { return r.master().limited_reason() == want; }, 30 * 60000));
    r.run_for(60000);
    const int l0 = r.sim.logins;
    const uint64_t restarts0 = r.master().stats().restarts;
    r.sim.baud = 9600;  // silent
    r.run_for(400000);
    r.sim.baud = 38400;
    r.run_for(10 * 60000);
    std::printf("review2 R5 variant %d: logins at fault %d, after a silence restart +%d, reason now %u, step %s\n", variant, l0,
                r.sim.logins - l0, (unsigned) r.master().limited_reason(), vcore::master_step_name(r.master().step()));
    VT_CHECK(r.master().stats().restarts > restarts0);  // the restart happened
    VT_CHECK(r.sim.logins == l0);
    VT_CHECK(r.master().limited_reason() == want);  // the fault is still shown
    if (variant == 1) {
      // The wait still ends: after the hour a new start runs, and now the download works.
      r.sim.answer_blocks = true;
      VT_CHECK(r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink; }, 70 * 60000));
      VT_CHECK(r.sim.logins > l0);
    }
  }
}


// F3: the panel keeps local time. With the wall clock an hour ahead of UTC, a panel that
// shows local time is not written; one that shows UTC is written once, to local time.
VT_TEST(review2_time_write_uses_local_time) {
  const int64_t utc = 1773480413;
  for (int variant = 0; variant < 2; variant++) {
    Rig2 &r = *rig_new();
    r.clock.wall_time.valid = true;
    r.clock.wall_time.unix_s = utc;
    r.clock.wall_time.local_offset_s = 3600;
    r.sim.clock_s = variant == 0 ? utc + 3600 : utc;
    r.cfg.time_sync = true;
    r.boot();
    VT_CHECK(r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink && r.master().startup_success(); }, 90000));
    r.run_for(10 * 60000);
    const int64_t off = r.sim.clock_s - (utc + 3600);
    std::printf("review2 F3 local: variant %d, %d time writes, panel clock off local by %lld s\n", variant, r.sim.time_writes,
                (long long) off);
    VT_CHECK(r.sim.time_writes == variant);
    VT_CHECK(off > -10 && off < 10);
    VT_CHECK(!r.master().time_write_failed());
  }
}

// F3: a refused clock-write login is a refusal of the download code: no second login for
// a day, and the code is in doubt. The day's hold survives a master restart.
VT_TEST(review2_time_login_denied_backs_off) {
  Rig2 &r = *rig_new();
  r.sim.clock_s = 1773480413 - 3600;
  r.clock.wall_time.valid = true;
  r.clock.wall_time.unix_s = 1773480413;
  r.cfg.time_sync = true;
  r.boot();
  VT_CHECK(r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink && r.master().startup_success(); }, 90000));
  r.sim.deny_logins = true;
  const int l0 = r.sim.logins;
  r.run_for(30 * 60000);
  std::printf("review2 F3 denied: %d logins in 30 min, failed %d, code doubt %d\n", r.sim.logins - l0, (int) r.master().time_write_failed(),
              (int) r.master().code_doubt());
  VT_CHECK(r.sim.logins - l0 == 1);
  VT_CHECK(r.master().time_write_failed());
  VT_CHECK(r.master().code_doubt() == vcore::CodeDoubt::kDownloadCode);
  // A silence restart (R9) does not clear the day's hold. The panel is still disarmed, so
  // the restart's own start logs in (and is refused); no clock write follows it.
  const int w0 = r.sim.time_writes;
  r.sim.baud = 9600;
  r.run_for(400000);
  r.sim.baud = 38400;
  r.run_for(20 * 60000);
  std::printf("review2 F3 denied: after a restart %d more clock writes\n", r.sim.time_writes - w0);
  VT_CHECK(r.master().stats().restarts >= 1);
  VT_CHECK(r.sim.time_writes == w0);
}


// F6: a disarmed panel in a 24 h alarm (fire) whose alarm event was missed. S3 on the
// decoded state must see the A5 alarm flag, as the boot read does: no clock-write login
// while it is set, and one once it clears.
VT_TEST(review2_s3_sees_the_alarm_flag_of_a_disarmed_panel) {
  Rig2 &r = *rig_new();
  r.clock.wall_time.valid = true;
  r.clock.wall_time.unix_s = 1773480413;
  r.cfg.time_sync = true;
  r.boot();
  VT_CHECK(r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink && r.master().startup_success(); }, 90000));
  r.run_for(5000);
  r.sim.status_flags = 0x81;  // alarm flag, disarmed
  r.sim.say_status(r.sim.now() + 5);
  r.run_for(1000);
  VT_CHECK(!r.state().s3_disarmed_idle());
  r.sim.clock_s = 1773480413 - 3600;  // the clock goes wrong: a clock write becomes due
  const int l0 = r.sim.logins;
  for (int i = 0; i < 20; i++) {
    r.run_for(30000);
    r.sim.clock_s = 1773480413 - 3600 + (r.sim.now() / 1000);
    r.sim.say_status(r.sim.now() + 5);  // the flag is repeated: the B0 polls do not clear it
  }
  std::printf("review2 F6: %d logins in 10 min with the alarm flag set\n", r.sim.logins - l0);
  VT_CHECK(r.sim.logins == l0);
  VT_CHECK(!r.state().s3_disarmed_idle());
  r.sim.status_flags = 0x01;
  r.sim.say_status(r.sim.now() + 5);
  VT_CHECK(r.run_until([&] { return r.sim.logins > l0; }, 10 * 60000));
}


// F7: the scheduler wipes a frame's bytes when it is written. After an arm the user code is
// not left in the line's queue (the master wipes its own copies; the line kept them).
VT_TEST(review2_line_wipes_a_written_command) {
  Rig2 &r = *rig_new();
  r.boot();
  VT_CHECK(r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink && r.master().startup_success(); }, 90000));
  r.run_for(3000);
  Done arm;
  vcore::CommandRequest req;
  req.origin = vcore::Origin::kHaAction;
  req.command = vcore::Command::kArmAway;
  vcore::Outcome refused = vcore::Outcome::kOk;
  VT_CHECK(r.master().submit_command(req, vcore::CommandDone{&Done::fn, &arm}, &refused) != 0);
  VT_CHECK(r.run_until([&] { return arm.calls == 1; }, 10000));
  r.run_for(2000);
  VT_CHECK(r.sim.arms == 1);
  // The A1 body with the build's user code: A1 00 00 05 12 34.
  static const uint8_t kArm[] = {0xA1, 0x00, 0x00, 0x05, 0x12, 0x34};
  const auto *line = reinterpret_cast<const unsigned char *>(&r.core->link().line);
  const size_t size = sizeof(r.core->link().line);
  int found = 0;
  for (size_t i = 0; i + sizeof(kArm) <= size; i++)
    if (std::memcmp(line + i, kArm, sizeof(kArm)) == 0)
      found++;
  std::printf("review2 F7: the arm frame found %d time(s) in the line scheduler\n", found);
  VT_CHECK(found == 0);
}


// F7: the baud is saved as 38400 only after a valid frame has been read at 38400. A panel
// that took the set-baud but stays at 9600 (a late refusal) leaves 9600 in the store; one
// that moves to 38400 gets it saved.
VT_TEST(review2_baud_saved_after_a_frame_at_the_new_rate) {
  for (int variant = 0; variant < 2; variant++) {
    Rig2 &r = *rig_new();
    (void) vcore::save(r.store, vcore::BaudRecord::of(9600));
    r.sim.baud = 9600;
    r.boot();
    VT_CHECK(r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink && r.master().startup_success(); }, 90000));
    VT_CHECK(r.run_until([&] { return r.master().baud() == 38400; }, 10000));
    if (variant == 1)
      r.sim.baud = 38400;  // the panel moved with the master
    r.run_for(20000);
    const vcore::Loaded<vcore::BaudRecord> b = vcore::load<vcore::BaudRecord>(r.store);
    std::printf("review2 F7 baud: variant %d, stored first %u\n", variant, (unsigned) b.value.first());
    VT_CHECK(b.value.known());
    VT_CHECK(b.value.first() == (variant == 0 ? 9600u : 38400u));
  }
}


// panel.baud: 9600 (MasterConfig::no_baud_change). Without it the master sends the set-baud
// once PowerLink is up and moves to 38400; with it the command is never sent and the line
// stays at 9600. The first variant is the control: it proves the rig would see the command.
VT_TEST(panel_baud_9600_never_sends_the_baud_command) {
  for (int variant = 0; variant < 2; variant++) {
    Rig2 &r = *rig_new();
    (void) vcore::save(r.store, vcore::BaudRecord::of(9600));
    r.sim.baud = 9600;
    r.cfg.no_baud_change = variant == 1;
    r.boot();
    VT_CHECK(r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink && r.master().startup_success(); }, 90000));
    r.run_for(20000);
    std::printf("panel.baud: variant %d, set-baud frames %d, line at %u\n", variant, r.sim.baud_commands, (unsigned) r.master().baud());
    if (variant == 0) {
      VT_CHECK(r.sim.baud_commands == 1);
      VT_CHECK(r.master().baud() == 38400);
    } else {
      VT_CHECK(r.sim.baud_commands == 0);
      VT_CHECK(r.master().baud() == 9600);
      VT_CHECK(r.state().mode() == vcore::MasterMode::kPowerlink);
    }
  }
}

// MO-40, MO-41, MO-44 (review 2's trace gaps): after a start that ends in download_failed,
// a disarmed panel is shown as disarmed, not unknown, as soon as the panel answers the
// master's own status request. The trace walker cannot answer that request (the oracle
// never sent it), which is why those traces show unknown there. With a panel that answers,
// the state follows within the request's reply.
VT_TEST(review2_disarmed_panel_shown_after_download_failed) {
  for (int variant = 0; variant < 2; variant++) {
    Rig2 &r = *rig_new();
    if (variant == 0)
      r.sim.answer_blocks = false;  // every download stalls (MO-40, MO-44)
    else
      r.sim.answer_logins = false;  // no login is answered (MO-41's start)
    r.boot();
    VT_CHECK(r.run_until([&] { return r.master().limited_reason() == vcore::LimitedReason::kDownloadFailed; }, 10 * 60000));
    const int64_t at = r.sim.now();
    const bool shown =
        r.run_until([&] { return r.state().ha_state() == vcore::HaState::kDisarmed && r.state().mode() == vcore::MasterMode::kStandard; }, 15000);
    std::printf("review2 MO-40/41/44: variant %d, download_failed at %lld ms, disarmed shown %s after %lld ms\n", variant, (long long) at,
                shown ? "yes" : "NO", (long long) (r.sim.now() - at));
    VT_CHECK(shown);
  }
}

// The same failing starts, as Home Assistant sees them (the model's view, which shows the
// boot's own read until the running decode has a state). From the first status the panel
// answers to the end of the fault, the view never reads unknown on this disarmed panel.
VT_TEST(review2_ha_view_never_unknown_through_a_failing_start) {
  for (int variant = 0; variant < 2; variant++) {
    Rig2 &r = *rig_new();
    if (variant == 0)
      r.sim.answer_blocks = false;
    else
      r.sim.answer_logins = false;
    r.boot();
    const vcore::DecodedPanelModel &model = r.core->link().model;
    VT_CHECK(r.run_until([&] { return model.view().word == vcore::PanelWord::kDisarmed; }, 20000));
    const int64_t first = r.sim.now();
    int64_t unknown_ms = 0;
    bool failed = false;
    while (r.sim.now() < first + 10 * 60000) {
      r.run_for(50);
      if (model.view().word != vcore::PanelWord::kDisarmed)
        unknown_ms += 50;
      failed = failed || r.master().limited_reason() == vcore::LimitedReason::kDownloadFailed;
      if (failed && r.state().ha_state() == vcore::HaState::kDisarmed)
        break;
    }
    std::printf("review2 MO-40/41/44 HA view: variant %d, disarmed first at %lld ms, not disarmed for %lld ms, download_failed %d\n", variant,
                (long long) first, (long long) unknown_ms, (int) failed);
    VT_CHECK(failed);
    VT_CHECK(unknown_ms == 0);
  }
}


// MO-48: a login-bucket refill that falls due while an image streams is put off; the
// scheduler then gave a wake time in the past that its tick did not clear, so the caller
// ticked again at once without end (the trace walker gave up and reported a missing poll).
// Its next wake must be later than now whenever it has been ticked.
VT_TEST(review2_line_wake_is_never_in_the_past_while_a_refill_waits) {
  alignas(vt::LineRig) static unsigned char storage[sizeof(vt::LineRig)];
  vt::LineRig &rig = *new (storage) vt::LineRig();
  static const uint8_t kHeader[] = {0x0d, 0xf4, 0x03, 0x00, 0x00, 0x15, 0x00, 0x04, 0x0f, 0x01, 0x00, 0x00, 0x00, 0x00, 0xa4,
                                    0x01, 0xff, 0xcd, 0x24, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x88, 0x0a};
  int past = 0, looks = 0;
  for (int i = 0; i < 400; i++) {  // 200 s of a capture streaming, a header every 500 ms
    rig.panel(kHeader, sizeof(kHeader));
    rig.run_for(500);
    vcore::ms_t at = 0;
    if (rig.line.next_wake(&at)) {
      looks++;
      past += at <= rig.now ? 1 : 0;
    }
  }
  std::printf("review2 MO-48: %d of %d wake times not after now while a refill waited\n", past, looks);
  VT_CHECK(looks > 0);
  VT_CHECK(past == 0);
  rig.~LineRig();
}


// The walker's order at one instant (fixm, MO-20): a frame from the panel at the moment of
// the subject's wake is fed before that wake's tick, as the adapter's loop polls the serial
// port before it calls Core::tick (visonic_hub.cpp, VisonicHub::loop). A subject that asks
// for a tick at exactly the time of the first panel frame must see the frame first.
namespace {
class OrderSubject final : public vt::TraceSubject {
 public:
  vt::us_t frame_at = 0;
  bool asked = true;      // still asking for the wake at frame_at
  int tick_before = 0;    // ticks at frame_at before the frame came
  int frames_at = 0;      // frames fed at frame_at
  bool frame_seen = false;
  void start(vt::us_t, uint32_t, bool) override {}
  void stop(vt::us_t) override {}
  void on_frame(vt::us_t now, vcore::ByteView) override {
    if (now == frame_at && !frame_seen)
      frames_at++;
    frame_seen = true;
    asked = false;
  }
  void tick(vt::us_t now) override {
    if (now == frame_at && !frame_seen)
      tick_before++;
    if (now >= frame_at)
      asked = false;  // one wake asked for, at the frame's instant
  }
  bool next_wake(vt::us_t *out) override {
    if (!asked)
      return false;
    *out = frame_at;
    return true;
  }
  bool state(const char *, int, const char *, char *, size_t) override { return false; }
  bool next_event(char *, size_t) override { return false; }
};
vt::TraceWalker g_order_walker;
vt::TraceSerial g_order_serial;
vt::TraceReport g_order_report;
}  // namespace

VT_TEST(review2_walker_feeds_a_panel_frame_before_the_tick_of_the_same_instant) {
  const char *path = "tests/scenarios/mo_03_zone_open_close.jsonl";
  std::FILE *f = std::fopen(path, "r");
  VT_CHECK(f != nullptr);
  if (f == nullptr)
    return;
  static char line[4096];
  long long first = -1;
  while (first < 0 && std::fgets(line, sizeof(line), f) != nullptr)
    if (std::strstr(line, "\"ch\":\"panel\",\"dir\":\"rx\"") != nullptr) {
      const char *t = std::strstr(line, "\"t_us\":");
      if (t != nullptr)
        first = std::atoll(t + 7);
    }
  std::fclose(f);
  VT_CHECK(first > 0);
  static OrderSubject subject;
  subject = OrderSubject();
  subject.frame_at = first;
  vt::TraceOptions options;
  options.observer = true;
  options.frames_only = true;  // only the order of the calls is looked at here
  (void) g_order_walker.walk(path, subject, g_order_serial, options, &g_order_report);
  std::printf("review2 walker order: first panel frame at %lld us, ticks before it at that instant %d, fed then %d\n", first,
              subject.tick_before, subject.frames_at);
  VT_CHECK(subject.frames_at == 1);
  VT_CHECK(subject.tick_before == 0);
}


// MO-35 (review 2's trace gaps): one acknowledgement per panel frame that wants one, never
// two. Statuses, polls, keep-alives and commands for five minutes in PowerLink: at no moment
// has the master written more acknowledgements than the panel sent frames that want one,
// and at the end it owes at most the one still in flight.
VT_TEST(review2_acks_written_equal_frames_owed) {
  Rig2 &r = *rig_new();
  r.boot();
  VT_CHECK(r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink && r.master().startup_success(); }, 90000));
  r.run_for(5000);
  r.sim.count_acks = true;
  int over = 0;
  Done d;  // outlives every command it is given to
  for (int i = 0; i < 3000; i++) {
    if (i % 70 == 0)
      r.sim.say_status(r.sim.now() + 3);
    if (i % 400 == 200) {
      vcore::CommandRequest req;
      req.origin = vcore::Origin::kHaAction;
      req.command = (i / 400) % 2 == 0 ? vcore::Command::kArmAway : vcore::Command::kDisarm;
      vcore::Outcome refused = vcore::Outcome::kOk;
      (void) r.master().submit_command(req, vcore::CommandDone{&Done::fn, &d}, &refused);
    }
    r.run_for(100);
    over += r.sim.acks_heard > r.sim.acks_owed ? 1 : 0;
  }
  r.sim.count_acks = false;
  const int heard = r.sim.acks_heard, owed = r.sim.acks_owed;
  std::printf("review2 MO-35: %d acknowledgements for %d frames that want one; %d samples with more written than owed\n", heard, owed, over);
  VT_CHECK(owed > 50);
  VT_CHECK(over == 0);
  VT_CHECK(owed - heard <= 1);
}

// MO-45 (review 2's trace gaps): a panel that refuses a command with access denied. The
// command ends denied, PIN_REJECTED is raised once, and the user code is in doubt.
VT_TEST(review2_refused_command_is_pin_rejected) {
  Rig2 &r = *rig_new();
  r.boot();
  VT_CHECK(r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink && r.master().startup_success(); }, 90000));
  r.run_for(3000);
  vcore::PanelState &st = r.core->link().state;
  r.core->link().feed_model = false;  // the test reads the master's events itself, as the trace glue does
  vcore::DecodeEvent ev;
  while (st.next_event(&ev)) {
  }
  r.sim.deny_commands = true;
  Done d;
  vcore::CommandRequest req;
  req.origin = vcore::Origin::kHaAction;
  req.command = vcore::Command::kArmAway;
  vcore::Outcome refused = vcore::Outcome::kOk;
  VT_CHECK(r.master().submit_command(req, vcore::CommandDone{&Done::fn, &d}, &refused) != 0);
  VT_CHECK(r.run_until([&] { return d.calls == 1; }, 10000));
  r.run_for(3000);
  int pin_rejected = 0;
  while (st.next_event(&ev))
    pin_rejected += ev.kind == vcore::DecodeEventKind::kPinRejected ? 1 : 0;
  std::printf("review2 MO-45: outcome %d, PIN_REJECTED %d, code doubt %d\n", (int) d.last, pin_rejected, (int) r.master().code_doubt());
  VT_CHECK(d.last == vcore::Outcome::kDenied);
  VT_CHECK(pin_rejected == 1);
  VT_CHECK(r.master().code_mismatch());
  VT_CHECK(r.master().code_doubt() == vcore::CodeDoubt::kUserCode);
  VT_CHECK(r.sim.arms == 0);
}


// MO-25 (review 2's trace gaps): R20, five checksum faults inside 600 s restart the master
// after the 90 s wait (the walker cannot feed the fifth, see the trace's region). Four do
// not. Each fault is a whole A5 status with a bad checksum, which is acknowledged (D19).
VT_TEST(review2_five_checksum_faults_restart_the_master) {
  Rig2 &r = *rig_new();
  r.boot();
  VT_CHECK(r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink && r.master().startup_success(); }, 90000));
  r.run_for(5000);
  const uint32_t restarts0 = r.master().stats().restarts;
  static const uint8_t kBad[] = {0x0D, 0xA5, 0x00, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43, 0x55, 0x0A};
  for (int i = 0; i < 4; i++) {
    r.sim.say(vcore::ByteView(kBad, sizeof(kBad)), r.sim.now() + 5);
    r.run_for(20000);
  }
  const bool after_four = r.master().step() != vcore::MasterStep::kRestartWait;
  r.sim.say(vcore::ByteView(kBad, sizeof(kBad)), r.sim.now() + 5);
  const bool waits = r.run_until([&] { return r.master().step() == vcore::MasterStep::kRestartWait; }, 3000);
  const bool down = r.state().ha_state() == vcore::HaState::kUnavailable || !r.state().up();
  VT_CHECK(r.run_until([&] { return r.master().stats().restarts > restarts0; }, 95000));
  VT_CHECK(r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink; }, 120000));
  std::printf("review2 MO-25: four faults keep running %d, the fifth starts the wait %d, shown down %d, restarted and back in PowerLink\n",
              (int) after_four, (int) waits, (int) down);
  VT_CHECK(after_four);
  VT_CHECK(waits);
  VT_CHECK(down);
}


// Not timed before (review 2, "Not done"): the first command accepted after a boot.
// boot-recovery.md section 2b: after a reset while the panel is armed, with a valid store, a
// disarm is accepted about 1 s after the UART opens, and at most 3 s later if it lands in
// step B5. A disarm is offered every 100 ms from the boot; the first one accepted must be
// written to the panel, and accepted within 4 s.
VT_TEST(review2_first_command_after_boot_is_accepted_early) {
  Rig2 &r = *rig_new();
  r.sim.status = 0x05;  // armed away
  r.boot();
  const int64_t boot = r.sim.now();
  Done d;
  int64_t accepted_at = -1;
  while (accepted_at < 0 && r.sim.now() < boot + 30000) {
    vcore::CommandRequest req;
    req.origin = vcore::Origin::kHaAction;
    req.command = vcore::Command::kDisarm;
    vcore::Outcome refused = vcore::Outcome::kOk;
    if (r.master().submit_command(req, vcore::CommandDone{&Done::fn, &d}, &refused) != 0)
      accepted_at = r.sim.now();
    else
      r.run_for(100);
  }
  VT_CHECK(accepted_at >= 0);
  VT_CHECK(r.run_until([&] { return d.calls == 1; }, 10000));
  std::printf("review2 2b: first disarm accepted %lld ms after boot, outcome %d, panel disarms %d\n", (long long) (accepted_at - boot),
              (int) d.last, r.sim.disarms);
  VT_CHECK(accepted_at - boot <= 4000);
  VT_CHECK(d.last == vcore::Outcome::kOk && r.sim.disarms == 1);
}

// Not tested before (review 2, "Not done"): a disarm in the 90 s restart wait. R-47
// (boot-recovery.md section 2b, "After a loss of the panel link"): the line stays up and a
// command in the restart wait is written at once. The wait is reached by R20 (five checksum
// faults), with the panel still answering.
VT_TEST(review2_disarm_in_the_restart_wait_is_written_at_once) {
  Rig2 &r = *rig_new();
  r.boot();
  VT_CHECK(r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink && r.master().startup_success(); }, 90000));
  Done arm;
  vcore::CommandRequest req;
  req.origin = vcore::Origin::kHaAction;
  req.command = vcore::Command::kArmAway;
  vcore::Outcome refused = vcore::Outcome::kOk;
  VT_CHECK(r.master().submit_command(req, vcore::CommandDone{&Done::fn, &arm}, &refused) != 0);
  VT_CHECK(r.run_until([&] { return arm.calls == 1 && r.sim.arms == 1; }, 10000));
  r.run_for(5000);
  static const uint8_t kBad[] = {0x0D, 0xA5, 0x00, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43, 0x55, 0x0A};
  for (int i = 0; i < 5; i++) {
    r.sim.say(vcore::ByteView(kBad, sizeof(kBad)), r.sim.now() + 5);
    r.run_for(2000);
  }
  VT_CHECK(r.master().step() == vcore::MasterStep::kRestartWait);
  r.run_for(10000);  // well inside the 90 s
  VT_CHECK(r.master().step() == vcore::MasterStep::kRestartWait);
  Done dis;
  req.command = vcore::Command::kDisarm;
  refused = vcore::Outcome::kOk;
  const vcore::Ticket t = r.master().submit_command(req, vcore::CommandDone{&Done::fn, &dis}, &refused);
  const int64_t at = r.sim.now();
  const bool written = r.run_until([&] { return r.sim.disarms == 1; }, 3000);
  std::printf("review2 R-47: disarm in the restart wait: ticket %u refused %d, written %d after %lld ms\n", (unsigned) t, (int) refused,
              (int) written, (long long) (r.sim.now() - at));
  VT_CHECK(t != 0);
  VT_CHECK(written);
  VT_CHECK(r.run_until([&] { return dis.calls == 1; }, 5000));
  VT_CHECK(dis.last == vcore::Outcome::kOk);
}


// Not tested before (integration report, "Not done"): a cloud read whose reply is fourteen
// frames, each 1.5 s after the last (a live fourteen-setting read), against kCloudSlotHardMs
// (T-A12). fixt, test-owner ruling of 19 Dec 2026: the limit is the live 30 s, not 10 s. At
// 10 s this read was cut in half and the cloud asked again. Each B0 frame extends the slot by
// kB0ReplyTailMs, never past the hard limit. What must hold: all fourteen frames reach the
// cloud, and a master poll queued behind the slot waits no longer than the hard limit.
// (The test keeps its name, which the review gave it.)
VT_TEST(review2_fourteen_frame_reply_at_1500_ms_stops_at_the_cloud_slot_hard_limit) {
  alignas(vt::LineRig) static unsigned char storage[sizeof(vt::LineRig)];
  vt::LineRig &rig = *new (storage) vt::LineRig();
  static uint8_t buf[vcore::kLineFrameMax];
  vcore::LineRequest req = vt::line_request(vcore::LineKind::kCB0, buf, true);
  static const uint8_t kB0 = 0xB0;
  req.matcher = vt::match_type;
  req.matcher_ctx = &kB0;
  const auto t = rig.submit_req(req);
  VT_CHECK(t.ok());
  rig.run_for(20);
  const long long written = rig.cloud.when(vcore::LineNoteKind::kWritten, t.value);
  VT_CHECK(written >= 0);
  const auto poll = rig.submit(vcore::LineKind::kMPoll);
  VT_CHECK(poll.ok());
  // A B0 03 27 chunk as MO-46's panel sends it.
  static const uint8_t frame[] = {0x0d, 0xb0, 0x03, 0x27, 0x06, 0xff, 0x08, 0xff, 0x01, 0x00, 0x4a, 0x43, 0x89, 0x0a};
  for (int i = 0; i < 14; i++) {
    // Exactly 1.5 s apart. Input first, then timers (core-contracts.md section 1, rule 3):
    // the frame that arrives at the tail's last millisecond is read before that tick.
    rig.run_for(i == 0 ? 90 : 1490);
    rig.now += 10;
    rig.panel(frame, sizeof(frame));
  }
  rig.run_for(3000);
  int replies = 0;
  long long last_reply = -1;
  for (size_t i = 0; i < rig.cloud.count && i < vt::LineOwnerLog::kCap; i++)
    if (rig.cloud.log[i].kind == vcore::LineNoteKind::kReply && rig.cloud.log[i].ticket == t.value) {
      replies++;
      last_reply = static_cast<long long>(rig.cloud.log[i].at);
    }
  const long long poll_written = rig.master.when(vcore::LineNoteKind::kWritten, poll.value);
  std::printf("review2 T-A12: 14 frames 1.5 s apart: %d reached the cloud, the last %lld ms after the write; the master's poll written %lld "
              "ms after it\n",
              replies, last_reply - written, poll_written - written);
  VT_CHECK(replies == 14);
  VT_CHECK(last_reply - written <= static_cast<long long>(vcore::kCloudSlotHardMs));
  VT_CHECK(poll_written >= 0 && poll_written - written <= static_cast<long long>(vcore::kCloudSlotHardMs) + 200);
  rig.~LineRig();
}


// Not tested before (review 2, "Not done"): the flood path off the trace. A status flood in
// PowerLink (five A5 frames a second for 45 s): the master goes silent, acknowledgements
// included, for at least kFloodSilenceMinMs (R19); a disarm in the silence is refused
// (recovery in progress, nothing written); then it restarts and is back in PowerLink.
// MO-20 walks the same path against the oracle.
VT_TEST(review2_flood_silence_refuses_commands_and_recovers) {
  Rig2 &r = *rig_new();
  r.boot();
  VT_CHECK(r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink && r.master().startup_success(); }, 90000));
  r.run_for(35000);  // eligible for 30 s
  const int64_t flood_from = r.sim.now();
  bool silent = false;
  int64_t silent_at = -1;
  for (int i = 0; i < 225; i++) {  // 45 s at five a second
    r.sim.say_status(r.sim.now() + 1);
    r.run_for(200);
    if (!silent && r.core->link().line.flood_silent()) {
      silent = true;
      silent_at = r.sim.now();
    }
  }
  VT_CHECK(silent);
  const int heard = r.sim.frames_heard;
  const vcore::MasterResult res = r.master().command(vcore::Command::kDisarm, vcore::Origin::kHaAction, 0, 0, r.clock.now);
  r.run_for(1000);
  const int heard_after_disarm = r.sim.frames_heard;
  VT_CHECK(r.run_until([&] { return !r.core->link().line.flood_silent(); }, 200000));
  const int64_t silence = r.sim.now() - silent_at;
  std::printf("review2 flood: silent %lld ms after the flood began, disarm -> %s, %d frames heard in the silence, silence %lld ms\n",
              (long long) (silent_at - flood_from), vcore::master_result_name(res), heard_after_disarm - heard, (long long) silence);
  VT_CHECK(res == vcore::MasterResult::kRecoveryInProgress);
  VT_CHECK(heard_after_disarm == heard);
  VT_CHECK(silence >= static_cast<int64_t>(vcore::kFloodSilenceMinMs));
  VT_CHECK(r.sim.disarms == 0);
  VT_CHECK(r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink; }, 200000));
}


// F7 (and F3): with a valid wall clock and time_sync off, the set-0 poll every 10 ticks
// runs while the panel's clock offset is unknown. In summer the panel's local time is an
// hour from UTC, so before F3 it never stopped. With the local offset known it stops: ten
// minutes in PowerLink write clearly fewer frames than with the offset wrong.
VT_TEST(review2_set0_poll_stops_when_the_local_offset_is_known) {
  int heard[2] = {0, 0};
  for (int variant = 0; variant < 2; variant++) {
    Rig2 &r = *rig_new();
    r.clock.wall_time.valid = true;
    r.clock.wall_time.unix_s = 1773480413;
    r.clock.wall_time.local_offset_s = variant == 0 ? 3600 : 0;  // variant 1: the zone is not known
    r.sim.clock_s = 1773480413 + 3600;                            // the panel keeps local time
    r.boot();
    VT_CHECK(r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink && r.master().startup_success(); }, 90000));
    r.sim.clock_s = r.clock.wall_time.unix_s + 3600;
    const int h0 = r.sim.frames_heard;
    for (int i = 0; i < 600; i++) {
      r.run_for(1000);
      r.sim.clock_s += 1;
      r.clock.wall_time.unix_s += 1;
    }
    heard[variant] = r.sim.frames_heard - h0;
    VT_CHECK(r.sim.time_writes == 0);
  }
  std::printf("review2 F7 set-0: frames heard in 10 min, offset known %d, offset unknown %d\n", heard[0], heard[1]);
  VT_CHECK(heard[0] + 30 < heard[1]);
}


// Not tested before (integration report, "Not done"): the EXIT that a release owes, next to
// an A2. A status request (A2) of the master's is queued at the moment its download is
// released with the EXIT owed (the EXIT was not written inside the stay). The owed EXIT
// goes first and the A2 keeps the minimum gap after it, never 0 ms; nothing else is written
// closer than kMinGapMs. Both delivery orders of the same instant are tried.
VT_TEST(review2_owed_exit_keeps_the_gap_next_to_an_a2) {
  static const uint8_t kA2[] = {0x0D, 0xA2, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43, 0x12, 0x0A};
  for (int variant = 0; variant < 2; variant++) {
    alignas(vt::LineRig) static unsigned char storage[sizeof(vt::LineRig)];
    vt::LineRig &rig = *new (storage) vt::LineRig();
    const auto mode = rig.line.request_master_download(rig.now);
    VT_CHECK(mode.ok());
    VT_CHECK(rig.granted(vcore::LineOwner::kMaster, mode.value, 15000));
    rig.run_for(500);
    const size_t from = rig.wire.count;
    vcore::LineRequest req;
    req.owner = vcore::LineOwner::kMaster;
    req.origin = vcore::LineOrigin::kInternal;
    req.kind = vcore::LineKind::kMPoll;
    req.frame = vcore::ByteView(kA2, sizeof(kA2));
    if (variant == 0) {
      rig.line.release_master_download(rig.now, false);
      VT_CHECK(rig.submit_req(req).ok());
    } else {
      VT_CHECK(rig.submit_req(req).ok());
      rig.line.release_master_download(rig.now, false);
    }
    rig.run_for(15000, 1);
    long exit_at = -1, a2_at = -1;
    vcore::ms_t closest = 1000000;
    for (size_t i = from; i < rig.wire.count && i < vt::LineWire::kLog; i++) {
      const vt::LineWire::Sent &w = rig.wire.log[i];
      if (w.len > 1 && w.bytes[1] == 0x0F && exit_at < 0)
        exit_at = static_cast<long>(i);
      if (w.len > 1 && w.bytes[1] == 0xA2 && a2_at < 0)
        a2_at = static_cast<long>(i);
      if (i > from && w.at - rig.wire.log[i - 1].at < closest)
        closest = w.at - rig.wire.log[i - 1].at;
    }
    std::printf("review2 owed EXIT: variant %d, EXIT at place %ld, A2 at place %ld, closest two frames %llu ms apart\n", variant,
                exit_at - (long) from, a2_at - (long) from, (unsigned long long) closest);
    VT_CHECK(exit_at >= 0 && a2_at >= 0);
    VT_CHECK(exit_at < a2_at);
    VT_CHECK(closest >= vcore::kMinGapMs);
    rig.~LineRig();
  }
}


// MO-49 (review 2's trace gaps): stop() inside the download sends nothing, as its contract
// says ("the port is closed and nothing is sent") and as the trace's kill shows. Before,
// the scheduler wrote the EXIT the release owed after the stop.
VT_TEST(review2_stop_inside_the_download_sends_nothing) {
  Rig2 &r = *rig_new();
  r.boot();
  VT_CHECK(r.run_until([&] { return r.master().download_mode(); }, 60000));
  r.run_for(300);
  r.master().stop(r.clock.now);
  r.sim.count_acks = true;
  const int heard = r.sim.frames_heard, exits = r.sim.exits;
  r.run_for(5000);
  // An acknowledgement of a block that was already on its way is the line's, not the master's.
  const int others = r.sim.frames_heard - heard - r.sim.acks_heard;
  std::printf("review2 MO-49: after stop inside the download %d frames other than acknowledgements heard, %d EXIT\n", others,
              r.sim.exits - exits);
  VT_CHECK(others == 0);
  VT_CHECK(r.sim.exits == exits);
}



// camera (verifier, 20 Dec 2026): the master's own capture request notes the zone for Home
// Assistant (origin `ha`), once; an arm notes nothing. The cloud side test plants the note by
// hand, so without this the call in PanelMaster::command could go and no native test fail.
VT_TEST(camera_a_capture_request_notes_its_zone_for_home_assistant) {
  Rig2 &r = *rig_new();
  r.boot();
  VT_CHECK(r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink && r.master().startup_success(); }, 90000));
  r.run_for(3000);
  uint8_t zone = 0, other = 0;
  for (uint8_t z = 1; z <= 64 && other == 0; z++)
    if (r.state().zone(z) != nullptr) {
      if (zone == 0)
        zone = z;
      else
        other = z;
    }
  VT_CHECK(zone != 0);
  Done arm, cap;
  vcore::CommandRequest req;
  req.origin = vcore::Origin::kHaAction;
  req.command = vcore::Command::kArmAway;
  vcore::Outcome refused = vcore::Outcome::kOk;
  VT_CHECK(r.master().submit_command(req, vcore::CommandDone{&Done::fn, &arm}, &refused) != 0);
  VT_CHECK(r.run_until([&] { return arm.calls == 1; }, 10000));
  for (uint8_t z = 1; z <= 64; z++)
    VT_CHECK(!r.master().take_ha_capture(z, static_cast<vcore::ms_t>(r.sim.now())));
  req.command = vcore::Command::kCaptureRequest;
  req.zone = zone;
  req.frames = 1;
  VT_CHECK(r.master().submit_command(req, vcore::CommandDone{&Done::fn, &cap}, &refused) != 0);
  VT_CHECK(r.run_until([&] { return cap.calls == 1; }, 10000));
  const vcore::ms_t now = static_cast<vcore::ms_t>(r.sim.now());
  if (other != 0)
    VT_CHECK(!r.master().take_ha_capture(other, now));
  VT_CHECK(r.master().take_ha_capture(zone, now));
  VT_CHECK(!r.master().take_ha_capture(zone, now));  // taken once
}


// Review 3 (line): a mode ask the master gives up must be withdrawn from the scheduler.
// A panel timeout (06) while the start-up login ask waits in wait_details ends the try. The
// old ask stayed live: it was later granted to nobody (a phantom master download held for
// 90 s), the new ask was refused, and the master wrote nothing until the hold watchdog.
VT_TEST(review3_end_try_withdraws_the_pending_ask) {
  Rig2 &r = *rig_new();
  r.boot();
  const int64_t boot = r.sim.now();
  VT_CHECK(r.run_until([&] { return r.master().step() == vcore::MasterStep::kWaitDetails && r.sim.now() >= boot + 8000; }, 20000));
  static const uint8_t kTimeout[] = {0x0D, 0x06, 0xF9, 0x0A};
  r.sim.say(vcore::ByteView(kTimeout, sizeof(kTimeout)), r.sim.now() + 5);
  const bool pl = r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink; }, 90000);
  std::printf("review3 end_try: PowerLink %d at %lld ms after boot, limited %d\n", (int) pl, (long long) (r.sim.now() - boot),
              (int) r.master().limited_reason());
  VT_CHECK(pl);
  VT_CHECK(r.sim.now() - boot < 80000);
}

// Review 3 (line): report_problem with the start-up login ask still pending. The ask expired
// in the restart wait, its kGrantFailed ran limited() and left the master in a dead Standard
// step that never restarted (HA unavailable until reboot).
VT_TEST(review3_report_problem_withdraws_the_pending_ask) {
  Rig2 &r = *rig_new();
  r.boot();
  const int64_t boot = r.sim.now();
  VT_CHECK(r.run_until([&] { return r.master().step() == vcore::MasterStep::kWaitDetails; }, 20000));
  r.run_for(3000);  // the login ask waits for the session gap
  static const uint8_t kBad[] = {0x0D, 0xA5, 0x00, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43, 0x55, 0x0A};
  for (int i = 0; i < 6 && r.master().step() != vcore::MasterStep::kRestartWait; i++) {
    r.sim.say(vcore::ByteView(kBad, sizeof(kBad)), r.sim.now() + 5);
    r.run_for(100);
  }
  const bool waited = r.master().step() == vcore::MasterStep::kRestartWait;
  const bool restarted = r.run_until([&] { return r.master().stats().restarts >= 1; }, 120000);
  const bool up = r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink; }, 120000);
  std::printf("review3 report_problem: wait %d restarted %d PowerLink %d at %lld ms, step %s\n", (int) waited, (int) restarted, (int) up,
              (long long) (r.sim.now() - boot), vcore::master_step_name(r.master().step()));
  VT_CHECK(waited);
  VT_CHECK(restarted);
  VT_CHECK(up);
}


// Review 3 (line): R-47 through the command desk, as every production caller submits. The
// desk read !line_up in the restart wait and refused every command kNotReady, so the
// master's R-47 branch was dead: an armed household could not disarm for 90 s.
VT_TEST(review3_desk_disarm_in_the_restart_wait_is_written) {
  Rig2 &r = *rig_new();
  r.boot();
  VT_CHECK(r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink && r.master().startup_success(); }, 90000));
  vcore::CommandFlags flags;
  flags.ha_arm = flags.ha_disarm = flags.ha_mute = flags.ha_panic = flags.ha_siren = true;
  vcore::CommandDesk desk(r.core->link().model, flags);
  Done arm;
  vcore::CommandRequest req;
  req.origin = vcore::Origin::kHaAction;
  req.command = vcore::Command::kArmAway;
  vcore::Outcome refused = vcore::Outcome::kOk;
  VT_CHECK(desk.submit(req, vcore::CommandDone{&Done::fn, &arm}, &refused) != 0);
  VT_CHECK(r.run_until([&] { return arm.calls == 1 && r.sim.arms == 1; }, 10000));
  r.run_for(5000);
  static const uint8_t kBad[] = {0x0D, 0xA5, 0x00, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43, 0x55, 0x0A};
  for (int i = 0; i < 5; i++) {
    r.sim.say(vcore::ByteView(kBad, sizeof(kBad)), r.sim.now() + 5);
    r.run_for(2000);
  }
  VT_CHECK(r.master().step() == vcore::MasterStep::kRestartWait);
  r.run_for(10000);
  VT_CHECK(r.master().step() == vcore::MasterStep::kRestartWait);
  Done dis;
  req.command = vcore::Command::kDisarm;
  refused = vcore::Outcome::kOk;
  const vcore::Ticket t = desk.submit(req, vcore::CommandDone{&Done::fn, &dis}, &refused);
  const bool written = r.run_until([&] { return r.sim.disarms == 1; }, 3000);
  std::printf("review3 R-47 via desk: ticket %u refused %d written %d\n", (unsigned) t, (int) refused, (int) written);
  VT_CHECK(t != 0);
  VT_CHECK(written);
}


// Review 3 (line): the clock write keeps pyvisonic's waits: DOWNLOAD_TIME 0.5 s, SETTIME 1.0 s
// (py_types_sending.py:53 and :57). They were 150 ms apart.
VT_TEST(review3_clock_write_keeps_the_upstream_waits) {
  Rig2 &r = *rig_new();
  r.sim.clock_s = 1773480413 - 3600;
  r.clock.wall_time.valid = true;
  r.clock.wall_time.unix_s = 1773480413;
  r.cfg.time_sync = true;
  r.boot();
  VT_CHECK(r.run_until([&] { return r.sim.time_writes >= 1 && r.sim.time_write_to_exit_ms >= 0; }, 600000));
  std::printf("review3 clock write: login to 46 %lld ms, 46 to EXIT %lld ms\n", (long long) r.sim.login_to_time_write_ms,
              (long long) r.sim.time_write_to_exit_ms);
  VT_CHECK(r.sim.login_to_time_write_ms >= 500);
  VT_CHECK(r.sim.time_write_to_exit_ms >= 1000);
}


// Review 3 (line): while the panel's clock offset is unknown the master polls set 0 every 10
// ticks. Every rota tick for set 2 is a multiple of 10, so set 2 (zone open/close, tamper
// activity) was replaced by set 0 and never polled. The rota set is now added as well.
VT_TEST(review3_time_poll_does_not_starve_set_2) {
  Rig2 &r = *rig_new();
  r.sim.clock_s = 1773480413 - 3600;
  r.clock.wall_time.valid = true;
  r.clock.wall_time.unix_s = 1773480413;
  r.cfg.time_sync = false;
  r.boot();
  VT_CHECK(r.run_until([&] { return r.state().mode() == vcore::MasterMode::kPowerlink && r.master().startup_success(); }, 90000));
  const int a0 = r.sim.openclose_asked;
  r.run_for(600000);
  std::printf("review3 time poll: set-2 requests in 10 min with the offset unknown %d\n", r.sim.openclose_asked - a0);
  VT_CHECK(r.sim.openclose_asked - a0 >= 2);
}

#endif
