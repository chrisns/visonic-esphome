# How `make check` is scheduled

`make check` runs in two phases (`mk/checkperf.mk`):

1. **The wide phase.** Every target of check whose verdict does not depend on time, `CHECK_J`
   (default 4) at a time. The ESPHome builds run one after another in `CHECK_ESPHOME`, because
   they share `tests/esphome/build` (`net_fence.dylib`, the secrets, the logs) and some share a
   node (`layout-proof` compiles `vcore-host` and `vcore-esp32` again). The emulator image is
   built first, so that its run under QEMU (`emu-heap`, guest time from `-icount`, so host load
   does not change its verdict) overlaps the other builds. The mutant harnesses run
   `VT_MUTANT_JOBS` mutants at once (default 4 in check, 1 when run by hand).
2. **The quiet phase.** The targets in `CHECK_QUIET`, one at a time, in the order of the serial
   run, after the wide phase has ended. These are the live runs against the mocks (the loop
   gate and the mock panel's byte timing), the stall tests on real threads, the TCP adapter's
   timeouts and Home Assistant's contract runs.

Nothing changes what a target does (a later change split the cloud rig's build out of `phase4-e2e` into `cloud-rig`; see below). The order comes from order-only prerequisites, and only
when `check`, `check-wide` or `quick` is the goal, so `make stall-gate` alone behaves as before.
`make check CHECK_SERIAL=1` is the old serial run.

| Goal | What it runs |
|---|---|
| `make check` | both phases |
| `make check-wide` | the wide phase only |
| `make quick` | every native configuration, the gates read off the sanitizer suite, the generator, the HTTPS hand-off under ThreadSanitizer, the surface's suites, two instruments, the plan check. No ESPHome build, no live run, no mutant |
| `make check-plan` | the plan tool's tests, then `plan.py verify` |

## Measurements (19 and 20 Dec 2026, this Mac shared with five other builds, load 10 to 140)

| What | Before | After |
|---|---|---|
| wide phase, every build directory removed first | 96.4 min (`make check-wide CHECK_SERIAL=1 VT_MUTANT_JOBS=1`: one target and one mutant at a time, load 5 to 25; mutants 48.6 min, phase4-mutants 13.9 min) | 21.4 min (`make check-wide`, CHECK_J=4, VT_MUTANT_JOBS=4, load 10 to 140) |
| `make quick`, native build directories removed first | (no such goal) | 2.1 min; 1.5 min warm |
| the quiet phase | not run here: its commands and order did not change | the same, about 50 min, derived from artefact times of serial runs in the main tree (fixt-gate alone is about 25 min) |

So a whole `make check` goes from about 145 min to about 70 min on this Mac (the quiet phase is
derived, not measured). The quiet phase is now most of what is left.

The longest chain of the wide phase is the native mutant harness (100 mutants, 19 min at four
at once on a loaded machine), started about 2 min in; the ESPHome lane ends earlier (19 min). make
3.81 queues a job that waits for a slot behind every job queued before it, so each link of the
ESPHome lane, and the mutants behind their generated table, wait for the short jobs queued
meanwhile: the lane holds about 10 min of builds. A higher CHECK_J or VT_MUTANT_JOBS shortens
both on a quieter machine. The quiet phase is the floor:
`fixt-gate` alone is about 25 min, its three scenarios each waiting out the 500 s limit.

## The proof that nothing was lost

`plan.py` reads what make itself would run (`make -n -B -i -d GOAL MAKE=:`), as pairs of a
target and one of its commands:

    python3 -B tools/checkperf/plan.py same 194047a          # check now against check at 194047a
    python3 -B tools/checkperf/plan.py commands               # every (target, command) of check
    python3 -B tools/checkperf/plan.py verify                 # the phases hold every target (make check-plan)

`same` exits 1 unless the two sets are identical. Against 194047a, the commit this work started
from, `diff` shows 527 commands then and 530 now. Nothing is lost. The differences are the
scheduler's own: `check-plan` (its tests, then `verify`), the line that ends the wide phase, and
`instrument-inventory`, whose list now also names `tools/checkperf` (its test files are run by
`check-plan`).

`verify` fails when a target that check reaches is in no phase, when a quiet target is reached
by the wide phase, when an order-only prerequisite pulls in work that the serial run does not
do, when a target runs an ESPHome build in the wide phase outside its lane, and when make drops
a circular dependency. `test_plan.py` plants each of those and requires the failure.

The order of commands is not compared: the phases change it on purpose. The item lists inside
scripts (mutant names, fuzz targets, scenarios) are not visible to make. The mutant harnesses
keep their lists and print their report in list order whatever `VT_MUTANT_JOBS` is.

## Timing a run

    make check-wide CHECKPERF_LOG=/abs/path/times.tsv
    python3 -B tools/checkperf/times.py /abs/path/times.tsv

In the phases every recipe line runs through `jobshell.sh`, which runs it as make would
(`/bin/bash -c`) and, with `CHECKPERF_LOG` set, logs its target, start, end and status.
`times.py` sums the log per target. For another goal:
`make SHELL='tools/checkperf/jobshell.sh $@' CHECKPERF_LOG=/abs/path/times.tsv test`.

`jobshell.sh` has a second job. GNU make 3.81 hands its job pipe to every child. A child of
an ESPHome build (the host build was compiling at the time) left the pipe non-blocking,
and the parallel make then stops with "read jobs pipe: Resource temporarily unavailable" (seen
in the first parallel run). A line that does not run make therefore gets neither the pipe nor
the job server words of MAKEFLAGS.

## The quiet phase (20 Dec 2026)

### Where its time went

From the artefact times of the night's full `make check` (59:40 wall, 6806 s user, 206% cpu; it
stopped at `fixt-gate`, so `fixt-log-scan`, `camera-e2e` and `camera-emu` did not run). The wide
phase ended at about 17 min; the quiet phase took the other 43.

| Quiet target | Wall (derived) | What waits |
|---|---|---|
| `fixt-gate` | 13.5 min | three integrated runs of about 270 s each, streaming a capture at 38400 baud with every cloud call stalled 15 s |
| `fixt-live` | 7.6 min | `fixt_status_flood` alone is 206 s: the master's 120 to 180 s of silence after a flood (MO-20) |
| `phase4-e2e` | 7.6 min | nine cloud rig scenarios of 30 to 90 s, after a build of the rig |
| `integ-e2e` | 5.3 min | `integ_film_streamed` (239 s) and `integ_strict` (80 s) |
| `tcp-link` to `stall-gate` | 5 min | the stall gate's eight runs, 11 to 28 s each |
| `phase3b-kill` | 2.7 min | the kill runs |
| the rest | about 2 min | `ha6-contract`, `log-scan`, `phase3b-live` (36 s), `fixh-package` (12 s) |

`tools/checktime` makes this repeatable: `tools/checktime targets LOG [--before OLD]` sums a
jobshell log per target and phase (and compares two), and `tools/checktime scenarios` lists the
wall time of every live run, read from the `wall_s` that `tests/e2e/runner.py` now writes into
each `verdict.json`.

### What changed

| Change | Before | After |
|---|---|---|
| `integ_gate_planted_stall` (in `fixt-gate`), the negative control of the integrated loop gate | 270 s: it ran on to the end of the capture after its stall at 90 s | 91 s, 3 runs (`loop_gate.end_when_caught`: the run ends once the gate holds its 20 reports and one breaks the 50 ms limit; the gate still judges every window logged, and the recipe still requires the gap among the reasons) |
| the cloud rig's build | in `phase4-e2e`, quiet (15 s on a loaded machine) | `cloud-rig`, a target of the wide phase; `phase4-e2e` only runs it |
| `camera-host`, an ESPHome compile | quiet | in the ESPHome lane (`CHECK_ESPHOME`), wide; `plan.py` now knows `tests/camera/build.sh` runs an ESPHome build, so it can only run in the lane |

So the quiet phase is about 3.5 min shorter. `plan.py diff e7da8cf` shows one command moved
(`tests/cloud_rig/build.sh`, from `phase4-e2e` to `cloud-rig`) and nothing lost.

`end_when_caught` cannot hide a fault: it ends a run only when the run has already failed on the
gap. `test_runner.py` holds it to scenarios that plant a stall and carry no pins.

### Not done, and why

- **The capture-streaming runs** (`integ_gate_tls_slow_15`, `integ_gate_https_stall_15`,
  `integ_film_streamed`) stream real files at 38400 baud against the mock panel's wall clock, with
  15 s stalls. A virtual clock would need the firmware, the mock panel and the mock cloud on one
  clock: not a night's work, and not something to rush.
- **`fixt_status_flood`** waits out the master's 120 to 180 s silence. Shortening it needs a
  test-only override of that window in the firmware, which then no longer tests the shipped value.
- **Quiet targets side by side.** Not tried: three stable runs of the whole quiet phase do not fit
  in a night on a shared machine, and the rule stands.
- **Unsteadiness seen.** The night's check failed in `fixt-gate`: `integ_gate_tls_slow_15` and
  `integ_gate_https_stall_15` logged `integration test: PASS` (about 269 s), so their pins for the
  F6 finding were not seen and the run failed. In earlier runs the same pins held. The finding
  comes and goes with load. The pins were left as they are: the finding is not known to be fixed.

## Considered and not done

- **ccache.** `tests/esphome/esphome.sh` turns it off because the host build's precompiled header
  and a shared cache do not mix (spike B2, H10). The native suites
  compile in under a minute each and run in parallel anyway.
- **Quiet targets side by side.** The quiet phase is most of the wall time (the two
  `integ_gate_*_15` scenarios of `fixt-gate` wait out their 500 s limit while their findings are
  pinned). Running them together would save the most, and is exactly what must not happen to
  a timing gate.
