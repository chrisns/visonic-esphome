# Cross-check: the reachability reports against the oracle traces

Work package WP2. Gate G0 (section 2) asks that the two reachability reports be checked against what
the oracle actually exercised before Phase 3 starts, because neither had an independent review.

- D1 is `docs/phase0/D1-reachability-control.md` (the control side).
- D2 is `docs/phase0/D2-reachability-decode.md` (the decode side).
- The traces are the 36 files `tests/scenarios/mo_NN_<name>.jsonl`, referred to as MO-01 to MO-36.
- Nine more traces, MO-37 to MO-45, were recorded on 17 Dec 2026 to close the holes this
  cross-check named. Sections 1 to 9 are the cross-check as it was made against the first 36, and
  their counts of traces are counts out of 36. A row that the new traces overtake says so and
  points to section 12, which has one row for each new trace.

Method. `tools/oracle/run.sh inventory` lists, across all traces, every sequencer state entered,
every class of frame the master sent, every class it received, every host command and event, and the
timer markers in pyvisonic's log. Each item was then looked up in D1 section 2 and D2 section 1 by
hand. A "class" is the type byte, plus the sub type where the type has one.

"Exercised" here means: unmodified pyvisonic 4.1.6 did it, against the strict mock panel, in a
committed trace. It does not mean a real panel would make it happen.

## 1. Result

| Question | Answer |
|---|---|
| Sequencer states reached | 17 of 19. Not reached: DoingStandardPlus (STUB) and DoingPowerlinkBridge (DROP) |
| States reached that D1 marks DROP | None |
| Frame classes sent that D1 marks DROP | Four: the bridge probe (`e1`), the clock write (`24` as DOWNLOAD_TIME, then `46`), the read of the download code, and the event log request (`a0`, MO-34 only). All four are tagged `oracle_only` in the traces. The fourth was tagged on 17 Dec 2026, once ruling R-39 had settled 7.5 |
| Frame classes received that D2 marks DROP | Eight B0 sub types that pyvisonic polls for and then ignores: 37, 38, 0A, 0B, 20, 27, 28, 53. They are in every polling trace and are not tagged |
| Other DROP items exercised | Pause and resume (mode PAUSED in every trace), the 1 s settle on entering a Doing state, the 10 s clock-offset poll |
| PORT rows with no oracle | Listed in section 6. The largest groups: the watchdog, the long silence rules, most failure exits of the download, the panel's enrol request, and about half of the decode forms. Since 17 Dec 2026 the watchdog, the 240 s silence, the enrol request, the zone life cycle and the three siren commands have one: section 12 |
| Factual errors found | Five, in section 7: three in D1, one in D2, and one place where D1 and D2 disagree with each other. Four smaller points follow them |

No conflict found means "port" is wrong. The conflicts are of three kinds: things marked DROP that
the oracle does (so the comparison must skip them, section 5), PORT rows the oracle never reaches (so
they will be ported with no check, section 6), and five statements that the source or the traces
contradict (section 7).

## 2. Sequencer states (D1 section 2a)

| State | D1 ruling | Entered in | Verdict |
|---|---|---|---|
| Invalid | STUB | Only as the "from" of the first step | Agrees |
| LookForPowerlinkBridge | STUB | 35 (all but MO-15) | Agrees. Its three frames are tagged oracle only |
| Reset | PORT | 35 | Has an oracle |
| InitialisePanel | PORT | 35 | Has an oracle, including repeated passes (MO-12, MO-17, MO-31, MO-32) |
| WaitingForPanelDetails | PORT | 35 | Has an oracle for: 3C, access denied (MO-12, MO-17), download retry (MO-31), no answer (MO-32). Not for the exit (0F) and timeout (06) branches |
| EPROMInitialiseDownload | PORT | 33 | Has an oracle |
| EPROMTriggerDownload | PORT | 33 | Has an oracle, including the ten-login limit (MO-24) |
| EPROMStartedDownload | PORT | 33 | Has an oracle for the normal exit only |
| EPROMDoingDownload | PORT | 33 | Has an oracle for completion and for the 3 s stall (MO-14, MO-24, MO-27). Not for the 90 s limit |
| EPROMDownloadComplete | PORT | 32 | Normal exit only. The type mismatch branch is not reached |
| GettingB0SensorMessages | PORT | 32 | One-tick pass only, as D1 predicted. Its failure exits are not reached |
| CreateSensors | PORT | 32 | Normal exit only |
| EPROMExitDownload | PORT | 32 | Has an oracle, including the pass through it from WaitingForEnrolSuccess (MO-18, MO-33) |
| EnrollingPowerlink | PORT | 32 | Has an oracle |
| WaitingForEnrolSuccess | PORT | 32 | Has an oracle for success, for no keep-alive (MO-33) and for no answer at all (MO-18). See 7.2 |
| DoingPowerlink | PORT | 30 | Has an oracle |
| AimingForStandard | PORT | MO-24 | One entry, through the download login limit |
| DoingStandard | STUB | MO-24 | 70 s of it: one status request and one 20-tag B0 request. Since 17 Dec 2026 also MO-40, MO-41, MO-44 and MO-45, with commands, the watchdog and the silence rule in it (section 12) |
| DoingStandardPlus | STUB | Never | No oracle. D1 4.6 and spike C both say upstream cannot reach it for this panel. Nothing here contradicts that |
| DoingPowerlinkBridge | DROP | Never | Agrees |

### Loop blocks that are not states (D1 section 2a, second table)

| Block | D1 ruling | Exercised | Verdict |
|---|---|---|---|
| Recovery silence gate | PORT | MO-20 | Has an oracle |
| Global link checks | PORT | The CRC fault limit only (MO-25) | No oracle for: no valid packet in 30 passes, 10,000 identical frames. See 7.3 for why the first is hard to reach on a serial port. The 240 s of silence has one since 17 Dec 2026: MO-41, in Standard mode, the only steady state where it can fire (erratum E-14) |
| Loopback test | DROP | Never | Agrees. The mock never echoes a stop |
| Delay loops | PORT | MO-12, MO-17 (4 passes), MO-31 (10 passes) | Has an oracle |
| Panel wants to enrol | PORT | MO-42, since 17 Dec 2026 | Has an oracle: acted on while the master waits in Standard Plus, acknowledged and not acted on in PowerLink |
| Unexpected panel keep-alive | STUB | MO-12, MO-30: a keep-alive arrives while the master is in STARTING | Agrees: the flag is set and nothing follows |
| Panel reset reload | DROP | Never | Agrees |
| Pause and resume | DROP | Every trace: the connection manager pauses the protocol until the port is up, and the master shows mode PAUSED | Exercised but DROP. D1's reason holds (the firmware has no transport phases), but the firmware needs a name for "not started yet" on the HA surface. Section 5 |
| Exception handlers | STUB | Never: the harness fails a run that logs a swallowed exception | Agrees |

## 3. Frames the master sent (D1 section 2b and 2c)

