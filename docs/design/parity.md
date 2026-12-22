# Parity with pyvisonic: what is compared, and how loosely

Work package WP2. This note says what "the C++ master has parity with pyvisonic 4.1.6" means, so
that Phase 3 has a pass condition it can run.

The oracle is the unmodified pinned library, driven through its own connection manager, on virtual
time, against the strict mock panel (`docs/design/mock-panel.md`). The recorded sessions are in
`tests/scenarios/mo_NN_<name>.jsonl`, in the format of `docs/design/trace-format.md`. Every figure
below was measured from those traces with `tools/oracle/run.sh stats`, `sensitivity` and `attribute`.

Parity is with pyvisonic against this mock. It is never parity with a real panel. Section 8 says
what that leaves open.

## 1. The scenarios

Thirty-six traces. 30 reach PowerLink. The six that do not are the ones built not to.

| Id | Scenario | PowerLink | Starts | Last mode | Frames | Virtual s | Strict rules broken |
|---|---|---|---|---|---|---|---|
| MO-01 | cold_start_9600_to_38400 | yes, 19.1 s | 1 | POWERLINK | 233 | 121 | ack_missing, min_gap |
| MO-02 | steady_state_10min | yes, 17.0 s | 1 | POWERLINK | 491 | 625 | ack_missing, min_gap |
| MO-03 | zone_open_close | yes, 17.0 s | 1 | POWERLINK | 199 | 58 | ack_missing, min_gap |
| MO-04 | arm_away_exit_delay_disarm | yes, 17.0 s | 1 | POWERLINK | 245 | 72 | ack_missing, min_gap |
| MO-05 | arm_home | yes, 17.0 s | 1 | POWERLINK | 247 | 66 | ack_missing, min_gap |
| MO-06 | entry_delay_disarm | yes, 17.0 s | 1 | POWERLINK | 249 | 61 | ack_missing, min_gap |
| MO-07 | entry_delay_expiry_alarm | yes, 17.0 s | 1 | POWERLINK | 271 | 78 | ack_missing, min_gap |
| MO-08 | entry_delay_expiry_event_first | yes, 17.0 s | 1 | POWERLINK | 275 | 83 | ack_missing, min_gap |
| MO-09 | instant_zone_alarm | yes, 17.0 s | 1 | POWERLINK | 247 | 62 | ack_missing, min_gap |
| MO-10 | exit_delay_end_alarm_delay_event | yes, 17.0 s | 1 | POWERLINK | 251 | 74 | ack_missing, min_gap |
| MO-11 | fire_alarm | yes, 17.0 s | 1 | POWERLINK | 229 | 95 | ack_missing, min_gap |
| MO-12 | master_restart_while_armed | yes, 2 times | 2 | POWERLINK | 464 | 203 | ack_missing, min_gap |
| MO-13 | master_restart_while_armed_login_allowed | yes, 2 times | 2 | POWERLINK | 422 | 116 | ack_missing, min_gap |
| MO-14 | panel_in_download_at_start | yes, 24.0 s | 1 | POWERLINK | 191 | 46 | ack_missing, min_gap, session_gap |
| MO-15 | panel_silent_at_start | no | 0 | PAUSED | 8 | 135 | none |
| MO-16 | wrong_baud_at_start | yes, 22.0 s | 1 | POWERLINK | 192 | 54 | ack_missing, min_gap |
| MO-17 | access_denied | no | 0 | STARTING | 67 | 75 | ack_missing, min_gap |
| MO-18 | enrol_never_answered | no | 0 | STANDARD_PLUS | 171 | 85 | ack_missing, min_gap |
| MO-19 | powerlink_lost_and_recovered | yes, 2 times | 2 | POWERLINK | 394 | 260 | ack_missing, min_gap |
| MO-20 | status_flood | yes, 2 times | 2 | POWERLINK | 757 | 260 | ack_missing, alive, min_gap |
| MO-21 | bypass | yes, 17.0 s | 1 | POWERLINK | 221 | 89 | ack_missing, min_gap |
| MO-22 | image_requested | yes, 17.0 s | 1 | POWERLINK | 240 | 80 | ack_missing, min_gap |
| MO-23 | image_panel_started | yes, 17.0 s | 1 | POWERLINK | 398 | 292 | ack_missing, image_unacked, min_gap |
| MO-24 | download_blocks_never_answered | no | 1 | STANDARD | 191 | 116 | ack_missing, min_gap |
| MO-25 | line_faults | yes, 2 times | 2 | POWERLINK | 445 | 284 | ack_missing, min_gap |
| MO-26 | busy_and_late_replies | yes, 17.0 s | 1 | POWERLINK | 265 | 195 | ack_missing, min_gap |
| MO-27 | download_block_late | yes, 21.1 s | 1 | POWERLINK | 203 | 43 | ack_missing, min_gap |
| MO-28 | oracle_only_code_walk | no | 0 | STARTING | 56 | 62 | ack_missing, min_gap |
| MO-29 | oracle_only_clock_write | yes, 17.0 s | 1 | POWERLINK | 245 | 90 | ack_missing, min_gap |
| MO-30 | restart_with_stale_saved_baud | yes, 2 times | 2 | POWERLINK | 394 | 116 | ack_missing, min_gap |
| MO-31 | download_retry_answer | yes, 47.0 s | 1 | POWERLINK | 201 | 69 | ack_missing, min_gap |
| MO-32 | login_not_answered | yes, 39.0 s | 1 | POWERLINK | 225 | 61 | ack_missing, min_gap |
| MO-33 | enrol_no_keepalive | no | 0 | STANDARD_PLUS | 203 | 145 | ack_missing, min_gap |
| MO-34 | event_log | yes, 17.0 s | 1 | POWERLINK | 245 | 64 | ack_missing, min_gap |
| MO-35 | alarm_reported_by_b0 | yes, 17.0 s | 1 | POWERLINK | 267 | 74 | ack_missing, min_gap |
| MO-36 | tamper_and_trouble | yes, 17.0 s | 1 | POWERLINK | 213 | 54 | ack_missing, min_gap |

