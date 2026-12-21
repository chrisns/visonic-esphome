# End-to-end runs on the host

One scenario, end to end, on this machine: the ESPHome host program against the mock panel
and the mock cloud. Loopback only. Nothing here builds, flashes or contacts a device.

```
host program  --TCP, record framing-->  mock panel (tools/mock_panel)
     |
     +--plain TCP-->  tls_shim.py  --TLS-->  mock cloud HTTPS (tools/mock_cloud)
```

| File | What |
|---|---|
| `runner.py` | starts both mocks, the shim and the host program, plays a scenario, collects the transcripts, stops everything, says pass or fail |
| `guardian.py` | ends every process of a run when the runner goes away, however it goes |
| `tls_shim.py` | carries the host program's plain TCP to the mock cloud's HTTPS port inside TLS |
| `scenarios/*.json` | the scenarios |
| `test_runner.py` | the runner's own tests |
| `rule_breaker.py` | a stand-in for the host program that breaks a rule of the mock panel on purpose: the control that a run fails on what the mock recorded |

## Run it

Build the host program once (`make host-build`), then:

```sh
make e2e          # the runner's own tests, then the stall gate
make stall-gate   # the two planted stalls, the six gate scenarios, then one line about all of them
make e2e-tests    # the runner's own tests

python3 -B tests/e2e/runner.py --list
python3 -B tests/e2e/runner.py tests/e2e/scenarios/gate_tls_slow_5.json
python3 -B tests/e2e/runner.py tests/e2e/scenarios/boot.json --out /some/dir
```

Exit status: 0 pass, 1 fail, 2 the run could not be set up. Without `--out` the transcripts
go to a new temporary directory, and the last line says where. `make` puts them in
`tests/e2e/build/<scenario>/`, which git ignores.

## What a run leaves

| File | From | What |
|---|---|---|
| `verdict.json` | the runner | passed or not, every reason it did not, the host program's result line, the attempts set aside before this one |
| `firmware.log` | the host program | its log, without colour codes |
| `panel.jsonl` | the mock panel | a recording of both directions of the serial line (`trace-format.md` section 7) |
| `panel-verdict.json` | the mock panel | its state, its counters and the rules that were broken, read at the end |
| `cloud.jsonl` | the mock cloud | its transcript (`mock-cloud.md` section 11) |
| `cloud-verdict.jsonl` | the mock cloud | its verdict. The last line is the summary |
| `shim.log` | the shim | each connection: when the handshake ended, the bytes each way |
| `guardian.log` | the guardian | what it found when the runner's pipe closed |
| `panel.err`, `cloud.err` | the mocks | what they wrote to standard error |

## Read a failure

The runner prints one line for each reason, then the host program's own result line.

1. Start with `verdict.json`: `problems` holds every reason.
2. "the host program's own verdict is FAIL": read the `RESULT:` line. Each number is named
   in `components/README.md`. `why=` says what ended the run early.
3. "bytes lost or gained": compare `bytes`, `adapter_rx` and `tapped` in the result line
   with the count of the mock panel. `tapped` is counted at the adapter, `bytes` in the
   core. If only `bytes` is off, the loss is between the two.
4. "the mock panel recorded broken rules": `panel-verdict.json` names the rules, and
   `mock-panel.md` section 3 says what each means. `image_ack_order` or `min_gap` means an
   acknowledgement left at the wrong moment.
5. "the mock cloud has findings": the `finding` lines of `cloud-verdict.jsonl` name the
   behaviour key. `mock-cloud.md` section 4 has the table.
6. "did not log ... within N s": the host program never got there. `firmware.log` shows
   how far it came. `panel.err` and `cloud.err` show a mock that did not start.
7. "processes were left behind": a fault in the runner. `guardian.log` says what was still
   running.

## Add a scenario

A scenario is one JSON file in `scenarios/`.

```json
{
  "kind": "boot",
  "about": "One sentence: what the run shows.",
  "panel": {"set": {"baud": 38400}},
  "cloud": {"profile": "strict", "args": ["--expect", "download=refuse"]},
  "firmware": {"env": {"VCORE_SELFTEST": "panel"}},
  "steps": [
    {"after_log": "panel link up", "panel": "zone 2 open"},
    {"at_s": 3.5, "panel": "zone 2 close"},
    {"at_s": 5.0, "cloud_signal": "USR1"}
  ],
  "wait_for": "a regular expression the host program's log must reach",
  "timeout_s": 30
}
```