| Class | D1 row | D1 ruling | Sent in | Verdict |
|---|---|---|---|---|
| `02` (4 bytes) | ACK | PORT | 34 | Has an oracle |
| `02 43` | ACK_PLINK | PORT | 32 | Has an oracle |
| `0b` | STOP | PORT | 35 | Has an oracle |
| `0f` | EXIT | PORT | 35 | Has an oracle |
| `24` | PANEL_DETAILS, DOWNLOAD_DL | PORT | 34 | Has an oracle |
| `24` | DOWNLOAD_TIME | DROP | MO-29, tagged | Exercised but DROP, on purpose |
| `3e` | DL | PORT | 33 | Has an oracle. The 29 reads are in the order and sizes of D1 section 1.4 (2,566 bytes) |
| `46` | SETTIME | DROP | MO-29, tagged | Exercised but DROP, on purpose |
| `a0` | EVENTLOG | DROP, pending spike B | MO-34 | Exercised but DROP. See 7.5. Tagged `oracle_only` since 17 Dec 2026 |
| `a1` modes 00, 04, 05 | ARM | PORT | 11, 1, 11 | Has an oracle. In Standard mode with the caller's code: MO-44, MO-45 |
| `a1` mode 0b | MUTE_SIREN | PORT, gated (E-10) | MO-37, MO-38, MO-39 | Has an oracle since 17 Dec 2026 |
| `a1` modes 14, 15 | ARM (instant) | PORT | Never | No oracle |
| `a2` mask 08 | STATUS_SEN | PORT | All 36 (the probe), and as the Standard keep-alive in MO-24 | Has an oracle |
| `a2` mask 20 | BYPASSTAT | PORT | 33 | Has an oracle |
| `a2` mask 3f | STATUS | PORT | MO-24, MO-32 | Has an oracle: after a reply timeout outside PowerLink |
| `ab 03` | ALIVE | PORT | 32 | Has an oracle |
| `ab 06` | RESTORE | PORT | 32 | Has an oracle |
| `ab 0a` enrol | ENROL | PORT | 32 | Has an oracle |
| `ab 0a` init | INIT | PORT | MO-24 only | Thin. D1 says it is sent on every pass after the first. In the traces the later passes of MO-12, MO-17, MO-31 and MO-32 have no INIT, because no 3C had been decoded. That matches D1's step 3 ("only if the panel type is already known") and not its note |
| `ad 0b` | GET_IMAGE | PORT | MO-22 | Has an oracle |
| `b0 00 19`, `b0 04 19` | bypass set and clear | PORT | MO-21 | Has an oracle |
| `b0 00 41` | PM_SETBAUD | PORT | MO-01 | Has an oracle, against a guessed panel |
| `b0 01 17` | data request | PORT | 33 | Has an oracle. Tag order: see `parity.md` D1 |
| `b0 01 42` | settings request | PORT for missing settings, DROP for the start-up read | 35, always the start-up read, tagged | The PORT use has no oracle: nothing was ever missing |
| `e1` | PL_BRIDGE | DROP | 35, tagged | Exercised but DROP, on purpose |
| `f4 07`, `f4 10` | image acknowledgements | PORT | MO-22 | Has an oracle for the upstream timing only (`parity.md` D7) |
| `b0 00 3e` | PM_SIREN | PORT, gated (E-10) | MO-39 | Has an oracle since 17 Dec 2026, with the 1.0 s hold after the frame |
| `b0 00 47` | PM_SIREN_MODE | PORT, gated (E-10) | MO-38, the panic mode | Has an oracle for panic since 17 Dec 2026. The fire and emergency modes of the same frame have none |
| none | SWITCH (STUB) | | Never | The STUB has no oracle |

Public commands (D1 2c) with no oracle: arm home instant and arm away instant, the bypass query
(`get_sensor_bypass_state`), the PGM switch, the reconnect service as a host call (the manager's own
restart is exercised in MO-19, MO-20 and MO-25). Mute, the siren trigger and panic had none when
this was written and have one now (section 12). Fire and emergency by command still have none.

## 4. Frames the master received (D2 sections 1.2 and 1.3)

### Types other than B0

| Type | D2 ruling | Received in | Verdict |
|---|---|---|---|
| `02`, `02 43` | PORT | 35 | Has an oracle |
| `06` time out | PORT | Never | No oracle. The mock sends it when a session times out, but no master was listening when one did |
| `07` | STUB | Never | |
| `08` access denied | PORT | MO-12, MO-17, MO-28 | Has an oracle for a refused login. Since 17 Dec 2026 also for a refused arm: MO-45. Not for a refused bypass or set-baud |
| `0f` exit from the panel | PORT | Never | No oracle. The mock sends it after the one command of a bare `09` login, which pyvisonic never uses |
| `25` download retry | PORT | MO-31 | Has an oracle |
| `3c`, `3f` | PORT | 33, 32 | Has an oracle. Includes a 3C marked not ready (MO-14) and a block that arrives after the master gave up on it (MO-27) |
| `a0` event log | PORT (small) | MO-34 | Has an oracle |
| `a5 01`, `a5 03` | PORT | MO-24, MO-32 (all bits clear) | Thin: never with a bit set |
| `a5 02`, `a5 04`, `a5 06` | PORT | 33, 35, 33 | Has an oracle |
| `a5 05` | STUB (other sub type) | MO-24, MO-32 | Agrees |
| `a7`, count 1 to 4 | PORT | 33 | Has an oracle for: armed, disarmed, alarm cancel, delay alarm, perimeter alarm, interior alarm, fire, tamper and restore, installer programming. Count 2 in one frame (disarm plus cancel) |
| `a7`, count ff | DROPPED (on purpose) | Native test | A periodic replay of an old report, not a live event. Since 20 Dec 2026 the decoder ignores it: no panel event, no state change |
| `ab 03` | PORT | 30 | Has an oracle |
| `ab 0a 01` enrol request | PORT | MO-42, since 17 Dec 2026 | Has an oracle |
| `ad 0d` | STUB | MO-22 | Agrees |
| `f4 01` | STUB | MO-22 | Agrees |
| `f4 03`, `f4 05` | PORT | MO-22, MO-23 | Has an oracle for a clean capture and for a refused one. Not for a bad CRC, a frame out of sequence, a header during an image, the 40 s stall, or F4 outside a running mode |
| noise | (framing) | MO-30: two bytes of it | Thin |
| a damaged frame | (framing, D2 F7, F8, F11) | MO-25: bad checksum, one byte short, cut in half | Has an oracle, with the caution of `parity.md` K5 |
| `0b`, `22`, `33`, `c0`, `e0`, `e1`, `f1` | DROP | Never | Agrees |
| `1f`, `a3`, `a6`, `ab 01`, `ab 05`, `ac`, `f4 15` | STUB | Never | |
| type 00 or fd, unknown type | PORT (framing) | Never | No oracle |

### B0 sub types