Each trace header has a paragraph on what it shows and the mock behaviours it leans on, with their
provenance tags. MO-28 and MO-29 are controls: they exist to show the oracle-only tagging and are
not behaviour to port. MO-08 and MO-13 are the same sessions as MO-07 and MO-12 with one mock switch
changed, recorded because nobody knows which a real panel does.

All start at 38400 with a saved baud of 38400, which is what runs live, except MO-01 (9600 both),
MO-15 (9600, silent), MO-16 (panel 38400, saved 9600) and MO-30 (restart with a stale 9600).

MO-24 to MO-27 and MO-31 to MO-36 go beyond the list the work package asked for. They were added
because the cross-check (`reachability-crosscheck.md`) showed PORT rows with no oracle that a few
lines of script could reach: the two Standard states, the reply timer, the download retry, the
CRC fault limit, the 60 tick enrol wait, the event log, and the two B0 forms of an alarm.

Nine more traces, MO-37 to MO-45, were recorded on 17 Dec 2026 by the package that closed
Phase 1: mute, panic, the siren trigger, the watchdog and the 240 s silence in Standard mode, the
panel's enrol request, a zone that appears and vanishes, and a command in Standard mode obeyed
and refused. Their figures, in the columns of the table above, are in `trace-format.md`
section 9, and `reachability-crosscheck.md` section 12 says what each is an oracle for. The
levels of section 2 apply to them. The windows, knife-edges and sensitivity runs of sections 3,
5 and 7 were measured on the first 36 and have not been made on these nine.

## 2. The levels

Level 1 and level 2 are mandatory for a scenario to count as passed. Level 3 is mandatory inside the
windows of section 3. Level 4 is never required.

| Level | Compare | How |
|---|---|---|
| 1 | Frames the master sends: content and order. Port open, re-rate and close in their place among the frames | Lines `ch: panel`, `dir: tx`. Use `cmp_hex` where present. Skip `oracle_only`. Bytes identical, order identical, apart from the differences of section 4 |
| 2 | Decoded state after each step, and host events | Lines `ch: state` with `k: master` or `k: zone`, and `ch: host`. After the master has taken the same `rx` frame, its state must equal the next state line. Events: same events, same order, same data, apart from `d_time` |
| 3 | When the master sends | `t_us` of each level 1 frame, inside the window for its rule |
| 4 | pyvisonic's internals | `k: internal`, `seq` and `marker` notes. Informational. The port is free to differ |

Order "per direction" means: the sequence of `tx` frames is compared on its own. Where a `tx` frame
and an `rx` frame are close together, which came first is not compared, except where a rule says a
frame is an answer (an acknowledgement follows the frame it answers, a reply request follows the
ask-me that caused it).

`d_time` in an event is pyvisonic's wall clock at the moment of the event. Compare it as a time with
the level 3 window of the frame that caused the event, or drop it.

## 3. Timing windows

"Oracle" is the time in the trace. A window of ±0 means the C++ virtual clock and the oracle agree to
the microsecond, which is reachable because both run on integer virtual time.

