# Phase 3b: the active PowerLink master. Included at the end of the Makefile. The tests are
# part of the native suites (tests/native/test_master3b.cpp), which `make test` builds and
# runs in every configuration.
#
#   make phase3b       the gate, read off the suite that make test ran under the sanitizers:
#                      the parity walk of the whole master over all 50 traces, 47 in full
#                      (fixm: 14 of the 17 gaps of the Phase 3b report section 3 closed by fixes
#                      or by exemption regions that name their rule; MO-14, MO-28 and MO-49
#                      still fail for their stated reason), the rules with no oracle against the scripted
#                      panel, the kill tests, and the wrong masters. Part of make check
#   make phase3b-host  the ESPHome host build that runs the master (tests/esphome/vcore-host-master.yaml)
#   make phase3b-live  the live host runner: that build against the mock panel in its firmware
#                      profile, cold start to PowerLink, then arm and disarm, zero violations
#   make phase3b-size  the static size of the master as the embedded compiler lays it out

P3B_OUT := $(B)/san/out.txt
P3B_TESTS := phase3b_master_walks_every_scenario phase3b_wrong_masters_fail_and_the_gates_hold \
  phase3b_br01_clean_boot_reaches_powerlink_with_the_firmware_settings phase3b_br06_armed_at_boot_no_login_and_a_disarm_works \
  phase3b_s7_a_cloud_origin_never_rides_on_the_masters_frame phase3b_br09_denied_logins_stop_at_the_limit_and_never_guess \
  phase3b_br29_a_failing_download_ends_at_the_login_cap_and_waits_an_hour phase3b_br10_the_enrol_limit_is_real \
  phase3b_time_sync_is_off_by_default_and_needs_a_trusted_clock phase3b_park_inside_the_download_leaves_no_session \
  phase3b_kill_at_login_mid_command_and_mid_enrol phase3b_s6_no_code_in_the_store_or_the_log \
  phase3b_every_login_takes_a_token_and_a_start_needs_two phase3b_a_command_through_the_desk_completes_once
P3B_PROGRAM := $(ET)/.esphome/build/vcore-host-master/.pioenvs/vcore-host-master/program

.PHONY: phase3b phase3b-host phase3b-live phase3b-size

phase3b: test-san
	@grep -q 'phase 3b parity: 47 of 50 traces in full, 3 known gaps' $(P3B_OUT) || { echo "phase3b: the parity walk did not report 47 of 50 in full and 3 known gaps" >&2; exit 1; }  # fixm
	@for t in $(P3B_TESTS); do grep -q -E "^ok +$$t$$" $(P3B_OUT) || { echo "phase3b: $$t did not pass" >&2; exit 1; }; done
	@grep 'phase 3b parity' $(P3B_OUT)
	@echo "phase3b: parity walk, $(words $(P3B_TESTS)) tests of the master"

phase3b-host:
	$(ET)/esphome.sh compile vcore-host-master.yaml

phase3b-live: phase3b-host
	rm -rf tests/e2e/build/master_cold_start_arm_cycle
	$(PY) -B tests/e2e/runner.py tests/e2e/scenarios/master_cold_start_arm_cycle.json --program $(abspath $(P3B_PROGRAM)) --out tests/e2e/build/master_cold_start_arm_cycle

phase3b-size: $(B)/riscv/vc_master.o $(B)/riscv/vc_line.o $(B)/riscv/vc_decode.o $(B)/riscv/vc_panel_state.o $(B)/riscv/vc_core.o
	@$(RISCV_BIN)/riscv32-esp-elf-size $^ > $(B)/phase3b-size.txt
	@cat $(B)/phase3b-size.txt

check: phase3b

# The esp32dev skeleton with the master running, compile only, through the size gate.
.PHONY: phase3b-esp32
phase3b-esp32:
	$(ET)/esphome.sh compile vcore-esp32-master.yaml
	python3 tools/size_gate.py $(ET)/.esphome/build/vcore-esp32-master

# The kill tests of the host binary (boot-recovery.md BR-15, BR-13, BR-16, BR-12).
.PHONY: phase3b-kill
phase3b-kill: phase3b-host
	rm -rf tests/e2e/build/kill_master
	$(PY) -B tests/e2e/kill_master.py --program $(abspath $(P3B_PROGRAM)) --out tests/e2e/build/kill_master