| Sub type | D2 ruling | Received in | Verdict |
|---|---|---|---|
| `06` invalid command | PORT | MO-14, MO-26, code 0d (retry later) | Has an oracle. Not for codes 2 and 4 |
| `0f` panel state 2 | PORT | Never | No oracle |
| `13` triggered zones | PORT | MO-35 | Has an oracle: it does give triggered, as D2 H8 says |
| `18`, `19` | PORT | 12, 2 | Has an oracle |
| `1d`, `1f`, `21`, `2d` (zone index) | PORT | 31 each | Has an oracle. A zone appears and vanishes in MO-43, added on 17 Dec 2026, so the life cycle of D2 T17 has one too |
| `24`, length 21 | PORT | 33 | Has an oracle. Lengths 28 and 29 have none |
| `3b` panel state 3 | PORT | MO-35 (panic) | Has an oracle for panic. Not for fire or emergency by this form |
| `3d` temperature | PORT | 6, always "no reading" | Thin |
| `39` ask-me | PORT | 14 | Has an oracle |
| `51` ask-me 2 | PORT | Never | No oracle |
| `4b` last event | PORT | MO-24, a one byte placeholder that no case matches | No oracle |
| `0e`, `08`, `09` | PORT | 4 or 5, all bits clear | Thin |
| `22` system capabilities | STUB | MO-24, a placeholder | Agrees |
| `42` settings | STUB | 33, the reply to the start-up read, tagged | Agrees |
| `37`, `38` | DROP | 31, 19 | Exercised but DROP. Section 5 |
| `0a`, `0b` | DROP | 6, 4 | Exercised but DROP |
| `20` (zone index) | DROP | 6 | Exercised but DROP |
| `27`, `28`, `53` | DROP | 19 each | Exercised but DROP |
| `35`, `77`, `36`, `2a`, `02`, `04` and the rest | DROP or STUB | Never | Agrees |

## 5. Exercised, but marked DROP

Every item here is something the comparison of `parity.md` has to know about.

| # | Item | Ruling | Where | What to do |
|---|---|---|---|---|
| X1 | Bridge probes (`e1`) at every start | D1 2b: DROP | 35 traces | Tagged `oracle_only`. Skip |
| X2 | Read of the download code (`b0 01 42`, setting 000f) at every start | D1 4.2: removed | 35 traces | Tagged, with the panel's two frames and the master's acknowledgement. Skip |
| X3 | Clock write: login, set-time, exit | D1 2b and 4.12: DROP | MO-29 | Tagged. Skip. A panel that answers a few seconds late with a stale time stamp would cause one too: the mock stamps a late reply with the time it leaves, so MO-26 does not |
| X4 | Download code walk | D1 4.2: removed | MO-28 | Tagged. Skip. The log marker "Moved on to next download code" also appears in MO-12 and MO-17, where the code does not change because it was given by the user |
| X5 | Polled sub types that decode to nothing: 37, 38, 0A, 0B, 20, 27, 28, 53 | D2 1.3: DROP, "D1 can drop the request too" | Every polling trace. The requests carry them and the panel answers each | Not tagged, because they sit inside requests that also carry kept tags. If the firmware shrinks its poll sets, apply `parity.md` D17. If it keeps them, nothing to do. This needed a decision before Phase 3, because it changes the bytes of every poll. It is ruled in section 11.3: the firmware keeps them (ruling R-38) |
| X6 | Pause and resume | D1 2a: DROP | Every trace shows mode PAUSED before the port is up | No frames depend on it. The state line `mode: PAUSED` has no firmware equivalent: map it to whatever the HA surface calls "link not up" |
| X7 | The 1 s settle on entering a Doing state | D1 3.3: DROP | Every start: the first poll is one tick after start-up success | Inside the tick window (`parity.md` K1) |
| X8 | The 10 s clock-offset poll | D1 3.5: DROP | MO-29: poll set 0 every 10 s while the clock is 40 s out | If dropped, that trace cannot be compared on poll timing. It is a control, so nothing is lost |
| X9 | The 10 ms polling of the despatcher | D1 3.1: DROP and CHANGE | Every trace: acknowledgements sit on a 10 ms grid | `parity.md` T3 |
| X10 | Event log request (`a0`) | D1 2b: DROP | MO-34 | See 7.5 |
| X11 | Send-queue order by wall-clock stamp | D1 3.1: CHANGE | Not visible | The harness already makes it first in, first out |

## 6. PORT rows that no scenario exercised

These will be ported with no oracle unless a scenario is added. "Mock can" says whether the strict
mock already has what such a scenario needs.

### Control side (D1)

| Row | Cite in D1 | Mock can | Note |
|---|---|---|---|
| Watchdog: 120 ticks with no ACK, AB or B0, and its budget of 10 in 24 hours | 3.5, 4.8 | Yes, but not as this row first said. Muting 02, AB and B0 in PowerLink ends in "PowerLink lost" at 100 ticks, never in the watchdog (erratum E-13) | MO-40 has one expiry, in Standard mode. The escalation at the eleventh cannot be reached in any mode this panel gets to |
| Silence: 240 s with no byte | 3.6, 4.1 | Yes: `silent`, once the master is in Standard mode | MO-41. In PowerLink a silent panel is found by the PowerLink-lost rule first (erratum E-14) |
| No valid packet in 30 passes | 3.6, 4.1 | Yes, but see 7.3 | |
| Same packet 10,000 times | 3.2, 4.1 | Yes: `flood` | 10,000 frames |
| Panel wants to enrol (`ab 0a 01`) | 2a, 1.6 | Yes: `enrol_request_after_loss`, or the scripted `ask_to_enrol` | MO-42 |
| Panel reads DOWNLOADING in steady state: the 5 tick kick | 3.5, 4.10 | Only with `session_dies_on_other_class` off, because a poll ends the session first | D1 already marks this CHANGE |
| Wrong mode for more than 5 ticks: Reset | 4.10 | No | |
| Download: 60 s to first data, 90 s in all, type mismatch, 30 bad blocks | 3.4, 4.3 | Partly: a short or damaged block by `truncate_next` | |
| B0 fetch after the download: 20 tick limit, invalid command 2 | 3.4, 4.3 | No: nothing is ever missing | |
| CreateSensors: user code slot outside the table | 4.3 | Yes: a slot above 2 would need a harness option | |
| Exit download never completes | 4.5 | No: the mock always leaves the session on exit | |
| WaitingForPanelDetails: exit (0F) and time out (06) from the panel | 4.2 | Yes for 06 (a session time out). No for 0F | |
| Steady state errors: 08 after an arm (PIN_REJECTED), 08 after a raw frame (COMMAND_REJECTED), 06, 25 | 4.9 | Yes. The harness can give a code since 17 Dec 2026 | PIN_REJECTED: MO-45. The other three have none |
| Flood recovery that fails (180 s) | 4.11 | Yes: a longer flood | |
| Baud change refused (invalid command 4) and the 6 minute guard | 6.5 | Yes: the mock refuses a rate it does not know, but pyvisonic only asks for 38400 | |
| Baud change accepted and the link dead after | 6.5 | Yes: `baud_switch_delay_ms` very large | |
| Arm home instant, arm away instant | 2c | Yes | |
| Bypass query | 2c | Yes | |
| B0 type 42 request for a missing setting | 2b | No | |
| "Retry later" re-adds a tag, without limit | 3.5 | Exercised once (MO-26) | Thin |
| Requests from an empty ask-me 2 | 1.7 | No | |
| Image stall: 40 s with no data | 3.5 | Yes: `silent` in mid image | |
| B0 hold for 15 s after an image frame | 3.5 | Exercised in MO-22 and MO-23, not asserted | Thin |

