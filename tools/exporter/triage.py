#!/usr/bin/env python3
"""The per-test triage of the Python reference, and the generator of docs/design/test-triage.md.

    python3 -B tools/exporter/triage.py            write docs/design/test-triage.md
    python3 -B tools/exporter/triage.py --check    fail if the document is stale or a test is unassigned

Every test function at the oracle tag gets exactly one bucket:
    V  VECTOR     pure function: inputs in, outputs out. Checked by golden vectors.
    S  SCENARIO   behaviour over time. To become a scenario on the virtual clock.
    D  DROPPED    tests code the plan does not carry over. The mechanism is named.
    R  REPLACED   tests Home Assistant glue. The ESPHome surface gets its own tests.

The table below is data. One line is ``CODE name name ...`` (names without ``test_``). CODE is the
bucket letter, ``!`` when the test pins a safety rule, ``:`` and a group key, and for vectors ``@``
and the family that carries it (``@-`` means pure but not exported in this pass).
A file's first line may be ``* CODE``: the default for every test not listed.
"""
from __future__ import annotations

import ast
import re
import sys
from collections import Counter
from pathlib import Path

import oracle

DOC = oracle.REPO / "docs" / "design" / "test-triage.md"
BUCKETS = {"V": "VECTOR", "S": "SCENARIO", "D": "DROPPED", "R": "REPLACED"}

# The hand-written triage of eight of the test files, and how its fates map onto the buckets here.
# UNIT has no bucket of its own and is placed by what the test does, so it is not compared.
OTHER = oracle.REPO / "docs" / "design" / "arbiter-manager-triage.md"
OTHER_FILES = {
    "arb": "tests/pl31/test_arbiter.py", "upl": "tests/pl31/test_uplink.py", "ses": "tests/pl31/test_session.py",
    "flm": "tests/pl31/test_film.py", "ka": "tests/pl31/test_keepalive.py", "mgr": "tests/panel_config/test_manager.py",
    "eng": "tests/panel_config/test_engine.py", "prod": "tests/panel_config/test_engine_production.py",
}
OTHER_FATES = {"GATE": "SCENARIO", "SCN": "SCENARIO", "MOCK": "SCENARIO", "VEC": "VECTOR", "DROP": "DROPPED", "HA": "REPLACED", "UNIT": None}