| Key | Meaning |
|---|---|
| `kind` | `boot`: start everything, play the steps, wait for `wait_for`. `stall_gate`: the gate, below. `pending`: a negative case that cannot run yet. It fails with exit 2 and its `waits_for`, and `test_runner.py` counts it |
| `panel.profile` | `firmware` (the default) or `oracle` (`mock-panel.md` section 3c) |
| `panel.allow_violations`, `panel.allow`, `panel.why` | rules of the mock panel this run may break, `dropped` or `unsatisfied` it may leave, each with its reason in `why`. Anything else the mock recorded fails the run |
| `cloud.expect_ok` | default true: the mock cloud's verdict must be ok, without a finding, and the mock must exit 0. The default profile is `no_cloud`: no connection at all |
| `panel.set` | switches of the mock panel (`mock-panel.md` section 3), given as `--set` |
| `cloud.profile`, `cloud.args` | the mock cloud's profile (`mock-cloud.md` section 8) and more of its options |
| `firmware.env` | environment of the host program. The ports of the mocks are added by the runner |
| `steps` | acts on the mocks, in order. `after_log` waits for a log line first, `at_s` for a time since the start. `panel` is one command of the mock panel's control port (`mock-panel.md` section 5.3). `cloud_signal` is `USR1` (queue the steps of `--on-usr1`) or `USR2` (hang up) |
| `bind` | only an address in 127.0.0.0/8. Anything else is refused before a process starts |
| `loop_gate` | the stall gate on any build (test review F6, `make fixt-gate`): with `VCORE_LOOP_REPORT_MS` in `firmware.env` the hub logs its loop in windows; every window after `after_log` must have its largest gap between passes under `max_tick_gap_ms`, no pass over the 20 ms budget and the loop thread real-time, and there must be at least `min_reports` windows. `VCORE_LOOP_STALL_MS` and `VCORE_LOOP_STALL_AFTER_MS` plant one stall: the negative control. `end_when_caught: true` (the negative control only, with no pins) ends the run as soon as the gate holds its `min_reports` windows and a window logged after the firmware's 'stall planted' line breaks the limit, instead of waiting for `wait_for`: the run has failed by then whatever follows |

The panel steps of an oracle trace can be had ready made:

```sh
python3 -B tests/e2e/runner.py --steps-from-trace tests/scenarios/mo_03_zone_open_close.jsonl
```

A test checks that every panel step of every committed trace has a control command.

## The stall gate

The gate of Phase 1 against the two mocks (`docs/design/INDEX.md` section 14, item 13).
While the mock panel streams a camera capture at 38400 baud, an HTTPS job is outstanding
against a mock cloud that starts its TLS handshake late (`tls_slow_5`, `tls_slow_15`) or
holds its reply back (`https_stall_5`, `https_stall_15`).

| Scenario | Stall | Capture | Must |
|---|---|---|---|
| `gate_tls_slow_5`, `gate_https_stall_5` | 5 s | 2 pictures and the audio clip, 25,584 bytes | pass |
| `gate_tls_slow_15`, `gate_https_stall_15` | 15 s | 6 pictures and the audio clip, 76,028 bytes | pass |
| `gate_job_limit` | the reply 15 s late, the job may take 8 s | as above | pass, with the job ended as a timeout at 8 s and the worker free then |
| `gate_inline_control` | 15 s, the job on the loop thread | 2 pictures | FAIL in the host program: the negative control. 15 s since Phase 7, so that a mock panel slowed down by a loaded machine still sees the first file's acknowledgement come late |
| `gate_stall_80_spin`, `gate_stall_80_sleep` | as `gate_tls_slow_5`, plus one 80 ms stall planted on the loop thread half way through the stream, after the pass was timed (spinning, then blocking) | 2 pictures | FAIL at the first attempt, with the gap check among the reasons (`make stall-gate-planted`, run by `make stall-gate`) |

A run passes when all of this holds:

- the host program counted every byte the mock panel sent, at the adapter and in the core:
  none lost, none twice;
- the largest gap between two loop passes was under 50 ms;
- the mock panel acknowledged nothing as broken: every file of the capture was
  acknowledged in the order it demands, none was sent again, no rule was broken;
- the job was outstanding for the whole stall and ended as the scenario says;
- the mock cloud applied its fault, saw one poll and found nothing wrong with it.

The 50 ms limit is a real-time limit on a machine that does other things. Before Phase 7 the
loop thread was an ordinary time-shared thread, and macOS let its 16 ms sleep wake 30 ms or
more late: timer coalescing for a thread of a low QoS class, on a busy or a quiet machine
alike. The gap then measured the machine, and the gate failed now and then with nothing
wrong in the firmware. Since Phase 7 the host program puts its loop thread in the real-time
class for the gate (`components/visonic/va_realtime.h`), reports it (`loop_rt=1`), and the
runner fails any gate run without it. The gap is then 17 ms, whatever else runs
(section 1 of the Phase 7 report has the measurements and the A/B).