### Decode side (D2)

| Row | Cite in D2 | Mock can | Note |
|---|---|---|---|
| `06`, `0f` from the panel | 1.2 | Yes | |
| `a7` with count ff | 1.2 | No | |
| `ab 0a 01` | 1.2 | Yes | MO-42 |
| B0 `0f`, B0 `24` lengths 28 and 29, B0 `51` | 1.3 | No | |
| B0 `4b` in its real two-page form | 1.3, 5.4 | No | D2 already says this needs a capture |
| B0 `1d` and `1f` for devices other than zones | 1.3 | No | |
| B0 `06` codes 2 and 4 | 1.3 | Code 4 only | |
| Zones that appear and vanish (T17) | 7.3 | Yes: the scripted `add_zone` and `remove_zone`, then the poll that asks which zones are enrolled. pyvisonic never sends `B0 25` itself | MO-43 |
| A5 04 zone events other than open, close, motion, tamper | 7.2 X1, X2 | No | The two swallowed exceptions with the most reach |
| A5 01, 02, 03 with bits set (trip, low battery, tamper) | 1.2 | Yes | |
| Trouble events and their precedence (H15), event code 00 (H9) | 3.4 | No for the events. Yes for the B0 24 flags (MO-36) | |
| Bell time: triggered clears by itself (H10), and the 20 minute default (H11) | 3.4 | Yes: no disarm for the bell time | MO-11 shows the alarm-type timer, not the siren timer |
| Order permutation A: alarm event while the stored status is disarmed (3.7 item 9) | 3.5 | Yes: `event_first` with an instant zone | MO-08 covers permutation B |
| Status 0C, 0D, 0E, 0F, 06, 1E (H7) | 3.2 | No | |
| Force arm and the bypass re-read (H17) | 3.4 | No | |
| Image errors: bad CRC and the three attempts, out of sequence, a header during an image, F4 outside a running mode | 6.4, 6.5 | Yes: `image_bad_crc`, `truncate_next` | |
| Keyfob and keypad battery events (H18) | 3.4 | No | |
| PGM and switch bits of A5 04 | 2.7 | No: always zero | |
| Temperature values | 1.3 | No: always "no reading" | |
| Type 00 or fd, the unknown-type scan (F4, F5), the early-ending 3F (F12) | 7.1 | Partly | Best covered by vectors and fuzzing, not scenarios |

## 7. Factual errors and corrections

### 7.1 D1: a short 3F block is at most 3 bytes short, not 5

D1 section 3.2 says "Short 3F block: up to 5 bytes short if the checksum passes". D2 F12 says 1 to
3. D2 is right.

Evidence: `py_visonic_protocol_base.py:710`. The branch needs `pdu_len + 1 < pm_incoming_pdu_len`
and `pm_incoming_pdu_len - pdu_len < pm_flexible_length`, with a flexible length of 5
(`py_types_receiving.py:62`). So the number of bytes still expected when the `0a` arrives is 2, 3 or
4, and the frame that is accepted is 1, 2 or 3 bytes short. The source comment at lines 716 to 717
says both things ("within 5 bytes" and "only up to 3 bytes short"), which is where the 5 comes from.

### 7.2 D1: the 3 tick enrol wait does not apply after a download, on this mock

D1 section 3.4 keeps "Enrol wait, no powerlink ACK yet: 3 ticks", and section 4.6 says the enrol
"is sent about every 3 s until the first `02 43`, then every 60 s".

In the traces the wait is 60 ticks from the first enrol on. MO-18 is a panel that never answers the
enrol at all: the enrols leave at 15.03 s and 75.03 s.

Why: the flag `received_powerlink_acknowledge` is set by any `02 43` from the panel while the mode is
Standard Plus (`py_visonic_message_handling.py:215-218`), and nothing clears it but a new context
or the loss of PowerLink (`py_visonic_sequencer.py:192, 1209`). The mode becomes Standard Plus in
CreateSensors. The next thing the master sends is the panel-state request of EPROMExitDownload. The
mock acknowledges a B0 request in the PowerLink form, so the flag is already set when the first
enrol is queued, and the test at `py_visonic_sequencer.py:1101` picks 60.

**This finding is conditional.** The source part is certain: any `02 43` in Standard Plus sets the
flag, whatever it answers. The panel part is not. That a real panel acknowledges a B0 request with
`02 43` is seen live, but only on a panel that was already enrolled (`mock-panel.md` L08). Whether
it uses that form between a download and the first enrol is a guess. If it uses the plain `02`
there, D1's sentence stands as written and the retry is every 3 ticks.

For the port, the consequence either way: the wait depends on a frame that is not an answer to the
enrol. Do not copy the flag. Decide the retry period as a number. If it is 60 ticks the download
code goes on the wire once a minute while the panel does not grant PowerLink. If it is 3, twenty
times as often.

### 7.3 D1: on a serial port a silent panel or a wrong baud never reaches the sequencer

D1 section 5.2 gives, for "Other baud rate" and for "Panel silent, wiring fault": "No valid packet
in 30 passes. Serial: re-probe, see 6.1". Section 4.1 has the same path as its first row.

On the serial transport, which D1 itself names as the one the firmware resembles, the sequencer is
not running in either case. The probe (`client_connection_test.py:128-139`) owns the port until a
status frame arrives. If none does in four tries the manager reports NO_CONNECTION_MADE and tries
again after the retry delay.

Evidence: MO-15 (silent panel) holds eight status requests in 135 s and no sequencer step at all.
MO-16 (wrong baud) finds the rate on the second try, 5 s in, and only then starts the sequencer. The
30 pass rule can only fire if the panel answers the probe and then goes silent before the first
valid frame of the real protocol, which is a much narrower case than D1's table suggests. It has no
oracle (section 6).

### 7.4 D2: an arm gives three panel events, not one

D2 section 3.7, scenario 2: "Arm away: status 02, then 05. Expect `arming`, then `armed_away`. One
ARMED_AWAY event, not two when A7 code 52 follows (H13)."

MO-04 has three ARMED_AWAY events for one arm, at 37.358 s, 37.367 s and 37.847 s. The same happens
at the disarm.

Why: H13's rule compares the whole event, and the event is name, action and partition
(`py_types.py:13-18`, time excluded). The status frame gives name 0. The A7 frame gives name 97
(user 1). They differ, so both are queued. The B0 24 reply that follows gives name 0 again, which
differs from the last one queued (97), so it is queued too
(`py_visonic_protocol_base.py:271-279`).

D2's own section 8.3 says "Without it HA sees two or three events per arm", which is what the trace
shows. The expectation in 3.7 is the one that is wrong. The count also depends on how the panel
announces a change (a status frame, an event frame and an ask-me in this mock), which is a guess.

### 7.5 D1 and D2 disagree about the event log

