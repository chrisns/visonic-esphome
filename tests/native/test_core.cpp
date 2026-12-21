// The Core's entry points: order inside a loop pass, time, the work budget, and what
// happens when a caller breaks the rules.
#include "vc_core.h"
#include "vt.h"
#include "vt_rig.h"

using namespace vcore;

namespace {

struct Count {
  int fired = 0;
};
void bump(void *ctx) { static_cast<Count *>(ctx)->fired++; }

Task<uint32_t> add_one(uint32_t value) { co_return value + 1; }

// An operation that never waits: it would hog the loop if nothing bounded it.
Root spin(OpTable::Slot *slot, uint32_t rounds, uint32_t *out) {
  uint32_t total = 0;
  for (uint32_t i = 0; i < rounds; i++) {
    Result<uint32_t> next = co_await add_one(total);
    if (!next.ok()) {
      slot->result = next.status;
      co_return;
    }
    total = next.value;
  }
  *out = total;
  slot->result = Status::kOk;
}

// An operation that polls with a sleep that is always due. It never gives the loop a
// reason to wait, and each of its awaits has its answer at once (review finding 1).
Root poll(OpTable::Slot *slot, Executor *exec, uint32_t rounds, uint32_t *turns) {
  for (uint32_t i = 0; i < rounds; i++) {
    co_await SleepUntil(exec->now());
    (*turns)++;
  }
  slot->result = Status::kOk;
}

struct Done {
  int calls = 0;
  Status status = Status::kFailed;
};
void done_cb(void *ctx, Ticket, Status status) {
  auto *done = static_cast<Done *>(ctx);
  done->calls++;
  done->status = status;
}

#if !VCORE_OBSERVER
// A broken adapter: it calls back into the core from inside the core's own transmit.
void reentering_tap(void *rig_ptr, ms_t at, ByteView) {
  auto *rig = static_cast<vt::Rig *>(rig_ptr);
  const uint8_t echo = SelfTest::kEcho;
  rig->core.on_bytes(Dir::kFromPanel, ByteView(&echo, 1), at);
  rig->core.tick(at);
}
#endif

}  // namespace

VT_TEST(core_time_follows_its_entry_points_and_never_runs_back) {
  vt::Rig rig;
  VT_CHECK(rig.core.now() == vt::Rig::kStart);
  rig.core.tick(2000);
  rig.core.on_bytes(Dir::kFromPanel, ByteView(), 1500);  // an older time is ignored
  VT_CHECK(rig.core.now() == 2000);
  HttpsResult result;
  rig.core.on_https_done(0, result, 2500);
  VT_CHECK(rig.core.now() == 2500);
  rig.core.on_tcp(TcpEvent::kClosed, ByteView(), 3000);
  VT_CHECK(rig.core.now() == 3000 && rig.core.stats().tcp_events == 1);
  rig.core.tick(0x100000000ull + 5);  // past 32 bits of milliseconds (49.7 days)
  VT_CHECK(rig.core.now() == 0x100000005ull);
  VT_CHECK(rig.core.stats().entries == 6 && rig.core.stats().reentered == 0);
}

VT_TEST(core_is_idle_and_has_nothing_to_wake_for_at_rest) {
  vt::Rig rig;
  ms_t next = 0;
  VT_CHECK(rig.core.idle() && !rig.core.next_wake(&next));
  Count count;
  Timer timer;
  rig.core.timers().arm_in(timer, 250, &bump, &count);
  VT_CHECK(rig.core.next_wake(&next) && next == vt::Rig::kStart + 250);
  rig.run();
  VT_CHECK(count.fired == 1 && rig.clock.now == vt::Rig::kStart + 250 && !rig.core.next_wake(&next));
  vt::check_at_rest(rig);
}

VT_TEST(timers_run_only_in_tick_and_at_most_a_budget_per_tick) {
  vt::Rig rig;
  Count count;
  Timer timers[40];
  for (Timer &timer : timers)
    rig.core.timers().arm_in(timer, 10, &bump, &count);
  rig.clock.now += 10;
  rig.core.on_bytes(Dir::kFromPanel, ByteView(), rig.clock.now);  // input does not run timers
  VT_CHECK(count.fired == 0);
  rig.core.tick(rig.clock.now);
  VT_CHECK(count.fired == static_cast<int>(kMaxTimersPerEntry));  // the rest wait for the next tick
  VT_CHECK(rig.core.stats().over_budget == 1 && rig.core.stats().max_timers == kMaxTimersPerEntry);
  ms_t next = 0;
  VT_CHECK(rig.core.next_wake(&next) && next == rig.clock.now);  // "now": there is work left
  rig.core.tick(rig.clock.now);
  rig.core.tick(rig.clock.now);
  VT_CHECK(count.fired == 40 && rig.core.stats().over_budget == 2);
  VT_CHECK(!rig.core.next_wake(&next));
}

