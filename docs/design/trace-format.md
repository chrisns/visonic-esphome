# Trace format for the master oracle

Work package WP2. Writer: `tools/mock_panel/trace.py`, used by `tools/oracle/harness.py` and by the
mock panel's TCP server. Traces: `tests/scenarios/mo_NN_<name>.jsonl`.

This is the fixture format of `docs/design/README.md` with the keys a master trace needs. A trace is
one scripted session of pinned pyvisonic 4.1.6 against the strict mock panel on virtual time: every
byte each way, every decoded state change, every call across the host boundary.

## 1. Rules

- JSON Lines. One flat object a line. Values are strings, integers or booleans only. No nesting, no
  arrays, no floats, no nulls.
- At most 24 fields on a line. That is the limit of the C++ reader (`tests/native/vt_jsonl.h`). The
  widest line written today has 22. `tools/oracle/tests/test_traces.py` enforces both rules, and
  every committed trace has been parsed by the C++ reader.
- Bytes are lower-case hex with no spaces.
- Keys are written in a fixed order: `t_ms`, `t_us`, `ch`, `dir`, `k`, `hex`, then the rest in
  alphabetical order. A reader must not depend on the order.
- Lines are in time order. Lines at the same instant are in the order things happened.
- `tx` and `rx` are from the master's point of view, which is the firmware's.

## 2. Time

`t_us` is virtual microseconds since the start of the run. `t_ms` is `t_us // 1000`, kept because the
repo format names it. Compare on `t_us`.

- A `tx` frame is stamped when the master hands its first byte to the UART.
- An `rx` frame is stamped when its last byte arrives. The whole frame is delivered at that instant.
- Byte time is ten bit times, rounded to a microsecond: 1,042 us at 9600 baud, 260 us at 38400.

The wall clock in the run is `epoch` (in the header) plus `t_us`. The panel's clock in its B0 24
replies is the same clock unless the scenario says otherwise.

## 3. The header line

The first line. It has `schema`, not `t_ms`.

| Key | Type | Meaning |
|---|---|---|
| `schema` | int | 1 |
| `kind` | string | `scenario` for an oracle trace. `recording` for one written by the TCP server |
| `oracle_tag` | string | `esphome-port-oracle-1` |
| `id` | string | `MO-01` and up, in the order of `tools/oracle/scenarios.py` |
| `name` | string | The scenario name. The file is `mo_NN_<name>.jsonl` |
| `description` | string | One paragraph: what the trace shows and how far to trust it |
| `leans_on` | string | The mock behaviours the scenario depends on, each with its provenance tag: `D05(live) S02(guess)`. The ids are rows of `docs/design/mock-panel.md` section 3 |
| `leans_on_tags` | string | The same, counted: `live 7, parser 4, guess 7` |
| `master` | string | `pyvisonic 4.1.6` |
| `epoch` | string | The virtual wall clock at `t_us` 0, ISO 8601, UTC |
| `random_seed`, `hash_seed` | int | The pins |
| `tie_rule` | string | The order of timers due at the same nanosecond: `first armed first` |
| `panel_baud` | int | The panel's rate at the start |
| `master_baud` | int | The rate the master believes it saved last time |
| `download_code_given` | bool | Whether the master was given a download code |
| `expect_violations` | string | The strict rules this run is expected to break, with the most times each |

## 4. Body lines

Every body line has `t_ms`, `t_us` and `ch`. There are four channels.

### 4.1 `ch: "panel"`: the serial line

**A frame** has `dir` and `hex`.

