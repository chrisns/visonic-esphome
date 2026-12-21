# The strict mock PowerMaster-30

Work package WP2. Code: `tools/mock_panel/`. Self-tests: `tools/mock_panel/tests/`.

This is the panel that both masters face: pinned pyvisonic 4.1.6 in the oracle (`tools/oracle/`), and
later the C++ firmware. It is one implementation, used three ways. It is strict by default. A master
that breaks a rule gets the consequence a real panel is known or believed to have, and the rule is
written to a violation list that a test can fail on.

Read section 7 before trusting anything this mock says about a real panel.

## 1. Files and the three ways to use it

| File | What |
|---|---|
| `panel.py` | `MockPanel`: the model. No asyncio, no sockets, no clock of its own |
| `model.py` | `PanelConfig` (every switch), the zones, the memory image |
| `wire.py` | Checksums, frame building, the reader for frames a master sends, the image CRC, a UART read at the wrong baud |
| `registry.py` | Every behaviour as one row of data. The table in section 3 is printed from it |
| `images.py` | Synthetic picture and sound files |
| `inproc.py` | `VirtualLine`: the panel on somebody else's loop, with a serial line and a baud rate at each end |
| `tcp_server.py` | The panel as a TCP server on 127.0.0.1 |
| `trace.py` | Writer and reader for traces in the repo fixture format |

Standard library only. The self-tests pass on Python 3.10, 3.12, 3.14 and 3.15.

**In process, on virtual time.** The oracle builds a `VirtualLine` on its virtual-time loop and
registers it as a serial port. pyvisonic's connection manager opens it, probes it, changes its
baud rate and closes it. Nothing sleeps.

**As a TCP server.** For the ESPHome host build and for end-to-end runs. Real time. See section 5.

```
cd tools && python3 -B -m mock_panel serve --uart-port 47001 --control-port 47002 --record run.jsonl
```

**As a recorder.** Both of the above can write a trace (`docs/design/trace-format.md`). The oracle
writes the committed traces in `tests/scenarios/`. The TCP server writes one with `--record`.

The model takes a scheduler with two methods, `now_ns()` and `call_at_ns(when, fn, *args)`, and a
callback for each frame it transmits. Bytes from the master go in through
`rx_bytes(data, baud, t_first_ns, t_last_ns)`, tagged with the rate they were sent at.

## 2. Provenance

Every behaviour carries one of three tags.

| Tag | Meaning |
|---|---|
| CONFIRMED LIVE | Seen on the real panel. The source is a counts table in `docs/phase0/G-capture-inventory.md` or one of the notes below |
| FROM PYVISONIC'S PARSER | Taken from what pyvisonic 4.1.6 sends or accepts. The source is file:line in `third_party/pyvisonic-4.1.6/src/pyvisonic` |
| GUESS | Neither. Nothing recorded says a real panel does this |

A row tagged CONFIRMED LIVE can still hold a guessed number. The source column says which part was
seen and which was not. No capture log was read for this work. The live evidence is second hand: it
comes from notes and code comments written by whoever ran the live tests, and from the counts in the
capture inventory.

Evidence keys used in the source column. Paths starting `pl31/` are under
a private research tree that is not published. Paths starting `uplink/` are under the oracle tree.

| Key | Where | What it records |
|---|---|---|
| N1 | `pl31/SPEC.md` section 13l | A bare `09` login is answered with `02` and `3C` in about 0.2 s. The panel closes the session itself with `0F` after each command. Enrol and delete by `B0 25`. An enrol resets the zone type and name |
| N2 | `pl31/SPEC.md` section 13m | Settings read and written by index with no login. Busy is `b0 03 06 02 0d xx`. Commands outside a session are acknowledged `02 43 ba` and ignored. A `09` session survives about one command when another master is talking |
| N3 | `pl31/SPEC.md` section 13n | A session puts the panel in installer programming for some seconds: B0 settings requests get busy. A login too soon after a session gets a 3C with status byte 07 and the read goes unanswered. Index 0x24 answers revision and type. Index 0x0F answers the download code. The verified index list |
| N4 | `pl31/SPEC.md` section 13o | A command sent in the same instant as the 3C is dropped, four of four. A 0.2 s pause fixes it. After a session, wait 10 s. The panel shows installer programming for some seconds |
| N5 | `pl31/SPEC.md` sections 13 and 13b | The image request `ad 0b`, the answer `ad 0d 0b`, the F4 stream some seconds later. Each image sent 3 times about 37 s apart when nothing acknowledges it. Each download cycle logs an installer-programming event. The panel sometimes acknowledges with `02 43 bb` |
| N6 | `uplink/custom_components/visonic/panel_config/maps/b0_index_pmax_8_63.json` and the settings map beside it | Which index number reads which setting, and the memory address of each |
| N7 | `pl31/IMAGES-EVENTS-PLAN.md` sections 0, A1 and (c) | Eleven files for ten pictures. The last has id 00, is the audio clip and carries the last flag. Every header after the first carries the real count. A second request is queued. A genuine module acknowledges about 0.1 s after an image and the next header follows about 6 s later. Which B0 sub types the panel answers to the master's polls |
| N8 | `uplink/custom_components/visonic/direct/pl31/arbiter.py:831-833` | The second image acknowledgement written back to back with the first was dropped by the panel and every image was sent three times |
| N9 | `uplink/custom_components/visonic/panel_config/manager.py:14-18, 734-736, 761-762` | An arm sent while the panel is in installer programming "would be refused" (a belief, not marked as seen). The panel can read disarmed and report installer mode a moment later (seen) |
| N10 | `uplink/custom_components/visonic/panel_config/engine.py:14-17, 28-29, 434-435, 461-466` | A session dies silently when another master talks. `0D 08` means armed or a wrong download code. The 3C with status 07. The dropped command after the login |
| N11 | `uplink/custom_components/visonic/direct/pl31/arbiter.py:608-616` | A reply can arrive after the requester gave up. Requests sent into another master's download end that download |
| N12 | `pl31/panel-config/LIVE-TEST-2026-12-17.md` item 12 | The panel still sent each image three times with the second acknowledgement sent separately by hand. Cause unknown. This weakens N8 |
| N13 | `uplink/custom_components/visonic/panel_config/frames.py:9-14` | Frames with the 43 terminal arrive in both checksum forms. Frames without it only in the standard form |
| N14 | `uplink/tests/panel_config/fake_panel.py` | The existing fake. Two behaviours learnt on the real panel are off by default there (`drop_glued_commands`, `busy_after_session`). Both are on by default here (D06, D09) |

## 3. The behaviours

Printed by `cd tools && python3 -B -m mock_panel table`. A self-test fails if this table and
`registry.py` differ. Counts: see `python3 -B -m mock_panel counts`.

<!-- table:begin -->
97 rows. 87 behaviours of the panel: 26 CONFIRMED LIVE, 16 FROM PYVISONIC'S PARSER, 45 GUESS. 10 rules of the firmware that the panel judges.

