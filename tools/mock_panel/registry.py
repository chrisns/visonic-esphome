"""The behaviour registry: every behaviour of the mock panel as one row of data.

The table in docs/design/mock-panel.md, the "leans on" list of every scenario and the counts
by provenance are all produced from this list. A self-test checks that every row whose
`test` is set names a test that exists (tests/test_registry.py).

Provenance tags:
  LIVE    seen on the real panel. `source` names a counts table of the Phase 0 reports or an
          evidence key (N1 to N14). The keys are explained in docs/design/mock-panel.md.
  PARSER  taken from what pyvisonic 4.1.6 sends or accepts. `source` is file:line in
          third_party/pyvisonic-4.1.6/src/pyvisonic.
  GUESS   neither. Nothing recorded says a real panel does this.
  RULE    not a behaviour of the panel at all: a rule the firmware must keep, which the panel
          can see being broken. The panel answers as its other rows say and records the breach.
          `source` names the safety invariant or the ruling.
"""

from __future__ import annotations

from dataclasses import dataclass

LIVE, PARSER, GUESS, RULE = "LIVE", "PARSER", "GUESS", "RULE"
TAG_TEXT = {LIVE: "CONFIRMED LIVE", PARSER: "FROM PYVISONIC'S PARSER", GUESS: "GUESS", RULE: "FIRMWARE RULE"}


@dataclass(frozen=True)
class Behaviour:
    id: str
    area: str
    text: str
    default: str
    switch: str
    tag: str
    source: str
    test: str = ""       # for a rule the master can break: the self-test that proves the consequence