| Key | Type | Meaning |
|---|---|---|
| `dir` | string | `tx`: the master wrote it. `rx`: the panel sent it |
| `hex` | string | `tx`: the bytes the master wrote. `rx`: the bytes the master's UART received |
| `n` | int | Frame number in the trace, both directions, from 1 |
| `baud` | int | The sender's rate for this frame |
| `note` | string | A label for people. Never compare it |
| `cmp_hex` | string | Only on a B0 data request whose tags are not in ascending order: the same frame with the tags sorted and the checksum redone. Compare this, not `hex` (section 6) |
| `oracle_only` | bool | Present and true on frames the firmware never sends, and on the panel's replies to them (section 6). The same key marks the host lines of a behaviour that is not ported (section 4.3) |
| `garbled` | bool | Present and true when the two ends were at different rates. On `tx` the panel got noise and did not answer. On `rx`, `hex` is the noise the master's UART read |
| `sent_hex` | string | Only with `garbled` on `rx`: what the panel sent |
| `heard` | bool | Present and false on an `rx` frame that arrived while the master's port was closed |

**A link event** has `k: "link"` and no `hex`.

| Key | Meaning |
|---|---|
| `ctl` | `open`: the master opened its port at `baud`. `baud`: the master changed its port to `baud`. `close`: the master closed its port |
| `baud` | The rate |
| `dir` | Always `tx`: these are the master's own acts |

The panel's own rate is not a link event. It shows in `baud` on its frames and in the mock's notes.

### 4.2 `ch: "state"`: what the master has decoded

Written only when something changed. The state is sampled after every frame and every 250 ms. Three
kinds, by `k`. Each line is a full copy of its kind, so a reader keeps the last line of each kind (and
of each zone) and has the whole state.

**`k: "master"`**: the panel as the master sees it.

| Key | Type | Meaning |
|---|---|---|
| `master` | string | `up` or `down`. When `down` only `mode` and `ha_state` are present and every zone is void |
| `mode` | string | pyvisonic's panel mode: `PAUSED`, `STARTING`, `DOWNLOAD`, `STANDARD`, `STANDARD_PLUS`, `POWERLINK`, `STOPPED`, or `NONE` when down |
| `ha_state` | string | The alarm state Home Assistant would show, by the integration's mapping (`docs/phase0/D2-reachability-decode.md` section 3.6): `disarmed`, `arming`, `pending`, `armed_home`, `armed_away`, `triggered`, `unknown`, or `unavailable` when down |
| `started` | bool | The start-up success event has been sent |
| `connected` | bool | A running mode and a known status |
| `baud` | int | The rate the master is working at |
| `p0_state` | string | Raw partition state: `DISARMED`, `ARMING_HOME`, `ARMING_AWAY`, `ENTRY_DELAY`, `ARMED_HOME`, `ARMED_AWAY`, `DOWNLOADING`, `INSTALLER`, `UNKNOWN` and the instant forms |
| `p0_ready`, `p0_memory`, `p0_bypass` | bool | Status flag bits 0, 1 and 3 |
| `p0_siren` | bool | The derived flag that `triggered` comes from |
| `p0_siren_zone` | int | The zone that triggered, or 0 |
| `p0_alarm` | string | Alarm type: `NONE`, `FIRE`, `PANIC`, `EMERGENCY` and so on |
| `p0_intruder` | bool | The intruder flag, which can be set without `p0_siren` |
| `p0_trouble` | string | Trouble text by pyvisonic's precedence |
| `p0_tamper`, `p0_battery` | bool | Panel tamper and battery trouble |
| `zones` | int | How many zone objects exist |

**`k: "zone"`**: one zone. `zone` is the number from 1.

| Key | Type | Meaning |
|---|---|---|
| `open` | string or bool | `none` until first reported, then true or false |
| `bypass`, `tamper`, `lowbatt`, `enrolled` | bool | |
| `trig` | int | Trigger counter |
| `type` | string | Zone type name, such as `delay_1` |
| `model` | string | Device model name |
| `img_len`, `img_audio` | int, bool | Only after an image: length of the last file held and whether it is the audio clip |
| `gone` | bool | Present and true when the zone object was deleted |

**`k: "internal"`**: pyvisonic's own bookkeeping. Informational. `seq` (sequencer state),
`download` (download flag), `pages` (memory pages held), `logins` (download login count), `model`,
`ident`. The port may be built differently, so do not require these to match.

### 4.3 `ch: "host"`: across the host boundary

**`dir: "rx"`, `k: "command"`**: the host asks the master to do something. This is an input.