| Id | Behaviour | Default | Switch | Provenance | Source |
|---|---|---|---|---|---|
| S01 | Status bytes: 00 disarmed, 01 and 02 exit delay, 03 entry delay, 04 and 05 armed, 07 download, 08 installer. Instant arming in the third status byte | on | none | FROM PYVISONIC'S PARSER | py_partition_state.py:127-153, py_visonic_message_base.py:183-198 |
| S02 | An arm command starts an exit delay. The panel is armed when it ends. A status frame and an event mark each step | 30 s | `exit_delay_s` | GUESS | no capture of arming exists: capture inventory G section 3 |
| S03 | A delay zone that opens while armed starts the entry delay. When it runs out the panel is in alarm and sends a delay-alarm event | 30 s | `entry_delay_s` | GUESS | no capture: capture inventory G section 3 |
| S04 | Perimeter and interior zones alarm at once when armed. Interior zones are ignored when armed home | on | none | GUESS | no capture: capture inventory G section 3 |
| S05 | Fire and emergency zones alarm in any arm state. Panic can be raised at the panel or by the master's siren-mode command | on | none | GUESS | event codes: py_enum.py:155-239. Command: py_types_sending.py:94 |
| S06 | The siren runs for the bell time and then stops. The alert-in-memory flag stays set until the next arm | 4 min | `bell_minutes`, `bell_time_s` | GUESS | flag bit: py_partition_state.py:443-444 |
| S07 | On a change the status frame leaves before the event frame. The other order is a switch, because the order decides whether the master shows triggered | status_first | `announce_order` | GUESS | report D2 section 3.5 |
| S08 | A delay-alarm event at the end of the exit delay with no breach | off | `exit_end_alarm_delay_event` | FROM PYVISONIC'S PARSER | comment at py_partition_state.py:377 |
| S09 | An alarm is reported by an event frame (A7). The B0 3B chunk and the B0 13 bitmap are the other two forms the master can decode | a7 | `alarm_report` | FROM PYVISONIC'S PARSER | py_visonic_message_handling.py:688-702, py_visonic_message_b0_chunk.py:619-650 and 692-727 |
| S10 | A zone opening or closing is reported by A5 04 with the event bit and by a pushed B0 18 bitmap. A motion or shock sensor sends event 5 | on | `push_zone_bitmap` | GUESS | formats: py_sensor_types.py:47-53, py_visonic_message_b0_chunk.py:729-735 |
| S11 | Battery, tamper and communication trouble in byte 4 of B0 24, and the trouble bit in the status flags | on | none | FROM PYVISONIC'S PARSER | py_visonic_message_b0_chunk.py:331-339, py_partition_state.py:443-455 |
| S12 | Bypass set and clear by B0 19. It needs the download code and a disarmed panel | on | `bypass_needs_download_code` | FROM PYVISONIC'S PARSER | py_visonic.py:386-433. The code check itself is a guess |
| S13 | The panel clock is in every B0 24 and equals the host clock unless an offset is set. A set-time frame (46) inside a session sets it | 0 s | `clock_offset_s` | FROM PYVISONIC'S PARSER | py_visonic_message_b0_chunk.py:341-350, py_visonic_message_base.py:129-132 |
| S14 | One model feeds the memory image and every status reply. Zones are configurable: contact, motion, camera detector, shock, smoke. On request the image is first filled with every default of the settings map, and every index of its B0 index file becomes readable | 6 zones, map off | `zones`, `settings_map_dir` | FROM PYVISONIC'S PARSER | py_eprom.py:86-223, py_visonic_devices.py:658-661. The settings map and its index file: N6 |
| S15 | Event log of arm, disarm, alarm and installer events, served newest first on an A0 request | on | none | FROM PYVISONIC'S PARSER | py_visonic_message_handling.py:356-397 |
| S16 | After a change the panel sends an ask-me (B0 39) that lists sub type 24 | on | none | GUESS | frame: py_visonic_message_b0_chunk.py:844-850. That the panel sends 39 at all: capture inventory G 2d |
| S17 | A B0 data request is answered with one frame per tag, in ascending tag order. Sub types the master cannot decode get a one byte placeholder chunk | on | none | GUESS | docs/design/parity.md. That the panel answers these sub types: N7 |
| S18 | A mute command (A1, mode 0b) stops the siren, as the end of the bell time does: a status frame and an ask-me, no event. The alarm stays in the alert memory and the arm state does not change. With no siren sounding it is acknowledged and nothing follows | on | none | GUESS | frame: py_types_sending.py:62, py_visonic.py:262-264. What a panel does with it: nothing recorded |
| S19 | A siren trigger (B0 00 3E) sounds the siren for the bell time in any arm state. The panel reports it as an alarm with no zone: the alarm bit in the status frame and event 05 (audible 24 hour alarm) | on | none | GUESS | frame: py_types_sending.py:95, py_visonic.py:267-270. The event code is the mock's own choice: nothing recorded |
| S20 | A device is enrolled or deleted at the panel itself. The panel says nothing about it: the master learns of the zone when it next asks which zones are enrolled | off | `add_zone()`, `remove_zone()` | GUESS | what a panel sends when its own keypad enrols a device is not known |
| L01 | The panel has one of two baud rates. Bytes sent at the other rate are read as noise and are never answered | 9600 | `baud` | GUESS | wire.resample models the UART |
| L02 | The set-baud command changes the rate once its acknowledgement has left. Frames queued behind it go at the new rate | 0 ms | `baud_switch_delay_ms` | GUESS | frame: py_visonic.py:332-369, py_types_sending.py:98. Never run on this panel: the G0 go/no-go section 4 |
| L03 | The panel keeps its baud rate when the master restarts | on | none | GUESS | reasoned, not seen |
| L04 | A reply starts after a turnaround time. Frames leave one at a time with a gap, each byte taking ten bit times at the panel's rate | 20 ms, 5 ms | `turnaround_ms`, `gap_ms` | GUESS | spike C section 7 |
| L05 | Transmit checksum by class: plus-one on AB, B0, A7 and 07 frames, standard on the rest | genuine | `tx_checksum` | CONFIRMED LIVE | capture inventory G 2d (July tap of a genuine module) |
| L06 | The 5 byte acknowledgement uses the checksum form of the frame it answers | mirror | `ack_checksum` | GUESS | fits the counts in capture inventory G 2a and 2d. N5 |
| L07 | Receive checksum: the standard form is always accepted. Plus-one is accepted only on frames that carry the 43 terminal. Anything else is dropped without a reply | terminal_plus_one | `rx_checksum` | CONFIRMED LIVE | both forms on 43 frames: capture inventory G 2d and section 8 point 5. The refusal on other frames is a guess: N13 |
| L08 | Acknowledgement form: 4 bytes (02) for session traffic, 5 bytes (02 43) for everything else | on | none | CONFIRMED LIVE | capture inventory G 2a: the 41 four-byte acknowledgements equal the 14 + 14 + 13 session frames. N2. Seen on an enrolled panel only: that the 5 byte form is also used before the first enrol is a guess |
| L09 | The two image acknowledgements are read as fixed 13 byte frames, because their body can hold 0a | on | none | CONFIRMED LIVE | capture inventory G 2d: 12 of 52 |
| L10 | A part frame from the master that is not finished within a second is dropped | 1 s | `rx_partial_timeout_s` | GUESS | none |
| L11 | A frame type the panel does not know is skipped and never answered | on | none | GUESS | none |
| R01 | Minimum gap between two frames from the master. A frame that starts sooner is dropped without a reply. Acknowledgements are exempt | 100 ms | `min_gap_ms` | GUESS | bracket: 0 ms fails and 200 ms works (N4). pyvisonic keeps 150 ms: py_const.py:119 |
| R02 | The panel's frames must be acknowledged before a deadline. The consequence is a recorded violation, a resend, or silence until the master speaks | note, 4 s | `ack_policy`, `ack_deadline_s`, `ack_resend_max` | GUESS | which frames want one: py_types_receiving.py:49-87 |
| R03 | Alive rule: with no valid frame from the master for 100 s the panel ends PowerLink. Its keep-alives stop and communication trouble is set. A switch says whether an acknowledgement alone counts as a frame | 100 s, counts | `alive_timeout_s`, `enrol_request_after_loss`, `alive_counts_acks` | GUESS | the figure is from the project plan (re-enrol at 100 s) |
| R04 | An enrol is accepted only with the right download code. A wrong code gets access denied | on | `enrol_needs_code` | GUESS | frame: py_types_sending.py:76, py_visonic_sequencer.py:524 |
| R05 | A set-baud is accepted only with a valid user code. A wrong code gets access denied and the rate stays | on | `setbaud_needs_user_code` | GUESS | frame: py_visonic.py:347-352 |
| R06 | Arm, disarm, mute and the two siren commands (B0 00 3E, B0 00 47) are accepted only with a valid user code. A wrong code gets access denied | on | `arm_needs_user_code` | FROM PYVISONIC'S PARSER | py_visonic_sequencer.py:417-420 |
| R07 | A command from a master that has not enrolled (arm, disarm, mute, siren, panic, bypass) is obeyed if its code is right. The switch makes the panel refuse it instead: with access denied, or with an acknowledgement and no effect | accept | `command_when_not_enrolled` | GUESS | nothing recorded says which a real panel does: docs/design/boot-recovery.md section 3 |
| R08 | No login (24 or 09) while the panel is armed, arming, in entry delay or in alarm (`login_while_armed`), or while a capture is on its way (`login_during_image`). No settings write, memory write or device enrol while it is not disarmed (`write_while_armed`). The panel answers as D04 and D12 say | on | `judge_login` | FIRMWARE RULE | docs/design/safety-gates.md invariant S3, gates G-N04, G-K01g and G-K01i |
| R09 | No frame of another class into a session that this master opened (`foreign_frame_in_session`). The session dies as D08 says. A session that somebody else left open is ended the same way with no breach: the master could not know of it | on | `judge_session` | FIRMWARE RULE | safety-gates.md invariant S4 |
| R10 | No arm, disarm or mute into the installer period that the master's own session caused (`command_in_installer`). The command is dropped as D10 says | on | `judge_session` | FIRMWARE RULE | safety-gates.md invariant S5, gate G-K10 |
| R11 | A refused login is not tried again without end, and never with another code (`login_repeat_denied`): at most three refusals in a row, where a refusal a day old (24 h, the master's one automatic start a day after its third denial) starts a new row; another code is a breach however late. No more than thirty logins in any hour (`login_budget`). And no more than four logins let in during one start of the master, from its port opening to its enrol (`start_login_max`) | 3, 86400, 30, 4 | `denied_login_limit`, `denied_login_reset_s`, `login_budget_per_hour`, `start_login_max` | FIRMWARE RULE | safety-gates.md invariant S9, gates G-N06 and G-N07. The figures: timing-contract.md T-N11, T-N01 and T-N21; the day: boot-recovery.md section 6 (kStartFaultRetryMs) |
| R12 | The count rule: acknowledgements never outnumber the frames that wanted one (`ack_unsolicited`). A frame that arrives whole with a bad checksum still wants one, by ruling R-33. One that lost bytes is not owed an answer, and an answer to it is counted, not judged. In the firmware profile, the panel's keep-alive to an enrolled master answered in the four-byte session form is `ack_form` (L08) | violation, off | `unsolicited_ack`, `judge_ack_form` | FIRMWARE RULE | docs/design/parity.md section 4, D19, and ruling R-33. Which frames want one: py_types_receiving.py:49-87 |
| R13 | A command frame has the fixed bytes that pyvisonic's send table gives it (`malformed_frame`). The panel still reads only the bytes it always read, so the frame is obeyed | on | `judge_frame_shape` | FIRMWARE RULE | py_types_sending.py:52-98 |
| R14 | A test can declare a command gated off (arm, disarm, mute, siren, panic, fire, emergency, bypass, image, login, enrol, setbaud, write, settime, device). Such a frame reaching the panel is `forbidden_command`, whatever the panel goes on to do | none | `forbid_commands` | FIRMWARE RULE | safety-gates.md invariants S1 and S7: a gate that is off lets no frame through, from either origin |
| P01 | After an enrol the panel acknowledges with 02 43, sends its first keep-alive (AB 03) after 2 s and then one every 30 s | 30 s, 2 s | `keepalive_period_s`, `first_keepalive_s` | CONFIRMED LIVE | the 30.0 s period: capture inventory G 2d. The 2 s is a guess |
| P02 | A restore (AB 06) is answered with A5 02, A5 04 and A5 06 | on | none | GUESS | py_visonic_despatcher.py:169 says only that it also gives status |
| P03 | The panel asks its master to enrol (AB 0A with 01 where the master's enrol has 00). It can do so when the alive rule ends PowerLink (R03), and a script can make it do so at any time | off | `ask_to_enrol()` | FROM PYVISONIC'S PARSER | py_visonic_message_handling.py:774-779. When a real panel sends it is a guess |
| D01 | A login with the download code (24) is answered with an acknowledgement and a 3C. The session stays open until an exit | on | none | FROM PYVISONIC'S PARSER | py_visonic_message_handling.py:280-291, py_visonic_sequencer.py:650 and 982 |
| D02 | A bare login (09) opens a session for one command. The panel then sends 0F itself and closes it | on | `one_command_per_bare_login` | CONFIRMED LIVE | N1 |
| D03 | A login with a wrong download code gets access denied (08) | on | `check_download_code` | FROM PYVISONIC'S PARSER | py_visonic_sequencer.py:414-416. N10 |
| D04 | A login while the panel is armed, arming or in entry delay gets access denied | on | `refuse_login_when_armed` | GUESS | stated as a belief in N10. report D1 section 5.2 calls it unknown |
| D05 | A login less than 10 s after the last session ended gets a 3C whose status byte is 07. Commands after it are ignored | 10 s | `session_gap_s` | CONFIRMED LIVE | N3, N10 |
| D06 | A session command that starts too soon after the 3C is dropped without a reply | 100 ms | `glue_ms` | CONFIRMED LIVE | seen at 0 ms, fine at 200 ms: N4. The 100 ms threshold is a guess |
| D07 | A session outlives a master that disappears. It ends on an exit, or after an idle time with a 06 frame | 30 s | `session_timeout_s` | GUESS | 06 as a time out: py_visonic_message_handling.py:224-227 |
| D08 | A frame of any other class sent into a session ends the session without a word. Reads after that are acknowledged with 02 43 and ignored | on | `session_dies_on_other_class` | CONFIRMED LIVE | N2, N10, N11 |
| D09 | For a few seconds after a session the panel reads as installer programming. Settings requests get a busy answer | 5 s | `installer_linger_s`, `installer_late_s` | CONFIRMED LIVE | N3, N4, N9. The length is a guess |
| D10 | An arm command sent during a session or during the installer period is dropped without a reply | on | `drop_arm_in_installer` | GUESS | stated as a belief in N9, not marked as seen |
| D11 | Raw reads (3E) and writes (3D) of the memory image work inside a session only. Outside one they are acknowledged with 02 43 and ignored | on | none | CONFIRMED LIVE | N1, N2. Frames: py_visonic_message_handling.py:293-354 |
| D12 | Settings can be read and written by index (B0 35, B0 42) with no session. A write needs the download code and a disarmed panel | on | none | CONFIRMED LIVE | N2, N3. Index numbers: N6 |
| D16 | One B0 35 read lists several settings and each is answered. One B0 42 read that starts 06 lists whole tables and each is answered. A setting or table the memory image does not model is answered with zeros when the switch is on (never a code), and left unanswered (`unsatisfied`) when it is off | off | `synthetic_settings` | GUESS | the request layouts: tools/mock_cloud/script.py, as the cloud sends them. That a real panel answers all of one read is not recorded |
| D13 | A device is enrolled or deleted with B0 25 inside a session. An enrol resets the zone type and name | on | none | CONFIRMED LIVE | N1 |
| D14 | Every login puts an installer-programming event (A7, code 61) in the log and on the wire | on | `installer_event_on_login` | CONFIRMED LIVE | that it is logged: N5. When it is sent is a guess |
| D15 | The download code can be read by index 0F without a session | on | `answer_code_index` | CONFIRMED LIVE | N3 |
| I01 | An image request (AD 0B) is answered with AD 0D 0B. The first frame follows after a delay | 6 s | `image_first_s` | CONFIRMED LIVE | N5. The 6 s is the median in capture inventory G section 4 |
| I02 | A capture is n pictures and then the audio clip, which is image 0 and carries the last flag. The count is ff in the first header and real from the second | on | none | CONFIRMED LIVE | N7. Fields: py_visonic_message_handling.py:1027-1033 |
| I03 | Header (F4 03) and data (F4 05) frames, 192 data bytes a frame, sequence rising by 0x10, whole-file CRC in the header | 0xC0 | `image_chunk`, `image_jpeg_bytes`, `image_audio_bytes` | FROM PYVISONIC'S PARSER | py_visonic_message_handling.py:1003-1069, py_sensor_image.py:95-100. N7 |
| I04 | An image that is not acknowledged is sent again after 37 s. After three sends the panel moves to the next image | 37 s, 3 | `image_resend_after_s`, `image_resend_count` | CONFIRMED LIVE | N5, N7 |
| I05 | The panel answers the first acknowledgement (F4 07) with 02 43. The second (F4 10) only counts once that answer has left. An early one is dropped. With no second acknowledgement the image is sent again at the resend interval (the other choices: wait for ever, or abandon the capture) | on, resend | `image_ack_order`, `image_07_without_10` | CONFIRMED LIVE | N8. N12 partly contradicts it. What follows a missing F4 10 is a guess: docs/design/film-streaming.md U7 |
| I06 | An F4 07 with status 1 makes the panel send the image again at once (the other choices: at the resend interval, or not at all) | resend_now | `image_on_status_1` | FROM PYVISONIC'S PARSER | comment at py_visonic_message_handling.py:982-987. docs/design/film-streaming.md U8 |
| I07 | An image acknowledgement that names another image is ignored | on | none | GUESS | none |
| I08 | After an accepted F4 10 the panel sends a fixed F4 01 frame and starts the next image after a gap | 6 s | `image_next_after_ack_s` | CONFIRMED LIVE | the 6 s: N7. Where F4 01 goes is a guess. Its bytes: py_types_receiving.py:82 |
| I09 | A second request waits for the capture in progress to end | on | none | CONFIRMED LIVE | N7 |
| I10 | An alarm from a camera zone starts a capture that nobody asked for | on, 1 picture, every camera zone | `capture_on_alarm`, `capture_on_alarm_images`, `alarm_capture_zones` | GUESS | believed: the G0 go/no-go section 2 |
| I11 | A B0 request that arrives while an image is being sent breaks the image off. A status request can be made to do the same | b0 | `image_breaks_on` | FROM PYVISONIC'S PARSER | comment at py_visonic_sequencer.py:1513-1514. The status request: docs/design/film-streaming.md U11 |
| I12 | An F4 07 that arrives while the image is already being sent again is taken: the resend stops and the panel waits for F4 10 | accept | `image_late_ack` | GUESS | docs/design/film-streaming.md U6 |
| I13 | The resend regime: every image is sent the full number of times even when it is acknowledged | off | `image_resend_always` | CONFIRMED LIVE | N5, N12. Why the panel does it is not known |
| I14 | The count in the first header of a capture is ff | on | `image_first_total_ff` | CONFIRMED LIVE | N7 |
| I15 | The panel measures how long each image acknowledgement takes: from the last byte of a file to the F4 07, and from its own answer to the F4 10. Past a limit it records `image_ack_late` | no limit | `image_ack_late_ms`, `image_next_late_ms` | FIRMWARE RULE | docs/design/parity.md T18. The firmware profile sets both limits |
| I16 | An F4 07 with status 0 for a send that the panel damaged is `acked_damaged_image`: the master never checked the file. The panel moves on as I05 says. A master that has asked for the file again twice may give it up: its third answer is no breach | 2 | `image_damaged_asks` | FIRMWARE RULE | ruling R-31, docs/design/film-streaming.md FS-04 and docs/design/parity.md section 4, D20 |
| I17 | An F4 07 that arrives before the last frame of the first send has left is `image_ack_early`: nothing whole was there to acknowledge. It is ignored as before | on | none | FIRMWARE RULE | docs/design/parity.md section 4, D20 |
| F01 | Silent panel: nothing is answered and nothing is sent | off | `silent` | GUESS | fault knob |
| F02 | Bad checksum on the next n frames | 0 | `bad_checksum_next` | GUESS | fault knob |
| F03 | One byte missing from the next n frames | 0 | `drop_byte_next` | GUESS | fault knob |
| F04 | The next n frames cut short | 0 | `truncate_next` | GUESS | fault knob |
| F05 | A flood of identical status frames at a set rate | off | `flood()` | GUESS | fault knob. The master's detector: py_recovery.py:19-66 |
| F06 | Busy answers (B0 03 06 02 0d and a sub type) to the next n requests | 0 | `busy_next` | CONFIRMED LIVE | the frame: N2. That the last byte names the sub type: py_visonic_message_handling.py:907-916 |
| F07 | Replies late by a set time, so they arrive after the requester gave up | 0 s | `late_reply_s`, `late_reply_count` | CONFIRMED LIVE | that it happens: N11 |
| F08 | Chosen frame classes never sent | none | `mute_classes` | GUESS | fault knob |
| F09 | Block reads inside a session never answered | off | `dead_eeprom` | GUESS | fault knob |
| F10 | Enrol accepted but no keep-alive ever sent | off | `no_keepalive` | GUESS | fault knob |
| F11 | Panel found in download mode | off | `open_session()` | CONFIRMED LIVE | that it happens: N2, N11 |
| F12 | Enrol never answered at all | off | `ignore_enrol` | GUESS | fault knob |
| F15 | The next n logins answered with 25 (download retry) and a delay byte | 0 | `download_retry_next`, `download_retry_delay_s` | FROM PYVISONIC'S PARSER | py_visonic_message_handling.py:256-261 |
| F16 | The next n logins not answered at all | 0 | `ignore_login_next` | GUESS | fault knob |
| F13 | A chosen send of a chosen image arrives damaged, so its whole-file CRC fails | none | `image_bad_crc` | GUESS | fault knob |
| F14 | A chosen image is very large (24,000 bytes by default) | off | `image_oversize`, `image_oversize_bytes` | GUESS | fault knob |
<!-- table:end -->

### 3a. Consequences and violation names

When the master breaks a rule the panel does what the table says and adds a line to
`MockPanel.violations`. The line starts with the rule name. `MockPanel.violation_log` has the
same breaches as records: the time, the rule, the master frame, who caused that frame and the
safety invariant behind the rule.

| Name | Rule | What the panel does |
|---|---|---|
| `min_gap` | R01 | Drops the frame. No reply |
| `ack_missing` | R02 | By `ack_policy`: `note` records it, `resend` sends the frame again (up to `ack_resend_max`), `quiet` stops unsolicited frames until the master sends anything, `off` ignores it |
| `alive` | R03 | Ends PowerLink: no more keep-alives, communication trouble set |
| `bad_checksum` | L07 | Drops the frame. No reply |
| `partial_frame` | L10 | Drops the part frame |
| `unknown_frame` | L11 | Skips it. No reply |
| `session_gap` | D05 | Answers with a 3C marked not ready (07) and ignores session commands until the next login or exit |
| `glue` | D06 | Drops the command. No reply |
| `image_ack_order` | I05 | Drops the second acknowledgement. The image is sent again when its timer runs out |
| `image_ack_wrong` | I07 | Ignores the acknowledgement |
| `image_unacked` | I04 | Recorded when an image is given up after its last send |
| `b0_during_image`, `a2_during_image` | I11 | Stops the image part way. It is sent again when its timer runs out |

Wrong codes (R04, R05, R06, S12, D03, D12) are answered with access denied (`0d 08 f7 0a`). A
wrong code is not a violation by itself: a master is allowed to be refused once. The same holds
for a command from a master that is not enrolled when the switch of R07 is set to refuse it.

### 3b. Rules of the firmware that the panel judges

These rows carry the tag FIRMWARE RULE. They are not behaviours of a panel. Each is a rule that
the firmware must keep and that the panel is placed to see broken. The panel answers exactly as
its other rows say, and records the breach. A run that must be clean fails on it.

Until 17 Dec 2026 none of these was a violation. A master could log in five times on an armed
panel, send a keep-alive into its own download session, acknowledge frames that were never sent
and call a damaged picture good, and `violations` stayed empty
(`docs/reviews/phase1/harness.md` B2, M4 and M7).

| Name | Row | Invariant | What breaks it | What the panel does |
|---|---|---|---|---|
| `login_while_armed` | R08 | S3 | A login (24 or 09) while the panel is armed, arming, in entry delay or in alarm | As D04: access denied, or the session if `refuse_login_when_armed` is off. A session opened this way is marked, and every frame sent into it is marked with it |
| `login_during_image` | R08 | S3 | A login while a capture is on its way | The login is answered |
| `write_while_armed` | R08 | S3 | A settings write (B0 35, B0 42), a memory write (3D) or a device enrol or delete (B0 25) while not disarmed | As D12: access denied |
| `foreign_frame_in_session` | R09 | S4 | A frame of another class into a session this master opened | As D08: the session dies |
| `command_in_installer` | R10 | S5 | An arm, disarm or mute into the installer period that the master's own session caused | As D10: dropped |
| `login_repeat_denied` | R11 | S9 | A fourth login after three refusals in a row (a refusal 24 h old starts a new row: `denied_login_reset_s`), or any login with another code after a refusal, however late | Answered like any login |
| `login_budget` | R11 | S9 | The thirty-first login inside an hour | Answered like any login |
| `start_login_max` | R11 | S9 | The fifth login let in during one start of the master (from its port opening to its enrol), `kStartLoginMax`. What it sends in that session carries the mark too | Answered like any login |
| `ack_unsolicited` | R12 | none | An acknowledgement when no frame is waiting for one, and no frame that lost bytes went out inside the acknowledgement deadline before it | Nothing |
| `ack_form` | R12 | none | Firmware profile only: the panel's keep-alive to an enrolled master answered in the four-byte session form | Nothing |
| `malformed_frame` | R13 | none | A command frame whose fixed bytes are not those of pyvisonic's send table | The command is obeyed: the panel reads only the bytes it always read |
| `forbidden_command` | R14 | S1, S7 | A command that the test declared gated off reaches the panel | The command is obeyed |
| `image_ack_late` | I15 | none | An image acknowledgement later than its limit, as the panel measured it | The acknowledgement counts |
| `acked_damaged_image` | I16 | none | An F4 07 with status 0 for a send the panel damaged | As I05: the panel moves on |
| `image_ack_early` | I17 | none | An F4 07 before the last frame of the first send has left | Ignored |

**Who owns a session.** A session opened by a login from this master is the master's own. One
that a script opened (`open_session`), or that was open when the master's end of the line was
closed or opened again, is nobody's: the next frame of another class ends it and nobody is
blamed. `master_gone()` is what tells the panel. `VirtualLine` calls it on attach and detach and
the TCP server calls it when its client goes away.

**The count rule (R12).** Acknowledgements never outnumber the frames that wanted one.
There is no identifier on the wire, so the panel takes each `02` as the answer to its oldest
unanswered frame. The panel cannot know that its frame was damaged on the wire, so a frame
that a fault switch gave a bad checksum, its length whole, still wants its answer: the master's
reader frames it and acknowledges it, as pyvisonic does and as runs live (ruling R-33,
`parity.md` D19). A frame that lost bytes (`drop_byte_next`, `truncate_next`) may or may not be
completed by the master's reader from the bytes that follow, so it is not owed an answer, and
an answer to it inside the deadline is counted (`ack of a frame that lost bytes`), not judged.
Until the re-review of 18 Dec 2026 the panel called an answer to any damaged frame
`acked_damaged_frame`. That violation is retired.

**Who caused a frame.** `MockPanel.commands` lists every command frame of the master: when, which
command, who caused it (`ha`, `cloud`, `internal`, or `unknown`) and what came of it (`obeyed`,
`denied`, `dropped`, `refused`). The caller says who caused a frame: in process through
`VirtualLine.origin_of`, over TCP through an ORIGIN record (section 5.2). The panel cannot tell
an arm from Home Assistant from an arm from the cloud by its bytes. So a gate is tested by
declaring the command forbidden for the time the gate is off (`forbid_commands`, R14): any such
frame is then a breach, whoever sent it.

**What the panel measures.** `MockPanel.judge()` gives the largest and the mean time the master
took to acknowledge a frame, and the same for the two image acknowledgements. Over TCP the
control command `judge` adds how late the server's own 5 ms timer was ever woken, which is the
server's measure of how busy the machine was. None of it is reported by the master.

### 3c. The firmware profile

The defaults of `PanelConfig` are the oracle's: pyvisonic was recorded against them and they stay
as they are. The firmware is judged against a second profile, `PanelConfig().firmware()`, or
`--profile firmware` on the TCP server. In it every behaviour tagged CONFIRMED LIVE whose default
is looser than what was seen is at the confirmed value, and the limits that only make sense for
a firmware are set. The live runner uses it unless a scenario says otherwise, and a scenario that
changes one of these switches names it in its own file.

<!-- profile:begin -->
| Switch | Default (the oracle's) | Firmware profile | Why |
|---|---|---|---|
| `glue_ms` | 100.0 | 200.0 | D06, CONFIRMED LIVE: a command in the same instant as the 3C was dropped four times of four, and a 0.2 s pause fixed it (N4). 200 ms is the only gap known to work. The default of 100 ms is a guess between the two |
| `installer_late_s` | 0.0 | 1.0 | D09, CONFIRMED LIVE: the panel can read disarmed and report installer programming a moment later (N9). The default of 0 never shows that. One second is a guess at the length of the moment |
| `image_resend_always` | False | True | I13, CONFIRMED LIVE, and N12 is the latest observation: every image is sent three times whatever the master acknowledges. The default is the regime of N8, where an acknowledged image is not sent again |
| `alive_counts_acks` | True | False | R03 is a guess either way. A master that only ever acknowledges has stopped doing its own work, so the firmware is held to sending a frame of its own inside the alive limit |
| `unsolicited_ack` | violation | violation | the count rule: acknowledgements never outnumber the good frames that wanted one. It is the default too, and is listed here so that a scenario which loosens it must say so |
| `image_ack_late_ms` | 0.0 | 250.0 | docs/design/parity.md T18: the first image acknowledgement leaves at the oracle's time or up to 150 ms later. 250 ms adds the 100 ms that timing-contract.md T-A06 lets the firmware wait before it. Measured by the panel |
| `image_next_late_ms` | 0.0 | 1500.0 | docs/design/parity.md T18 and timing-contract.md T-A05: the second acknowledgement not later than 1.5 s after the panel answered the first |
| `synthetic_settings` | False | True | not a behaviour: the mock cloud's strict profile reads fourteen settings and two tables that the memory image does not model. A real panel has them all. The values are zeros and say nothing; only the exchange is judged. Codes are never made up |
| `judge_ack_form` | False | True | L08, CONFIRMED LIVE: the four-byte acknowledgement is the session form. pyvisonic answers a frame of type 40 and up with the five-byte form whenever it is enrolled, and none of its four-byte answers in the traces answers a keep-alive in PowerLink. A keep-alive to an enrolled master answered in the session form is `ack_form` (harness review M7) |
<!-- profile:end -->

Two things the profile does not do, and why:

- **The minimum gap (R01) stays at 100 ms.** Its tag is GUESS. The only live figures are 0 ms
  (fails) and 200 ms (works), both for a command after the 3C, which is D06. pyvisonic leaves
  134 ms of quiet between its frames and runs live at that. A profile at 200 ms would fail a
  master that keeps pyvisonic's spacing, which `parity.md` T1 requires.
- **The form of the master's acknowledgement is judged in one case only** (`judge_ack_form`,
  firmware profile): the panel's keep-alive to an enrolled master answered in the four-byte
  session form is `ack_form` (harness review M7). pyvisonic never does that, so no oracle trace
  changes. Beyond that case the form is not judged. pyvisonic answers 331 frames that
  end in 43 with the 4 byte form in the committed traces, and 1,468 with the 5 byte form: the
  form follows its own mode, not the frame. Nothing recorded says which form a panel requires.
  The panel counts the forms and has no rule.

Things the panel chose not to act on are also listed, in order, in `MockPanel.dropped`. Requests it
has no model for are in `MockPanel.unsatisfied`. The oracle fails a run if that list is not empty.

How an acknowledgement is matched. There is no identifier on the wire, so the panel takes each
`02` from the master as the answer to its oldest unacknowledged frame. If the master skips one, the
violation names the frame whose deadline ran out, which may be a later frame than the one skipped.

## 4. The model in brief

- **Zones.** Six by default: a delay contact (1), a perimeter contact (2), an interior motion
  detector (3), an interior camera detector (4), a perimeter shock sensor (5) and a smoke detector on
  a fire zone (6). The list is a switch.
- **Memory.** A 64 KiB image built from the same model as every status reply. It holds what
  pyvisonic's 29 block reads fetch, plus the chime bytes and the device records the settings map
  names. Codes in it are synthetic: user codes 1234 and 2468, download code 5678, panel id 1A2B3C.
  The first user code and the download code are the frozen fixture values of the repo
  (`docs/design/INDEX.md` section 12). The download code was 8642 until 17 Dec 2026: see the
  table at the end of this file.
- **The settings map, on request.** With `settings_map_dir` set to the integration's `maps`
  directory, the image is first filled from the resolved map for this panel (`pmax_8_63` and its
  parents): 3,966 of its 4,200 settings, each at its address and width. The map has a default for
  only 186 settings, so most get the first value their option list allows. The 62 sensitive
  settings are skipped. Every index in `b0_index_pmax_8_63.json` then reads and writes without a
  session (21 scalars and 5 tables, against 5 and 4 built in). The model is written last, so codes,
  zones, delays and identity stay synthetic. The switch is off by default and off in every oracle
  trace, so that a trace never depends on a file outside this repo. The map is read in place and
  never copied here. The loader sets `sys.dont_write_bytecode`, and a self-test checks that no
  bytecode appears in that tree.
- **Arm cycle.** Disarmed, exit delay, armed home or away, entry delay, alarm. An alarm is intruder,
  fire, panic or emergency, or the siren alone. The siren runs for the bell time.
- **Mute, panic and the siren.** Three commands a master can send with a user code, all guesses on
  the panel's side (S05, S18, S19). The siren-mode frame (`b0 00 47`) raises a fire, an emergency or
  a panic alarm by the event code it carries. The siren trigger (`b0 00 3e`) sounds the siren with
  no zone and is reported as event 05. Mute (`a1`, mode 0b) stops whatever siren is sounding: the
  alarm stays in the alert memory and the arm state does not change. pyvisonic can send all three,
  so each has an oracle trace (MO-37, MO-38, MO-39).
- **A master that is not enrolled.** By default the panel obeys its commands if the code is right.
  `command_when_not_enrolled` makes it refuse them: `deny` answers access denied, `ignore`
  acknowledges and does nothing. It covers arm, disarm, mute, the siren trigger, siren mode and
  bypass. Status requests, settings and image requests are not commands in this sense and are
  served as before. Which of the three a real panel does is not known (R07).
- **Zones that come and go.** `add_zone` and `remove_zone` stand for somebody enrolling or deleting
  a device at the panel's own keypad. The panel says nothing about it (S20). A master learns of the
  change when it next asks which zones are enrolled.
- **Announcing a change.** A status frame (A5 04), then the event frame (A7), then an ask-me
  (B0 39) naming sub type 24. `announce_order` swaps the first two.
- **Sessions.** `24` with the download code opens a session that lasts until an exit. A bare `09`
  opens one for a single command. After any session the panel reads as installer programming for
  `installer_linger_s`.
- **PowerLink.** Enrol with the download code. Keep-alive every 30 s. The alive rule ends it. The
  panel can ask to be enrolled (`ab 0a` with 01): after the alive rule if `enrol_request_after_loss`
  is on, or when a script calls `ask_to_enrol` (P03).
- **Images.** A capture is a queue of files. Each file is a header and data frames. The panel waits
  for F4 07, answers it, waits for F4 10, sends F4 01 and moves on.
- **Baud.** One rate, changed by the set-baud command once its acknowledgement has left.

## 5. TCP mode

### 5.1 Ports

Both sockets bind 127.0.0.1 and nothing else. This is in code, not configuration.

| Port | Default | Who connects | What it carries |
|---|---|---|---|
| UART | 47001 | The firmware's serial adapter. One client at a time | Records, both ways |
| Control | 47002 | Test scripts. Any number | Text commands, one a line |

The panel belongs to the server, not to a connection. When the client goes away the panel keeps its
baud rate, its session, its arm state and its enrolment. That is the point: a firmware restart must
find the panel as it left it.

### 5.2 UART port: the record format

The framing is the one fixed in `docs/design/core-contracts.md` section 11. The host adapter
(`components/visonic/va_serial_host.cpp`) already speaks it, so this section does not change it. It
adds what the records mean to the panel.

The stream in each direction is a sequence of records.

```
+--------+----------------+-------------------+
| type   | length         | payload           |
| 1 byte | 2 bytes, big   | `length` bytes    |
|        | endian         |                   |
+--------+----------------+-------------------+
```

| Type | Name | Payload | From the firmware | From the mock |
|---|---|---|---|---|
| 0x01 | DATA | 1 to 1024 raw bytes | Bytes the master's UART transmits, at its current rate | Bytes the master's UART receives |
| 0x02 | BAUD | 4 bytes, big endian | The master's UART is now at this rate. The adapter sends one when it connects and one each time the core calls `set_baud` | Never sent |
| 0x7E | NOTE | ASCII text | Not used | Why the mock is about to close the link. A receiver skips a type it does not know, so the firmware ignores it |

- A receiver skips a record of a type it does not know, by its length. The mock does the same.
- A length above 1024 is a protocol error. The mock sends a NOTE and closes the link.
- A BAUD value other than 9600 or 38400 is a protocol error.
- Until the first BAUD record the mock takes the master to be at 9600.
- A second client on the UART port gets a NOTE and is closed.

**A BAUD record waits for the master's transmit to drain.** `core-contracts.md` section 7: a
rate change never overtakes bytes handed over before it. A BAUD record that arrives while bytes
of an earlier DATA record are still on the wire takes effect when the last of them has left: those
bytes go at the old rate, and a DATA record after the BAUD goes at the new one, behind them. The
firmware's own `set_baud` answers `kBusy` in that case, so an early BAUD record is a fault of the
adapter: the server counts it (`baud record while the transmit was busy`) and notes it in the
recording (`k: baud_while_busy`). Until the re-review the record took effect at once (core
review, finding 7).

**A BAUD record is about the master's UART only.** It does not change the panel. The panel changes
rate only when it accepts the set-baud command (`b0 00 41`) inside a DATA record.
`core-contracts.md` section 11 says the same: "A `BAUD` record states the rate of the master's
own UART. It does not move the panel, which changes rate only on the set-baud command in a
`DATA` record and acknowledges at the old rate. Only 9600 and 38400 are legal." That is this
mock: the acknowledgement of the set-baud command leaves at the old rate and the panel moves
when it has left (behaviour L02), and a BAUD value other than 9600 or 38400 is a protocol error.
If the two rates differ, the mock does what a wire does:

- bytes from the master reach the panel as noise and are never answered;
- bytes from the panel are passed through a model of a UART read at the wrong rate, and the client
  gets the noise that results, in DATA records.

So the adapter needs no mismatch logic. It forwards what it gets. A firmware that sends BAUD without
the set-baud command, or the command without BAUD, ends up talking noise, as it would on the bench.

**Timing of bytes from the master.** The mock stamps a DATA record when it reads it from the
socket. It treats the bytes as leaving the master's UART from that moment, one byte every ten bit
times at the master's rate, queued behind any bytes of an earlier record that are still on the wire.
A frame counts as received when its last byte has arrived. The rules about gaps (R01, D06) use these
times. An adapter that batches several frames into one record keeps their order but loses the gap
between them, so write one frame per record, when the frame is handed to the UART.

**Timing of bytes from the panel.** With `--pace byte` (the default) a frame is delivered in
pieces, each sent when its last byte would have arrived at the panel's rate. A piece covers at most
`--chunk-ms` of line time (default 2 ms, which is 1 byte at 9600 and 7 bytes at 38400). The client
therefore receives bytes at the real line rate: 960 bytes a second at 9600 and 3,840 at 38400. That
is the pacing the stall test needs. With `--pace frame` each frame arrives whole, at the time of its
last byte.

DATA records carry no time stamp. The server runs on real time, so the arrival time is the time.

### 5.3 Control port

One command a line, ASCII, words separated by spaces. The reply is one flat JSON object on one line.
It always has `ok`. On failure it has `error`.

| Command | Effect |
|---|---|
| `state` | The panel's own state: `arm`, `alarm`, `status`, `baud`, `master_baud`, `session`, `installer`, `enrolled`, `ready`, `open`, `bypass`, `capture`, `violations`, `client` and counters |
| `violations` | `count`, `rules` and the first ten lines |
| `dropped` | What the panel chose not to act on |
| `counts` | Every internal counter |
| `zone N open` / `close` / `motion` / `tamper_on` / `tamper_off` | Something happens at zone N |
| `zone N add` / `remove` | A contact is enrolled as zone N at the panel, or zone N is deleted there. The panel sends nothing |
| `keypad arm_away` / `arm_home` / `disarm` (add `instant` to arm instant) | Somebody uses the keypad |
| `keypad mute` | Somebody mutes the siren at the keypad. The reply has `ok: false` when no siren is sounding |
| `alarm fire` / `panic` / `emergency` / `siren` | Raise that alarm at the panel. `siren` is the siren alone, as the master's trigger gives |
| `enrol_request` | The panel sends its own enrol request (`ab 0a` with 01) |
| `capture ZONE COUNT` | The panel starts a capture nobody asked for |
| `trouble battery` / `tamper` / `comms`, then `on` or `off` | Set a trouble flag |
| `flood RATE SECONDS` | Status frames at RATE a second for SECONDS |
| `session open` (add `24` or `09`) | Leave the panel in download mode |
| `set SWITCH VALUE` | Change a `PanelConfig` switch. Booleans take `on` or `off`. `mute_classes` takes hex types (`ab b0`). `image_bad_crc` takes pairs of image id and send (`1:1 2:3`). `alarm_capture_zones` takes zone numbers (`4 9`). The zone list and the identity cannot be set this way |
| `reset` | A fresh panel with the switches the server was started with. Open, bypassed and tampered zones are forgotten too |
| `quit` | Stop the server |

### 5.4 A session, byte for byte

The adapter connects at 9600, the master asks for status (`a2`, mask 08), and later moves to 38400:

```
firmware: 02 00 04 00 00 25 80                                    BAUD 9600, sent on connect
firmware: 01 00 0f 0d a2 00 00 08 00 00 00 00 00 00 00 43 12 0a   DATA, one frame
mock:     01 00 01 0d   01 00 01 02   01 00 01 43   ...           DATA, a byte at a time at 9600:
                                                                  0d 02 43 ba 0a, then the a5 frame
firmware: 01 00 15 0d b0 00 41 0d 12 34 01 ff 28 0c 05 01 00 96 00 00 05 43 a0 0a   DATA: set baud 38400
mock:     01 00 01 0d   ...                                       DATA: 0d 02 43 ba 0a at 9600. The panel is now at 38400
firmware: 02 00 04 00 00 96 00                                    BAUD 38400
```

### 5.5 Switches other design notes name

`docs/design/film-streaming.md` section 13 lists the image-side switches its tests need. They exist
here under these names.

| Name there | Switch here | Note |
|---|---|---|
| `image_resend_after_s` | `image_resend_after_s` | Default 37 |
| `image_resend_count` | `image_resend_count` | Default 3. It counts sends of one image in all |
| `image_late_ack` | `image_late_ack` | `accept` (default) or `ignore` |
| `image_07_without_10` | `image_07_without_10` | `resend` (default here), `wait`, `abort`. That note now lists `resend` first too and marks it as the mock's default. The default is `resend` because the mock's design requires that a second acknowledgement sent too early causes a resend, and with `wait` it would cause nothing. The firmware's own default does not depend on it: it holds both acknowledgements when it paces (`film-streaming.md` section 7) |
| `image_on_status_1` | `image_on_status_1` | `resend_now` (default), `resend_after_interval`, `ignore` |
| `image_next_after_ack_s` | `image_next_after_ack_s` | Default 6 |
| `image_resend_always` | `image_resend_always` | Default off |
| `image_breaks_on` | `image_breaks_on` | `b0` (default), `b0_and_a2`, `nothing` |
| `image_first_total_ff` | `image_first_total_ff` | Default on |
| `image_bad_crc` | `image_bad_crc` | A set of (image id, which send). That send arrives damaged |
| `image_oversize` | `image_oversize`, `image_oversize_bytes` | An image id, or -1 for off. 24,000 bytes by default |
| `alarm_capture` | `capture_on_alarm`, `alarm_capture_zones`, `capture_on_alarm_images` | On by default for every camera zone. A zone list narrows it |

## 6. In-process use

```python
from mock_panel import PanelConfig
from mock_panel.inproc import VirtualLine

line = VirtualLine(loop, PanelConfig(), wall=clock)   # loop needs time_ns() and call_at_ns()
line.attach(transport, 9600)                          # transport needs feed(bytes)
line.master_write(frame)                              # what the master's UART transmits
line.master_set_baud(38400)
line.panel.zone_event(2, True)                        # scripted events
line.panel.violations                                 # what the master broke
```

`line.on_master_frame`, `line.on_panel_frame` and `line.on_link` are observer hooks. The oracle
harness uses them to write the trace.

## 7. What this mock cannot tell you about a real panel

1. **Whether a real panel accepts what the firmware sends.** The mock accepts what pyvisonic's
   parser and a handful of live notes say. Where pyvisonic is wrong about the panel, the mock is
   wrong the same way, and the firmware will match both.
2. **Anything about arming.** No arm, disarm, exit delay, entry delay, alarm or bypass has ever
   been captured on this panel or any other (`docs/phase0/G-capture-inventory.md` section 3). Rows
   S02 to S10 and S16 are guesses built from the frames pyvisonic can decode. In particular nobody
   knows whether the status frame or the event frame comes first, and that order decides whether the
   master shows triggered.
3. **Any real timing.** The turnaround, the gap between frames, the minimum gap the panel needs,
   the acknowledgement deadline, the installer period, the first keep-alive and the image delays are
   guesses or loose figures from notes. No source is a wire-time record.
4. **What the panel does when it is not acknowledged.** Whether it waits, resends or carries on is
   not known. The default records the lapse and changes nothing.
5. **The 100 s alive rule.** The figure comes from the plan. What a real panel does when its master
   goes silent has never been observed.
6. **The baud change.** It has never run on this panel over a serial path. When the panel switches,
   and what happens to frames in flight, are guesses.
7. **Whether a login is refused while armed.** Believed, not seen. If a real panel accepts it, the
   scenario `master_restart_while_armed` shows the wrong thing and
   `master_restart_while_armed_login_allowed` the right one.
8. **Whether an arm sent in the installer period is dropped.** Stated as a belief in the code that
   works round it. Not marked as seen.
9. **The image acknowledgement rule.** One code comment says a back-to-back pair was dropped (N8).
   A test note the same day says a hand-sent second acknowledgement did not stop the resends (N12).
   The mock implements N8. The real cause of resends is not known. `image_resend_always` gives the
   regime that N12 describes, where nothing the master does stops them.
10. **Checksum choice.** The class-by-class form comes from one tap of a genuine module. That the
    acknowledgement mirrors the master is an inference from two sets of counts.
11. **Real content.** Pictures are 420 bytes, not 4,000 to 12,000. Sub types 27, 28, 37, 38, 53, 22
    and 4B are one-byte placeholders. Only 6 zones exist. By default the memory image is zeros
    outside what the model writes. With the settings map switched on the layout is real, but most
    values are the first allowed option, not what a panel in service holds.
12. **Partitions, keyfobs, sirens, repeaters, wired zones, X10, the event log by B0.** Not modelled
    beyond one siren record and one keypad record in the memory image.
13. **Noise as a real UART sees it.** The wrong-baud model samples an ideal waveform. It has no
    glitches, no break conditions and no driver quirks.
14. **Two masters.** The mock has one UART peer. Nothing here models the cloud or a second requester.
15. **What mute, panic and the siren trigger do.** Only the frames a master sends are known, from
    pyvisonic's send table. What the panel then does and reports is invented here: that a mute
    sends no event, that a triggered siren is reported as event 05, that either works while
    disarmed. A trace that shows the master's reaction shows its reaction to this invention.
16. **Whether a panel obeys a master that has not enrolled.** The default is that it does, because
    pyvisonic's Standard mode is built on it. Nothing recorded shows this panel doing it. The
    firmware's limited mode depends on the answer, so `command_when_not_enrolled` gives all three
    outcomes, and MO-44 and MO-45 record pyvisonic against each.
17. **What a panel says when a device is enrolled or deleted at its keypad.** The mock says
    nothing, so the master finds out at its next poll of the zone tables, up to 180 s later.

## 8. Self-tests

```
python3 -B -m unittest discover -s tools/mock_panel/tests -t tools
```

- `test_panel.py`, class `StrictRules`: one test for each rule a master can break. Each shows the
  consequence, the violation, and that the rule's switch turns it off. For example
  `test_arm_during_installer_period_is_dropped`, `test_login_inside_the_session_gap_is_refused`,
  `test_second_image_ack_too_early_causes_a_resend`.
- `test_panel.py`, classes `Model` and `Faults`: the replies, the arm cycle, the image stream, the
  fault switches. Mute, the siren trigger and siren mode each have a test here
  (`test_mute_stops_the_siren_and_keeps_the_alarm_in_memory`, `test_siren_trigger_sounds_the_siren`,
  `test_siren_mode_command_raises_panic_fire_and_emergency`), and so have the zones that come and
  go and the panel's enrol request.
- `test_panel.py`, `StrictRules.test_command_from_a_master_that_is_not_enrolled`: all three values
  of the switch, for each of the five commands.
- `test_registry.py`: every rule row names a test that exists, every `StrictRules` test is in the
  registry, every `PanelConfig` switch is a row, and section 3 of this file equals the registry.
- `test_wire.py`: checksums, the frame reader (including `0a` inside a body), the wrong-baud model.
- `test_panel.py`, class `ImageSwitches`: the switches of section 5.5.
- `test_tcp.py`: the record format, loopback binding, baud mismatch, the control port, the recorder.

## 9. Open after Phase 1

What other documents asked of this mock when Phase 1 was consolidated, and how each stands after
the closing package of 17 Dec 2026 (INDEX.md section 14, items 1, 4, 5, 19 and 20).

| # | What was asked | State | Proof |
|---|---|---|---|
| 1 | One fixture download code: 5678 here as in the vectors | Done. `model.py` holds 5678 and all traces were recorded again. Nothing but the code bytes and the checksums of the frames that carry them changed: `trace-format.md` section 9 | the 91 self-tests, `tools/oracle/run.sh record`, `tools/oracle/tests/test_traces.py::test_codes_are_the_fixture_codes` |
| 2 | A model for mute (`a1`, mode 0b) and for the siren trigger (`b0 00 3e`) | Done: S18 and S19, each tagged GUESS. Siren mode (`b0 00 47`) was already answered and now has a test | the three tests named in section 8. Traces MO-37, MO-38, MO-39 |
| 3 | Scenarios for the watchdog, the 240 s silence, the panel's enrol request and a zone that appears and vanishes | Done: MO-40 to MO-43. The mock gained `add_zone`, `remove_zone` and `ask_to_enrol` for the last two | `tools/oracle/scenarios.py`, `reachability-crosscheck.md` section 12 |
| 4 | The second user code 2468 has no frozen name | Open. It is a matter for the registry, not for this mock | `docs/design/INDEX.md` section 12 |
| 5 | A switch for "refuse a command from a master that is not enrolled" | Done: `command_when_not_enrolled`, rule R07. The default is still to accept | `StrictRules.test_command_from_a_master_that_is_not_enrolled`. Traces MO-44 and MO-45 |
| 6 | The code check of the firmware needs a mock whose user table does not hold the build's code | Open. The user table is identity and cannot be set over the control port. In process it can. Any code other than 1234 and 2468 serves as the build's code in that test | `boot-recovery.md` BR-26 |

## Changed in consolidation

End of Phase 1, 17 Dec 2026. The behaviour table of section 3 was not touched: it is printed
from `registry.py` and a self-test compares the two.

| Where | Before | Now | Why |
|---|---|---|---|
| Section 4, memory | the mock's codes only | also the frozen fixture values, and that the download code differs | the vectors use 5678, and that value was frozen by decision |
| Section 5.2 | "the one place where this document says more than `core-contracts.md`" | the two now agree | `core-contracts.md` section 11 was reworded to this file's meaning |
| Section 5.5, `image_07_without_10` | "That note lists `wait` first" | it lists `resend` first | `film-streaming.md` section 13 was already changed |
| Section 9 | not there | what is still asked of this mock | the final reports of the other packages |

### After the design answers and the settings table package, 17 Dec 2026

The behaviour table of section 3 was not touched.

| Where | Before | Now | Why |
|---|---|---|---|
| Section 5.2 | "`core-contracts.md` section 11 says the same since the consolidation pass" | quotes the new sentence of that section and ties it to behaviour L02 | the settings table package asked for the two to agree on the old-rate acknowledgement and the legal rates |
| Section 9 | four items | six: commands from a master that is not enrolled, and the user table for the code check | R-03 answered: the user code is in the build |

### Closing package of Phase 1, 17 Dec 2026

The behaviour table of section 3 was printed again from `registry.py`: 86 rows where there were 81.

| Where | Before | Now | Why |
|---|---|---|---|
| The download code | 8642 | 5678, the frozen fixture value | INDEX.md section 14, item 1. Every trace was recorded again |
| Section 3, rows S18, S19, S20, P03, R07 | not there | mute, the siren trigger, zones that come and go, the panel's enrol request, commands from a master that is not enrolled | INDEX.md section 14, items 4, 5 and 19 |
| Section 3, row R06 | "Arm and disarm are accepted only with a valid user code" | also mute and the two siren commands | they carry the same code |
| Switch `command_when_not_enrolled` | not there | `accept` (default), `deny`, `ignore` | INDEX.md section 14, item 19 |
| Panel methods `mute_siren`, `add_zone`, `remove_zone`, `ask_to_enrol` | not there | scripted events, also on the control port (`keypad mute`, `zone N add`, `zone N remove`, `enrol_request`, `alarm siren`) | the new oracle scenarios need them |
| Section 4 | the arm cycle, sessions, PowerLink | also mute, panic and the siren, the master that is not enrolled, zones that come and go | the same |
| Section 7 | 14 points | 17: what the three siren commands do, whether a panel obeys a master that is not enrolled, what it says when its keypad enrols a device | each is a guess the new traces lean on |
| Section 9 | six open items | four done, two open | this package |

### Changed after the Phase 1 review, 18 Dec 2026

From `docs/reviews/phase1/harness.md` B2, M4, M7 and M9. The behaviour table was printed again
from `registry.py`.

| Where | Before | Now | Why |
|---|---|---|---|
| Section 2, tags | LIVE, PARSER, GUESS | also RULE (printed FIRMWARE RULE): a rule of the firmware that the panel sees broken | B2: none of S3, S4, S5, S9 was a violation |
| Section 3b | not there | fourteen violation names, rows R08 to R14 and I15 to I17, with the invariant each serves | B2, M4, M7 |
| Section 3c | not there | the firmware profile, printed from `model.FIRMWARE_PROFILE`. The live runner uses it unless a scenario names another | M7 |
| Row R03 | an acknowledgement alone keeps PowerLink alive | a switch, `alive_counts_acks`. Off in the firmware profile | M7 |
| Row D16 | not there | one B0 35 read of several settings, and one B0 42 read of a list of tables, is answered in full. `synthetic_settings` answers what the image does not model with zeros, never a code. On in the firmware profile | the mock cloud's strict profile reads fourteen settings and two tables. Before, one setting of the fourteen and neither table was answered |
| Commands | not recorded | `MockPanel.commands`: what, when, from which origin (ORIGIN record, section 5.2), and the outcome | B2: a command carries its origin |
| Control port | `state`, `violations`, `counts`, `dropped`, `unsatisfied` | also `judge`, what the panel measured of its master, and `commands` | M5: latency measured by the mock, not by the program under test |
| Self-tests | 91 | 108 | each new row has one, named in the registry |

### Changed after the re-review, 18 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| R12, the count rule | a frame the panel damaged is not owed an answer, and an answer to it is `acked_damaged_frame` | a frame damaged with its length whole is owed one; one that lost bytes may be answered; `acked_damaged_frame` retired | ruling R-33, `parity.md` D19 |
| R12, `judge_ack_form`, `ack_form` | the form of the master's acknowledgement not judged | judged for the panel's keep-alive to an enrolled master, firmware profile only | harness review M7, wrong master 5 |
| R11, `start_login_max` | no limit per start | at most four logins let in during one start | harness review B2, design review blocker 1 |
| Section 5, BAUD record | took effect at once | waits for the master's transmit to drain, and an early one is counted | core review, finding 7 |