# group key -> (title, note). Scenario groups name the behaviour a later package picks up.
GROUPS = {
    # SCENARIO
    "gates": ("Cloud gates: allow flags and refusal", "S1. A refused, invalid or dry-run request is never written and never acknowledged."),
    "smuggle": ("Cloud gates: one payload is one allowlisted frame", "S2. The pure part is in the `arb_classify` and `arb_single` vectors."),
    "filter": ("Cloud gates: sensitive setting filter on replies", "S6. A code-bearing settings reply goes up only when the cloud listed that index. Pure part: `arb_is_reply`."),
    "window": ("Reply windows and forwarding", "Which panel frames join a cloud request's window, the reply tails, unsolicited classes."),
    "ackrelay": ("Acknowledgement relay", "The panel's ACK is relayed, or a synthetic one goes before the first reply. No ACK unless the write happened."),
    "queue": ("Cloud request queue, resend and dedupe", "Bounded queue, ACK follows the write, a resent request is acknowledged again and not rewritten."),
    "defer": ("Bounded wait for the line", "A request that cannot be written within the limit is dropped unacknowledged. In the port the scheduler is the reason it waits, not a quiet-line guess."),
    "imgack": ("Image acknowledgement", "First ACK when the file is complete, second after the panel's ACK or 1.5 s. No ACK when the link is not ours."),
    "dlcache": ("Download cycle cache", "Repeat download cycles are answered from cache. A write or a session of the port's own expires it."),
    "own": ("Line ownership: who holds the line and until when", "Inputs for the scheduler's contention matrix. The `busy` and `hold` calls themselves are dropped."),
    "e2e": ("Uplink end to end", "Cloud request to panel and reply back, against the mock cloud and mock panel."),
    "sess": ("Session: connect, resend, hang-up and backoff", "Message ids, ACK matching, resend then drop, the cloud's routine hang-up, backoff growth and reset, watchdog."),
    "pause": ("Session: pause and resume keep the backoff", "Today the trigger is the TCP link to the bridge. In the port it is the panel not being ready."),
    "enc": ("Session: DC-09 encrypted link", "Both directions sealed, NAK clock resync, replay and time-window drops."),
    "store": ("Stored state", "Message id survives a restart. A damaged store falls back and fails closed."),
    "ka": ("Keep-alive polling", "Cadence from the reply, failure counting, independence from the session."),
    "tls": ("HTTPS worker policy", "Certificate handling and job order. New design in the port."),
    "film": ("Film upload", "Redesigned as stream-per-file (plan, G0 section 2). Carried over: one post per file, one retry, stop on a fatal reply, resends ignored, a new capture closes the old one, an upload failure never reaches the panel side."),
    "reader": ("Frame reader and ACK policy", "One reader, one ACK policy: which classes are acknowledged, exactly once, before the next transmit. Split and stale input."),
    "expect": ("Reply matching for config operations", "First match wins, skipped frames are used up, time-outs. Becomes the awaitable of the coroutine executor."),
    "observer": ("Observer mode", "With transmit removed nothing is ever written."),
    "eng-id": ("Engine: identify the panel and choose the map", "The map is baked in at build time. The identity check stays."),
    "eng-raw": ("Engine: raw read and write inside a download session", "One login per chunk, read back after write, replies for other addresses ignored."),
    "eng-sens": ("Engine: sensitive setting filter", "S6. Code areas and code indexes are refused for read, write and dump."),
    "eng-retry": ("Engine: retries and backoff", "Lost replies, busy replies, stolen session, four attempts, denial ends at once."),
    "eng-code": ("Engine: download code custody", "S6. In the port the download code is a build secret. It never reaches a log."),
    "eng-b0": ("Engine: settings by index and the fallback to a session", "Index and table reads and writes without a login, verify after write, reply must match table and range."),
    "eng-dev": ("Engine: enrol, remove and partitions", "Judged by the device record, not by the ACK. Never sent twice."),
    "eng-guard": ("Engine: guard, one operation at a time, cancel", "The guard is entered once per attempt. A cancelled operation logs out. Each operation gets the cancel sweep test."),
    "eng-pace": ("Engine: session gap and command delay", "S5. Ten seconds between sessions, no command glued to the login reply."),
    "mock": ("Mock panel behaviour learnt live", "Specification for tools/mock_panel, not for the firmware."),
    "safe": ("check_safe_to_configure", "S3. No session unless the decoded state is positively disarmed and idle. Unknown means refuse."),
    "settle": ("Installer mode after the port's own session", "S5. Settle wait, late installer report is a retryable busy, the hold is capped."),
    "budget": ("Refresh policy and session budget", "Routine refresh opens no session. Session passes are capped per hour."),
    "cfg": ("Config set and enrol rules above the engine", "What a set may touch and how a partial enrol is reported."),
    "logs": ("Log redaction end to end", "S6. No code, key or full panel id in any log line. Phase 7 log-sink scan."),
    "timing": ("Timing constants", "Inputs for the timing table: the values that run live."),
    "sched": ("Line scheduler: what replaces the dual-master mechanisms", "The mechanism under test is dropped (hold, command lock, quiet-line guess, stealth). docs/design/arbiter-manager-triage.md section 10 names the scheduler scenario that tests its replacement."),
    "master-img": ("Master: image reassembly", "pyvisonic side. Not collectable at the tag: the pyvisonic sources are not in the tree. Port against third_party/pyvisonic-4.1.6."),
    "master-dl": ("Master: start-up download, stop denial", "pyvisonic side. Not collectable at the tag."),
    # DROPPED
    "x-hold": ("hold, busy and HOLD_GRACE as calls", "Plan triage: dual-master only."),
    "x-stealth": ("stealth and own-versus-foreign download", "Plan triage: dual-master only. The invariant survives as S4 and gets new scheduler scenarios."),
    "x-quiet": ("quiet-line guess", "Plan triage: dual-master only. The scheduler knows who is talking."),
    "x-lock": ("Home Assistant command lock", "Plan triage: dual-master only. S5 is tested on the scheduler."),
    "x-idle": ("pyvisonic-idle wait", "Plan triage: dual-master only."),
    "x-seed": ("coordinator seeding", "Plan triage: dual-master only."),
    "x-shared": ("line shared with other masters", "Plan triage: the firmware is the sole master."),
    "x-opt": ("an option the firmware does not have", "docs/design/arbiter-manager-triage.md AR-26."),
    "x-code": ("download code taken from pyvisonic or read from the panel", "Plan: the download code is a build secret."),
    "x-dump": ("single-call settings dump", "Plan, Not doing."),
    "x-poll": ("old update.php summons poll in session.py", "docs/design/arbiter-manager-triage.md SE-12: not used live. The JSON keep-alive replaced it."),
    "x-img": ("images left to Home Assistant", "G0 section 2: the firmware reassembles and acknowledges every capture."),
    "x-tcp": ("TCP link to the serial bridge", "Plan triage: `transport` and `esp.py` are replaced by the in-process line scheduler."),
    "x-async": ("asyncio task lifecycle", "Plan triage: control flow is rewritten. The cancel sweep and kill tests replace these."),
    "x-py": ("Python packaging, documentation and repr checks", "No counterpart in the firmware."),
    "x-cli": ("command line tool", "A Python tool. Not part of the firmware."),
    "x-build": ("map chain resolution", "Stays Python: the map generator calls `settings_map.resolve_map` at build time. Keep running these in Python."),
    "x-capture": ("comparison with a private capture file", "Skipped at the tag. Never a source of fixtures."),
    # REPLACED
    "r-ent": ("entities and discovery", "Plan triage: replaced. Phase 6 entity manifest test."),
    "r-name": ("entity naming", "Plan: firmware names are generic."),
    "r-opt": ("options, config flow and supervision", "Plan triage: every option gets a home in the Options and state table. YAML schema tests."),
    "r-svc": ("services and buttons", "Plan triage: mapped to firmware actions."),
    # VECTOR
    "v": ("Golden vectors", ""),
}