| Key | Meaning |
|---|---|
| `cmd` | `arm_away`, `arm_home`, `arm_away_instant`, `arm_home_instant`, `disarm`, `mute`, `panic`, `trigger` (the siren), `fire`, `emergency`, `bypass`, `image`, `event_log`, `restart` |
| `args` | Text. `bypass`: zone, then `True` or `False`. `image`: zone, then seconds. A command of the arm family: empty, or `code=NNNN` when the caller supplied the user code (see below) |
| `result` | What pyvisonic returned at once, such as `SUCCESS`. This part is an output |
| `oracle_only` | Present and true on a command the firmware does not have. Today that is `event_log` (ruling R-39) |

Starting and stopping the master are script lines (4.4), because they are acts on the master, not
calls into it.

Mute, panic and the siren trigger are in MO-37, MO-38 and MO-39. `fire` and `emergency` are the
other two modes of the frame that carries panic: the harness can send them and no trace does.

**`code=NNNN`.** In PowerLink pyvisonic takes the user code from the panel's memory, and the
command line has no argument. In Standard mode it holds no code, so the caller must give one, and
the trace says which. Called with no code there, it does not refuse: it puts `00 00` in the frame
and the panel answers access denied (`py_visonic.py:206-216`, `py_visonic_devices.py:134-138`).
The firmware has its user code from the build in every mode, so a replay calls the command and
ignores the argument. MO-44 and MO-45 are the traces with a caller's code.

**`dir: "tx"`, `k: "event"`**: the master tells its host something. This is an output.

| `ev` | Other keys | Meaning |
|---|---|---|
| `panel_change` | `cond`, and the callback's data as `d_<name>` | pyvisonic's panel callback. `cond` is `PANEL_UPDATE` (with `d_event`, `d_name`, `d_time`), `STARTUP_SUCCESS`, `DOWNLOAD_SUCCESS`, `DOWNLOAD_TIMEOUT`, `IMAGE_UPDATE`, `WATCHDOG_TIMEOUT_RETRYING` (MO-40), `PIN_REJECTED` (MO-45) and others. `PUSH_CHANGE` is left out: it only says "something changed", and the state lines carry the change |
| `sensor` | `create`, `zone` | A zone object was made or removed |
| `sensor_change` | `zone`, `cond` | `STATE`, `BYPASS`, `ARMED`, `TRIGGER`, `CAMERA`, `ENROLLED` and others |
| `device`, `switch` | `create`, `uid` or `id` | Other devices |
| `problem` | `termination` | pyvisonic reported a link problem |
| `connection` | `status`, `attempt` | A step of the connection manager |
| `baud_saved` | `baud` | The working rate to store for the next start |
| `event_log` | `total`, `current`, `when`, `zone`, `event`, `oracle_only` | One event log entry. Always tagged `oracle_only`: the event log is not ported (ruling R-39) |

### 4.4 `ch: "note"`: for people and for the script

Never compared. `k` says what it is.

| `k` | Keys | Meaning |
|---|---|---|
| `script` | `text` | A step of the scenario: `host: start the master`, `host: stop the master`, `panel: zone_event 2 True`, `panel switch: ...`, `reached: ...` |
| `mock` | `arm`, `alarm`, `status`, `baud`, `session`, `installer`, `enrolled`, `ready`, `open`, `bypass`, `capture`, `violations` | The panel's own truth, written when it changes. `open` and `bypass` are 8 byte bitmaps in hex, zone 1 in bit 0 of the first byte |
| `seq` | `frm`, `to`, `counter` | A step of pyvisonic's sequencer, from its own log |
| `marker` | `text` | A timer or branch inside pyvisonic that the wire does not show |
| `log` | `lvl`, `src`, `text` | A pyvisonic warning or error |
| `end` | totals | The last line: frame count, states reached, problems, the rules broken, what the panel dropped, `fatal`, `missed` |

## 5. Replaying a trace against the C++ master

A native test builds the core with a serial stub and a virtual clock, then walks the trace.

