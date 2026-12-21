# fixc: the open findings of the integration's second review, cloud area
# (the firmware's cloud review). Included at the end of the Makefile. The native tests
# (tests/native/test_review2_cloud_fixc.cpp and one in test_uplink_https.cpp) run in every
# `make test` configuration.
#
#   make fixc      the fixc native tests by name, read off the sanitizer suite
#   make fixc-tls  the esp32 full build (integ-esp32) checked for how the cloud's certificate
#                  is handled: cloud.tls_verify reaches the worker, the bundle option that the
#                  per-connection "none" needs is on, and the two image-wide skips are off
#                  (tests/esphome/tls_proof.sh). Compile only

FIXC_TESTS := fixc_m1_peer_ids_do_not_force_a_mark_write_per_frame fixc_m1_admitted_reads_with_stepped_ids_stay_bounded \
  fixc_m1_hangup_after_a_refused_request_takes_the_backoff fixc_m1_hangup_after_a_served_poll_redials_after_one_second \
  fixc_m2_clear_nak_does_not_reopen_replay fixc_m3_cloud_login_with_another_code_is_refused \
  fixc_m3_no_build_code_means_no_cloud_login fixc_m3_denied_cloud_login_holds_every_cloud_login \
  fixc_m3_late_denial_still_holds_cloud_logins fixc_m3b_enter_then_hangup_spends_no_token \
  fixc_m3b_grant_without_a_login_spends_no_token fixc_m3b_probe_cycles_are_limited fixc_m3c_wide_3e_is_refused \
  fixc_m4_3e_length_is_bounded_in_the_gate fixc_m3c_cache_key_is_the_full_length \
  fixc_m3_keepalive_gap_holds_with_a_worker_that_runs_to_its_slot_deadline

.PHONY: fixc fixc-tls

fixc: test-san
	@for t in $(FIXC_TESTS); do grep -q -E "^ok +$$t$$" $(B)/san/out.txt || { echo "fixc: $$t did not pass" >&2; exit 1; }; done
	@echo "fixc: $(words $(FIXC_TESTS)) review 2 cloud tests pass"

fixc-tls: integ-esp32
	$(ET)/tls_proof.sh

check: fixc fixc-tls