VT_TEST(an_operation_that_never_waits_is_spread_over_ticks) {
  vt::Rig rig;
  Done done;
  uint32_t total = 0;
  OpTable::Slot *slot = rig.core.ops().claim(Completion{&done_cb, &done});
  VT_CHECK(slot != nullptr);
  VT_CHECK(rig.core.ops().launch(slot, spin(slot, 100, &total)).ok());  // 201 coroutine steps
  rig.core.tick(rig.clock.now);
  VT_CHECK(done.calls == 0 && !rig.core.idle());
  VT_CHECK(rig.core.stats().max_steps == kMaxStepsPerEntry && rig.core.stats().over_budget == 1);
  int ticks = 1;
  ms_t next = 0;
  while (rig.core.next_wake(&next) && ticks < 100) {
    VT_CHECK(next == rig.clock.now);  // no time has to pass, only loop passes
    rig.core.tick(rig.clock.now);
    ticks++;
  }
  VT_CHECK(done.calls == 1 && done.status == Status::kOk && total == 100);
  VT_CHECK(ticks == 7);  // 201 steps in portions of 32
  VT_CHECK(rig.core.stats().max_steps == kMaxStepsPerEntry && rig.core.idle());
  VT_CHECK(FramePool::stats().in_use == 0);
}

VT_TEST(an_operation_whose_awaits_finish_at_once_is_spread_over_ticks) {
  vt::Rig rig;
  Done done;
  uint32_t turns = 0;
  OpTable::Slot *slot = rig.core.ops().claim(Completion{&done_cb, &done});
  VT_CHECK(slot != nullptr);
  VT_CHECK(rig.core.ops().launch(slot, poll(slot, &rig.core.executor(), 200, &turns)).ok());  // 201 steps
  rig.core.tick(rig.clock.now);
  // One entry point, one budget: the loop did not run to its end inside it.
  VT_CHECK(done.calls == 0 && turns < kMaxStepsPerEntry && !rig.core.idle());
  VT_CHECK(rig.core.stats().max_steps == kMaxStepsPerEntry && rig.core.stats().over_budget == 1);
  int ticks = 1;
  ms_t next = 0;
  while (rig.core.next_wake(&next) && ticks < 100) {
    rig.core.tick(rig.clock.now);
    ticks++;
  }
  VT_CHECK(done.calls == 1 && done.status == Status::kOk && turns == 200);
  VT_CHECK(ticks == 7);  // 201 steps in portions of 32
  VT_CHECK(rig.core.stats().max_steps == kMaxStepsPerEntry && rig.core.idle());
  VT_CHECK(FramePool::stats().in_use == 0);
}

#if !VCORE_OBSERVER
VT_TEST(a_call_from_inside_an_entry_point_is_ignored_and_counted) {
  vt::Rig rig;
  rig.set_on_tx(&reentering_tap, &rig);
  Done done;
  VT_CHECK(rig.core.self_test().start(Completion{&done_cb, &done}, true).ok());
  rig.run();
  // The tap pushed an echo from inside transmit. Had the core taken it, the operation
  // would have passed. It was refused, so the operation saw no echo.
  VT_CHECK(done.calls == 1 && done.status == Status::kTimeout);
  VT_CHECK(rig.core.stats().reentered == 4);  // two calls for the probe, two for the release
}

VT_TEST(destroying_the_core_ends_operations_without_calling_back) {
  // The Core under test is a second one on the rig's doubles, so that the serial double
  // outlives it and shows what the destructor itself sent.
  vt::Rig rig;
  Done done;
  {
    Core core(rig.core.ports());
    core.tick(rig.clock.now);
    VT_CHECK(core.self_test().start(Completion{&done_cb, &done}, true).ok());
    for (int pass = 0; pass < 4; pass++) {  // the probe is out and the operation waits for its echo
      core.tick(rig.clock.now);
      rig.clock.now += 16;
    }
    VT_CHECK(core.self_test().holds_line() && FramePool::stats().in_use == 1);
    VT_CHECK(rig.serial.count_sent(SelfTest::kProbe) == 1 && rig.serial.count_sent(SelfTest::kRelease) == 0);
  }  // ~Core, with the operation in hand. Nothing is done by hand first
  VT_CHECK(rig.serial.count_sent(SelfTest::kRelease) == 1);  // the guard ran: the line was released
  VT_CHECK(done.calls == 0 && FramePool::stats().in_use == 0);
}

#endif

VT_TEST(core_destructor_frees_every_frame) {
  Done done;
  {
    vt::Rig rig;
    VT_CHECK(rig.core.self_test().start(Completion{&done_cb, &done}, false).ok());
    rig.run_cadence(vt::Rig::kStart + 16);
    VT_CHECK(FramePool::stats().in_use == 1);
  }  // ~Core with an operation in hand
  VT_CHECK(done.calls == 0 && FramePool::stats().in_use == 0);
}

VT_TEST(the_operation_table_is_destroyed_before_the_roles_its_guards_refer_to) {
  // A guard of an operation refers to the role that started it. Members are destroyed in
  // the reverse of their order in the class, and a later member has the higher address.
  // So the table must come after every role: then ~Core ends the operations, and runs
  // their guards, while the roles are still whole. This is what the test above cannot
  // see for itself: a guard that runs on a dead role still sends its bytes.
  vt::Rig rig;
  const auto address = [](const void *member) { return reinterpret_cast<uintptr_t>(member); };
  VT_CHECK(address(&rig.core.ops()) > address(&rig.core.self_test()));
  VT_CHECK(address(&rig.core.ops()) > address(&rig.core.https()));
  VT_CHECK(address(&rig.core.ops()) > address(&rig.core.executor()));  // and it needs the executor alive
}
