#include "vt_sweep.h"

#include <cstdio>

namespace vt {

namespace {

constexpr int kMaxInstants = 256;

struct Probe {
  Rig *rig;
  SweepOutcome outcome;
};

void completed(void *ctx, Ticket ticket, Status status) {
  auto *probe = static_cast<Probe *>(ctx);
  probe->outcome.calls++;
  probe->outcome.status = status;
  probe->outcome.at = probe->rig->clock.now;
  VT_CHECK(ticket == probe->outcome.ticket);
}

void start(const SweepCase &sweep_case, Rig &rig, Probe *probe) {
  probe->rig = &rig;
  probe->outcome = SweepOutcome{};
  const Started started = sweep_case.start(rig, Completion{&completed, probe});
  probe->outcome.accepted = started.ok();
  probe->outcome.ticket = started.ticket;
  VT_CHECK(probe->outcome.calls == 0);  // never completes inside the call that starts it
}

void cancel(const SweepCase &sweep_case, Rig &rig, const Probe &probe) {
  if (probe.outcome.accepted && probe.outcome.calls == 0)
    sweep_case.cancel(rig, probe.outcome.ticket);
}

void settle(const SweepCase &sweep_case, Rig &rig, const Probe &probe) {
  rig.run();
  VT_CHECK(probe.outcome.calls == (probe.outcome.accepted ? 1 : 0));
  check_at_rest(rig);
  if (sweep_case.at_rest != nullptr)
    sweep_case.at_rest(rig);
}

// After a cancelled run the same rig must still do the operation properly.
void check_still_usable(const SweepCase &sweep_case, Rig &rig) {
  if (sweep_case.recover != nullptr)
    sweep_case.recover(rig);
  Probe again;
  start(sweep_case, rig, &again);
  VT_CHECK(again.outcome.accepted);
  rig.run();
  VT_CHECK(again.outcome.calls == 1 && again.outcome.status == Status::kOk);
  check_at_rest(rig);
  if (sweep_case.at_rest != nullptr)
    sweep_case.at_rest(rig);
}

}  // namespace

void run_sweep(const SweepCase &sweep_case, SweepTotals *totals) {
  static char where[96];
  static ms_t instants[kMaxInstants];
  int instant_count = 0;
  uint32_t straight_passes = 0;

  // 1. Straight through.
  {
    std::snprintf(where, sizeof(where), "%s | straight", sweep_case.name);
    g_where = where;
    FramePool::reset_stats();
    Rig rig;
    if (sweep_case.arrange != nullptr)
      sweep_case.arrange(rig);
    Probe probe;
    start(sweep_case, rig, &probe);
    while (rig.step()) {
      if (instant_count < kMaxInstants && (instant_count == 0 || instants[instant_count - 1] != rig.clock.now))
        instants[instant_count++] = rig.clock.now;
      if (rig.passes > 100000)
        break;
    }
    VT_CHECK(rig.passes <= 100000);
    straight_passes = rig.passes;
    settle(sweep_case, rig, probe);
    if (sweep_case.verify != nullptr)
      sweep_case.verify(rig, probe.outcome);
    if (FramePool::stats().high_water > totals->pool_high_water)
      totals->pool_high_water = FramePool::stats().high_water;
    if (FramePool::stats().largest_request > totals->largest_frame)
      totals->largest_frame = FramePool::stats().largest_request;
  }

  // 2. Cancel right after each loop pass (0 passes: cancel before anything has run).
  for (uint32_t cut = 0; cut <= straight_passes; cut++) {
    std::snprintf(where, sizeof(where), "%s | cancel after pass %u", sweep_case.name, static_cast<unsigned>(cut));
    g_where = where;
    Rig rig;
    if (sweep_case.arrange != nullptr)
      sweep_case.arrange(rig);
    Probe probe;
    start(sweep_case, rig, &probe);
    for (uint32_t i = 0; i < cut && rig.step(); i++) {
    }
    cancel(sweep_case, rig, probe);
    settle(sweep_case, rig, probe);
    check_still_usable(sweep_case, rig);
    totals->cancel_runs++;
  }

  // 3. Cancel just before the pass at each instant: the clock is there, nothing has run yet.
  for (int i = 0; i < instant_count; i++) {
    std::snprintf(where, sizeof(where), "%s | cancel at t=%llu", sweep_case.name,
                  static_cast<unsigned long long>(instants[i]));
    g_where = where;
    Rig rig;
    if (sweep_case.arrange != nullptr)
      sweep_case.arrange(rig);
    Probe probe;
    start(sweep_case, rig, &probe);
    ms_t next = 0;
    while (rig.next_time(&next) && next < instants[i])
      rig.step();
    rig.clock.now = instants[i];
    cancel(sweep_case, rig, probe);
    settle(sweep_case, rig, probe);
    check_still_usable(sweep_case, rig);
    totals->cancel_runs++;
  }

  totals->cases++;
  g_where = "";
}

}  // namespace vt