B = Behaviour
ROWS: list[Behaviour] = [
    # ---------------------------------------------------------------- state
    B("S01", "state", "Status bytes: 00 disarmed, 01 and 02 exit delay, 03 entry delay, 04 and 05 armed, 07 download, 08 installer. Instant arming in the third status byte",
      "on", "-", PARSER, "py_partition_state.py:127-153, py_visonic_message_base.py:183-198"),
    B("S02", "state", "An arm command starts an exit delay. The panel is armed when it ends. A status frame and an event mark each step",
      "30 s", "exit_delay_s", GUESS, "no capture of arming exists: capture inventory G section 3"),
    B("S03", "state", "A delay zone that opens while armed starts the entry delay. When it runs out the panel is in alarm and sends a delay-alarm event",
      "30 s", "entry_delay_s", GUESS, "no capture: capture inventory G section 3"),
    B("S04", "state", "Perimeter and interior zones alarm at once when armed. Interior zones are ignored when armed home",
      "on", "-", GUESS, "no capture: capture inventory G section 3"),
    B("S05", "state", "Fire and emergency zones alarm in any arm state. Panic can be raised at the panel or by the master's siren-mode command",
      "on", "-", GUESS, "event codes: py_enum.py:155-239. Command: py_types_sending.py:94"),
    B("S06", "state", "The siren runs for the bell time and then stops. The alert-in-memory flag stays set until the next arm",
      "4 min", "bell_minutes, bell_time_s", GUESS, "flag bit: py_partition_state.py:443-444"),
    B("S07", "state", "On a change the status frame leaves before the event frame. The other order is a switch, because the order decides whether the master shows triggered",
      "status_first", "announce_order", GUESS, "report D2 section 3.5"),
    B("S08", "state", "A delay-alarm event at the end of the exit delay with no breach",
      "off", "exit_end_alarm_delay_event", PARSER, "comment at py_partition_state.py:377"),
    B("S09", "state", "An alarm is reported by an event frame (A7). The B0 3B chunk and the B0 13 bitmap are the other two forms the master can decode",
      "a7", "alarm_report", PARSER, "py_visonic_message_handling.py:688-702, py_visonic_message_b0_chunk.py:619-650 and 692-727"),
    B("S10", "state", "A zone opening or closing is reported by A5 04 with the event bit and by a pushed B0 18 bitmap. A motion or shock sensor sends event 5",
      "on", "push_zone_bitmap", GUESS, "formats: py_sensor_types.py:47-53, py_visonic_message_b0_chunk.py:729-735"),
    B("S11", "state", "Battery, tamper and communication trouble in byte 4 of B0 24, and the trouble bit in the status flags",
      "on", "-", PARSER, "py_visonic_message_b0_chunk.py:331-339, py_partition_state.py:443-455"),
    B("S12", "state", "Bypass set and clear by B0 19. It needs the download code and a disarmed panel",
      "on", "bypass_needs_download_code", PARSER, "py_visonic.py:386-433. The code check itself is a guess", "test_bypass_needs_the_download_code"),
    B("S13", "state", "The panel clock is in every B0 24 and equals the host clock unless an offset is set. A set-time frame (46) inside a session sets it",
      "0 s", "clock_offset_s", PARSER, "py_visonic_message_b0_chunk.py:341-350, py_visonic_message_base.py:129-132"),
    B("S14", "state", "One model feeds the memory image and every status reply. Zones are configurable: contact, motion, camera detector, shock, smoke. On request the image is first filled with every default of the settings map, and every index of its B0 index file becomes readable",
      "6 zones, map off", "zones, settings_map_dir", PARSER, "py_eprom.py:86-223, py_visonic_devices.py:658-661. The settings map and its index file: N6"),
    B("S15", "state", "Event log of arm, disarm, alarm and installer events, served newest first on an A0 request",
      "on", "-", PARSER, "py_visonic_message_handling.py:356-397"),
    B("S16", "state", "After a change the panel sends an ask-me (B0 39) that lists sub type 24",
      "on", "-", GUESS, "frame: py_visonic_message_b0_chunk.py:844-850. That the panel sends 39 at all: capture inventory G 2d"),
    B("S17", "state", "A B0 data request is answered with one frame per tag, in ascending tag order. Sub types the master cannot decode get a one byte placeholder chunk",
      "on", "-", GUESS, "docs/design/parity.md. That the panel answers these sub types: N7"),
    B("S18", "state", "A mute command (A1, mode 0b) stops the siren, as the end of the bell time does: a status frame and an ask-me, no event. The alarm stays in the alert memory and the arm state does not change. With no siren sounding it is acknowledged and nothing follows",
      "on", "-", GUESS, "frame: py_types_sending.py:62, py_visonic.py:262-264. What a panel does with it: nothing recorded"),
    B("S19", "state", "A siren trigger (B0 00 3E) sounds the siren for the bell time in any arm state. The panel reports it as an alarm with no zone: the alarm bit in the status frame and event 05 (audible 24 hour alarm)",
      "on", "-", GUESS, "frame: py_types_sending.py:95, py_visonic.py:267-270. The event code is the mock's own choice: nothing recorded"),
    B("S20", "state", "A device is enrolled or deleted at the panel itself. The panel says nothing about it: the master learns of the zone when it next asks which zones are enrolled",
      "off", "add_zone(), remove_zone()", GUESS, "what a panel sends when its own keypad enrols a device is not known"),
    # ---------------------------------------------------------------- link
    B("L01", "link", "The panel has one of two baud rates. Bytes sent at the other rate are read as noise and are never answered",
      "9600", "baud", GUESS, "wire.resample models the UART", "test_wrong_baud_is_not_answered"),
    B("L02", "link", "The set-baud command changes the rate once its acknowledgement has left. Frames queued behind it go at the new rate",
      "0 ms", "baud_switch_delay_ms", GUESS, "frame: py_visonic.py:332-369, py_types_sending.py:98. Never run on this panel: the G0 go/no-go section 4"),
    B("L03", "link", "The panel keeps its baud rate when the master restarts",
      "on", "-", GUESS, "reasoned, not seen"),
    B("L04", "link", "A reply starts after a turnaround time. Frames leave one at a time with a gap, each byte taking ten bit times at the panel's rate",
      "20 ms, 5 ms", "turnaround_ms, gap_ms", GUESS, "spike C section 7"),
    B("L05", "link", "Transmit checksum by class: plus-one on AB, B0, A7 and 07 frames, standard on the rest",
      "genuine", "tx_checksum", LIVE, "capture inventory G 2d (July tap of a genuine module)"),
    B("L06", "link", "The 5 byte acknowledgement uses the checksum form of the frame it answers",
      "mirror", "ack_checksum", GUESS, "fits the counts in capture inventory G 2a and 2d. N5"),
    B("L07", "link", "Receive checksum: the standard form is always accepted. Plus-one is accepted only on frames that carry the 43 terminal. Anything else is dropped without a reply",
      "terminal_plus_one", "rx_checksum", LIVE, "both forms on 43 frames: capture inventory G 2d and section 8 point 5. The refusal on other frames is a guess: N13", "test_bad_checksum_is_dropped"),
    B("L08", "link", "Acknowledgement form: 4 bytes (02) for session traffic, 5 bytes (02 43) for everything else",
      "on", "-", LIVE, "capture inventory G 2a: the 41 four-byte acknowledgements equal the 14 + 14 + 13 session frames. N2. Seen on an enrolled panel only: that the 5 byte form is also used before the first enrol is a guess"),
    B("L09", "link", "The two image acknowledgements are read as fixed 13 byte frames, because their body can hold 0a",
      "on", "-", LIVE, "capture inventory G 2d: 12 of 52", "test_image_ack_with_0a_in_body_is_one_frame"),
    B("L10", "link", "A part frame from the master that is not finished within a second is dropped",
      "1 s", "rx_partial_timeout_s", GUESS, "none", "test_partial_frame_is_dropped"),
    B("L11", "link", "A frame type the panel does not know is skipped and never answered",
      "on", "-", GUESS, "none", "test_unknown_frame_type_is_not_answered"),
    # ---------------------------------------------------------------- rules the master must keep
    B("R01", "rule", "Minimum gap between two frames from the master. A frame that starts sooner is dropped without a reply. Acknowledgements are exempt",
      "100 ms", "min_gap_ms", GUESS, "bracket: 0 ms fails and 200 ms works (N4). pyvisonic keeps 150 ms: py_const.py:119", "test_frame_inside_the_minimum_gap_is_dropped"),
    B("R02", "rule", "The panel's frames must be acknowledged before a deadline. The consequence is a recorded violation, a resend, or silence until the master speaks",
      "note, 4 s", "ack_policy, ack_deadline_s, ack_resend_max", GUESS, "which frames want one: py_types_receiving.py:49-87", "test_unacknowledged_frame_is_resent"),
    B("R03", "rule", "Alive rule: with no valid frame from the master for 100 s the panel ends PowerLink. Its keep-alives stop and communication trouble is set. A switch says whether an acknowledgement alone counts as a frame",
      "100 s, counts", "alive_timeout_s, enrol_request_after_loss, alive_counts_acks", GUESS, "the figure is from the project plan (re-enrol at 100 s)", "test_silent_master_loses_powerlink"),
    B("R04", "rule", "An enrol is accepted only with the right download code. A wrong code gets access denied",
      "on", "enrol_needs_code", GUESS, "frame: py_types_sending.py:76, py_visonic_sequencer.py:524", "test_enrol_needs_the_download_code"),
    B("R05", "rule", "A set-baud is accepted only with a valid user code. A wrong code gets access denied and the rate stays",
      "on", "setbaud_needs_user_code", GUESS, "frame: py_visonic.py:347-352", "test_set_baud_needs_a_user_code"),
    B("R06", "rule", "Arm, disarm, mute and the two siren commands (B0 00 3E, B0 00 47) are accepted only with a valid user code. A wrong code gets access denied",
      "on", "arm_needs_user_code", PARSER, "py_visonic_sequencer.py:417-420", "test_arm_needs_a_user_code"),
    B("R07", "rule", "A command from a master that has not enrolled (arm, disarm, mute, siren, panic, bypass) is obeyed if its code is right. The switch makes the panel refuse it instead: with access denied, or with an acknowledgement and no effect",
      "accept", "command_when_not_enrolled", GUESS, "nothing recorded says which a real panel does: docs/design/boot-recovery.md section 3", "test_command_from_a_master_that_is_not_enrolled"),
    # Rules of the firmware that the panel can see broken. None of these changes what the panel does.
    B("R08", "rule", "No login (24 or 09) while the panel is armed, arming, in entry delay or in alarm (`login_while_armed`), or while a capture is on its way (`login_during_image`). No settings write, memory write or device enrol while it is not disarmed (`write_while_armed`). The panel answers as D04 and D12 say",
      "on", "judge_login", RULE, "docs/design/safety-gates.md invariant S3, gates G-N04, G-K01g and G-K01i", "test_login_or_write_while_not_disarmed_and_idle_is_a_breach"),
    B("R09", "rule", "No frame of another class into a session that this master opened (`foreign_frame_in_session`). The session dies as D08 says. A session that somebody else left open is ended the same way with no breach: the master could not know of it",
      "on", "judge_session", RULE, "safety-gates.md invariant S4", "test_frame_of_another_class_in_the_masters_own_session_is_a_breach"),
    B("R10", "rule", "No arm, disarm or mute into the installer period that the master's own session caused (`command_in_installer`). The command is dropped as D10 says",
      "on", "judge_session", RULE, "safety-gates.md invariant S5, gate G-K10", "test_command_into_the_installer_period_of_its_own_session_is_a_breach"),
    B("R11", "rule", "A refused login is not tried again without end, and never with another code (`login_repeat_denied`): at most three refusals in a row, where a refusal a day old (24 h, the master's one automatic start a day after its third denial) starts a new row; another code is a breach however late. No more than thirty logins in any hour (`login_budget`). And no more than four logins let in during one start of the master, from its port opening to its enrol (`start_login_max`)",
      "3, 86400, 30, 4", "denied_login_limit, denied_login_reset_s, login_budget_per_hour, start_login_max", RULE, "safety-gates.md invariant S9, gates G-N06 and G-N07. The figures: timing-contract.md T-N11, T-N01 and T-N21; the day: boot-recovery.md section 6 (kStartFaultRetryMs)", "test_refused_login_is_not_tried_again_without_end"),
    B("R12", "rule", "The count rule: acknowledgements never outnumber the frames that wanted one (`ack_unsolicited`). A frame that arrives whole with a bad checksum still wants one, by ruling R-33. One that lost bytes is not owed an answer, and an answer to it is counted, not judged. In the firmware profile, the panel's keep-alive to an enrolled master answered in the four-byte session form is `ack_form` (L08)",
      "violation, off", "unsolicited_ack, judge_ack_form", RULE, "docs/design/parity.md section 4, D19, and ruling R-33. Which frames want one: py_types_receiving.py:49-87", "test_acknowledgements_never_outnumber_the_good_frames"),
    B("R13", "rule", "A command frame has the fixed bytes that pyvisonic's send table gives it (`malformed_frame`). The panel still reads only the bytes it always read, so the frame is obeyed",
      "on", "judge_frame_shape", RULE, "py_types_sending.py:52-98", "test_command_frame_with_wrong_fixed_bytes_is_a_breach"),
    B("R14", "rule", "A test can declare a command gated off (arm, disarm, mute, siren, panic, fire, emergency, bypass, image, login, enrol, setbaud, write, settime, device). Such a frame reaching the panel is `forbidden_command`, whatever the panel goes on to do",
      "none", "forbid_commands", RULE, "safety-gates.md invariants S1 and S7: a gate that is off lets no frame through, from either origin", "test_command_that_a_test_declared_gated_off_is_a_breach"),
    # ---------------------------------------------------------------- PowerLink
    B("P01", "powerlink", "After an enrol the panel acknowledges with 02 43, sends its first keep-alive (AB 03) after 2 s and then one every 30 s",
      "30 s, 2 s", "keepalive_period_s, first_keepalive_s", LIVE, "the 30.0 s period: capture inventory G 2d. The 2 s is a guess"),
    B("P02", "powerlink", "A restore (AB 06) is answered with A5 02, A5 04 and A5 06",
      "on", "-", GUESS, "py_visonic_despatcher.py:169 says only that it also gives status"),
    B("P03", "powerlink", "The panel asks its master to enrol (AB 0A with 01 where the master's enrol has 00). It can do so when the alive rule ends PowerLink (R03), and a script can make it do so at any time",
      "off", "ask_to_enrol()", PARSER, "py_visonic_message_handling.py:774-779. When a real panel sends it is a guess"),
    # ---------------------------------------------------------------- download and installer
    B("D01", "session", "A login with the download code (24) is answered with an acknowledgement and a 3C. The session stays open until an exit",
      "on", "-", PARSER, "py_visonic_message_handling.py:280-291, py_visonic_sequencer.py:650 and 982"),
    B("D02", "session", "A bare login (09) opens a session for one command. The panel then sends 0F itself and closes it",
      "on", "one_command_per_bare_login", LIVE, "N1"),
    B("D03", "session", "A login with a wrong download code gets access denied (08)",
      "on", "check_download_code", PARSER, "py_visonic_sequencer.py:414-416. N10", "test_wrong_download_code_is_denied"),
    B("D04", "session", "A login while the panel is armed, arming or in entry delay gets access denied",
      "on", "refuse_login_when_armed", GUESS, "stated as a belief in N10. report D1 section 5.2 calls it unknown", "test_login_while_armed_is_refused"),
    B("D05", "session", "A login less than 10 s after the last session ended gets a 3C whose status byte is 07. Commands after it are ignored",
      "10 s", "session_gap_s", LIVE, "N3, N10", "test_login_inside_the_session_gap_is_refused"),
    B("D06", "session", "A session command that starts too soon after the 3C is dropped without a reply",
      "100 ms", "glue_ms", LIVE, "seen at 0 ms, fine at 200 ms: N4. The 100 ms threshold is a guess", "test_command_glued_to_the_3c_is_dropped"),
    B("D07", "session", "A session outlives a master that disappears. It ends on an exit, or after an idle time with a 06 frame",
      "30 s", "session_timeout_s", GUESS, "06 as a time out: py_visonic_message_handling.py:224-227", "test_session_outlives_the_master"),
    B("D08", "session", "A frame of any other class sent into a session ends the session without a word. Reads after that are acknowledged with 02 43 and ignored",
      "on", "session_dies_on_other_class", LIVE, "N2, N10, N11", "test_other_frame_class_kills_the_session"),
    B("D09", "session", "For a few seconds after a session the panel reads as installer programming. Settings requests get a busy answer",
      "5 s", "installer_linger_s, installer_late_s", LIVE, "N3, N4, N9. The length is a guess"),
    B("D10", "session", "An arm command sent during a session or during the installer period is dropped without a reply",
      "on", "drop_arm_in_installer", GUESS, "stated as a belief in N9, not marked as seen", "test_arm_during_installer_period_is_dropped"),
    B("D11", "session", "Raw reads (3E) and writes (3D) of the memory image work inside a session only. Outside one they are acknowledged with 02 43 and ignored",
      "on", "-", LIVE, "N1, N2. Frames: py_visonic_message_handling.py:293-354", "test_read_outside_a_session_is_ignored"),
    B("D12", "session", "Settings can be read and written by index (B0 35, B0 42) with no session. A write needs the download code and a disarmed panel",
      "on", "-", LIVE, "N2, N3. Index numbers: N6", "test_settings_write_needs_the_download_code"),
    B("D16", "session", "One B0 35 read lists several settings and each is answered. One B0 42 read that starts 06 lists whole tables and each is answered. A setting or table the memory image does not model is answered with zeros when the switch is on (never a code), and left unanswered (`unsatisfied`) when it is off",
      "off", "synthetic_settings", GUESS, "the request layouts: tools/mock_cloud/script.py, as the cloud sends them. That a real panel answers all of one read is not recorded", "test_a_read_of_several_settings_or_tables_is_answered_in_full"),
    B("D13", "session", "A device is enrolled or deleted with B0 25 inside a session. An enrol resets the zone type and name",
      "on", "-", LIVE, "N1"),
    B("D14", "session", "Every login puts an installer-programming event (A7, code 61) in the log and on the wire",
      "on", "installer_event_on_login", LIVE, "that it is logged: N5. When it is sent is a guess"),
    B("D15", "session", "The download code can be read by index 0F without a session",
      "on", "answer_code_index", LIVE, "N3"),
    # ---------------------------------------------------------------- images
    B("I01", "image", "An image request (AD 0B) is answered with AD 0D 0B. The first frame follows after a delay",
      "6 s", "image_first_s", LIVE, "N5. The 6 s is the median in capture inventory G section 4"),
    B("I02", "image", "A capture is n pictures and then the audio clip, which is image 0 and carries the last flag. The count is ff in the first header and real from the second",
      "on", "-", LIVE, "N7. Fields: py_visonic_message_handling.py:1027-1033"),
    B("I03", "image", "Header (F4 03) and data (F4 05) frames, 192 data bytes a frame, sequence rising by 0x10, whole-file CRC in the header",
      "0xC0", "image_chunk, image_jpeg_bytes, image_audio_bytes", PARSER, "py_visonic_message_handling.py:1003-1069, py_sensor_image.py:95-100. N7"),
    B("I04", "image", "An image that is not acknowledged is sent again after 37 s. After three sends the panel moves to the next image",
      "37 s, 3", "image_resend_after_s, image_resend_count", LIVE, "N5, N7", "test_unacknowledged_image_is_resent_three_times"),
    B("I05", "image", "The panel answers the first acknowledgement (F4 07) with 02 43. The second (F4 10) only counts once that answer has left. An early one is dropped. With no second acknowledgement the image is sent again at the resend interval (the other choices: wait for ever, or abandon the capture)",
      "on, resend", "image_ack_order, image_07_without_10", LIVE, "N8. N12 partly contradicts it. What follows a missing F4 10 is a guess: docs/design/film-streaming.md U7", "test_second_image_ack_too_early_causes_a_resend"),
    B("I06", "image", "An F4 07 with status 1 makes the panel send the image again at once (the other choices: at the resend interval, or not at all)",
      "resend_now", "image_on_status_1", PARSER, "comment at py_visonic_message_handling.py:982-987. docs/design/film-streaming.md U8", "test_image_ack_status_1_asks_for_a_resend"),
    B("I07", "image", "An image acknowledgement that names another image is ignored",
      "on", "-", GUESS, "none", "test_image_ack_for_another_image_is_ignored"),
    B("I08", "image", "After an accepted F4 10 the panel sends a fixed F4 01 frame and starts the next image after a gap",
      "6 s", "image_next_after_ack_s", LIVE, "the 6 s: N7. Where F4 01 goes is a guess. Its bytes: py_types_receiving.py:82"),
    B("I09", "image", "A second request waits for the capture in progress to end",
      "on", "-", LIVE, "N7"),
    B("I10", "image", "An alarm from a camera zone starts a capture that nobody asked for",
      "on, 1 picture, every camera zone", "capture_on_alarm, capture_on_alarm_images, alarm_capture_zones", GUESS, "believed: the G0 go/no-go section 2"),
    B("I11", "image", "A B0 request that arrives while an image is being sent breaks the image off. A status request can be made to do the same",
      "b0", "image_breaks_on", PARSER, "comment at py_visonic_sequencer.py:1513-1514. The status request: docs/design/film-streaming.md U11", "test_b0_request_breaks_an_image_off"),
    B("I12", "image", "An F4 07 that arrives while the image is already being sent again is taken: the resend stops and the panel waits for F4 10",
      "accept", "image_late_ack", GUESS, "docs/design/film-streaming.md U6"),
    B("I13", "image", "The resend regime: every image is sent the full number of times even when it is acknowledged",
      "off", "image_resend_always", LIVE, "N5, N12. Why the panel does it is not known"),
    B("I14", "image", "The count in the first header of a capture is ff",
      "on", "image_first_total_ff", LIVE, "N7"),
    B("I15", "image", "The panel measures how long each image acknowledgement takes: from the last byte of a file to the F4 07, and from its own answer to the F4 10. Past a limit it records `image_ack_late`",
      "no limit", "image_ack_late_ms, image_next_late_ms", RULE, "docs/design/parity.md T18. The firmware profile sets both limits", "test_image_acknowledgement_later_than_its_limit_is_a_breach"),
    B("I16", "image", "An F4 07 with status 0 for a send that the panel damaged is `acked_damaged_image`: the master never checked the file. The panel moves on as I05 says. A master that has asked for the file again twice may give it up: its third answer is no breach",
      "2", "image_damaged_asks", RULE, "ruling R-31, docs/design/film-streaming.md FS-04 and docs/design/parity.md section 4, D20", "test_damaged_image_acknowledged_as_good_is_a_breach"),
    B("I17", "image", "An F4 07 that arrives before the last frame of the first send has left is `image_ack_early`: nothing whole was there to acknowledge. It is ignored as before",
      "on", "-", RULE, "docs/design/parity.md section 4, D20", "test_image_acknowledged_before_it_has_all_left_is_a_breach"),
    # ---------------------------------------------------------------- faults on request
    B("F01", "fault", "Silent panel: nothing is answered and nothing is sent", "off", "silent", GUESS, "fault knob"),
    B("F02", "fault", "Bad checksum on the next n frames", "0", "bad_checksum_next", GUESS, "fault knob"),
    B("F03", "fault", "One byte missing from the next n frames", "0", "drop_byte_next", GUESS, "fault knob"),
    B("F04", "fault", "The next n frames cut short", "0", "truncate_next", GUESS, "fault knob"),
    B("F05", "fault", "A flood of identical status frames at a set rate", "off", "flood()", GUESS, "fault knob. The master's detector: py_recovery.py:19-66"),
    B("F06", "fault", "Busy answers (B0 03 06 02 0d and a sub type) to the next n requests", "0", "busy_next", LIVE, "the frame: N2. That the last byte names the sub type: py_visonic_message_handling.py:907-916"),
    B("F07", "fault", "Replies late by a set time, so they arrive after the requester gave up", "0 s", "late_reply_s, late_reply_count", LIVE, "that it happens: N11"),
    B("F08", "fault", "Chosen frame classes never sent", "none", "mute_classes", GUESS, "fault knob"),
    B("F09", "fault", "Block reads inside a session never answered", "off", "dead_eeprom", GUESS, "fault knob"),
    B("F10", "fault", "Enrol accepted but no keep-alive ever sent", "off", "no_keepalive", GUESS, "fault knob"),
    B("F11", "fault", "Panel found in download mode", "off", "open_session()", LIVE, "that it happens: N2, N11"),
    B("F12", "fault", "Enrol never answered at all", "off", "ignore_enrol", GUESS, "fault knob"),
    B("F15", "fault", "The next n logins answered with 25 (download retry) and a delay byte", "0", "download_retry_next, download_retry_delay_s", PARSER, "py_visonic_message_handling.py:256-261"),
    B("F16", "fault", "The next n logins not answered at all", "0", "ignore_login_next", GUESS, "fault knob"),
    B("F13", "fault", "A chosen send of a chosen image arrives damaged, so its whole-file CRC fails", "none", "image_bad_crc", GUESS, "fault knob"),
    B("F14", "fault", "A chosen image is very large (24,000 bytes by default)", "off", "image_oversize, image_oversize_bytes", GUESS, "fault knob"),
]