### 5.1 Inputs: feed these to the master

| Line | Do |
|---|---|
| `note`, `k: "script"`, text starts `host: start the master, saved baud N` | Construct the master with N as its stored baud and start it |
| `note`, `k: "script"`, text `host: stop the master` | Stop and destroy it. The panel side of the trace carries on |
| `host`, `dir: "rx"`, `k: "command"` | Call the matching command at `t_us`, unless `oracle_only` is true. Ignore `code=` in `args` (section 4.3) |
| `panel`, `dir: "rx"`, with `hex` | At `t_us` push the bytes into the serial stub, unless `heard` is false or `oracle_only` is true |

The header's `master_baud` and `download_code_given` are start-up inputs. The download code is 5678
and the user codes are 1234 and 2468 in every trace. They are the frozen fixture values of the
repo (`INDEX.md` section 12), so a trace and a vector can be used in one test. A replay must give
the master those codes: the firmware's user code is a build secret since 17 Dec 2026
(`panel.user_code`), and in a replay it is 1234, the mock's first user. Two traces carry another
download code on purpose: MO-17 gives the master the wrong code 1111, and every login of MO-28
is a code pyvisonic guessed. `tools/oracle/tests/test_traces.py` checks the rest.

An `rx` frame with `garbled` is still an input: push its `hex`, which is the noise. But see 5.4.

### 5.2 Expected outputs: check these

| Line | Check | Parity level (`docs/design/parity.md`) |
|---|---|---|
| `panel`, `dir: "tx"`, with `hex`, not `oracle_only` | The master wrote these bytes. Use `cmp_hex` when present | 1 for bytes and order, 3 for time |
| `panel`, `k: "link"` | The master opened, re-rated or closed its port | 1, with the frames |
| `state`, `k: "master"` and `k: "zone"` | The decoded state after the step | 2 |
| `host`, `dir: "tx"`, `k: "event"` | The master raised this event | 2 |
| `result` on a command line | What the call returned | 2 |

### 5.3 Oracle only: skip these

A line with `oracle_only: true` belongs to a behaviour the firmware does not have. The rule is
the same on the `panel` channel and on the `host` channel.

- On `tx`: do not expect it. That is a frame the master wrote, or an event it raised.
- On `rx`: do not feed it. The firmware never sent the request, so the panel would not have sent
  the reply. On the `host` channel it is a command the firmware does not have.

Removing them changes what follows by a little, because pyvisonic spent time on them. The clearest
case is the start: pyvisonic sends two bridge probes and a settings read in the first second, then
resets. The firmware goes straight to the reset sequence. So the times of the first real frames
(exit, stop, login) are compared loosely. `parity.md` gives the windows.

`state`, `k: "internal"` lines and every `note` line are never compared.

### 5.4 What a replay can and cannot do

A trace is a recording, not a panel. The `rx` lines are what the mock sent in answer to what
pyvisonic sent, when pyvisonic sent it. If the firmware sends a frame early, late, or not at all,
the recorded replies no longer fit.

- **Replay** (this section) is right for decode parity and for stretches where the master only
  reacts: feed `rx`, check state and events.
- **A live run** is right for dialogue parity: run the same scenario script against the same mock
  (in process through a binding, or over the TCP server) and compare the two traces by the levels of
  `parity.md`. The mock then answers what the firmware actually sent.

Both are needed. A replay cannot show that the firmware keeps a rule of the mock, because nothing in
a replay can refuse a frame.

Both runners exist since 17 Dec 2026. Neither has a master to run yet, because no protocol
code is written.

