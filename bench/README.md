# Bench capture kit (WP7)

A passive tap that records what a genuine PowerLink 3.1 module and a spare PowerMaster panel
say to each other. It records both serial wires, from power-on, with microsecond times. The
port's PowerLink master is checked against these recordings before it is built (plan, gate G0).

Nothing here has run on hardware yet. The firmware is compile-checked only. The loopback test
in section 5 is its first real test, and you run it before the tap goes near the panel.

Read sections 1 to 5 once before touching anything. Sections 6 to 9 are the bench job itself.

## 1. Safety rules

1. **The tap only listens.** The tap firmware never sets a tap pin as an output. Keep it that
   way: use the capture build on the panel, never the loopback build.
2. **Three wires only: wire A, wire B and ground.** Never connect any supply pin of the module
   or the panel to the ESP. Not to its 3V3 pin, not to its 5V pin, not to anything. A supply pin
   of the module tied to the ESP 3V3 pin is what destroyed the ESP32-C3 on 16 Dec.
3. **Power the ESP from the Mac's USB port only.** No other supply, no powered hub with its own
   adapter if you can avoid it. Run the Mac on battery during a capture if you can. That removes
   the mains earth path through the charger.
4. **Common ground.** ESP GND goes to the panel and module ground. Without it the readings are
   noise and the inputs can see voltages they should not.
5. **Measure before you connect.** With the panel and module powered and idle, and no tap lead
   fitted yet, measure each data line against ground with a multimeter on DC volts. This is the
   one job done on a powered panel: meter probes only, on the low-voltage connector, well away
   from the mains side. Power the panel off again before you fit the tap leads. A serial line
   rests high.
   - About 3.3 V (2.8 to 3.4 V): correct. The notes of the earlier rigs say this link is 3.3 V
     TTL, and the live bridge has been wired straight to it since July.
   - Above 3.6 V: **stop. Do not connect.** The link is not what the notes say. A divider would
     be needed (the 10 kΩ series resistor, plus 20 kΩ from the ESP pin to ground, turns 5 V into
     3.3 V), and the finding should go back into the plan first.
   - Near 0 V: wrong pin, or that side has no power.
6. **A 10 kΩ resistor in series in each tap wire, on both boards.** It limits the current to a
   fraction of a milliamp if anything is ever wrong. It also keeps the link working when the ESP
   has no power: an unpowered ESP pulls on a line through its protection diodes, and the
   resistor makes that pull too weak to matter.
7. **Order of connection.** ESP on USB first, then ground, then the two tap wires. To take it
   apart: tap wires off first, USB last.
8. **The panel is mains and battery powered.** Do all wiring with the panel fully off: mains
   adapter unplugged and battery disconnected. Stay away from the mains terminals and the power
   supply area. Keep the tap leads short and tied down so that they cannot swing into them.
   Power the panel only when the wiring has been checked and your hands are out.
9. **Alarms on the bench are real alarms.** Before session 2, make sure the spare panel cannot
   report to anyone: no SIM, no phone line, no monitoring station set up. The sounder is loud at
   arm's length. Cover it or wear ear protection.
10. **Dummy codes only.** Set a user code on the spare panel for this test that is used nowhere
    else. Captures hold every code that is typed or sent.

## 2. Parts

- A spare ESP32 board. Either the classic one (`esp32dev`, WROOM module) or the ESP32-S3 board
  used for the PowerLink bench rig. The classic board is the better tap: its two tap pins have
  no output driver at all.