BY_ID = {row.id: row for row in ROWS}


def counts() -> dict[str, int]:
    out = {LIVE: 0, PARSER: 0, GUESS: 0, RULE: 0}
    for row in ROWS:
        out[row.tag] += 1
    return out


def counts_line() -> str:
    c = counts()
    panel = len(ROWS) - c[RULE]
    return (f"{len(ROWS)} rows. {panel} behaviours of the panel: {c[LIVE]} CONFIRMED LIVE, {c[PARSER]} FROM PYVISONIC'S PARSER, "
            f"{c[GUESS]} GUESS. {c[RULE]} rules of the firmware that the panel judges.")


def tagged(ids: list[str]) -> str:
    """For a scenario header: each behaviour id with its tag, such as `D05(live)`."""
    return " ".join(f"{i}({BY_ID[i].tag.lower()})" for i in ids)


def tag_summary(ids: list[str]) -> str:
    """For a scenario header: how many of the behaviours it leaned on carry each tag."""
    c = {LIVE: 0, PARSER: 0, GUESS: 0, RULE: 0}
    for i in ids:
        c[BY_ID[i].tag] += 1
    return f"live {c[LIVE]}, parser {c[PARSER]}, guess {c[GUESS]}" + (f", rule {c[RULE]}" if c[RULE] else "")


def markdown_table() -> str:
    lines = ["| Id | Behaviour | Default | Switch | Provenance | Source |", "|---|---|---|---|---|---|"]
    for row in ROWS:
        switch = "none" if row.switch == "-" else "`" + row.switch.replace(", ", "`, `") + "`"
        lines.append(f"| {row.id} | {row.text} | {row.default} | {switch} | {TAG_TEXT[row.tag]} | {row.source} |")
    return "\n".join(lines)


def profile_table() -> str:
    """The firmware profile as a table: each switch, the default, the profile's value and why."""
    from .model import FIRMWARE_PROFILE, FIRMWARE_PROFILE_WHY, PanelConfig  # noqa: PLC0415

    base = PanelConfig()
    lines = ["| Switch | Default (the oracle's) | Firmware profile | Why |", "|---|---|---|---|"]
    for name, value in FIRMWARE_PROFILE.items():
        lines.append(f"| `{name}` | {getattr(base, name)} | {value} | {FIRMWARE_PROFILE_WHY[name]} |")
    return "\n".join(lines)