D1 2b marks the EVENTLOG command DROP (pending spike B) and 2c marks `send_get_event_log` DROP. D2
1.2 marks the `a0` handler PORT (small), with "Drop if spike B finds the event-log service unused".
One of the two must change. MO-34 is an oracle for both halves if it is kept. Ruled in section
11.2, E-05: not ported (ruling R-39).

### 7.6 Smaller points

- **D2 finding 4 and section 6.4.** "The library sends F4-07 and F4-10 back to back" is right about
  the queue and wrong as a picture of the wire. The despatcher's minimum gap puts the F4 10 150 ms
  after the F4 07 (MO-22: 31.493 s and 31.643 s). On the mock the panel's answer to the F4 07 arrives
  25 ms after it, so upstream's pair already satisfies "second acknowledgement after the panel
  answers the first". The defect the plan describes (both in the same instant) belongs to the bridge
  firmware, not to pyvisonic.
- **D1 section 1.1, note on INIT.** "It is sent on every later pass" holds only once a 3C has been
  decoded. With a refused or unanswered login it is never sent (MO-12, MO-17, MO-31, MO-32).
- **D1 section 6.4.** "Host switches at about t0 plus 0.6 s." Measured from the write of the
  set-baud frame it is 650 ms in MO-01: the 0.6 s sleep starts at the next 0.1 s poll after the frame
  has left the queue.
- **D1 section 4.11.** FLOOD_RECOVERY_COMPLETE restarts the client but does not reach the host's
  problem callback (`client_manage_connection.py:659-664` returns first). MO-20 has the restart and
  no problem event.

## 8. Rulings that gate G0 changed after D1 and D2 were written

`docs/phase0/G0-go-no-go.md` section 2 is binding and overrides the reports. Where it does, the
question for this cross-check is whether the ruling that now stands has an oracle.

| Topic | D1 or D2 said | G0 section 2 says | Oracle for what now stands |
|---|---|---|---|
| PowerLink lost | D1 4.7: CHANGE. Re-enrol in place first, restart only if that fails | Copy upstream: restart the whole start-up after 90 s, inside the login budget | Yes: MO-19. D1's in-place re-enrol would have had none |
| Siren, panic, mute | D1 2b and 2c: DROP for MUTE_SIREN, PM_SIREN, PM_SIREN_MODE and the five commands, "decision for G0" | "S7 grows: siren, panic and mute are gated", which reads as kept behind a gate | Yes, since 17 Dec 2026: MO-37 (mute), MO-38 (panic) and MO-39 (the siren trigger). The oracle is for what the master sends and for how it decodes what the mock answers. The mock's side of all three is a guess (`mock-panel.md` S05, S18, S19) |
| Time sync | D1 3.5: drop the clock writes, and also drop the 10 s clock-offset poll. D2 finding 2: keep the flag, drop the three sends | Keep the periodic polling, drop the three clock writes | Yes for the polling (MO-02). The writes are MO-29, tagged |
| Captures the panel starts | D2 finding 5: upstream ignores them | Reassemble and acknowledge every capture | No oracle for the ruling. MO-23 is the oracle for what upstream does. `parity.md` D6 |
| Image acknowledgement | D2 finding 4: both at once is what the library does | Two steps: the second after the panel answers the first, 1.5 s fallback | No oracle, as G0 says. The strict mock can fail a master that gets it wrong (`mock-panel.md` I05). See 7.6 for why upstream passes that rule anyway |
| Fire, panic, emergency as triggered | D2 finding 6: never triggered | Keep that, and expose the alarm type | Yes: MO-11 (fire, by event), MO-35 (panic, by B0 3B) |
| Start-up | D1 11.3: read the state before any login | The same, and S3 applies to the start-up download | No oracle for the new behaviour. MO-12 and MO-13 show the two upstream outcomes |
| Fallbacks | D1 4.2 and 4.6: neither fallback exists upstream | New designs, reviewed by hand | None, by definition. MO-17, MO-18, MO-33 and MO-24 are the upstream behaviour they replace |
| B0 tags | D1 1.7: order of a Python set | Sorted | `cmp_hex` in every trace |
| Loopback, proxy, reset event, extended status | DROP in both | Not ported | Not exercised. Agrees |

## 9. Confirmed by the traces

These statements of D1 and D2 were checked and hold.

- The block list of D1 1.4: 29 reads, in that order, 2,566 bytes.
- One start costs two logins (D1 finding 9).
- The start-up order of D1 1.1 to 1.7, and the baud change on start-up success (D1 6.2, 6.3).
- The poll rota of D1 1.7: four sets, 45 ticks apart, in the order 0, 3, 2, 1.
- Access denied on a login with a code the user gave: the same login for ever (D1 4.2, MO-17).
- PowerLink lost reports a problem and the client restarts from nothing after the retry delay (D1
  finding 3, MO-19).
- Flood recovery silences every write for 120 s (D1 4.11, MO-20).
- The CRC fault limit ends in a restart (D1 4.1, MO-25).
- The reply timer sends a status request after 5 s, and the panel-details wait starts again after 7 s
  (D1 4.2, MO-32). Download retry holds 10 passes (MO-31).
- A delay alarm at the end of the exit delay does not trigger, and leaves the intruder flag set (D2
  H3, H4, MO-10).
- An alarm event during entry delay never triggers afterwards without a further event (D2 H6, MO-08). The firmware differs on purpose: the status that leaves the entry delay for armed triggers (`parity.md` D21).
- Fire sets the alarm type only, and a timer of the bell time clears it (D2 H12, MO-11).
- A capture the panel starts is neither reassembled nor acknowledged (D2 finding 5, MO-23).
- A change to disarmed asks for the bypass status again (D2 hand-offs, 33 traces).
- B0 `13` for a perimeter zone while armed gives triggered (D2 H8, MO-35).

## 10. What this asks of the plan and of other packages

1. **Decide X5 before Phase 3**: does the firmware ask for the eight dead sub types or not. It
   changes every poll frame.
2. **Take 7.2 into the enrol design.** Upstream's retry period is 60 or 3 ticks depending on which
   form of acknowledgement the panel gives to an unrelated request. Which it is on a real panel is
   not known. Pick the number on purpose: it sets how often the download code goes on the wire.
3. **Settle the event log** (7.5).
4. **The largest holes in the oracle** are the watchdog, the 240 s silence and the panel's enrol
   request. Each is one scenario of two to four virtual minutes, and the mock already has the switches.
5. **Zone life cycle** (appear, vanish) has no oracle and is the decode risk D2 ranks third. The mock
   can do it through enrol and delete.
6. **Siren, panic and mute**, if G0 keeps them behind a gate, need scenarios and, for mute and the
   siren trigger, a model in the mock (section 8).

State of these six after the consolidation pass: 1 is ruled (R-38: keep asking). 2 is ruled
(R-40, timing row T-N20: 60 ticks). 3 is ruled (R-39: not ported, and asked as part
of Q19). 4, 5 and 6 were work for the package that next changed the mock panel and the oracle.
That package ran on 17 Dec 2026 and all three are done: section 12.

## 11. Errata to the Phase 0 reachability reports

