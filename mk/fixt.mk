# fixt: the repairs of test review 2 (the firmware's test review). Included at the end of
# the Makefile.
#
#   make fixt-live      the master's recovery paths that the parity walk leaves unjudged (F3),
#                       live against the strict mock panel in its firmware profile: alarms
#                       reported by B0 3B and B0 13 (MO-35), a login answered "retry" (MO-31),
#                       a login not answered (MO-32), a status flood (MO-20, BR-22)
#   make gap-coverage   every pinned trace gap names its design rule and what judges it
#                       instead (tests/gaps/coverage.json), checked against the suite's output
#   make fixt-gate      the stall gate on the integrated firmware (F6): the build of
#                       tests/esphome/vcore-host-integ.yaml, master, cloud side and config
#                       engine, streaming a capture while the mock cloud's TLS starts 15 s late
#                       or its replies are held back 15 s; then the planted 80 ms stall, which
#                       must fail it on the loop gate
#   make fixt-log-scan  the firmware logs of every live run that logs in, arms, posts or
#                       writes (the master runs, the integration runs, the kill runs, the
#                       integrated gate), scanned for the fixture codes. A missing or empty log
#                       fails it
#   make inventory-planted  a test file that no target runs fails instrument-inventory
#
# Also: phase3b-kill, phase4-mutants and emu-heap are now part of `make check` (F9), the
# soak runs the integrated core (mk/phase7.mk), and log-scan waits for the gate runs it reads.

FIXT_LIVE := fixt_alarm_by_b0_3b fixt_alarm_by_b0_13 fixt_login_retry_answer fixt_login_not_answered fixt_status_flood
FIXT_GATE := integ_gate_tls_slow_15 integ_gate_https_stall_15
FIXT_GATE_PLANTED := integ_gate_planted_stall

.PHONY: fixt-live gap-coverage fixt-gate fixt-log-scan inventory-planted fixt

fixt-live: phase3b-host
	@fail=0; for n in $(FIXT_LIVE); do \
	  rm -rf $(E2E)/build/$$n; \
	  if $(PY) -B $(E2E)/runner.py $(E2E)/scenarios/$$n.json --program $(abspath $(P3B_PROGRAM)) --out $(E2E)/build/$$n; \
	  then echo "fixt-live: $$n: pass"; else echo "fixt-live: $$n: FAIL"; fail=1; fi; done; exit $$fail

gap-coverage: test-san
	@cd tests/gaps && $(PIPEFAIL) $(PYRUN) -m unittest -q test_check 2>&1 | tail -1
	@$(PYRUN) tests/gaps/check.py tests/gaps/coverage.json $(NT)/test_master3b.cpp $(B)/san/out.txt mk

# The negative control first: a stall planted on the loop thread must fail the gate, on the gap.
fixt-gate: integ-host
	@mkdir -p $(E2E)/build
	@for n in $(FIXT_GATE_PLANTED); do rm -rf $(E2E)/build/$$n; \
	  if $(PY) -B $(E2E)/runner.py $(E2E)/scenarios/$$n.json --program $(abspath $(INTEG_PROGRAM)) --out $(E2E)/build/$$n > $(E2E)/build/$$n.txt 2>&1; then \
	    echo "fixt-gate: $$n PASSED: an 80 ms stall on the loop thread of the integrated firmware went unseen" >&2; exit 1; fi; \
	  grep -q 'loop gate: the largest gap between loop passes was' $(E2E)/build/$$n/verdict.json \
	    || { echo "fixt-gate: $$n failed, but not on the loop gate's gap" >&2; cat $(E2E)/build/$$n.txt >&2; exit 1; }; \
	  echo "fixt-gate: $$n: the planted stall failed the gate, on the gap"; done
	@fail=0; for n in $(FIXT_GATE); do rm -rf $(E2E)/build/$$n; \
	  if $(PY) -B $(E2E)/runner.py $(E2E)/scenarios/$$n.json --program $(abspath $(INTEG_PROGRAM)) --out $(E2E)/build/$$n; \
	  then echo "fixt-gate: $$n: pass"; else echo "fixt-gate: $$n: FAIL"; fail=1; fi; done; exit $$fail