TABLE = {
    "tests/pl31/test_codec.py": """
* V:v@codec_cloud_parse
V:v@codec_crc16 crc16_arc_check_value docstring_vector
V:v@codec_cloud_build hello_vector spec_worked_examples build_frame_only_builds_vis
V:v@codec_cloud_parse capture_frames_decode_with_valid_crc nak_and_adm_cid lax_hex_header_rejected
V:v@codec_cloud_reader split_and_merged_reads embedded_delimiters_in_payload garbage_and_bad_crc_resync bogus_vis_len_does_not_stall_following_frames vis_len_capped
V:v@codec_next_id msg_ids
V:v@codec_checksum panel_checksums
V:v@codec_panel_reader panel_reassembly_split panel_bad_checksum_resync panel_stale_partial_dropped panel_f4_image_frames_use_length_byte short_3f_same_split_or_merged short_3f_data_never_yields_phantom_exit_download panel_stream_independent_of_chunking zero_length_types_take_pyvisonic_tolerant_checksums zero_length_bad_checksum_still_dropped unknown_type_with_embedded_0a_kept stray_unknown_start_does_not_hold_back_known_frames
V:v@codec_length_table length_table_matches_pyvisonic
V:v@arb_class_sets no_host_ack_set_matches_pyvisonic
V:v@sess_update_reply parse_update_reply
V!:v@codec_redact redact_panel_hides_codes
D:x-capture capture_matches_file
""",
    "tests/pl31/test_dc09.py": """
* S:enc
V:v@dc09_unseal annex_b4_decrypts wrong_key_is_rejected unseal_rejects_malformed unseal_rejects_garbage_plaintext pad_only_region_gives_empty_data
V:v@dc09_seal annex_b4_encrypts_to_the_published_frame seal_unseal_with_binary_payload_holding_delimiters
V:v@codec_cloud_seal annex_b4_crc_and_len_cover_the_lower_case_hex
V:v@dc09_aes aes_round_trip_all_key_lengths
V:v@dc09_key key_validation
V!:v@dc09_key parse_key_error_does_not_echo_the_key
V:v@dc09_timestamp_parse timestamp_format_and_parse
V:v@dc09_skew skew_window_is_plus_20_minus_40
V:v@dc09_pad padding_fills_whole_blocks_and_avoids_delimiters
D:x-py cipher_repr_hides_the_key session_needs_cryptography_only_with_a_key
S!:logs debug_logs_hide_panel_codes
""",
    "tests/pl31/test_film.py": """
* S:film
V:v@film_assembler assembler_rebuilds_an_image_from_header_and_data_chunks assembler_marks_the_audio_clip out_of_sequence_chunk_drops_the_image_and_a_resend_assembles an_image_failing_its_header_crc_is_not_returned oversized_chunk_drops_the_image
V:v@film_camera camera_is_the_bcd_zone_byte_in_decimal
V:v@film_body film_body_matches_the_proven_format
D:x-async submit_runs_in_the_background_and_stop_cancels
R:r-opt film_url_comes_from_the_cloud_host uplink_uploads_only_with_the_images_option
""",
    "tests/pl31/test_keepalive.py": """
* S:ka
V:v@ka_body body_has_every_field_in_the_live_order_and_a_fresh_token
V:v@ka_interval interval_from_ka_time_is_clamped connect_command_is_recognised
V:v@http_reply chunked_reply_is_read
S:tls certificate_is_not_verified_by_default
D:x-async stop_during_a_slow_poll_leaves_no_task cancelled_supervisor_takes_the_keepalive_with_it
D:x-py docs_mention_the_keepalive
R:r-opt uplink_url_comes_from_the_cloud_host uplink_polls_update_php_and_shows_the_last_keepalive
""",
    "tests/pl31/test_session.py": """
* S:sess
V:v@sess_delays no_ack_and_nak_do_not_reset_the_backoff
D:x-poll poll_delay_is_clamped bad_ka_time_does_not_hot_loop_or_stall pause_during_update_poll_does_not_dial
S:pause esp_flapping_does_not_bypass_cloud_backoff esp_up_longer_than_resume_delay_still_keeps_the_cloud_backoff esp_blip_does_not_cut_cloud_disconnect_backoff_short resume_waits_for_the_panel_link_to_settle
S:timing default_backoff_max_is_five_minutes
S!:logs debug_raw_frames_mask_the_panel_id
D:x-async stop_does_not_wait_for_a_hung_update_fetch stop_survives_a_failed_task
""",
    "tests/pl31/test_uplink.py": """
S:sched manual_stealth_blocks_reconnect
D:x-poll update_php_poll_then_connect
* S:sess
S:e2e a2_poll_reaches_panel_and_a5_reaches_cloud
S!:gates cloud_acks_never_written_to_serial dry_run_writes_acks_and_forwards_nothing
S:queue cloud_resend_is_reacked_but_written_once resend_after_unanswered_request_is_written_again queued_request_not_acked_and_dropped_when_cloud_link_goes
S:window window_closes_and_unsolicited_not_forwarded unsolicited_class_forwarded_when_configured
D:x-stealth stealth_on_download_traffic_and_resume stealth_ends_after_idle_without_exit_frame
S:pause cloud_link_held_down_while_panel_link_down
S!:logs info_logs_mask_the_panel_id_and_update_replies_are_debug
""",
    "tests/pl31/test_esp.py": """
* D:x-tcp
S:observer read_only_refuses_writes
""",
    "tests/pl31/test_arbiter.py": """
S!:dlcache cache_expiry_inside_a_cached_cycle_keeps_the_rest_of_it_off_the_panel
S!:queue queue_is_bounded_and_acks_follow_writes
V:v@arb_is_reply b0_read_reply_must_match_subtype b0_invalid_command_reply_counts_as_answer b0_chunked_02_reply_counts_as_answer b0_35_many_indexes_all_go_up b0_42_table_range_and_list
V!:v@arb_is_reply b0_ask_list_only_the_sub_commands_it_asks_for
V:v@arb_canonical_ack off_by_one_panel_ack_is_relayed_canonical
S:sched write_waits_for_panel_line_to_go_quiet the_clouds_own_download_is_not_taken_for_a_foreign_one hold_keeps_cloud_requests_queued_until_release hold_release_drops_requests_older_than_max_defer held_uplink_ignores_the_other_masters_download_and_forwards_nothing a_late_reply_just_after_a_hold_is_not_taken_for_a_foreign_download cloud_arm_waits_while_ha_sends_a_command cloud_read_does_not_wait_for_ha_commands
S!:sched cloud_arm_behind_a_long_ha_command_is_dropped_after_max_defer
S!:imgack image_ack_skipped_if_stealth_is_on_when_it_fires
D:x-opt image_acks_off_when_disabled
S!:gates cloud_commands_outside_the_read_allowlist_are_refused arm_and_write_need_their_own_flags b0_delete_is_a_write tolerated_checksum_is_written_and_bad_checksum_is_not_acked dry_run_forwards_acks_and_writes_nothing
S:gates cloud_reads_are_written
S!:smuggle second_frame_smuggled_in_one_payload_is_refused download_payload_carrying_disarm_writes_and_eeprom_writes_is_refused
V!:v@arb_classify download_payload_carrying_a_disarm_is_refused download_requests_have_fixed_lengths same_length_payload_hiding_a_second_frame_is_refused
V:v@arb_is_reply is_reply_3f_must_match_the_requested_address_and_length
S:ackrelay ack_goes_before_reply_when_panel_sends_no_ack panel_ack_is_relayed_before_reply
S!:ackrelay failed_panel_write_is_not_acked
S:window no_unsolicited_events_forwarded_by_default unsolicited_a7_forwarded_when_enabled only_expected_reply_classes_join_a_window b0_ask_list_replies_reach_cloud access_denied_in_window_goes_to_cloud 3c_answering_a_cloud_24_is_own
S!:filter b0_35_reply_for_an_index_not_asked_for_stays_local b0_35_code_indexes_go_up_only_when_the_cloud_listed_them
S!:queue resent_arm_is_reacked_not_rewritten
S:defer busy_panel_line_drops_request_unacked
S!:logs cloud_user_code_never_logged
S:imgack cloud_requested_image_is_acked_to_panel_not_forwarded f4_10_is_not_glued_to_the_f4_07 image_not_acked_until_complete
S!:imgack no_image_ack_after_stealth_or_panel_link_loss
D:x-img images_ha_asked_for_are_left_to_ha
S:dlcache download_cycle_served_from_cache_after_first_real_one download_cache_miss_on_3e_falls_back_next_cycle cloud_write_expires_the_download_cache foreign_download_keeps_the_download_cache expire_download_cache_is_public
D:x-stealth foreign_download_silences_the_cloud_link_until_the_panel_exits download_frames_long_after_the_clouds_request_count_as_foreign ha_download_overlapping_a_cloud_3e_triggers_stealth_and_is_not_forwarded second_3c_after_a_cloud_09_is_foreign download_frame_just_after_the_clouds_transaction_is_foreign download_busy_answer_to_the_clouds_request_is_not_foreign
S:own busy_while_a_cloud_request_is_open_or_queued busy_while_the_gate_timer_is_pending busy_while_a_cloud_image_window_is_open busy_during_a_real_cloud_download_cycle_until_its_0f download_cycle_busy_lapses_without_a_0f
D:x-hold busy_during_a_download_cycle_served_from_cache cached_cycle_busy_lapses_when_the_cloud_abandons_it
D:x-hold a_foreign_download_after_the_hold_grace_still_triggers_stealth
""",
    "tests/pl31/test_cloud_uplink.py": """
* R:r-opt
S:store start_stop_and_message_id_persistence damaged_store_falls_back_to_configured_id
S:enc encrypted_uplink_sends_starred_frames
D:x-hold hold_busy_and_cache_expiry_are_safe_without_a_bridge hold_reaches_the_bridge_and_survives_a_restart
D:x-lock bridge_waits_for_the_integrations_own_panel_link_and_its_command_lock
D:x-py missing_cryptography_does_not_start disabled_uplink_does_not_import_the_bridge uplink_strings_and_docs_stand_alone
D:x-async cancelled_supervisor_takes_its_workers_with_it
""",
    "tests/panel_config/test_frames.py": """
* V:v@frm_reader
V:v@frm_build constants known_good_vectors build_shapes bad_arguments_are_refused
V:v@frm_checksum checksum_end_around_carry checksum_matches_the_modulo_255_form panel_frames_carry_one_of_the_two_checksum_flavours
V:v@frm_enrol code_carrying_vectors builders_accept_bytes_for_digits_and_count_from_one
V!:v@frm_enrol a_bad_download_code_is_refused_without_quoting_it
V:v@frm_is_valid is_valid_wants_exactly_one_frame trailer_is_required_from_a0_and_refused_below checksum_flavour_two_only_with_the_trailer
V:v@frm_predicates frame_type_and_predicates
V:v@frm_parse_3c parse_3c
V:v@frm_parse_3f parse_3f
V:v@frm_parse_b0 parse_b0_and_records b0_records_several_and_truncated
V:v@frm_index_reply parse_b0_index parse_index_reply
V:v@frm_table_reply parse_table_reply
V:v@frm_index_read index_and_table_requests_match_the_live_frames index_and_table_requests_refuse_bad_arguments
V!:v@frm_redact index_and_table_writes_are_redacted download_code_never_shows redacted_text_is_the_same_for_every_download_code code_frame_redaction_exact_text block_data_in_a_sensitive_range_is_masked range_end_is_inclusive_so_half_open_ranges_are_safe unknown_ranges_mask_all_block_data login_frames_with_a_payload_are_fully_masked b0_setting_values_are_masked malformed_input_is_masked_and_never_raises redaction_of_a_frame_that_is_not_valid_shows_at_most_start_type_and_end
V:v@frm_redact block_data_outside_the_sensitive_ranges_is_shown plain_frames_are_shown_as_they_are
D:x-py pure_modules_import_only_the_standard_library package_init_is_a_docstring_and_nothing_else
""",
    "tests/panel_config/test_settings_map.py": """
* V:v@-
V:v@smap_setting spot_checks duplicate_keys_first_one_wins keys_with_stray_spaces
V:v@smap_filename for_panel
V!:v@smap_sensitive codes_are_sensitive_and_inside_the_ranges
V:v@smap_sensitive ordinary_settings_are_not_sensitive
V:v@smap_encode bits_encode_keeps_neighbouring_bits every_flag_write_only_changes_its_own_bits byte_encode_and_labels code_types_use_the_proven_byte_order time_and_string unproven_types_decode_but_refuse_to_encode
V:v@smap_decode every_setting_decodes_and_writable_ones_round_trip
""",
    "tests/panel_config/test_map_overlays.py": "* D:x-build",
    "tests/panel_config/test_entities_static.py": """
* R:r-ent
R:r-name clean_label option_map_keeps_order_and_hides option_map_is_lossless slug_from_key is_slug_rejects every_zone_base_key_gives_a_prunable_slug
R:r-opt panel_configuration_off_creates_nothing switching_the_option_reloads_the_entry_once switching_it_off_reloads_too switched_off_keeps_the_configuration_entities_registered
""",
    "tests/panel_config/test_coverage.py": "* R:r-ent",
    "tests/panel_config/test_cli.py": "* D:x-cli",
    "tests/panel_config/test_transport.py": """
* D:x-tcp
S:reader login_exchange_and_auto_ack ack_and_reply_in_one_segment_are_both_seen frames_ha_does_not_ack_are_never_acked every_non_ack_frame_is_acked_exactly_once ack_goes_out_before_the_callers_next_frame garbage_is_not_acked frames_split_across_tcp_segments a_stale_partial_frame_cannot_swallow_what_follows a_frame_that_pauses_briefly_is_still_put_together on_frame_sees_every_frame_in_order
D:x-shared nothing_is_acked_before_our_first_send
S:expect expect_takes_the_first_match_and_does_not_replay_what_it_skipped an_expect_that_times_out_has_used_up_what_it_looked_at expect_returns_frames_in_arrival_order expect_times_out_with_none expect_wakes_as_soon_as_the_frame_arrives a_predicate_that_raises_does_not_break_the_link send_forgets_frames_that_arrived_before_it cancelling_expect_leaves_the_link_usable
D:x-quiet wait_idle_on_a_quiet_line wait_idle_waits_for_traffic_to_stop wait_idle_gives_up_on_a_busy_line last_rx_time_follows_received_bytes
S!:logs log_lines_never_carry_a_code
S:logs log_shows_eeprom_data_outside_the_given_sensitive_ranges
D:x-py no_frame_formatting_when_debug_is_off
""",
    "tests/panel_config/test_engine.py": """
S!:eng-dev device_read_back_is_one_attempt_inside_the_outer_loop
S!:eng-dev enrol_is_not_sent_twice_when_the_link_drops_after_it
S!:eng-dev enrol_refuses_an_occupied_zone
D:x-dump dump_leaves_the_codes_out dump_with_codes_only_when_asked
S:eng-id identify_logs_in_once_and_caches identify_unknown_panel a_known_panel_needs_no_login a_broken_chain_of_maps_is_an_unknown_panel key_methods_identify_lazily
S:eng-raw read_is_one_session_with_one_command read_splits_above_0xb0_into_one_session_per_chunk read_ignores_3f_frames_for_other_addresses write_is_acked_in_session_and_read_back write_verify_failure write_outside_a_session_is_a_failed_attempt raw_write_read_back_is_one_attempt_and_the_write_is_not_sent_again
S!:eng-sens read_refuses_sensitive_ranges write_refuses_sensitive_and_unmapped code_indexes_are_refused_outright get_refuses_codes get_many_batches_and_never_reads_a_sensitive_byte set_refuses_codes_and_bad_values no_raw_read_of_the_download_code sensitive_indexes_match_the_cloud_uplink_when_present
S:eng-retry dropped_login_replies_are_retried_with_backoff four_failed_attempts_raise_panel_busy a_stolen_session_is_retried busy_replies_are_retried noise_around_every_reply_changes_nothing b0_busy_and_lost_replies_are_retried b0_write_is_sent_again_when_the_ack_is_lost guard_busy_is_a_failed_attempt_then_panel_busy
S!:eng-retry armed_panel_denies_at_once wrong_download_code_is_denied_without_retry
D:x-tcp a_refused_connection_is_reported_as_such
D:x-code download_code_is_read_once_from_0x20e download_code_from_the_caller
S!:eng-code the_download_code_never_reaches_the_log eeprom_data_is_masked_until_the_map_is_known
S:eng-b0 index_read_and_write_need_no_session table_read_and_write_need_no_session b0_write_verify_failure b0_reply_must_match_table_and_range get_many_groups_table_settings_into_one_range_read b0_read_falls_back_to_a_session set_zone_chime_performs_no_login set_bits_is_read_modify_write_in_sessions set_verify_failure without_an_index_map_everything_goes_by_session unverified_indexes_are_not_trusted_by_default b0_checks_the_line_again_inside_the_guard
S:eng-dev zone_snapshot zone_snapshot_of_an_empty_zone enrol_then_restore_the_zone enrol_accepts_seven_digits_and_checks_its_arguments an_ignored_enrol_is_sent_again enrol_is_judged_by_the_record_not_by_the_ack_form enrol_without_effect enrol_reports_what_was_done_when_a_later_step_fails remove_returns_what_was_removed remove_other_device_kinds remove_of_an_empty_slot_sends_nothing a_delete_without_effect set_partitions_primitive
S:eng-guard queued_operations_run_one_after_the_other guard_is_entered_once_per_attempt_and_not_held_while_waiting what_the_guard_raises_ends_the_operation
S!:eng-guard a_cancelled_operation_logs_out
S!:eng-pace settle_runs_before_the_link_opens_after_the_gap
S:mock fake_panel_builds_the_replies_the_real_panel_sent
D:x-async stats_and_close
D:x-build index_map_matches_the_settings_map
D:x-py engine_imports_only_the_standard_library
""",
    "tests/panel_config/test_engine_production.py": """
* S:mock
S!:mock fake_identity_index_is_a_knob
S:eng-pace command_delay_is_waited_on_the_injected_sleep glued_check_does_not_depend_on_real_time
S!:eng-pace production_raw_read_and_write_keep_the_gap
S:eng-code download_code_given_by_the_caller_needs_no_read
S:eng-b0 production_identify_and_b0_get_need_no_session production_b0_set production_read_settings_without_a_session busy_b0_does_not_fall_back_to_a_session_when_sessions_are_off merge_gap_reads_sparse_zones_in_one_session
S:eng-dev production_enrol_and_remove
V:v@eng_plan plan_reads_needs_the_map
D:x-shared production_flows_with_other_masters_on_the_line
S:eng-retry production_session_stolen_by_another_master
""",
    "tests/panel_config/test_manager.py": """
S!:cfg bytes_settings_are_read_only
S!:safe guard_allows_standard_plus
S!:budget session_only_setting_is_given_up_after_three_failed_passes
S!:budget a_failed_session_pass_uses_up_the_budget
S:cfg set_by_option_label
S!:safe guard_fails_closed_when_a_private_attribute_is_missing
D:x-py no_engine_without_the_session_guard
S:own a_busy_cloud_uplink_refuses_the_attempt
S:timing production_engine_options_are_the_live_ones
D:x-py manager_uses_no_private_engine_attributes
S:budget routine_refresh_sends_no_download_session first_automatic_refresh_reads_reed_switches_in_one_session requested_refresh_may_open_sessions busy_b0_reads_fail_the_routine_refresh session_pass_is_capped_and_reads_what_was_put_off_first set_of_a_session_setting_gets_the_long_timeout_and_no_session_reread failed_pass_count_resets_on_success
R:r-svc refresh_button_and_service_are_requests remove_deletes_the_ha_sensor_only_when_something_was_removed
S!:settle settle_wait_after_an_own_session installer_mode_reported_late_after_our_session_is_retried a_second_operation_waits_out_installer_mode_from_our_session settle_wait_gives_up_and_the_guard_refuses lock_is_held_after_an_own_session_until_installer_mode_ends lock_hold_after_a_session_is_capped
S:settle settle_wait_holds_no_link settle_wait_ends_at_once_when_stopping
S!:safe guard_refuses_when_armed guard_fails_closed_on_unexpected_coordinator_shapes guard_refuses_modes_other_than_powerlink_and_standard_plus guard_refuses_without_a_running_protocol
D:x-idle guard_refuses_while_pyvisonic_has_work_in_flight guard_waits_out_a_short_burst_of_pyvisonic_traffic the_busy_condition_is_logged_at_debug
S:cfg enrol_reports_incomplete_when_a_later_step_is_refused
S!:logs leak_check_finds_the_encodings nothing_logged_or_returned_holds_the_download_code
D:x-code the_download_code_pyvisonic_holds_is_used an_untrusted_pyvisonic_code_is_not_used a_malformed_pyvisonic_code_refuses
R:r-ent reed_switch_stays_enabled_by_default
D:x-seed seeded_device_class_follows_the_coordinator a_class_change_from_the_coordinator_notifies_the_entities a_record_read_from_the_panel_beats_the_seed
S:own the_cloud_uplink_stays_held_until_installer_mode_ends
D:x-hold the_cloud_uplink_is_held_for_each_attempt an_uplink_whose_busy_check_fails_counts_as_busy
S:dlcache b0_reads_leave_the_uplink_download_cache_alone a_b0_write_expires_the_uplink_download_cache_once a_download_session_expires_the_uplink_download_cache
S!:safe no_manager_while_panel_configuration_is_off
""",
    "tests/test_image_assembly.py": """
* S:master-img
V:v@film_crc f4_crc16_matches_frames_captured_off_the_wire
""",
    "tests/test_download_stop_denied.py": "* S:master-dl",
}