`docs/phase0/D1-reachability-control.md` and `docs/phase0/D2-reachability-decode.md` are not
edited: Phase 0 is closed. This section is the list of what is wrong in them, and the rulings
that changed since. **Where this section and D1 or D2 differ, this section stands.** A port that
works from the D1 and D2 tables must read this first.

Ids E-01 to E-14 are local to this file. Elsewhere they are written "erratum E-02". E-13 and E-14
were added on 17 Dec 2026, when the scenarios of section 12 were recorded.

### 11.1 Confirmed errors

| Id | Where | The report says | The corrected fact | Evidence | Design documents that had inherited it |
|---|---|---|---|---|---|
| E-01 | D1 section 3.2, row "Short 3F block" | "up to 5 bytes short if the checksum passes" | At most 3 bytes short. The frame that is accepted is 1, 2 or 3 bytes short. D2 F12 has it right | Section 7.1. `py_visonic_protocol_base.py:710`, `py_types_receiving.py:62` | none |
| E-02 | D1 section 3.4, row "Enrol wait, no powerlink ACK yet: 3 ticks", and section 4.6 | the enrol is sent about every 3 s until the first `02 43`, then every 60 s | The 3 tick wait ends as soon as any `02 43` arrives in Standard Plus, whatever it answers. On this mock that is before the first enrol, so the wait is 60 ticks from the first enrol on. What a real panel does is not known | Section 7.2. `py_visonic_message_handling.py:215-218`, `py_visonic_sequencer.py:192, 1101, 1209`. MO-18: enrols at 15.03 s and 75.03 s | `boot-recovery.md` section 5 row R16, `timing-contract.md` section 6 row D1-3.4.20. Both corrected. The firmware uses one number: T-N20, ruling R-40 |
| E-03 | D1 section 5.2, rows "Other baud rate" and "Panel silent", and section 4.1, first row | "No valid packet in 30 passes. Serial: re-probe" | On a serial link the sequencer is not running in either case. The probe owns the port until a status frame arrives, and after four tries the manager reports no connection and tries again after the retry delay. The 30 pass rule can only fire when the panel answers the probe and then sends nothing valid | Section 7.3. `client_connection_test.py:128-139`. MO-15: eight status requests in 135 s and no sequencer step. MO-16: the rate is found on the second try | `boot-recovery.md` section 5 row R9, corrected. `timing-contract.md` section 6 row D1-3.6.5, note added |
| E-04 | D2 section 3.7, scenario 2 | "One ARMED_AWAY event, not two when A7 code 52 follows" | Three panel events for one arm, and three for one disarm, before any coalescing. D2 section 8.3 has it right ("two or three events per arm") | Section 7.4. MO-04: 37.358 s, 37.367 s, 37.847 s. `py_types.py:13-18`, `py_visonic_protocol_base.py:271-279` | none. `ha-surface.md` section 8.1 and `ha-platform-triage.md` port the coalescing that makes it one |
| E-05 | D1 section 2b and 2c against D2 section 1.2 | D1: the event log command is DROP. D2: the handler for its reply is PORT | They cannot both stand. Ruled: the command is DROP. The `a0` class is STUB: it stays in the receive table so that such a frame is framed and acknowledged, and it is not decoded | Section 7.5. No consumer of the event log (`ha-platform-triage.md`, loss L11). Ruling R-39, and question Q19 for the user | none |
| E-06 | D2 finding 4 and section 6.4 | "The library sends F4-07 and F4-10 back to back" | True of the queue, not of the wire. The minimum gap puts the F4 10 150 ms after the F4 07. On the mock the panel's answer to the F4 07 arrives 25 ms after it, so upstream's pair already has the second acknowledgement after the panel's answer. The defect of two acknowledgements in the same instant belongs to the bridge firmware | Section 7.6. MO-22: 31.493 s and 31.643 s | none. `timing-contract.md` X-2 already says "one minimum gap apart" |
| E-07 | D1 section 1.1, note on INIT | "It is sent on every later pass" | Only once a 3C has been decoded. With a refused or unanswered login it is never sent | Section 7.6. MO-12, MO-17, MO-31, MO-32 | none |
| E-08 | D1 section 6.4 | "Host switches at about t0 plus 0.6 s" | 650 ms from the write of the set-baud frame: the 0.6 s sleep starts at the next 0.1 s poll after the frame has left the queue | Section 7.6. MO-01 | `line-scheduler.md` section 7.3 and scenario LS-34, corrected. `timing-contract.md` section 6 row D1-3.6.8, note added. The window is `parity.md` T17 |
| E-09 | D1 section 4.11, step 4 | "shut down and report FLOOD_RECOVERY_COMPLETE. The client restarts at once", which reads as a report to the host | The client restarts. The host's problem callback is not reached: the manager returns first | Section 7.6. `client_manage_connection.py:659-664`. MO-20 has the restart and no problem event | none |
| E-13 | D1 section 4.8, rows "Normal expiry" (RESTORE in powerlink) and "Eleventh in 86400 ticks, mode POWERLINK", and its ruling "the escalation in powerlink costs a download". Section 6 of this file said the same until 17 Dec 2026 | the watchdog expires in PowerLink after 120 ticks without an acknowledgement, an AB or a B0 frame, and the eleventh expiry in a day repeats the whole start | In PowerLink the watchdog cannot expire. The PowerLink count is reset only by a panel keep-alive and by a B0 frame, and each of those resets the watchdog too. PowerLink is declared lost when that count passes 100, which is 20 ticks before the watchdog's 120. So "PowerLink lost" always comes first, and the escalation for PowerLink has no path. The watchdog does expire in Standard mode, where the escalation is switched off. Standard Plus has both, and its steady state is not reached for this panel | `py_visonic_message_handling.py:216, 712, 733, 854, 857`, `py_visonic_sequencer.py:1206-1213, 1435, 1453`, `py_const.py:77, 109`. MO-19: with AB and B0 muted the master reports PowerLink lost at 100 ticks. MO-40: one expiry in Standard mode | `boot-recovery.md` section 5 row R18 and scenario BR-23 ("eleven watchdog expiries in 24 h"), `timing-contract.md` section 6 rows D1-3.5.4 and D1-3.5.5 ("the eleventh expiry costs a download"). All corrected later on 17 Dec 2026: the watchdog is kept outside PowerLink only, its budget of ten in 24 h is dropped, BR-23 is retired and BR-27 takes its place |
| E-14 | D1 section 3.6 row "Silence" and section 4.1, as the rule that finds a panel that stops talking in steady state | "240 s since the last byte ... the panel has stopped sending data" | The rule is tested on every tick in every state, and in PowerLink it never gets to fire: a panel that goes silent sends no keep-alive, so PowerLink is declared lost 101 ticks after its last keep-alive or B0 frame. The manager then closes the port, waits the retry delay and probes. The 240 s rule fires only where no PowerLink count runs: in Standard mode, and while the master waits for its enrol to be granted. After it the manager also waits the retry delay before it probes | `py_visonic_sequencer.py:876-885, 1206-1213`, `client_manage_connection.py:580-585, 698-707`. MO-41: silent in Standard mode, the report 240 s after the last byte, the port reopened 90 s later | `boot-recovery.md` section 5 row R9 ("In steady state: no byte for 240 s"), `timing-contract.md` rows T-B01 and T-H03 and conflict X-6 (the `Panel link` sensor goes off after 240 s). All corrected later on 17 Dec 2026: in PowerLink the detector is the PowerLink-lost rule and the probe after it, about 211 s, and the 240 s rule is kept for the other modes |