- **The trace walker** (`tests/native/vt_trace.h`, part of `make test`). It feeds the `rx`
  frames, the script lines and the host commands of a trace to a component at their virtual
  times, and compares by the levels of `parity.md`: level 1, the frames sent, their order and
  the rate of the UART, with `cmp_hex` where a line has it. Level 2, the decoded state and the
  result of a host command. Level 3, when each frame leaves, inside a window. Lines tagged
  `oracle_only` are neither fed nor expected. Since the Phase 1 review the state is compared at
  every change and on a 250 ms cadence with mandatory keys, events are compared in order, an
  acknowledgement is tied to its frame, a command can be played with its gate off, and there is
  an observer mode. What it may be loosened by is data (`parity.md` section 10). It stops at the
  first divergence and reports its kind, the place of the frame, both times and both byte
  strings. Its proof is `tests/native/test_trace.cpp`: a stand-in that acts out each trace as a
  correct master would passes on all 50 committed traces, in both modes, and twenty-one wrong
  stand-ins fail with the right diagnosis. So a pass today proves the walker, not a master.
- **The live host runner** (`tests/e2e/runner.py`, `make e2e`, `tests/e2e/README.md`). It
  starts the mock panel, the mock cloud, a TLS shim and the ESPHome host program on loopback,
  plays a scenario, collects the transcripts and stops everything. A panel step is one command
  of the mock panel's control port, and `--steps-from-trace FILE` writes the panel steps of an
  oracle trace in that form. A test checks that every panel step of every committed trace has
  a control command. The mock panel records the run in the format of section 7. Every run is
  judged on what the two mocks recorded (`tests/e2e/README.md`). What it does not do yet: it
  does not compare a run with an oracle trace by the levels of `parity.md`. Its scenarios today
  are the stall gate, the boot of the skeleton and three pending negative cases.

Left for Phase 3: the glue from the walker to the real master, and the comparison of a live
run with its oracle trace.

A trace recorded under `garbled` conditions holds noise that depends on the exact instant of a baud
change. Replay it for robustness (the master must survive the noise), not for byte parity.

## 6. The three kinds of deliberate difference a reader meets

1. **`cmp_hex`.** pyvisonic lists the sub types in a B0 data request in the iteration order of a
   Python set. The firmware sorts them. `cmp_hex` is the sorted form with the checksum redone. The
   mock answers in ascending order whatever the request order, so everything after the request is
   the same for both masters.
2. **`oracle_only`.** Tagged today: the two bridge probes (`e1`), the read of the download code
   (`b0 01 42`, setting 000f) with the panel's acknowledgement and reply and the master's
   acknowledgement of that reply, a login with a code the master guessed, the three frames of a
   clock write (login, `46`, exit) with what the panel answers, and the event log of MO-34: the
   host command, the `a0` request, the panel's acknowledgement and its four `a0` frames, the
   master's acknowledgements of those, and the three entries handed to the host (14 lines).
3. **Notes.** Everything on `ch: "note"`.

## 7. Traces written by the TCP server

`python3 -B -m mock_panel serve --record FILE` writes `kind: "recording"`. Time is real time since
the server started. `tx` lines are raw DATA records as they arrived (`raw: true`), not reassembled
frames. `rx` lines are whole frames as in section 4.1. There are no `state` or `host` lines: the
server cannot see inside the master.

## 8. Tools

```
tools/oracle/run.sh list
tools/oracle/run.sh run NAME [--out FILE] [--log FILE]   one scenario; --log keeps pyvisonic's debug log
tools/oracle/run.sh check [NAME ...]                     run twice in fresh processes and compare bytes
tools/oracle/run.sh record [NAME ...]                    check, then write tests/scenarios/mo_NN_NAME.jsonl
tools/oracle/run.sh show FILE [--frames]                 a trace as text
tools/oracle/run.sh inventory                            states and frame classes the traces exercised
tools/oracle/run.sh stats                                acknowledgement lateness and gaps
tools/oracle/run.sh sensitivity [NAME ...]               start offsets and the reversed tie rule
tools/oracle/run.sh attribute [NAME ...]                 which strict rule of the mock changes the master's frames
tools/oracle/run.sh selftest                             determinism, hash seeds, a second Python, a negative control
```

## 9. The traces as recorded on 17 Dec 2026

45 traces, MO-01 to MO-45. `tools/oracle/run.sh record` runs each scenario twice in fresh
processes, requires the two outputs to be the same bytes, and only then writes the file.

