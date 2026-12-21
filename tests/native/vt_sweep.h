#pragma once
// The cancel sweep: the generic test every operation gets (coroutine rule 13).
//
// A case says how to arrange the stubs, how to start the operation and how to cancel it.
// The driver then plays it:
//   1. straight through, with the case's own checks and the at-rest invariants;
//   2. once per loop pass of that run, cancelling the operation right after that pass;
//   3. once per distinct instant of that run, cancelling just before the pass at that
//      instant.
// After every cancelled run: the operation completed exactly once, the rig is at rest
// (vt_rig.h: nothing in hand, no timer armed, no frame in use, nothing sent with no
// operation in hand), and the same operation started again with the faults off ends kOk.

#include "vt_rig.h"

namespace vt {

struct SweepOutcome {
  bool accepted = false;
  Ticket ticket = 0;
  int calls = 0;  // times the completion ran
  Status status = Status::kOk;
  ms_t at = 0;
};

struct SweepCase {
  const char *name;
  // Script the stubs for this case: replies, faults, delays. May be nullptr.
  void (*arrange)(Rig &rig);
  // Start the operation under test.
  Started (*start)(Rig &rig, Completion done);
  void (*cancel)(Rig &rig, Ticket ticket);
  // Checks of the straight run. May be nullptr.
  void (*verify)(Rig &rig, const SweepOutcome &outcome);
  // Extra invariants at rest, after any run. May be nullptr.
  void (*at_rest)(Rig &rig);
  // Switch every fault off so that a fresh operation must succeed. May be nullptr.
  void (*recover)(Rig &rig);
};

struct SweepTotals {
  int cases = 0;
  int cancel_runs = 0;
  uint32_t pool_high_water = 0;
  uint32_t largest_frame = 0;
};

void run_sweep(const SweepCase &sweep_case, SweepTotals *totals);

}  // namespace vt