| # | Rule | What pyvisonic does (measured) | Window for the port | Why not tighter |
|---|---|---|---|---|
| T1 | Gap before a command | 150 ms from the previous write of any kind, measured write to write. On the wire that leaves 134.4 ms of quiet at 9600 and 146.1 ms at 38400. Before the panel type is known the figure is 190 ms | Not earlier than the oracle. Up to 20 ms later | The port will measure from the end of its last byte, not from the write |
| T2 | Command after an acknowledgement of the master's own | 150 ms after the acknowledgement was written: 144.8 ms of quiet or more | Not earlier. Up to 20 ms later | As T1 |
| T3 | Acknowledgement of a panel frame, line idle | At once: median 8 ms after the last byte in the traces, 0 when nothing else was sent in the last 150 ms | Oracle to oracle + 10 ms | pyvisonic polls every 10 ms while a reply is awaited |
| T4 | Acknowledgements of a burst | One every 150 ms. Six replies to one request are acknowledged over 0.9 s. 90th centile lateness about 500 ms, worst 826 ms in PowerLink | If the port keeps the 150 ms spacing: ±10 ms. If it acknowledges promptly (section 4, D3): every acknowledgement not later than the oracle's | The spacing is the thing under decision |
| T5 | Acknowledgement held by a post-send delay | Nothing is written during the delay after EXIT and STOP (1.5 s), INIT (3.0 s), ENROL and set-baud (2.5 s), login (0.5 s). Worst lateness seen: 2.6 s after set-baud (MO-01), 3.1 s behind an EXIT and a STOP (MO-12), 2.7 s in Standard mode (MO-24) | As T4 | As T4 |
| T6 | Reset sequence at start | EXIT, then STOP 1.5 s later, then the login 1.5 s after that | EXIT (rule T6a): from the hand-over of the probe to the oracle's time plus 20 ms (K7). STOP: T5. The first login of a start (rule T6c): **10 s after the master's own EXIT of that start, not earlier, up to 1.01 s later**, by ruling R-29. Everything after the login is compared from it | The oracle logs in 3 s after its EXIT. That is F3, which is not copied. Changed after the Phase 1 review: the old window, ±10 ms between the three, could not hold together with R-29 |
| T7 | Block reads | Next read 150 ms after the master's acknowledgement of the previous block | T2 | |
| T8 | Keep-alive to the panel | When the queue is empty and 15 ticks have passed with no write of any kind. Seen 14.95 to 15.0 s after the previous write | Oracle ± 1,010 ms | The tick is a 1 s sleep, not a clock. See K1 |
| T9 | Answer to a panel keep-alive | Acknowledgement at once, then the master's keep-alive 150 ms later | T3, then T2 | See K2 |
| T10 | Polling rota | One of four sets every 45 ticks, in the order 0, 3, 2, 1. First set one tick after start-up success | Oracle ± 1,010 ms. Order of sets identical | K1 |
| T11 | Request after an ask-me | 150 ms after the acknowledgements that are queued ahead of it | T2. Not later than oracle + 300 ms | |
| T12 | Panel-state request after a command | Queued with the command. Leaves 150 ms after it | T1 | |
| T13 | Download stall | New login after 3 s with no byte, tested on the tick | Oracle ± 1,010 ms, where it is compared at all: since the re-review every repeat login after a stall is inside a region (D16), so T13 holds only the second login of the pair | K3 |
| T14 | PowerLink lost | More than 100 ticks with no panel keep-alive and no B0 frame | Oracle ± 1,010 ms | K4 |
| T15 | Restart after a problem | Port closed at once, reopened 90 s later | ± 10 ms from the close | The 90 s is under decision (section 4, D9) |
| T16 | Baud probe | One status request for each rate tried, 5.0 s apart | ±10 ms | |
| T17 | Baud change | Set-baud written, port re-rated 650 ms later (0.6 s wait plus the poll that sees the queue empty), nothing written for 2.5 s after the set-baud | Re-rate not earlier than the oracle, not later than oracle + 100 ms. Silence at least 2.5 s | Never run on this panel on a serial path |
| T18 | Image acknowledgements | F4 07 when the last data frame is decoded (0 ms). F4 10 150 ms after it | F4 07: oracle to oracle + 150 ms. F4 10: not before the panel's answer to the F4 07, and not later than 1.5 s after the F4 07 | The firmware waits for the panel's answer (section 4, D7) |
| T19 | Flood silence | No write for 120 s at least, 180 s at most | The silence must cover the oracle's. Its end ± 1,010 ms | Tick driven |

Rules that are tick driven (T8, T10, T13, T14, T19) get ±1,010 ms: one tick, plus one 10 ms poll.
The port should count ticks as pyvisonic does where D1 keeps the rule, and the window is there for
the cases in section 5.

## 4. Deliberate differences

Each of these is a place where the firmware will not do what the trace shows. A comparison tool must
know them by name, or it will report them as failures.