**MO-01 to MO-36 were recorded again** when the mock panel's download code became 5678. Compared
line by line with the traces before:

- 34 of the 36 files changed. MO-15 (a silent panel) and MO-28 (the code walk) did not: neither
  holds the panel's download code.
- No line was added or removed, and no key but `hex` changed its value.
- The frames whose `hex` changed are the frames that carry the code, 219 in all: the login `24`
  (100 frames), the enrol `ab 0a` (40), the two bypass frames `b0 00 19` and `b0 04 19` (1 each),
  the memory block at address 522 that holds both download-code slots (38) and the panel's answer
  to the start-up read of setting 000f (39).
- In each of them the bytes that differ are the code bytes and the checksum byte before the `0a`,
  and no others. No time changed.

**MO-34** was then recorded once more with the event log tagged `oracle_only` (section 6). Its
description changed, and 14 lines gained the key. Nothing else in it differs.

**MO-37 to MO-45 are new**: mute, panic and the siren trigger, the watchdog, the 240 s silence,
the panel's own enrol request, a zone that appears and vanishes, and an arm and a disarm in
Standard mode against a panel that obeys and one that refuses. `reachability-crosscheck.md`
section 12 says what each is an oracle for. Their figures, in the columns of `parity.md`
section 1:

| Id | Scenario | PowerLink | Starts | Last mode | Frames | Virtual s | Strict rules broken |
|---|---|---|---|---|---|---|---|
| MO-37 | mute_siren | yes, 17.0 s | 1 | POWERLINK | 273 | 71 | ack_missing, min_gap |
| MO-38 | panic_command | yes, 17.0 s | 1 | POWERLINK | 239 | 95 | ack_missing, min_gap |
| MO-39 | siren_trigger | yes, 17.0 s | 1 | POWERLINK | 293 | 76 | ack_missing, min_gap |
| MO-40 | watchdog_in_standard | no | 1 | STANDARD | 199 | 291 | ack_missing, min_gap |
| MO-41 | silent_for_240s | yes, 419.1 s, on the second start | 2 | POWERLINK | 408 | 441 | ack_missing, min_gap |
| MO-42 | panel_asks_to_enrol | yes, 38.0 s | 1 | POWERLINK | 226 | 103 | ack_missing, min_gap |
| MO-43 | zone_appears_and_vanishes | yes, 17.0 s | 1 | POWERLINK | 383 | 399 | ack_missing, min_gap |
| MO-44 | standard_mode_arm_and_disarm | no | 1 | STANDARD | 213 | 109 | ack_missing, min_gap |
| MO-45 | standard_mode_command_refused | no | 1 | STANDARD | 182 | 102 | ack_missing, min_gap |

The two rules broken are the two that every start breaks (`parity.md` F1 and F2). No new
scenario breaks another. The windows, knife-edges and sensitivity runs of `parity.md` were made
on the first 36 traces and have not been made on these nine.

## Changed in consolidation

End of Phase 1, 17 Dec 2026. No key and no rule of the format was changed. `README.md` in this
folder was brought up to this file: it now has the channel `host`, the optional keys `t_us` and
`k`, the kinds `scenario` and `recording`, and the limit of 24 keys on a line.

| Where | Before | Now | Why |
|---|---|---|---|
| Section 5.1 | the codes in the traces | also that the frozen download code is 5678 and the traces still carry 8642 | the vectors use 5678, and that value was frozen by decision |
| Section 5.4 | "Both are needed" | also that neither runner exists yet | the oracle package's report |
| Section 4.3 | the list of commands | also that mute, panic and siren are in no trace | they are PORT, gated, with no oracle |
| Section 5.1, on 17 Dec 2026 | "A replay must give the master those codes" | also that the firmware's user code is a build secret and is 1234 in a replay | the design answer to ruling R-03 |

### Closing package of Phase 1, 17 Dec 2026

No key and no rule of the format was removed. Two things were added: `oracle_only` on `host`
lines, and `code=NNNN` in the `args` of a command.

