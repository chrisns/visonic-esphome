# Integration: the master, the cloud uplink, the config engine and the HA surface in one Core.
# Included at the end of the Makefile. The native tests (test_cloud_side.cpp, test_tap_join.cpp,
# test_review2_master.cpp and the ls_integ_ tests) run in every `make test` configuration.
#
#   make integ-host   the ESPHome host build of the whole core (tests/esphome/vcore-host-integ.yaml)
#   make integ-e2e    that build against the mock panel (firmware profile) and the mock cloud,
#                     through tests/e2e/runner.py: integ_strict (cloud session, cloud arm and
#                     disarm, hang-up and redial, HA arm and disarm) and integ_film_streamed (a
#                     cloud capture streamed file by file and offered to HA). Zero violations
#                     on both mocks, both verdicts ok
#   make integ-esp32  the full firmware for esp32dev (vcore-esp32-full.yaml), compile only,
#                     through the size gate
#   make integ        the native integration tests by name, read off the sanitizer suite

INTEG_PROGRAM := $(ET)/.esphome/build/vcore-host-integ/.pioenvs/vcore-host-integ/program
INTEG_SCENARIOS := integ_strict integ_film_streamed
INTEG_TESTS := integ_a_pinned_slot_is_never_written integ_a_resent_file_is_offered_once integ_the_pacer_holds_while_no_slot_is_free \
  tap_join_a_running_powerlink_master_reaches_powerlink tap_a_master_that_restarts_without_a_download_reaches_powerlink \
  tap_join_a_standard_mode_master_never_claims_powerlink ls_integ_a_queued_exit_is_written_after_its_session \
  ls_integ_panel_changes_after_a_session_and_a_write ls_integ_an_early_normal_reading_does_not_end_the_hold \
  ls_integ_f410_keeps_the_minimum_gap_after_f407 review2_lost_command_locks_out_commands integ_own_session_is_shown_while_we_hold_the_line \
  r2_unparsed_table_read_carries_no_code_with_code_reads_off r2_ask_list_for_42_carries_no_code_with_code_reads_off \
  integ_f6_a_file_with_no_slot_is_read_past_and_acknowledged_good integ_f6_a_bad_copy_with_no_slot_is_refused_for_a_resend \
  integ_f6_the_fill_plan_posts_lost_pictures_below_the_index_in_order ls_integ_f6_an_owed_image_ack_is_not_delayed_by_a_status_ack \
  integ_f6_the_master_never_holds_the_image_ack_for_a_slot

.PHONY: integ integ-host integ-e2e integ-esp32

integ: test-san
	@for t in $(INTEG_TESTS); do grep -q -E "^ok +$$t$$" $(B)/san/out.txt || { echo "integ: $$t did not pass" >&2; exit 1; }; done
	@echo "integ: $(words $(INTEG_TESTS)) integration tests pass"

integ-host:
	$(ET)/esphome.sh compile vcore-host-integ.yaml

integ-e2e: integ-host
	@fail=0; for n in $(INTEG_SCENARIOS); do \
	  rm -rf tests/e2e/build/$$n; \
	  if $(PY) -B tests/e2e/runner.py tests/e2e/scenarios/$$n.json --program $(abspath $(INTEG_PROGRAM)) --out tests/e2e/build/$$n; \
	  then echo "integ-e2e: $$n: pass"; else echo "integ-e2e: $$n: FAIL"; fail=1; fi; done; exit $$fail

integ-esp32:
	$(ET)/esphome.sh compile vcore-esp32-full.yaml
	python3 tools/size_gate.py $(ET)/.esphome/build/vcore-esp32-full

check: integ integ-e2e integ-esp32 phase3b-live phase4-e2e