| # | Difference | In the traces | How to compare |
|---|---|---|---|
| D1 | **B0 request tags are sorted.** pyvisonic sends them in the iteration order of a Python set, which depends on the hash seed | Every B0 data request with more than one tag. `cmp_hex` holds the sorted form | Compare `cmp_hex`. The mock answers in ascending order whatever was asked, so the frames that follow are the same. Checked: hash seeds 1, 2 and 3 change nothing else (`run.sh selftest`) |
| D2 | **No bridge probes and no read of the download code at start.** The firmware drops the two `e1` frames and the `b0 01 42` read of setting 000f | Tagged `oracle_only` in all 29 traces that start a session | Skip them. The first second of every start then differs: see K7 |
| D3 | **Prompt acknowledgement, if adopted.** pyvisonic spaces acknowledgements 150 ms apart and holds them behind post-send delays | T4 and T5 | Level 1 still holds for content and order within the acknowledgements. Level 3 becomes "not later than the oracle". A command may then leave earlier than the oracle relative to the acknowledgements round it, because pyvisonic lets a command overtake a waiting acknowledgement: compare commands and acknowledgements as two sequences |
| D4 | **No download code walk.** | MO-28 only, all tagged | Never compared. In MO-17 (a wrong code that the user gave) pyvisonic repeats the same login every 9 s for ever. The firmware must stop and fall to Standard: a new design with no oracle |
| D5 | **No clock writes.** The firmware keeps the polling and drops the login, set-time and exit | MO-29 only, all three tagged with what the panel answers | Never compared. After the write the trace shows the installer period that the session caused: the firmware will not show it |
| D6 | **Captures the panel starts are reassembled and acknowledged** (G0 section 2, ruling 1). Upstream ignores them | MO-23: pyvisonic sends nothing, the panel sends each file three times and gives up | Level 1 for MO-23 does not apply after the alarm. Expect instead what MO-22 shows for each file: F4 07, then F4 10 after the panel's answer. Run MO-23's script live against the mock and require `image_unacked` not to appear |
| D7 | **The second image acknowledgement waits for the panel's answer to the first**, with a 1.5 s fallback (G0 section 2, ruling 4). Upstream sends both 150 ms apart with no test | MO-22: the panel's answer happens to arrive 25 ms after the F4 07, so the oracle's F4 10 comes after it | T18. Bytes identical to the oracle |
| D8 | **Fire, panic and emergency do not show as triggered** (G0 section 2, ruling 2). The firmware copies upstream here | MO-11 | No difference today. Level 2 applies in full. The alarm type sensor is `p0_alarm` |
| D9 | **PowerLink lost: restart from nothing, inside a login budget** (G0 section 2, ruling 3). The firmware copies upstream when the panel is disarmed and idle. When it is not, the restart is warm: no download, the decoded data is kept (`boot-recovery.md` section 4, ruling R-28, provisional) | MO-19, recorded with the panel disarmed | Level 1 applies to MO-19. The 90 s wait is a host setting upstream. If the firmware picks another value, shift the second start by the difference. The warm restart has no oracle |
| D10 | **Boot reads the panel state before any login**, and safety rule S3 applies to the start-up download | MO-12: upstream logs in on an armed panel every 9 s. MO-13: it reads an armed panel's memory | No oracle for the new behaviour. From MO-12 keep only: the probe, the decode of the status reply, and that the master must show the armed state, which upstream never does there |
| D11 | **One login per start is possible.** Upstream logs in twice (panel details, then the download) | Every start: two `24` frames 1.0 s apart | If adopted, the first login and its 3C move. Compare the block reads, not the logins |
| D12 | **Monotonic clock everywhere.** Upstream paces from the wall clock | Not visible: the oracle's two clocks never drift | None needed |
| D13 | **Sequence numbers order the send queue.** Upstream uses a wall-clock stamp | Not visible: the harness makes the stamp strictly increasing | None needed |
| D14 | **No 1 s settle on entering a Doing state**, if D1's ruling is applied | The first poll after start-up success | See K1: it is already inside the tick window |
| D15 | **Flood recovery enters the contention matrix.** Upstream silences every write | MO-20 | Level 1 applies to the master's own frames. The silence breaks the mock's alive rule, so decide before copying it (section 6, F4) |
| D17 | **Polling sets may shrink.** D1 and D2 rule that sub types 37, 38, 0A, 0B, 20, 27, 28 and 53 decode to nothing and need not be asked for | Every poll: the four sets hold 5 or 6 tags each, and the panel answers the dropped ones with placeholders | Ruling R-38, provisional: the firmware keeps asking for all eight, so nothing is to be done here. If that ruling changes: remove those tags from `cmp_hex` and redo the length and checksum before comparing, and skip the `rx` replies for them. Keep 24 in every set |
| D16 | **Limits where upstream has none**: login attempts, enrol attempts, exit-download repeats, re-asks of an unanswered tag. Since the re-review the repeat logins of a start too: at most `kStartLoginMax` (4), each after an EXIT and the gap | MO-17, MO-18, MO-33 and MO-12 run until the script ends. MO-24, 27, 31, 32, 40, 41, 44 and 45: a region from the third login of the start, with `most: 24=2` | Compare up to the limit the firmware sets. After it there is no oracle |
| D19 | **A damaged whole frame is acknowledged, as upstream does.** Not a difference any more: by ruling R-33 the firmware does what pyvisonic does and what runs live. A known type that arrives at its length with a bad checksum is acknowledged, not decoded, and counted as a checksum fault. A frame that lost bytes may be answered if the reader completes it from what follows, and is not owed an answer. Unverified until the bench capture (`bench/QUESTIONS.md` B3) | MO-25: the two frames with a bad checksum and their acknowledgements, which carry `ack_of` and are compared. The frames that lost bytes are inside region MO-25:region1 and carry `may_ack` | The mock counts a frame it damaged with a bad checksum as still wanting its acknowledgement: a master that withholds it is `ack_missing` there and MISSING in the walker. An answer to a frame that lost bytes is counted by the mock and allowed by the walker. In the region only the count of faults is an oracle (K5). Ruling R-33, settled 18 Dec 2026. It said the opposite from the Phase 1 review until the re-review |
| D20 | **An image is acknowledged only whole and checked.** An F4 07 before the last frame of the first send has left, or with status 0 for a send the panel damaged, acknowledges nothing whole | MO-46 (a damaged image, pyvisonic asks again: ruling R-31) and MO-48 (each image sent three times) | The mock records `image_ack_early` and `acked_damaged_image`. A master may give a damaged file up after asking for it twice. Added after the Phase 1 review |
| D21 | **The end of an entry delay shows triggered in either frame order** (finding MO-08, decided on 21 Dec 2026). When the alarm event leaves before the status, pyvisonic tests the siren at the event, while it still reads entry delay, and never again: Home Assistant sees armed_away with the panel in alarm until the disarm (D2 section 3.5, H6). The firmware remembers an intruder alarm event that came during an entry delay and tests the siren again when the status leaves the entry delay for armed (`PanelState::update_partition`), so the state is triggered whichever frame comes first. A disarm during the entry delay never triggers: the disarmed status clears the intruder, and the test needs the new row armed. An intruder flag left over from the exit delay's own Delay Alarm (MO-10) does not count: only an alarm event that arrived in the entry delay is tested again. An entry delay that turns straight into an exit delay (the disarmed status between was lost) is not tested: somebody is at the keypad | MO-08: the two `state` lines from the status at 56.0128 s to the disarm event (trace lines 352 and 377) are amended to `ha_state=triggered`, `p0_siren=true`, `p0_siren_zone=1`, the values of MO-07. The frames and events are pyvisonic's, unchanged | Compare as recorded. The amendment is data (`amend` in `tools/oracle/scenarios.py`): a re-recording applies it, and stops if it no longer matches two lines. Reason: a panel that is sounding must never read armed in Home Assistant, and which order a real panel uses is not known (K8) |
| D18 | **A command in Standard mode always carries the user code of the build.** pyvisonic holds no code in Standard mode. Given one by its caller, it sends the command with it. Given none, it does not refuse: it puts `00 00` where the code goes and sends the frame, and the panel answers access denied (`py_visonic.py:206-216`, `py_visonic_devices.py:134-138`). The refusal that D1 section 2d describes is made above the library, by the Home Assistant integration | MO-44 and MO-45: an arm and a disarm with the caller's code, written `code=1234` in `args`. No trace holds the zero-code frame | Level 1 applies to MO-44 and MO-45, because the caller's code there is the fixture user code, which is also the build's. A replay calls the command and ignores `code=` (`trace-format.md` section 4.3). The firmware never sends the zero-code frame, so that frame is never compared. Added on 17 Dec 2026 |