# Resolved when the recipe runs, after the runs it depends on. Every log named must be there
# and hold lines.
FIXT_SCANNED = $(foreach n,master_cold_start_arm_cycle $(INTEG_SCENARIOS) $(FIXT_LIVE) $(FIXT_GATE),$(E2E)/build/$(n)/firmware.log)
fixt-log-scan: phase3b-live integ-e2e fixt-live fixt-gate phase3b-kill
	@for f in $(FIXT_SCANNED); do [ -s $$f ] || { echo "fixt-log-scan: $$f is missing or empty" >&2; exit 1; }; done
	@kills=$$(find $(E2E)/build/kill_master -name '*.log' -size +0 | sort); [ -n "$$kills" ] \
	  || { echo "fixt-log-scan: the kill runs left no log" >&2; exit 1; }; \
	  $(PYRUN) tests/logscan/scan.py $(FIXT_SCANNED) $$kills

# The gate logs that log-scan reads exist only after the gate has run.
log-scan: stall-gate

# instrument-inventory over a tree with one test file in a directory that no target runs: it
# must fail, and say which file.
inventory-planted:
	@rm -rf $(B)/inventory-planted && mkdir -p $(B)/inventory-planted/tests/unlisted
	@printf 'print("never run")\n' > $(B)/inventory-planted/tests/unlisted/test_unlisted.py
	@if $(MAKE) -s instrument-inventory INVENTORY_ROOTS=$(B)/inventory-planted/tests INVENTORY_MIN=1 'INVENTORY_SKIP=/(\.esphome|__pycache__)/' \
	    > $(B)/inventory-planted/out.txt 2>&1; then \
	  echo "inventory-planted: a test file that no target runs was not noticed" >&2; exit 1; fi
	@grep -q 'no target runs .*tests/unlisted/test_unlisted.py' $(B)/inventory-planted/out.txt \
	  || { echo "inventory-planted: the inventory failed, but not on the unlisted file" >&2; cat $(B)/inventory-planted/out.txt >&2; exit 1; }
	@echo "inventory-planted: a test file that no target runs fails the inventory"

# Every test file under tests/ (test review F9): the directory or the file, and the target of
# `make check` that runs it.
INVENTORY += tests/gaps:gap-coverage tests/cloud_rig:phase4-e2e tests/emu:emu-heap tests/emu/components/emu_probe:emu-heap \
  tests/soak:soak tests/phase5:phase5 tests/ha6:ha6 tests/fuzz:phase2 \
  tests/native:test tests/native/mutants.py:mutants tests/native/mutants_phase4.py:phase4-mutants \
  tests/native/negcompile:negcompile tests/native/riscv:test-riscv tests/native/tcp:tcp-link tests/native/tidy:tidy \
  tests/native/tsan:tsan tests/e2e/kill_master.py:phase3b-kill \
  tests/esphome/esphome.sh:host-build tests/esphome/dummy_secrets.sh:host-build tests/esphome/run_host.sh:stall-host \
  tests/esphome/loopback_peer.py:stall-host tests/esphome/net_fence.c:stall-host tests/esphome/net_fence_check.c:stall-host \
  tests/esphome/layout_proof.sh:layout-proof tests/esphome/maps_proof.sh:maps-proof tests/esphome/observer_builds.sh:observer-builds \
  tests/esphome/panel_link.sh:panel-link tests/esphome/validate.sh:validate tests/esphome/secrets_hidden.sh:validate \
  tests/esphome/subdevices_proof.py:validate tests/esphome/zone_aliases_match.py:validate \
  tests/esphome/secrets_proof.py:secrets-proof tests/esphome/validate/stub_components/stream_server:validate \
  tests/esphome/tls_proof.sh:fixc-tls

fixt: fixt-live gap-coverage fixt-gate fixt-log-scan inventory-planted

check: phase3b-kill phase4-mutants emu-heap fixt