def test_names() -> dict[str, list[str]]:
    """Every test function at the tag, per file, in source order (read with ast, nothing imported)."""
    out: dict[str, list[str]] = {}
    for path in sorted((oracle.TREE / "tests").rglob("*.py")):
        names = [n.name for n in ast.walk(ast.parse(path.read_text())) if isinstance(n, (ast.FunctionDef, ast.AsyncFunctionDef)) and n.name.startswith("test")]
        if names:
            ordered = sorted(names, key=lambda name: next(n.lineno for n in ast.walk(ast.parse(path.read_text())) if getattr(n, "name", None) == name))
            out[str(path.relative_to(oracle.TREE))] = ordered
    return out


def parse_code(code: str) -> dict:
    head, _, rest = code.partition(":")
    group, _, fam = rest.partition("@")
    if head[0] not in BUCKETS or group not in GROUPS:
        raise SystemExit(f"triage: bad code {code}")
    return {"bucket": BUCKETS[head[0]], "safety": "!" in head, "group": group, "family": fam}


def assign() -> list[dict]:
    rows = []
    names = test_names()
    if set(names) != set(TABLE):
        raise SystemExit(f"triage: files differ: {sorted(set(names) ^ set(TABLE))}")
    for file, tests in names.items():
        default = None
        chosen: dict[str, dict] = {}
        for line in TABLE[file].strip().splitlines():
            code, *listed = line.split()
            if code == "*":
                default = parse_code(listed[0])
                continue
            for short in listed:
                name = "test_" + short
                if name not in tests or name in chosen:
                    raise SystemExit(f"triage: {file}::{name} is unknown or listed twice")
                chosen[name] = parse_code(code)
        for name in tests:
            entry = chosen.get(name) or default
            if entry is None:
                raise SystemExit(f"triage: {file}::{name} has no bucket")
            rows.append({"file": file, "name": name, **entry})
    return rows