## 5. Knife-edges: compare loosely

Found by running every scenario again with the master started 137 us and 3.3 ms later, and with the
order of timers due at the same nanosecond reversed (`run.sh sensitivity`). A later start moved no
frame in any scenario. The reversed order moved frames in most. On a real machine both are decided by
scheduling jitter, so pyvisonic itself is not deterministic at these points. The oracle picks one
outcome. The port must not be failed for picking the other.

| # | Where | What moves | Seen in | Compare |
|---|---|---|---|---|
| K1 | The first poll after start-up success | The request and the six acknowledgements behind it leave 810 ms earlier under the other tie rule | Every scenario that reaches PowerLink | T10 window |
| K2 | A panel keep-alive that lands on the master's own keep-alive tick | The acknowledgement moves by 140 ms | MO-02, 12 of 246 frames | Acknowledgement inside oracle ± 150 ms |
| K3 | The login after a download stall | It and every frame of that download move by 10 ms | MO-14, MO-24, MO-27 | T13 window, then compare intervals from the login, not absolute times |
| K4 | The tick on which a count reaches its limit | PowerLink lost is reported one tick earlier, and the restart with it | MO-19: 103 frames by 1,000 ms | T14 window, then compare the second start relative to its own port open |
| K5 | A damaged frame in the reader when a request falls due | An acknowledgement and a B0 request swap places, and times move by seconds | MO-25: bytes and order differ under the other tie rule | Level 1 does not apply to MO-25 between the first damaged frame and the restart. Compare the state, the CRC problem event and the restart |
| K6 | Sessions where the panel says nothing | Spike C found whole-second moves in a silent session | MO-15 is immune here, because the probe paces it. MO-17, MO-18 and MO-28 did not move | Tick windows |
| K7 | The first real frame of a start | Its time is 2.0 s after the hand-over from the probe, of which 1.0 s is the wait for bridge replies that the firmware does not send | Every start | Compare the reset sequence relative to its own first frame (T6). Do not compare the first frame's absolute time |
| K8 | Status frame against event frame at the end of an entry delay | Which one the panel sends first decides whether the master shows triggered at all | MO-07 (status first: triggered) and MO-08 (event first: pyvisonic not triggered until disarm) | Both are oracles. The port must match each, with MO-08's state amended by D21: triggered from the status on. Which a real panel does is not known |
| K9 | The baud change | Anything the panel sends between its own switch and the master's is noise to the master. In MO-01 nothing happened to be sent in that 600 ms | MO-01, MO-30 | Do not compare noise bytes. Compare what the master sends and that it recovers |
| K10 | The clock write | Under the other tie rule the order of frames round it changes | MO-29 | Never compared (D5) |

## 6. Where unmodified pyvisonic breaks the strict rules

The mock is strict by default and its defaults were not loosened to let pyvisonic pass. These are
the rules it breaks, in the traces, with what that means for the port.