- A USB data cable for it.
- 2 resistors of 10 kΩ (any small type).
- 3 jumper leads for the tap (A, B, ground) and 2 more for the loopback test.
- A multimeter.
- The spare PowerMaster panel, its battery and mains adapter.
- A genuine PowerLink 3.1 module, fitted to that panel in the normal way.
- Enrolled on the spare panel, for the sessions:
  - a contact set as a **delay** zone (entry and exit),
  - a detector set as an **instant** zone,
  - a **PIR camera** (session 3),
  - a keyfob, if you have one (session 2 arms once by keypad and once by keyfob),
  - something with a tamper switch (any detector, or the panel's own cover).
- A printed test card (a page of large text or a pattern) to put in front of the camera, so that
  the pictures in the capture show nothing of the house.

Decide before you start whether the module's network cable is plugged in. With it plugged in the
module talks to the vendor's cloud as the spare panel, and what it says on the serial wires
changes. Both states are worth having. Type the state as a marker at the start of every session
(for example `module ethernet unplugged`).

## 3. Wiring

The tap points are the two serial data lines between the panel and the module, at the module's
panel port (J2 "PM" on the PL3.1 board). This runbook does not know that connector's pin order.
Use the pin notes of the earlier rigs. The module stays plugged into the panel as normal: the tap
leads are added in parallel.

| Signal | Classic ESP32 (`vtap-esp32dev.yaml`) | ESP32-S3 (`vtap-s3.yaml`) | Through |
|---|---|---|---|
| Wire A: module TX to panel RX | GPIO34 | GPIO11 | 10 kΩ in series |
| Wire B: panel TX to module RX | GPIO35 | GPIO15 | 10 kΩ in series |
| Ground | GND | GND | straight |
| Everything else | not connected | not connected | |

- If A and B end up swapped, nothing is lost. The decoder works out which wire is which from the
  traffic and says so in the `[wires]` line.
- On the S3, GPIO11 and GPIO15 are the receive pins of the earlier bench rig, so they are known
  to be broken out on that board. **Take every other wire of the old rig off the board first**
  (GPIO9 and GPIO13 used to drive the module).
- Other pins: change `tap_a_pin` and `tap_b_pin` in the YAML. The build refuses strapping pins,
  flash pins and the USB serial pins.

Loopback test wiring (section 5 only, nothing else connected to the board):

| Board | Jumper 1 | Jumper 2 |
|---|---|---|
| Classic ESP32 | GPIO25 to GPIO34 | GPIO26 to GPIO35 |
| ESP32-S3 | GPIO9 to GPIO11 | GPIO13 to GPIO15 |

## 4. What is in this folder

| Path | What |
|---|---|
| `firmware/vtap-esp32dev.yaml`, `firmware/vtap-s3.yaml` | The capture builds. These are the only builds for use on the panel |
| `firmware/vtap-*-loopback.yaml` | The loopback test builds. They drive two spare pins. Bench test only |
| `firmware/vtap-*-noedges.yaml` | Fallback capture builds without edge capture. Only if the loopback test says the normal build cannot be used |
| `firmware/components/vtap/` | The tap component. `vtap_wire.h` is the record format |
| `firmware/host_test/` | A Mac build of the firmware's record packer, used by the tests |
| `capture.py` | Recorder: USB serial port to file, live status, markers |
| `decode.py` | Capture file to frame trace and summary. Also checks a loopback capture |
| `loopback_script.py` | The traffic of the loopback test (one source for firmware and checker) |
| `synth.py` | A model of the tap, used by the tests and self-tests. All its data is made up |
| `vtap_format.py`, `vtap_analysis.py`, `visonic_frames.py`, `vtap_paths.py` | Shared code of the two tools |
| `tests/test_bench.py` | Unit tests |
| `QUESTIONS.md` | What the captures must answer, and where in the summary each answer appears |

The Mac tools use the Python standard library only. They run on the system Python 3.9 and on
Homebrew Python. They read the serial device as a file. They never write to it.

## 5. Before the bench day

Run all of this at the desk. Commands are run from the repo root unless they say otherwise.

**5.1 Tool self-tests (no hardware, one minute).**

```
python3 bench/decode.py --selftest
python3 bench/capture.py --selftest
python3 -m unittest discover -s bench/tests
```

Each must end with `PASS` or `OK`. They push made-up traffic through the real code: a rate
switch, lost edges, lost bytes, damaged records, a frame split in two, junk bytes.

**5.2 Find the board's serial device.**

```
python3 bench/capture.py --list
```

Plug the board in and run it again. The new name is the board (`/dev/cu.usbserial-...` for the
classic board, `/dev/cu.usbmodem...` for the S3).

**5.3 Flash the loopback build.** This is the one flashing command. You run it; nothing in this
kit flashes by itself. From `bench/firmware`:

```
esphome run vtap-esp32dev-loopback.yaml --device /dev/cu.usbserial-XXXX --no-logs
```

For the S3 use `vtap-s3-loopback.yaml` and its `usbmodem` device. If the S3 does not take the
upload, hold its BOOT button while you plug it in and try again. `--no-logs` matters: the port
carries binary records, not log text.

**5.4 Loopback test.** Fit the two jumpers of section 3 and nothing else. Then:

```
python3 bench/capture.py /dev/cu.usbserial-XXXX --out private/bench --loopback-check
```

It records for 20 seconds and checks the recording against the test script. The board sends
itself made-up frames at 9600 and 38400 baud: a rate switch, a wire that hops between the rates,
a picture of about 8 kB sent almost without pause, and both wires at once. The last line must be
`RESULT: PASS`.

The check also prints the first real timing figures of this board (the `info` lines). Keep them:
they are the measured accuracy that section 10 can only describe by design. A `note` line is not
a failure, but report it.

If it fails, stop and report the output. Do not go on to the panel. Three cases help the report:

| What the check or the status line shows | What it means |
|---|---|
| `NO RECORDS FROM THE TAP YET` | Wrong device name, wrong build flashed, or the board did not start |
| `the edge path delivered bytes` fails, or `NO EDGES` | Edge capture does not work on this board. The UART path still records. The `-noedges` builds exist for this case, with the limits in section 10 |
| `the UART path delivered bytes` fails | The UART path does not work. The edges still record everything, but there is no second path to check them against |

**5.5 Flash the capture build and remove the jumpers.**

```
esphome run vtap-esp32dev.yaml --device /dev/cu.usbserial-XXXX --no-logs
```

Check it: run `capture.py` for a few seconds with nothing connected. The status line must show
records arriving and must **not** say `LOOPBACK TEST BUILD`. Loose inputs float, so wire levels
and a few stray bytes mean nothing at this point.

## 6. Recording a session

```
python3 bench/capture.py /dev/cu.usbserial-XXXX --out private/bench --label s1-cold-start
```

- `--out private/bench` is inside the repo's git-ignored `private/` folder. The tool refuses any
  folder that git would track.
- The status line shows, for each wire, the rate of the tap's UART, the bytes seen and whether
  the line rests high (`idle-hi`) or is low (`LOW`). After that come the loss counters, or
  `no loss`.
- Type a marker and press Enter at any moment. Type it just **before** you act, so the action
  falls after it. Keep markers short and literal: `arm away by keypad`.
- Ctrl-C ends the capture cleanly and prints the file name.
- Start the capture before you power or touch anything in the session. Leave it running for the
  whole session. One file per session.

Afterwards:

```
python3 bench/decode.py private/bench/vtap-<date>-<time>-s1-cold-start.vtap
```

This prints the summary and writes `...summary.txt` and `...trace.jsonl` beside the capture. Add
`--payload` to see frame bytes in the summary. Add `--images` to write out the camera files.

First thing to read in every summary: the `[integrity.verdict]` line. `CLEAN` means no record
was lost or damaged, the tap overflowed nowhere and its two capture paths agree. Otherwise every
kind of loss is listed under it, with counts.

## 7. The four sessions

Do them in this order. Times are rough. Every session starts with the marker for the network
cable state.

### Session 1: cold start (about 20 minutes)

Proves: the rate each side starts at, the enrol exchange, whether and when the rate moves to
38400, what the module reads from the panel at start, and what steady state looks like.

1. Panel fully off (no mains, no battery). Module fitted. Tap wired. ESP on USB.
2. Start `capture.py` with `--label s1-cold-start`. Both wires will show `LOW` while the panel
   is off. That is expected.
3. Marker `module ethernet unplugged` (or `plugged`).
4. Marker `panel power on`, then power the panel the way its manual says.
5. Watch the status line: bytes start to count on both wires, and both become `idle-hi`.
6. When the panel shows it is ready, marker `panel ready`. If the panel or module shows that the
   link is up, marker `link up`.
7. Leave it alone for 10 more minutes. That is the steady-state record.
8. Ctrl-C.

It worked if: `[q.first.M>P]` and `[q.first.P>M]` list the first frames of each side with their
rates; `[baud.A]` and `[baud.B]` show the rates over time; `[frames.*]` show `ab 0a` (enrol)
frames; `[cadence.*]` lines exist for the keep-alive classes; the verdict is `CLEAN`, or lists
only losses from the minute before power-on (see section 8).

### Session 2: one alarm cycle (about 40 minutes)

Proves: the status frames of arming, exit delay, entry delay, disarm, an alarm, a tamper and a
bypass. No recording of any of these exists today. Do each step slowly and let the panel settle
for 20 seconds between steps.

Start `capture.py` with `--label s2-alarm-cycle` from steady state. Markers, each typed just
before the action:

1. `module ethernet unplugged` (or `plugged`)
2. `arm away by keypad`, then `exit delay ended` when the panel shows armed
3. `delay zone opened` (entry delay starts), then `disarm by keypad` before it runs out
4. `arm away by keyfob`, `exit delay ended`, `disarm by keyfob` (skip without a keyfob)
5. `arm away by keypad`, and during the exit delay `instant zone tripped in exit delay`
6. `exit delay ended`, then `instant zone tripped` (the alarm sounds), wait 15 seconds,
   `disarm by keypad`
7. `arm away by keypad`, `exit delay ended`, `delay zone opened`, and this time let the entry
   delay run out: `entry delay expired` when the alarm starts, wait 15 seconds, `disarm by keypad`
8. With the panel disarmed: `instant zone tripped while disarmed`
9. `tamper opened`, wait 15 seconds, `tamper closed`
10. `zone bypassed` (set a bypass on one zone in the panel menu), `arm away by keypad`,
    `exit delay ended`, `disarm by keypad`, `bypass cleared`
11. Only if the module is online and you want it: `arm from app`, `disarm from app`. This is the
    only way to see a genuine module send an arm command.

It worked if: every `[marker.N]` is followed by `[marker.N.classes]`, `[marker.N.first]` and
`[marker.N.frame]` lines (what was sent after the marker, with offsets); `[frames.P>M.a5-04]` and
`[frames.P>M.a7]` have counts; `[q.a7]` and `[q.b0-13]` are filled in. `[q.cmd.a1]` stays at 0
unless you did step 11.

### Session 3: a camera capture (about 20 minutes)

Proves: the complete picture stream with its acknowledgements, on the wire, with real times. The
July record of this is cut short.

Put the test card in front of the PIR camera so that it fills the view.

A capture can start in two ways. Which of them works with the network cable out is itself one of
the open questions, so try in this order:

- **3a, by alarm.** Arm, wait for the exit delay, trip the PIR camera. Markers `arm away by keypad`,
  `exit delay ended`, `camera zone tripped`, and after a minute `disarm by keypad`.
- **3b, on demand.** Only with the module online: ask for a picture of that zone in the app.
  Markers `module ethernet plugged`, `picture requested in app`.

Use `--label s3-camera`. If 3a gives no `f4` frames within a minute, type the marker
`no pictures after alarm` and go on to 3b. That absence is a finding too.

It worked if: `[image]` counts files; each `[image.N]` line says `complete` and `CRC good`;
`[image.ack07]`, `[image.panel-ack]`, `[image.ack10]` and `[image.after10]` carry the timing of
the two-step acknowledgement; `[image.resends]` says whether the panel sent anything twice.
`python3 bench/decode.py <file> --images` writes the pictures out so you can see the test card.

### Session 4: the master goes away (about 40 minutes)

Proves: what the panel does when its master falls silent or restarts, in steady state, in the
middle of a picture and in the middle of enrol. The port's recovery rules and kill tests rest on
guesses about this today.

This session unplugs a live connector on purpose. That is the one step in this runbook that can
harm the spare module or panel. If you will not risk them, do 4a only, and do it by powering the
whole panel down and up.

Use `--label s4-master-loss`.

- **4a, steady state.** Marker `module unplugged`, unplug the module, wait 5 minutes, marker
  `module plugged`, plug it back, wait until the link is up again, marker `link up`. The second
  half is also a record of a module starting against a panel that is already running.
- **4b, in the middle of a picture.** Start a camera capture as in session 3. As soon as wire B
  starts counting fast, marker `module unplugged mid picture` and unplug. Wait 3 minutes. Plug
  back, marker `module plugged`, wait for the link.
- **4c, in the middle of enrol.** Unplug, wait 30 seconds, plug back, and a few seconds later,
  while the module is still starting, unplug again: marker `module unplugged mid enrol`. Wait
  3 minutes. Plug back and wait for the link.

If your leads let you open **only wire A** between the tap point and the panel, that is a second
experiment worth having: the module keeps running, but the panel hears nothing (marker
`wire A opened`, later `wire A closed`). The tap still sees the module, so the capture shows both
sides of a master that is alive but mute.

While the module is unplugged, wire A is not driven by anything. Expect `LOW` or noise on A,
edge storms, unframed bytes on A, bursts at no known rate and a `LOSSES` verdict. That is normal
for this session. It
worked if: `[silence.N]` lines show the master silent for the minutes you waited;
`[silence.N.first]` says when each class of panel frame first appeared in that silence;
`[frames.P>M]` keeps counting through it; each marker has frames after it.

## 8. Reading the result

- `[integrity.*]` first. `CLEAN` is the goal for sessions 1 to 3.
- Losses that are **expected**: storms and unframed bytes on a wire that is not driven (panel
  off, module unplugged). They sit at those moments only.
- Losses that are **not** expected in a quiet session: `byte ring`, `edge ring`, `FIFO overflow`,
  `did not reach the file`, `CRC`, `records missing`, any `DISAGREEMENTS`. One or two do not
  spoil a capture, because each is located in time and the other capture path covers it. A
  steady stream of them means the rig has a problem: stop and report.
- `[wires]` says which wire carried the master. If it says the wires are swapped, nothing needs
  redoing.
- `[timing.edges]` and `[timing.uart.*]` are the measured timing quality of that capture.
- `QUESTIONS.md` lists every question and the summary tag that answers it.

## 9. Where the files go

Everything goes to `private/bench/` in this repo, which git ignores: the `.vtap` capture, the
summary, the trace and any pictures. Files are created readable by you only.

**Captures hold codes and pictures, and the panel's settings memory if the module reads it. They
are never committed, never pasted into a chat or an issue, and never shared as they are.** The
only way anything derived from them enters the repo is through the scrubber (`tools/exporter`),
under the rules in section 6 of capture inventory G. `tools/leak_check.sh --all`
must still pass afterwards.

`private/` is not backed up by git. Copy the captures somewhere safe that is also private.

## 10. How the tap works, and its limits

**Two capture paths per wire.** Each tap pin feeds two things at once.

1. A hardware UART, receive side only. Its interrupt fires for every byte (receive threshold 1;
   a two-byte-time receive timeout is kept as a safety net only). The handler reads the
   microsecond clock as its first statement and stores the byte with that time.
2. A capture timer (MCPWM capture), which latches an 80 MHz counter in hardware on every edge.
   The edges go into the stream too.

The Mac rebuilds the bytes from the edges at whatever rate they were sent, checks them against
the UART bytes one by one, and uses the UART bytes where edges are missing.

**Time stamps, by design. None of this is measured yet: the loopback test and every summary
print the measured figures.**

- Edge times are latched by hardware in 12.5 ns steps. They do not depend on how late the
  interrupt ran. The start of every byte is one of these edges. Gaps between any two edges, on
  either wire, are as exact as the board's crystal (tens of parts per million).
- All edges sit on the tap's microsecond clock with one constant offset: the shortest interrupt
  latency seen, expected to be a few microseconds.
- A UART time stamp is taken when the byte is handed over, about 9.5 bit times after its start
  edge, plus the interrupt latency. The four capture interrupts sit on a CPU core that does no
  other work for the tap, all at one priority, so the latency should be a few microseconds, and
  tens when two of them coincide. If two bytes are ever read in one interrupt, both are flagged
  and the earlier one's stamp is late.
- Marker times come from the Mac: the last tap time seen plus the time since. Good to a few
  milliseconds, which is far better than a hand on a keyboard.

**The rate switch.** The edge path does not care about the rate, so both 9600 and 38400 (and
19200, 57600 and 115200) are recorded at all times with no setting to touch. After each burst
the firmware measures the bit time from the pulse widths and moves that wire's UART to the rate
of the burst. Each move is recorded with its time. The first burst at a new rate reaches the UART
while it is still at the old rate; the UART's garbage for that burst is thrown out and the burst
is decoded from its edges. So nothing is lost at a switch, unless edges are lost in that same
burst, and that is reported. A wire that hops between rates on every burst is decoded in full.

If the edge path does not work on a board (the status line says `NO EDGES`), the firmware falls
back to a cruder rule: two bursts in a row that do not look like frames make the UART try the
other rate. In that mode the first two bursts after a switch are lost as frames and reported as
unframed bytes, and time stamps are UART stamps only.

**Losses are counted, never silent.** Two rings sit between the interrupts and the USB port, one
for bytes and one for edges, each with a drop counter. The UART FIFO overflow, missed edges and
edge storms have counters too. Every record has a sequence number and a CRC. Every heartbeat
(four a second) says exactly how many bytes and edges were sent for each wire, so the Mac can
tell which wire lost what, and between which two heartbeats.

**Known limits and open risks.**

- The firmware has only been compiled. The loopback test is its first run.
- The classic board's USB serial port carries 92 kB a second. One wire sending without pause at
  38400 baud needs about 63 kB a second, most of it edges. Both wires sending without pause at
  the same time would not fit. Edges are then dropped first, counted, and the bytes are kept.
  The S3's native USB port has no such limit. The loopback test sends a picture-sized burst to
  show the margin on your board and cable. If edge ring drops ever appear, `output_baud` in the
  YAML and `--baud` of `capture.py` can be raised together, if the board's USB chip allows it.
- An input that nothing drives floats and can toggle very fast. The firmware masks such a wire's
  edge capture for 0.2 s at a time and counts it as a storm. The UART path keeps running.
- A line that is held low (its driver has no power) reads on a UART as an endless run of zero
  bytes with framing errors. The tap records the first byte of such a run and counts the rest
  in the break and framing error counters of `[integrity.tap.A]` and `[integrity.tap.B]`. So
  those two counters climb while a wire is dead. That is not a loss of data.
- Rates above 115200 baud are not decoded.
- The S3 has no input-only pins. Its safety rests on the firmware never driving the tap pins and
  on the two resistors.
- Opening the serial device can restart some boards. The tap sends its settings again every five
  seconds, so a capture that starts late still has them.
