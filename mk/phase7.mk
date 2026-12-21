# Phase 7: robustness. Included at the end of the repo Makefile.
#
#   make stall-gate-planted  the gap's negative control: two gate runs with an 80 ms stall planted on
#                            the loop thread (spinning, then blocking). Each must fail at its first
#                            attempt, caught by the gap check. `make stall-gate` runs it first
#   make stall-gate-loaded   ROUNDS (default 20) full `make stall-gate` runs in a row under artificial
#                            load, with the host program's timers waking late on purpose. Not part of
#                            check: about an hour
#   make failure-modes       the failure-mode table (tests/failure_modes/table.json) against the native
#                            suite: every ready row's tests passed, every pending row says what it waits for
#   make soak                60 simulated days of the core from just below 2^32 ms, a counting allocator,
#                            the core's log sink scanned; then three planted controls that must fail
#   make log-scan            the host program's DEBUG logs of an e2e boot run and of the gate runs,
#                            scanned for every encoding of the fixture codes; the scanner's own tests
#   make emu-build           the esp32dev image for Espressif's QEMU (tests/esphome/vcore-emu.yaml)
#   make emu-heap            that image under QEMU against the mock panel, measured from inside;
#                            fails on the heap, stack and loop gates of tests/emu/run_emu.py. Not
#                            part of check: several minutes, and it needs Espressif's QEMU
#                            (qemu-system-xtensa on PATH, or VCORE_QEMU)
#   make phase7              the parts of all this that `make check` runs
#
# Design and results: the Phase 7 report.

P7_PLANTED := gate_stall_80_spin gate_stall_80_sleep
ROUNDS ?= 20

.PHONY: stall-gate-planted stall-gate-loaded failure-modes soak log-scan emu-build emu-heap phase7

stall-gate-planted: host-build
	@mkdir -p $(E2E)/build
	@for scenario in $(P7_PLANTED); do \
	  if $(PYRUN) $(E2E)/runner.py $(E2E)/scenarios/$$scenario.json --out $(E2E)/build/$$scenario > $(E2E)/build/$$scenario.txt 2>&1; then \
	    echo "stall-gate-planted: $$scenario PASSED: an 80 ms stall on the loop thread went unseen" >&2; exit 1; fi; \
	  $(PYRUN) $(E2E)/runner.py --expect-planted-stall 80 $(E2E)/build/$$scenario || exit 1; \
	done

# The planted stalls run with every stall gate.
stall-gate: stall-gate-planted

stall-gate-loaded: host-build
	$(E2E)/loaded_gate.sh $(ROUNDS)

# robust: the rows about the TCP adapter on lwIP and the panel UART are judged on the models' output
# (lwip-model, uart-model).
failure-modes: test-san lwip-model uart-model
	@cd tests/failure_modes && $(PIPEFAIL) $(PYRUN) -m unittest -q test_check 2>&1 | tail -1
	@cat $(B)/san/out.txt $(B)/lwip/out.txt $(B)/uart/out.txt > $(B)/failure-modes-out.txt
	@$(PYRUN) tests/failure_modes/check.py tests/failure_modes/table.json $(B)/failure-modes-out.txt $(NT)/test_failure_modes.cpp $(NT)/test_fixt.cpp $(NT)/test_robust.cpp

# The soak: its own binary (its counting allocator replaces operator new for the whole program),
# under the sanitizers, from the core's sources and the suite's doubles and fixture reader.
SOAK := $(B)/soak/soak
$(B)/soak/soak_needles.inc: tests/logscan/scan.py
	@mkdir -p $(@D)
	$(PYRUN) tests/logscan/scan.py --c-needles > $@
# fixt (test review F6): and the scripted panel, for the integrated core the soak now runs.
$(SOAK): $(B)/soak/soak_needles.inc tests/soak/soak.cpp $(CORE_SRC) $(CORE_HDR) $(NT)/vt.cpp $(NT)/vt_stubs.cpp $(NT)/vt_jsonl.cpp $(NT)/vt_panel_sim.cpp $(TEST_HDR) $(GEN_FULL) mk/phase7.mk
	@mkdir -p $(@D)
	$(LLVM)/clang++ $(STD) $(WARN) -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer \
	  $(INC) -I$(B)/soak $(CORE_SRC) $(NT)/vt.cpp $(NT)/vt_stubs.cpp $(NT)/vt_jsonl.cpp $(NT)/vt_panel_sim.cpp tests/soak/soak.cpp $(GEN_FULL) -o $@

soak: $(SOAK)
	$(PIPEFAIL) ASAN_OPTIONS=detect_leaks=1 $(SOAK) | tee $(B)/soak/out.txt | grep -E '^soak'
	@for control in leak logleak stall32 silent; do \
	  if ASAN_OPTIONS=detect_leaks=0 $(SOAK) --control $$control > $(B)/soak/control-$$control.txt 2>&1; then \
	    echo "soak: the planted control '$$control' PASSED: a check of the soak cannot fail" >&2; exit 1; fi; \
	  grep -q 'soak: FAILED' $(B)/soak/control-$$control.txt || { echo "soak: control '$$control' failed for no stated reason" >&2; exit 1; }; \
	done
	@echo "soak: 60 days passed; the planted leak, log leak, stall after 2^32 and silent log sink each failed it"

# The scan of the programs' own logs, at DEBUG (the highest level rule R3 allows): the host
# program's own self-tests (run_host.sh, whose secrets self-test compares the build's codes),
# the panel link (baud changes against the mock panel), an e2e boot run, and whatever gate and
# emulator runs left behind.
LOG_SCAN_RUN := $(E2E)/build/log-scan-boot
log-scan: stall-host panel-link
	@cd tests/logscan && $(PIPEFAIL) $(PYRUN) -m unittest -q test_scan 2>&1 | tail -1
	$(PYRUN) $(E2E)/runner.py $(E2E)/scenarios/boot.json --out $(LOG_SCAN_RUN)
	$(PYRUN) tests/logscan/scan.py $(LOG_SCAN_RUN)/firmware.log $(ET)/build/host-*.log $(ET)/build/panel-link/host.log \
	  $(wildcard $(E2E)/build/gate_*/firmware.log) $(wildcard tests/emu/build/uart0.log)

emu-build:
	$(ET)/esphome.sh compile vcore-emu.yaml

emu-heap: emu-build
	$(PYRUN) tests/emu/run_emu.py --seconds 2400
	@# The gates must be able to fail: the same log judged against a heap gate it cannot meet.
	@rc=0; $(PYRUN) tests/emu/run_emu.py --rejudge tests/emu/build --min-free-heap 100000000 > /dev/null 2>&1 || rc=$$?; \
	  [ $$rc -eq 1 ] || { echo "emu-heap: the heap gate did not fail against an impossible floor" >&2; exit 1; }
	$(PYRUN) tests/logscan/scan.py tests/emu/build/uart0.log

# The new instruments' own tests are counted by `make instruments` (instrument-inventory).
INVENTORY += tests/failure_modes:failure-modes tests/logscan:log-scan

phase7: stall-gate-planted failure-modes soak log-scan

check: phase7