| # | Rule | What pyvisonic does | Where | For the port |
|---|---|---|---|---|
| F1 | R02, acknowledge every frame | The baud probe ends the moment it sees a status frame. The probe protocol is stopped before its acknowledgement is written (`client_connection_test.py:176-183`), so that frame is never acknowledged | Once per start, in every trace that starts. The mock's first-in first-out matching then reports the next frame as the unacknowledged one | Acknowledge the probe's reply. Ruling R-35, settled by default on 17 Dec 2026: fix |
| F2 | R01, minimum gap | The first frame after the probe leaves 30 to 46 ms after the probe's status request. The new protocol object does not know about the probe's write | Once per start. The frame is a bridge probe, so it is oracle only, and the panel dropping it changes nothing | Carry the last-write time across the hand-over. No ruling: `line-scheduler.md` section 3 |
| F3 | D05, session gap | When the panel is found in somebody else's session, the probe's status request ends that session. pyvisonic then logs in 5 s later, inside the 10 s gap. The panel answers not ready and ignores the block reads. pyvisonic recovers by its 3 s stall rule, at the cost of two extra logins | MO-14, MO-49 | Wait out the 10 s gap after the EXIT of every boot before the first login, whatever the boot saw: a boot cannot know whether a session was open before it (ruling R-29, settled by default on 17 Dec 2026: fix). The walker holds the port to it on every trace through window T6c. The extra logins of MO-14 and MO-49 are marked `nc: session_gap` |
| F4 | R03, alive rule | Flood recovery writes nothing for 120 s. The mock's alive limit is 100 s, so the panel ends PowerLink while the master is recovering | MO-20 | Decide before copying flood recovery: either the silence is shortened, or keep-alives are exempt from it. Both figures are unverified. Ruling R-36, provisional: copy |
| F5 | R02 | The clock write sends set-time and exit ahead of waiting acknowledgements, each with its own hold. One acknowledgement leaves 4.0 s late | MO-29 | Dropped with the clock write |
| F6 | R03, nearly | After PowerLink is lost the master closes its port for 90 s. Its last frame was 7 s before that, so the panel sees 97 s without a frame, against the 100 s limit | MO-19 | A restart delay of 90 s leaves 3 s of margin on a guessed limit. A restart that is one keep-alive later would lose PowerLink at the panel too. Ruling R-37, provisional: copy |
| F7 | I04 | A capture the panel starts is never acknowledged | MO-23 | D6 |

Everything else pyvisonic does keeps the strict rules, with these margins: at least 134.4 ms of
quiet before a command against the mock's 100 ms; the first block read 241 ms or more after the 3C against 100 ms;
the second image acknowledgement 125 ms after the panel answered the first; worst acknowledgement
lateness of 3.1 s against the 4 s deadline, outside F5 and the damaged frames of MO-25.

## 7. Which strict rules change what pyvisonic sends

`run.sh attribute` runs each scenario again with one strict rule switched off and compares the
frames the master sends. A rule that changes nothing is one pyvisonic already keeps, or one whose
consequence does not reach the master's transmit side in these sessions.

<!-- attribution:begin -->
Sixteen switches, thirty-six scenarios. Ten switches changed nothing anywhere: `min_gap_ms`, `glue_ms`, `ack_policy`,
`session_timeout_s`, `drop_arm_in_installer`, `image_ack_order`, `image_breaks_on`, `rx_checksum`,
`tx_checksum` and `ack_checksum`. So pyvisonic keeps those rules, or (for `min_gap_ms` and
`ack_policy`) the only breach is F1 and F2 above, which have no effect on what it sends.

| Switch turned off | Scenarios where the master's frames change | What changes |
|---|---|---|
| `installer_linger_s` | Every scenario with a completed download (33) | After the download the panel reads disarmed at once, not installer. One acknowledgement fewer, and the first poll comes a tick sooner. From 19 s on |
| `installer_event_on_login` | Every scenario with a login that is accepted (34) | No installer event after the 3C, so one acknowledgement fewer per login. From 5.7 s on |
| `refuse_login_when_armed` | MO-12 | The master gets in while armed. That run is MO-13 |
| `session_gap_s` | MO-14 | The first login is accepted. Three frames fewer |
| `session_dies_on_other_class` | MO-14 | The session survives the probe. The settings read is served inside it, and the exit that follows ends it |
| `alive_timeout_s` | MO-20 | The panel keeps PowerLink through the flood silence. Ten frames differ after the restart |

The two that matter everywhere are the installer period and the installer event. Both are tagged
CONFIRMED LIVE in substance and GUESS in timing. They decide how the first seconds after a download
look, so that stretch of every trace is the least certain part of the start.
<!-- attribution:end -->

## 8. What a pass proves, and what it does not

A pass at levels 1 to 3 on these traces proves:

- for these sessions, against this mock, the C++ sends the same frames in the same order as
  pyvisonic 4.1.6, inside the stated windows, apart from the listed differences;
- it decodes the same state and raises the same host events from the same input.

It does not prove:

- **anything about a real panel.** 44 of the mock's 86 behaviours are guesses and the whole arm and
  alarm cycle is among them (`mock-panel.md` section 7);