Nothing is set aside and run again: every attempt counts. The rule that used to set an
attempt aside when a sleeping thread of the same program had also been woken late is gone.
With the loop real-time that thread says nothing about the loop, and the rule set aside a
planted 80 ms firmware stall in 2 of 6 attempts. The thread is still there
(`probe_worst_late_ms`), as is the runner's own timer (`runner_timer_worst_late_ms`): both
are written down as a record of how busy the machine was, and decide nothing.

Two more causes of the old flakiness were in the mock panel, and are fixed there:

- byte pacing scheduled one asyncio timer per piece of a frame, and asyncio does not keep two
  timers in order when their due times tie or cross on a late loop. Two adjacent pieces were
  swapped: the recording of a failed run of 18 Dec 2026 (`the bytes differ`) matches the
  firmware's CRC-32 exactly when pieces 5006 and 5007 are swapped. The pieces now leave from
  one queue in order (`tools/mock_panel/tests/test_late_loop.py`);
- SIGTERM ended the mock before it wrote its recording, which Python 3.14 and later buffers
  128 KiB of. The runner sends `quit` and then SIGTERM, so on a loaded machine the recording
  could be empty (`the mock panel sent 0 bytes`). SIGTERM now ends it as `quit` does
  (`tools/mock_panel/tests/test_sigterm.py`).

`make stall-gate-loaded` runs the whole gate 20 times in a row under `tests/e2e/loadgen.py`,
with the host program's threads given late-waking timers on purpose (`VCORE_GATE_QOS=utility`).

### What it exercises, and what it does not

Exercised, as it will ship:

- the host serial adapter (`TcpSerial`) and the core's entry points, under a real stream
  at the panel's pace from the real mock panel;
- the HTTPS worker thread: the hand-over of a job, the loop running while the worker is
  held, the whole-job limit, the completion on the loop thread;
- the mock panel's strict rule for image acknowledgements (second acknowledgement only
  after the panel answered the first, quiet between frames), with nothing switched off;
- the mock cloud's strict check of the keep-alive request, through real TLS on its side.

Not exercised:

- **TLS in the firmware.** A host build has none. The worker's stand-in transport speaks
  plain TCP and the shim does the handshake. A late handshake therefore holds the worker
  in a blocking receive, not inside mbedTLS. Handshake time and heap on the ESP32 stay
  on the unverified list.
- **Any protocol logic.** The acknowledgement frames and the keep-alive request are made
  by the runner: the frames by a dry run of the mock panel's own code, the request from
  `mock-cloud.md` section 6. The stand-in in the host program sends each acknowledgement
  when a count of received bytes is reached. It reads no frame. The real frame reader and
  the real image path replace it in Phase 3, the real request in Phase 4.
- **A UART.** The panel link is TCP, which loses nothing when the loop stands still. The
  negative control fails on the gap between loop passes, and on a model of the 2048 byte
  ring that says how many bytes a UART would have lost in that gap (`ring_model_lost`).
  The native stall test (`tests/native/test_stall.cpp`) has the ring itself.
- **The TCP session to the cloud** (port 5001). Nothing dials it yet.

## What every run is judged on

Whatever its kind, a run fails when the mock panel recorded a broken rule, a dropped frame or
an unanswered request that the scenario does not allow by name, when the mock panel ran
another profile than the scenario names, when the mock cloud wrote no verdict, has a finding,
is not ok or exits with an error. `test_runner.py` proves it with `rule_breaker.py`: the same
stand-in fails a boot run when it sends one acknowledgement with nothing to answer, and passes
when it does not. The runner of 17 Dec 2026 passed both.

The stall gate also reads what the mock panel measured itself (`judge` on its control port):
at least one first image acknowledgement per file, none later than 250 ms after the last byte
of its file. The negative control must show the mock measuring its acknowledgements as late.
The gate scenarios keep `image_resend_always` off, and say why in their own files.

## Negative cases that cannot run yet

`cl_hangup_every_few_seconds`, `cl_request_during_local_command` and
`ce_config_write_refused_while_armed` are `pending`: the firmware has no uplink and no config
engine. Each holds the scenario it will become (`when_ready`).

## Rules the runner keeps

- **127.0.0.1 only.** An address that is not in 127.0.0.0/8, or a name, is refused before
  anything starts. Both mocks bind loopback in their own code. The host program runs
  inside `net_fence` and its open sockets are checked while it runs.
- **Nothing is left behind.** Every process is started in the process group of
  `guardian.py`. The runner stops each one in good order (SIGTERM, then SIGKILL for one
  that ignores it, and the run then fails and names it). If the runner itself is killed,
  the guardian sees its pipe close and ends the group the same way. `test_runner.py`
  kills a runner in the middle of a run and looks for survivors, does it again with a
  process that ignores SIGTERM, and runs the same kill with the guardian made inert to
  show that it would find them.
- **Standard library only**, and Python never writes bytecode into the repo.