| Where | Before | Now | Why |
|---|---|---|---|
| Section 4.1 and 5.3, `oracle_only` | on `panel` lines only | also on the `host` lines of a behaviour that is not ported | ruling R-39: the event log of MO-34 |
| Section 4.3, commands | nine commands, and "no trace holds a mute, a panic or a siren command" | `mute`, `panic`, `trigger`, `fire` and `emergency` added, with the traces that hold them | INDEX.md section 14, item 4 |
| Section 4.3, `args` | zone and seconds | also `code=NNNN`, the user code the caller supplied | INDEX.md section 14, item 20: commands in Standard mode |
| Section 5.1 | "the traces carry 8642 until the mock panel is changed" | the traces carry 5678, the frozen value | INDEX.md section 14, item 1 |
| Section 6, item 2 | four kinds of tagged frame | also the event log of MO-34 | INDEX.md section 14, item 6 |
| Section 9 | not there | what the re-recording changed | so that the change can be checked against a claim |

### After the firmware closure package, 17 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| Section 5.4, last paragraph but one | "Neither runner exists yet ... nothing walks one" | both exist: the trace walker of the native tests and the live host runner. Neither has a master to run, and the live runner does not compare by parity levels yet | `tests/native/vt_trace.h`, `tests/native/test_trace.cpp`, `tests/e2e/runner.py`. INDEX.md section 14, item 12 |

## 10. Keys added after the Phase 1 review

All are written by `tools/oracle/harness.py` and read by the walker. A trace without them is
refused with "record the trace again".

| Where | Key | Meaning |
|---|---|---|
| Header | `state_sample_us`, `state_offset_us` | the cadence the walker samples the state on. It must equal the limits of `parity/rules.jsonl` |
| `panel`, `tx` | `w` | the timing rule of `parity/rules.jsonl` this frame is judged by |
| `panel`, `tx` | `ack_of` | an acknowledgement: the `n` of the frame it answers |
| `panel`, `tx` | `origin` | who caused the frame: `ha`, `cloud`, `internal` |
| `panel`, `rx` | `wants_ack` | the frame wants an acknowledgement. Since ruling R-33 a frame the panel damaged with its length whole wants one too |
| `panel`, `rx` | `may_ack` | the panel damaged the frame and it lost bytes: an acknowledgement of it is allowed and not owed (R-33) |
| `panel`, `rx` | `unacked` | the oracle never answered it. `handover`: the firmware must, within `ack_owed_us` (ruling R-35). `never`: it may |
| `panel`, `rx` | `damaged` | the mock damaged this frame on purpose. It is not counted as wanting an acknowledgement |
| `panel`, both | `nc` | not copied: the oracle broke the named rule of the mock here. Not fed, not expected, and FORBIDDEN if a subject sends it |
| `state` | `by` | what the change came with: `rx`, `tx`, `cmd`, `script`, `timer`. It picks the tolerance |
| `state`, `k: zone` | `img_sha` | the first 16 hex digits of the SHA-256 of the image held |
| `host`, `k: command` | `origin`, `result` | who asked, and what the call answered at once |
| `note`, `k: region` | `ctl`, `id`, `forbid`, `require`, `expect`, `most`, `then`, `frames`, `not_copied` | a stretch with no oracle (`parity.md` section 10). `most`, `TT=N`: no more than N frames of type TT there |

### Changed after the Phase 1 review, 18 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| Traces | 45, MO-01 to MO-45 | 50: MO-46 a damaged image, MO-47 an image of real size, MO-48 each image sent three times, MO-49 a reboot inside the download, MO-50 commands pyvisonic refuses | harness review M4, M6, M9 |
| Section 10 | not there | the keys above | B1, B2, M3, M8 |
| Section 5.4 | the walker compared state only at the oracle's own lines, and events not at all; 45 traces | state on a cadence and at each change, events, command results, acknowledgement causality, gates, observer mode; 50 traces (`parity.md` section 10) | B1, B2, M3, M6, M8 |
| Section 5.4, the live runner | judged the mocks in the stall gate only | judges both mocks in every run | M1 |