- **that pyvisonic's behaviour is good.** The endless login on an armed panel (MO-12), the endless
  enrol (MO-18) and the endless wrong-code login (MO-17) would all be copied faithfully without D10
  and D16;
- **behaviour outside the scenarios.** `docs/design/reachability-crosscheck.md` lists the PORT rows
  that no scenario exercised;
- **the new designs.** D4, D6, D7, D10 and the limits of D16 have no oracle. They need tests written
  against the mock's strict rules, not against these traces;
- **the line scheduler.** One master talks here. Nothing shares the UART.

## 9. Which ruling stands behind each difference

The ids in the first column are local to this file. In another document they are written with
the file name: `parity.md` D7. The rulings are in `open-rulings.md`.

| Here | Ruling | Needs a decision | State, 17 Dec 2026 |
|---|---|---|---|
| D3, T4, T5 | R-01, when panel frames are acknowledged | no | project default |
| D7, T18 | R-02, the form of the image acknowledgement | no | project default |
| D9, T15 | R-28 (warm restart) and R-37 (the 90 s) | yes | R-28 settled by default. R-37 open: waits for the bench |
| D10 | R-03, restart while armed | yes | answered: the user code is a build secret, so commands work in Standard mode. The download still waits for a disarmed panel |
| D11 | R-26, one login per start | no | project default |
| D16 | R-24, limits where upstream has none, and R-40, the enrol retry period | no | project default |
| D17 | R-38, the eight polled sub types | no | made |
| D18 | R-03, the user code is a build secret | yes | answered. The zero-code frame is a known difference |
| F1 | R-35 | yes | settled by default: fix |
| F3 | R-29 | yes | settled by default: fix |
| F4, D15, T19 | R-36 | yes | open: waits for the bench |
| F6 | R-37 | yes | open: waits for the bench |
| the event log command of MO-34 | R-39 | yes, as Q19 | settled by default: not ported |
| D19 | R-33, the frame reader and the damaged frame | no | settled 18 Dec 2026: acknowledged, as runs live. Unverified until the bench capture |
| D20 | R-31, a file that fails its CRC is asked for again | no | project default |
| D21 | No ruling: finding MO-08, a deliberate decision | no | settled 21 Dec 2026 |
| T6 (T6a, T6c) | R-29 | yes | settled by default: fix. The walker holds every trace to it |

One more difference follows from the answer to R-03, and it is D18 in section 4. In Standard
mode the firmware sends an arm or a disarm with the user code of its build. pyvisonic holds no
code there. It does not refuse: with a code from its caller it sends the command with that code
(MO-44, MO-45), and with none it sends the frame with a zero code and the panel answers access
denied. The firmware always has a code, so it never sends the zero-code frame. That is a known
difference and no trace on either side holds that frame.

The traces carry the download code 5678, the frozen fixture code, since they were recorded
again on 17 Dec 2026 (`trace-format.md` sections 5.1 and 9).

## Changed in consolidation

End of Phase 1, 17 Dec 2026. No level, window or measured figure was changed. Section 7, between
its markers, was not touched.

| Where | Before | Now | Why |
|---|---|---|---|
| D9 | "The firmware copies upstream" | it does when the panel is disarmed and idle. Otherwise the restart is warm | `boot-recovery.md` section 4 designed the warm restart because S3 forbids the download while armed. Provisional under R-28 |
| D17 | "If the firmware drops them" | the provisional ruling is that it keeps them | R-38 |
| Section 6, F1 to F6 | what the port should do | also the ruling for each "copy or fix" | a ruling on each of the four was needed before the port could follow it |
| Section 9 | not there | the ruling behind each difference | so that every cross-reference resolves |

### After the design answers, 17 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| Section 6, F1 and F3 | "provisional: fix" | settled by default | no answer was given and the recommendation stands |
| Section 9 | three columns | a fourth with the state of each ruling, and a note on commands in Standard mode | the design answers. R-03 puts the user code in the build |

### After the closure packages, 17 Dec 2026

No level, window or measured figure was changed. Section 7, between its markers, was not touched.

| Where | Before | Now | Why |
|---|---|---|---|
| Section 1 | 36 traces, and no word on later ones | a paragraph on MO-37 to MO-45, and that sections 3, 5 and 7 were measured on the first 36 only | the mocks closure package recorded nine more |
| Section 4 and section 9, D18 | not there | a command in Standard mode always carries the build's user code. pyvisonic sends a zero code when it is given none | `reachability-crosscheck.md` section 12, point 1 |
| Section 8 | "40 of the mock's 81 behaviours are guesses" | 44 of 86 | `mock-panel.md` section 3 |
| Section 9, last two paragraphs | "pyvisonic holds no code there and refuses, unless its caller gives one. No trace has a command in Standard mode". "The traces carry the download code 8642" | it sends the frame with a zero code and the panel refuses. MO-44 and MO-45 are the traces. The traces carry 5678 | the mocks closure package: recording showed the refusal is made by the integration above the library |

## 10. The judge as data