def render(rows: list[dict]) -> str:
    out = ["# Per-test triage of the Python reference", ""]
    out += [
        f"Generated by `tools/exporter/triage.py` from the tree at tag `{oracle.TAG}`. Do not edit by hand: change the table in that",
        "file and run it again. `check.py` fails when this document is stale or a test has no bucket.",
        "",
        "## How to read it",
        "",
        "| Bucket | Meaning | What happens next |",
        "|---|---|---|",
        "| VECTOR | A pure function: bytes or numbers in, bytes or numbers out | Golden vectors in `tests/vectors/`. The family is named. `-` means pure but not exported in this pass |",
        "| SCENARIO | Behaviour over time | Becomes a scenario on the virtual clock. Grouped below by the behaviour it pins |",
        "| DROPPED | Tests code the plan does not carry over | Nothing to port. The mechanism is named |",
        "| REPLACED | Tests Home Assistant glue | The ESPHome surface gets its own tests in Phase 6 |",
        "",
        "Rules used for rows the four buckets do not name:",
        "",
        "- A test of the TCP link to the serial bridge (`transport.py`, `esp.py`) is DROPPED when it pins socket life cycle. It is",
        "  SCENARIO when it pins something the line scheduler must still do (ACK policy, reply matching, stale input).",
        "- For the eight files that `docs/design/arbiter-manager-triage.md` section 10 also rules on, this table follows its fate:",
        "  GATE, SCN and MOCK are SCENARIO here, VEC is VECTOR, DROP is DROPPED, HA is REPLACED. UNIT has no bucket of its own and is",
        "  placed by what the test does. Every GATE test carries the safety mark. A test of a dropped dual-master mechanism is",
        "  SCENARIO when that document names a scheduler scenario for what replaces it. The two tables agree on every row",
        "  of that document under this mapping. The generator compares them each time it runs: it refuses to write this file,",
        "  and `check.py` fails, when a row of that document has another fate than the bucket here.",
        "- A test of Python packaging, imports, documentation text or object repr is DROPPED.",
        "- A test of map chain resolution is DROPPED from the port but stays alive in Python: the map generator uses that code.",
        "- An async test that only calls a pure function is VECTOR.",
        "- A test marked **S** pins a safety rule (plan S1 to S7). Those are ported first, red then green.",
        "",
        "Counting basis: test *functions* found with `ast` in `tests/` at the tag. Parametrised cases are not counted separately",
        "(pytest collects 374 and 939 items from the two packages). Two files, 24 functions, cannot be collected at the tag because",
        "they load pyvisonic sources that are not in the tree. They are classified by reading.",
        "",
    ]
    total = Counter(r["bucket"] for r in rows)
    out += ["## Counts", "", "| Bucket | Tests | Of which safety |", "|---|---|---|"]
    for bucket in BUCKETS.values():
        out.append(f"| {bucket} | {total[bucket]} | {sum(1 for r in rows if r['bucket'] == bucket and r['safety'])} |")
    out.append(f"| total | {len(rows)} | {sum(1 for r in rows if r['safety'])} |")
    out += ["", "| File | Tests | VECTOR | SCENARIO | DROPPED | REPLACED | Safety |", "|---|---|---|---|---|---|---|"]
    files = list(dict.fromkeys(r["file"] for r in rows))
    for file in files:
        mine = [r for r in rows if r["file"] == file]
        c = Counter(r["bucket"] for r in mine)
        out.append(f"| `{file}` | {len(mine)} | {c['VECTOR']} | {c['SCENARIO']} | {c['DROPPED']} | {c['REPLACED']} | {sum(r['safety'] for r in mine)} |")
    exported = sum(1 for r in rows if r["bucket"] == "VECTOR" and r["family"] != "-")
    out += ["", f"Of the {total['VECTOR']} VECTOR tests, {exported} are covered by an exported family and {total['VECTOR'] - exported} are pure but not",
            "exported in this pass (map lookup helpers: the map generator decides which lookups the firmware table needs).", ""]

    def section(title: str, bucket: str, intro: str) -> None:
        out.extend([f"## {title}", "", intro, ""])
        keys = [k for k in GROUPS if any(r["bucket"] == bucket and r["group"] == k for r in rows)]
        out.extend(["| Group | Tests | Safety | Note |", "|---|---|---|---|"])
        for key in keys:
            mine = [r for r in rows if r["bucket"] == bucket and r["group"] == key]
            out.append(f"| {GROUPS[key][0]} | {len(mine)} | {sum(r['safety'] for r in mine)} | {GROUPS[key][1]} |")
        out.append("")
        for key in keys:
            mine = [r for r in rows if r["bucket"] == bucket and r["group"] == key]
            out.extend([f"### {GROUPS[key][0]}", ""])
            for r in mine:
                mark = " **S**" if r["safety"] else ""
                out.append(f"- `{r['file']}::{r['name']}`{mark}")
            out.append("")

    out += ["## Safety tests, to be ported first", "",
            "Each pins one of: allow flags (S1), one payload is one allowlisted frame (S2), check_safe_to_configure (S3), session gap and",
            "installer handling (S5), the sensitive setting filter and redaction (S6), no acknowledgement on refusal, dry run.", "",
            "| Test | Bucket | Group |", "|---|---|---|"]
    for r in rows:
        if r["safety"]:
            where = r["family"] if r["bucket"] == "VECTOR" else GROUPS[r["group"]][0]
            out.append(f"| `{r['file']}::{r['name']}` | {r['bucket']} | {where} |")
    out.append("")
    section("SCENARIO tests by behaviour", "SCENARIO", "Each group is a specification for a later package. The tests in it are the cases to reproduce on the virtual clock.")
    section("DROPPED tests by mechanism", "DROPPED", "Nothing to port. The note says which line of the plan's triage table or of G0 section 2 drops the mechanism.")
    section("REPLACED tests", "REPLACED", "Home Assistant glue. Phase 6 writes new tests against the ESPHome surface.")
    out += ["## VECTOR tests and the family that carries each", "", "| Test | Family | Safety |", "|---|---|---|"]
    for r in rows:
        if r["bucket"] == "VECTOR":
            out.append(f"| `{r['file']}::{r['name']}` | {'`' + r['family'] + '`' if r['family'] != '-' else '-'} | {'S' if r['safety'] else ''} |")
    out += ["", "## Every test, in file order", "", "| Test | Bucket | Group or family | Safety |", "|---|---|---|---|"]
    for r in rows:
        where = r["family"] if r["bucket"] == "VECTOR" else GROUPS[r["group"]][0]
        out.append(f"| `{r['file']}::{r['name']}` | {r['bucket']} | {where} | {'S' if r['safety'] else ''} |")
    return "\n".join(out) + "\n"