### 11.2 Rulings that changed since the reports

| Id | Where | The report's ruling | The ruling now | Reason |
|---|---|---|---|---|
| E-10 | D1 section 2b: MUTE_SIREN, PM_SIREN, PM_SIREN_MODE. D1 section 2c: `send_command` MUTE, TRIGGER, and FIRE, EMERGENCY, PANIC | DROP, "decision for G0" | **PORT, gated**, for mute (MUTE_SIREN), the siren trigger (PM_SIREN) and panic (PM_SIREN_MODE in its panic mode). Each needs its own allow flag (gate G-N03) and enters the one command function with its origin (S7). Fire and emergency are the other two modes of PM_SIREN_MODE: the frame is ported with panic, and the surface does not offer them (`ha-surface.md` section 7.2). The 1.0 s post-send delay of PM_SIREN (D1 section 3.1, ruled DROP "commands dropped") is KEEP again | G0 section 2: "S7 grows: siren, panic and mute are gated". The census found mute and panic in use (`ha-surface.md` section 7.2). Whether the user wants them at all is ruling R-20 and question Q6. Each has a model in the mock and an oracle trace since 17 Dec 2026: MO-37, MO-38 and MO-39 (section 12) |
| | D1 section 4.7, PowerLink lost | CHANGE: enrol again in place first | Upstream's full restart after 90 s when the panel is disarmed and idle (G0). A warm restart when it is not (`boot-recovery.md` section 4, ruling R-28, provisional) | G0 section 2, then S3 |
| | D1 section 3.5, time sync | drop the clock writes and the 10 s clock-offset poll | As D1: both dropped. The 45 tick poll rota is kept (G0 section 2). See X8 below | G0 section 2 |
| E-11 | D1 section 2d, Standard mode: "No user code is held ... With the plan's code-less disarm that means arm and disarm are refused. That is the fail-closed result" | arm and disarm refused in Standard mode | **Sent.** The user code is a build secret from YAML, so a code is held in every mode, and arm, disarm, mute, panic and siren are sent in Standard mode with it. Bypass still waits for the download | The user's answer to ruling R-03, 17 Dec 2026. pyvisonic sends such a command with the code its caller gives, and MO-44 records an arm and a disarm that way. MO-45 records the same arm against a panel that refuses a master that is not enrolled |
| E-12 | D1 section 7.2 and D2 section 4.3, step 6: the user code is taken from the decoded user table at the configured slot, and Standard Plus is reached only if that slot is inside the table | the code that is used comes from the panel, by slot | **The code that is used comes from the build.** The slot option is retired. After a completed download the mode is Standard Plus without the slot test. The user table is still decoded, for one purpose: to check that the build's code is in it (`boot-recovery.md` section 3) | The same answer. The oracle runs with slot 1, which is inside the table, so no trace changes |

### 11.3 Exercised by the oracle and marked DROP: the ruling for each

A ruling here is PORT (the firmware does it and it is compared with the oracle), STUB (the
firmware accepts it and does nothing with it) or DROP (the firmware does not do it, and the
comparison skips it).

**The eight poll tags (X5, ruling R-38).** For all eight: the request is PORT, so the tag stays
in its poll set and every poll frame equals the oracle's `cmp_hex`. The reply is STUB: it is
framed, acknowledged and not decoded. One reason holds for all: these polls are what the panel
has been sent every 45 ticks for as long as pyvisonic has run against it, and a shorter poll is
a frame this panel has never been sent, for a saving of a few bytes. The second column is why
the reply is not decoded.

| Sub type | Poll set | Why the reply is STUB and not PORT | Cite in D2 section 1.3 |
|---|---|---|---|
| `37` PANEL_STATE_4 | 0 and 2 | upstream writes no state from it | B0C:655-665 |
| `38` PANEL_STATE_5 | 1 and 3 | upstream has no case for it | B0C:970-986 |
| `0A` TAMPER_ACTIVITY | 1 and 2 | upstream left the decode commented out ("50% sure") | B0C:745-759 |
| `0B` TAMPER_ALERT | 1 and 2 | the same | B0C:745-759 |
| `20` ASSIGNED_PARTITION | 2 | partitions are off on this panel. The zone form writes nothing | B0C:761-774 |
| `27` wired status | 3 | upstream has no case for it | B0C:970-986 |
| `28` wired status | 3 | the same | B0C:970-986 |
| `53` wired status | 3 | the same | B0C:970-986 |

**The other items of section 5.**

| Item | What | Ruling | Reason |
|---|---|---|---|
| X1 | Bridge probes (`e1`) at every start | DROP | The firmware is on the UART. There is no bridge to look for. Tagged `oracle_only` |
| X2 | Read of the download code at every start (`b0 01 42`, setting 000f) | DROP | The download code is a build secret and is never read from the panel (S6, gate G-K05). Tagged |
| X3 | Clock write: login, set-time, exit | DROP | Panel time sync is off (plan, G0 section 2). Tagged |
| X4 | Download code walk | DROP | The firmware never guesses a code (S9, gate G-N07). Tagged |
| X6 | Pause and resume | DROP as a mechanism. The state it shows is kept under another name | The firmware has no transport phases. A trace line `mode: PAUSED` compares with `Panel mode` `starting` and `Panel link` off (`ha-surface.md` section 2.1) |
| X7 | The 1 s settle on entering a Doing state | DROP | It only moves the first poll by one tick, which is inside the window of `parity.md` K1 |
| X8 | The 10 s clock-offset poll | DROP | With no clock write an offset never clears, so the fast poll would never end, and it hides poll set 2 (D1 section 3.5). MO-29 is a control and is not compared on poll timing |
| X9 | The 10 ms polling of the despatcher | DROP, replaced by a timer | The firmware is event driven. The window is `parity.md` T3 |
| X10 | Event log request (`a0`) | DROP for the request, STUB for the reply class | E-05, ruling R-39. In MO-34 the `a0` frames are oracle only, and are tagged so since 17 Dec 2026, with the host command and the entries handed to the host |
| X11 | Send-queue order by wall-clock stamp | DROP, replaced by a sequence number | D1's own change. Not visible in a trace |
| section 3 | `b0 01 42` as the start-up read | DROP. The same frame for a missing setting stays PORT, with no oracle | X2 |
| section 2 | mode PAUSED in every trace | see X6 | |

## 12. The traces added on 17 Dec 2026

Nine scenarios, appended to `tools/oracle/scenarios.py`, recorded like the first 36. Each closes a
row of this cross-check. The column "leans on a guess" names what the mock invents for it
(`mock-panel.md` section 3). The oracle is always for pyvisonic against this mock, never for a
real panel.

