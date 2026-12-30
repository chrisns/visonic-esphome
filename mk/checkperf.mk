# How `make check` runs its targets: in two phases, so that it takes less time and the timing
# gates still run on a quiet machine. Included last by the Makefile. tools/checkperf/README.md
# has the measurements.
#
#   make check        1. the wide phase: every target of check that times nothing, CHECK_J
#                        (default 4) at a time. The ESPHome builds run one at a time, in the
#                        order of the serial run: they share build directories and files under
#                        tests/esphome. The mutant harnesses run VT_MUTANT_JOBS mutants at once.
#                     2. the quiet phase: the targets whose verdict depends on time (CHECK_QUIET),
#                        one at a time, in the order of the serial run, after the wide phase has
#                        ended and with nothing else of check running
#                     The commands are those of the serial run, every one of them (plan.py same).
#   make check-wide   phase 1 only
#   make quick        the most valuable subset in a few minutes: every native configuration, the
#                     gates read off the sanitizer suite, the generator, the HTTPS hand-off under
#                     ThreadSanitizer, the surface's suites, the fixtures. No ESPHome build, no
#                     live run, no mutant
#   make check-plan   every target that check reaches is in one phase, and the quiet ones in no
#                     other; a target that is not placed fails it (tools/checkperf/plan.py verify)
#   make check CHECK_SERIAL=1   the old way: one target at a time, in the serial order
#
# Nothing here changes what a target does. Order-only prerequisites (after `|`) give the order,
# and only when check, check-wide or quick is the goal: `make stall-gate` alone is as before.

CHECK_J ?= 4
# What each mutant harness runs at once in the wide phase (tests/native/mutants.py, the Phase 4
# list, tests/ha6/mutants.py), and how many compilers they may start in all.
VT_MUTANT_JOBS ?= 4
VT_MUTANT_COMPILERS ?= 4

# The timing-sensitive targets, in the order of the serial run. Each waits for the one before,
# the first for the whole wide phase. Live runs against the mocks (loop gate, byte timing), the
# stall tests on real threads, the TCP adapter's timeouts, and Home Assistant's contract runs.
CHECK_QUIET := tcp-link stall-host panel-link e2e-tests stall-gate-planted stall-gate ha6-contract log-scan \
  integ-e2e phase3b-live phase4-e2e fixh-package phase3b-kill fixt-live fixt-gate fixt-log-scan \
  camera-e2e camera-ha-proxy camera-emu home-component emu-home emu-full

# The ESPHome builds, one at a time: they share tests/esphome/build (net_fence.dylib, the
# secrets, the logs) and some share a node (layout-proof compiles vcore-host and vcore-esp32
# again). The emulator image first, so that its long run under QEMU overlaps the rest; then
# the order of the serial run.
CHECK_ESPHOME := emu-build host-build validate secrets-proof layout-proof esp32 observer-builds maps-proof \
  ha6-host ha6-size integ-host integ-esp32 phase3b-host emu-net-build camera-host home-host emu-home-build

# Targets of the wide phase that only read an ESPHome build that is finished by then.
CHECK_ESPHOME_READERS := size fixc-tls emu-heap

# Every target of check that is not quiet. The quiet targets' own prerequisites are among them.
# make starts prerequisites from the left as job slots free up, so the longest chains come
# first: the ESPHome lane (and the emulator run behind its first build), the mutants, the
# instruments; the short native work fills the slots in between.
CHECK_WIDE := require-reference check-plan $(CHECK_ESPHOME) emu-heap mutants phase4-mutants instruments \
  test mapgen-test tsan size fixc-tls make-selftest phase2 ha6 phase3 phase3b phase4 failure-modes soak \
  phase5 integ fixc fixh-jobs gap-coverage inventory-planted eprom-vectors ha-migrate-live cloud-rig home-san

QUICK := require-reference test mapgen-test tsan phase3 phase3b phase4 phase5 integ fixc failure-modes \
  gap-coverage ha6-san ha6-hostlike ha6-lean ha6-riscv inst-fixtures inst-mock-panel check-plan eprom-vectors

.PHONY: check-wide check-plan quick

check-wide: $(CHECK_WIDE)
	@echo "make check: the wide phase passed; the quiet phase runs next, one target at a time"

quick: $(QUICK)
	@echo "make quick: passed (no ESPHome build, no live run, no mutant: make check runs those)"

# The plan's own tests (each planted mistake must fail it, a clean build directory builds in
# one run), then the plan of this tree.
check: check-plan
check-plan: | $(INST)
	@$(call run-unittest-dir,tools/checkperf,checkperf)
	@$(PYRUN) tools/checkperf/plan.py verify

INVENTORY += tools/checkperf:check-plan

# layout-proof reads the sanitizer suite. The serial run built it first; CHECK_WIDE puts the
# ESPHome lane first, so the edge holds with CHECK_SERIAL=1 too.
ifneq ($(filter check check-wide quick,$(MAKECMDGOALS)),)
layout-proof: | $(B)/san/suite
endif

# The order, only for the goals that run phases. CHECKPERF_DRY is set by plan.py, which reads
# the order with make -n and needs no job slots.
ifneq ($(filter check check-wide quick,$(MAKECMDGOALS)),)
ifeq ($(CHECK_SERIAL),)
ifeq ($(CHECKPERF_DRY),)
MAKEFLAGS += -j$(CHECK_J)
# Each recipe line through tools/checkperf/jobshell.sh: /bin/bash -c as before, but a line that
# does not run make does not get make's job pipe (make 3.81 stops when a child leaves that pipe
# non-blocking, as an ESPHome build did). With CHECKPERF_LOG=/abs/file it
# also logs each line's time for tools/checkperf/times.py.
SHELL = $(CURDIR)/tools/checkperf/jobshell.sh $@
endif
export VT_MUTANT_JOBS VT_MUTANT_COMPILERS
# order-chain a b c: b waits for a, c for b.
order-chain = $(if $(word 2,$(1)),$(eval $(word 2,$(1)): | $(word 1,$(1)))$(call order-chain,$(wordlist 2,$(words $(1)),$(1))))
$(call order-chain,$(CHECK_ESPHOME))
$(call order-chain,check-wide $(CHECK_QUIET))
# Orders that the serial run gave by its left-to-right walk and that a parallel run must state:
#   test-observer's positive control reads the sanitizer suite's symbols, and skips itself when
#   the suite is not built yet; layout-proof reads that suite too; differential reads the corpora
#   that fuzz-smoke writes.
test-observer: | $(B)/san/suite
differential: | fuzz-smoke
# check-plan's dry runs execute the lines that name $(MAKE) (as `:`), which truncates the files
# that make-selftest and inventory-planted write and then read. They run after it.
make-selftest inventory-planted: | check-plan
# Not for correctness: the three longest instrument runs (about 6, 3 and 1 min) would take job
# slots the moment the build starts, while the mutant harnesses still wait for the generated
# table and the emulator run for its image. They wait for those, so the long chains start first.
inst-mock-cloud inst-exporter inst-oracle: | emu-build $(GEN_FULL) $(MAP_EXPECT)
endif
endif