def disagreements(rows: list[dict]) -> list[str]:
    """Rows of the hand-written triage whose fate is not the bucket this table gives the same test.

    The sentence in the document says the two agree. This is what keeps it true.
    """
    if not OTHER.is_file():
        return [f"{OTHER.relative_to(oracle.REPO)} is missing"]
    text = OTHER.read_text()
    start = text.find("## 10. Test fates")
    if start < 0:
        return [f"{OTHER.name} has no section 10"]
    end = text.find("\n## ", start + 1)
    section = text[start:end if end > 0 else len(text)]
    mine = {(r["file"], r["name"]): r["bucket"] for r in rows}
    found = re.findall(r"^\| ([a-z]+)-\d+ \| `(test_\w+)` \| \d+ \| ([A-Z]+) \|", section, re.M)
    if not found:
        return [f"{OTHER.name} section 10 has no rows this generator can read"]
    out = []
    for prefix, name, fate in found:
        file = OTHER_FILES.get(prefix)
        if file is None or fate not in OTHER_FATES:
            out.append(f"{prefix} {name}: unknown file prefix or fate {fate}")
        elif (file, name) not in mine:
            out.append(f"{file}::{name} is in {OTHER.name} and not in the reference tree")
        elif OTHER_FATES[fate] not in (None, mine[(file, name)]):
            out.append(f"{file}::{name} is {fate} there and {mine[(file, name)]} here")
    return out


def main() -> int:
    oracle.guard()
    rows = assign()
    differ = disagreements(rows)
    if differ:
        print(f"triage: {OTHER.name} and this table disagree on {len(differ)} rows:\n  " + "\n  ".join(differ[:20]), file=sys.stderr)
        return 1
    text = render(rows)
    if "--check" in sys.argv[1:]:
        if not DOC.is_file() or DOC.read_text() != text:
            print("triage: docs/design/test-triage.md is stale; run tools/exporter/triage.py", file=sys.stderr)
            return 1
        print(f"triage: {len(rows)} tests, document is current")
        return 0
    DOC.write_text(text)
    c = Counter(r["bucket"] for r in rows)
    print(f"triage: {len(rows)} tests: " + ", ".join(f"{b} {c[b]}" for b in BUCKETS.values()) + f"; safety {sum(r['safety'] for r in rows)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