| Id | Scenario | What it is an oracle for | Rows it closes | Leans on a guess |
|---|---|---|---|---|
| MO-37 | mute_siren | The mute frame (`a1`, mode 0b, user code) and the panel-state request behind it. After a mute with no event the master goes on showing triggered until the disarm | section 3 and section 8, MUTE_SIREN | S18: what a panel does on mute |
| MO-38 | panic_command | The siren-mode frame (`b0 00 47`) in its panic mode. The alarm type becomes PANIC, the state stays disarmed, and the master's own bell-time timer clears the type | section 3 and section 8, PM_SIREN_MODE | S05, S18 |
| MO-39 | siren_trigger | The siren trigger (`b0 00 3e`) and its 1.0 s hold on the line, disarmed and armed. Disarmed: the intruder flag for one second, no triggered. Armed away: triggered | section 3 and section 8, PM_SIREN | S19: the event the panel reports |
| MO-40 | watchdog_in_standard | One watchdog expiry in Standard mode: the report to the host, the queue dropped, the full status request | section 6, watchdog. Erratum E-13 | F08: which classes the panel stops sending |
| MO-41 | silent_for_240s | The 240 s silence rule in Standard mode: the 5 s reply timer loop, the report, the port closed and reopened after the retry delay, the second start | section 2 and section 6, silence. Erratum E-14 | F01 |
| MO-42 | panel_asks_to_enrol | The panel's enrol request: acted on at the next tick in Standard Plus, acknowledged and not acted on in PowerLink | section 2, section 4 and section 6, `ab 0a 01` | P03: when a panel sends it |
| MO-43 | zone_appears_and_vanishes | A sensor created from the zone tables of a poll and removed by a later one, with an open and a close between | section 4 and section 6, D2 T17 | S20: the panel says nothing by itself |
| MO-44 | standard_mode_arm_and_disarm | An arm and a disarm in Standard mode with the code the caller gives. Plain acknowledgements, no keep-alive, state from status frames | section 11.2, E-11 | R07: the panel obeys a master that is not enrolled |
| MO-45 | standard_mode_command_refused | The same arm refused: access denied gives PIN_REJECTED and no change, an acknowledgement with no effect gives nothing at all | section 4 (`08` after an arm), section 6 (PIN_REJECTED) | R07, the other two values |

What recording them showed, beyond the two errata:

1. **A command in Standard mode with no code is not refused by pyvisonic.** It puts `00 00` where
   the code goes and sends the frame, and it is the panel that answers access denied
   (`py_visonic.py:206-216`, `py_visonic_devices.py:134-138`). The refusal that D1 section 2d
   describes is made by the Home Assistant integration above the library, which returns before
   it calls it (`coordinator_direct.py:387-401` in the reference tree). No committed trace holds
   this frame, because the firmware never sends it.
2. **After a siren trigger while disarmed the intruder flag lasts one second.** The audible-alarm
   event sets it. The panel-state reply that pyvisonic asks for 1.0 s later reads disarmed, which
   it takes as a disarm event, and that clears it (MO-39).
3. **After the watchdog expired the master's traffic changed shape** and the watchdog did not
   expire again. Before it, unanswered B0 requests went out every 10 s and no status request
   fell due. After it a status request went out every 20 s, and each answer reset the watchdog
   (MO-40). So muting `02` and `b0` gives one expiry, not one every 120 ticks.
4. **Still with no oracle** after these nine: the instant arm modes, fire and emergency by
   command, the bypass query, a refused bypass or set-baud, the failure exits of the download
   other than the stall, the eleventh watchdog expiry (which cannot be reached, E-13), "no valid
   packet in 30 passes" and "the same packet 10,000 times".

## Changed in consolidation

End of Phase 1, 17 Dec 2026. Sections 1 to 9 are as the oracle package wrote them, with four
pointers added (X5, 7.5, the siren row of section 8, and the state of the six points of
section 10).

| Where | Before | Now | Why |
|---|---|---|---|
| Section 11 | not there | the errata to D1 and D2, the changed rulings, and a ruling for every item that the oracle exercises and a report marked DROP | the Phase 0 reports cannot be edited, and Phase 3 ports from their tables |
| X5 | "This needs a decision before Phase 3" | ruled: the firmware keeps the eight tags | ruling R-38 |
| Section 7.5 | "One of the two must change" | ruled: not ported | ruling R-39 |
| Section 8, siren row | "If they are kept" | they are kept | G0 section 2, gate G-N03 |

### After the design answers, 17 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| Section 11.2, E-11 and E-12 | not there | two more rulings of the reports that changed: commands in Standard mode, and where the user code comes from | R-03 answered: the user code is a build secret in YAML |
| Section 11.1, E-05 and section 11.3, X10 | the event log is "not ported (ruling R-39)", asked as part of Q19 | the same, now settled by default | no answer was given to Q19 |
| Section 11.2, E-10 | whether to build mute, panic and siren "is ruling R-20 and question Q6" | settled by default: built, mute and panic on in the example YAML, siren off | no answer was given |

### Closing package of Phase 1, 17 Dec 2026

Sections 1 to 9 keep their counts out of 36 traces. Rows that the nine new traces overtake were
changed in place and say "since 17 Dec 2026".

| Where | Before | Now | Why |
|---|---|---|---|
| Top of the file | 36 traces | also MO-37 to MO-45, and how the older sections are to be read | INDEX.md section 14, items 4, 5 and 20 |
| Section 1, 2, 3, 4, 6 and 8 | "no oracle" for mute, panic, the siren trigger, the watchdog, the 240 s silence, the enrol request, the zone life cycle, a refused arm | each names its trace | the scenarios exist |
| Section 3 and 11.3, the event log request | "not tagged" | tagged `oracle_only` | INDEX.md section 14, item 6 |
| Section 6, watchdog and silence rows | "Mock can: yes, mute classes 02, AB and B0" and "silent after the start" | both live in Standard mode only | recording them showed the PowerLink-lost rule always comes first |
| Section 11.1 | E-01 to E-09 | also E-13 and E-14 | the same finding, as errata to D1 |
| Section 11.2, E-10 and E-11 | "no oracle scenario" and "no trace has a command in Standard mode" | the traces are named | the scenarios exist |
| Section 12 | not there | one row for each new trace, and what recording them showed | this package |

### After the closure packages: the documents pass of 17 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| Section 11.1, E-13 and E-14, last column | "Not corrected here" | the rows they name were corrected, and how | `boot-recovery.md` rows R9, R11, R18 and tests BR-08, BR-23, BR-27. `timing-contract.md` rows T-B01, T-H03, T-N04, section 6 and conflict X-6 |

### Changed after the Phase 1 review, 18 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| Section 6 | five PORT rows with no scenario among them: a damaged image, an image of real size, the resend regime, a reboot inside the download, a refused command | MO-46 to MO-50 exist (`trace-format.md` section 10). A refused arm before the start and during the download now has an oracle (MO-50: `FAIL_INVALID_STATE`, `FAIL_DOWNLOAD_IN_PROGRESS`), and so has a refused bypass in PowerLink | harness review M4, M6, M9 |