Added after the Phase 1 review (`docs/reviews/phase1/harness.md` B1, B2, M3, M6, M8). The
walker (`tests/native/vt_trace.h`) holds no figure of its own. What it may be loosened by is in
three committed places, and a change to any of them shows in a diff:

| Where | What | Written by |
|---|---|---|
| `tests/scenarios/parity/rules.jsonl` | the window of every timing rule (T1 to T18b, each frame of a trace names its rule in `w`), the state keys that must be shown and which of them an observer shows, the event kinds and event keys that are compared, the tolerance of a state change by what it came with, and five limits | by hand, with the derivation of each figure |
| `nc` on a trace line, and `k: region` notes | a frame the oracle sent that broke a rule of the mock panel and that a correct master does not send, and a stretch where the oracle is no reference, with what replaces the comparison there (`forbid`, `require`, `expect`, `then`) | `tools/oracle/harness.py`, from the mock's violations |
| `tests/scenarios/parity/not_copied.jsonl` | the two above counted per trace: how many frames each row takes out of the comparison | `tools/oracle/not_copied.py`. `oracle.py verify` fails when it does not follow from the traces |

What the walker now judges, and the stand-in that shows it (`tests/native/test_trace.cpp`):

| Level or rule | How | A wrong master that fails it |
|---|---|---|
| 2, state | Every value of every state line is compared at the instant of each change and on a cadence of 250 ms. A key that rules.jsonl marks `must` and the subject does not show is a divergence. A change that came with a panel frame shows in that instant: there is no tolerance | no state; right for 1 s after each change and wrong after; shown late but in time for the cadence; one zone too many; wrong mode |
| 2, images | `img_sha`, the first 16 hex digits of the SHA-256 of the image held, is a mandatory zone key | a master that keeps picture 1 and shows its hash for pictures 2 and 3 of MO-22, which have the same length |
| 2, events | A sequence. Each event that counts must come in its order, in the tolerance of what it came with. `d_time`, `d_message` and `by` are not compared | the first PANEL_UPDATE never raised |
| 2, results | What each command answers is compared. No answer is a divergence. A command tagged `oracle_only` is never played | SUCCESS to everything (MO-50 has refusals); no answer |
| D19 | A frame that arrives whole with a bad checksum is acknowledged (R-33). An acknowledgement answers the oldest frame that wants one and never leaves before it has arrived; one with nothing to answer is a divergence. A frame that lost bytes may be answered (`may_ack`) | every acknowledgement 300 ms early, under both acknowledgement policies; a master that leaves MO-25's two damaged whole frames unanswered (`trace_walker_wants_a_damaged_whole_frame_acknowledged_as_upstream_does`) |
| D20 | An image is acknowledged only once all of it has arrived and its CRC was checked. The mock records `image_ack_early` and `acked_damaged_image` | the mock's self-tests; MO-46 and MO-48 hold the oracle's side |
| B2 | A command can be played with the gate of its origin off. It must answer `gate_off`, and no frame of it may leave in the next 2 s | a master with no gate fails on each of the 48 gated commands of the traces, and so does one that answers `gate_off` and lets the frame out; a gated one passes each |
| B2 | A frame marked `nc`, or of a type a region forbids, is FORBIDDEN. A region may also cap a frame type (`most`) | a master that copies upstream's logins on an armed panel (MO-12); one that makes upstream's eleven logins in a start (MO-24, 40, 41, 44, 45), while one that keeps `kStartLoginMax` passes all 50 (`trace_walker_passes_a_master_that_keeps_the_start_login_cap`) |
| R-29 | T6c, above | a master that logs in 3 s after the EXIT, as upstream does |
| Phase 3a | Observer mode: both directions are fed, the state keys marked `observer` are judged, the rate of the line is followed, one byte written is a divergence | an observer that writes |

A walk made with `frames_only`, or one that ends at a gate check, says it is not a parity pass.

### Changed after the Phase 1 review, 18 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| Section 3, T6 | ±10 ms between EXIT, STOP and the login | T6a, T5 and T6c: the first login 10 s after the master's own EXIT | design review finding 10: T6 and R-29 could not both hold |
| Section 6, F3 | wait out the gap after seeing download or installer state | wait it out after every boot | R-29 as settled, and B6 of `boot-recovery.md` |
| Section 10 | not there | the judge as data, and the wrong masters that fail it | harness review B1, B2, M3, M6, M8 |
| D19, D20 | named in the code and the tables, not here | section 10 | M4 |

### Changed after the re-review, 18 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| D19 | "A damaged frame is not acknowledged", project default with no ruling, while `line-scheduler.md` said the opposite | a damaged whole frame is acknowledged, as runs live: ruling R-33. MO-25 recorded again | re-review, design finding 13 and the Phase 2 entry condition |
| Section 4, D11 and D16 | the repeat logins of one start were compared (T13) | from the third login of a start the trace is a region with at most two more logins (`most: 24=2`); the mock panel marks a fifth login let in `start_login_max`. MO-24, 27, 31, 32, 40, 41, 44 and 45 recorded again. T13 now applies only where no region covers the login | re-review, harness B2 and design blocker 1 |
| Section 10 | D19 and B2 as before | as above | the same |
