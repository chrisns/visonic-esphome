# Native tests for the portable core

One test binary, built from `components/visonic_core/*.cpp`, every `*.cpp` in this
directory and the generated settings table. It runs on a virtual clock: no test sleeps and
no test reads the real time. It uses `printf` and nothing else from the library, so the
same suite also runs bare-metal.

Two inputs are generated before the suites build (`tests/native/build/gen/`):

- the settings table, by `tools/mapgen/mapgen.py`, the generator ESPHome code generation
  calls. Maps: `NATIVE_MAPS` in the Makefile, `pmax_8_63` and `pmax_7_5`;
- `map_expect.jsonl`, by `tools/mapgen/expect.py`: what the reference integration says
  about every row of those maps. This needs the reference tree
  (`tools/mapgen/reference.py` says where). Without the tree `make test` still runs
  everything else: the one test that reads this file is skipped, and `make test` ends with
  one line that says so and why. `make check` refuses to run without the tree, so on a
  machine that has it nothing is ever skipped. `make make-selftest` checks both.

Run everything from the repo root:

```sh
make test
```

That builds and runs all of the following, and fails if any of them fails.

| Target | Compiler and flags | What it is for |
|---|---|---|
| `make test-san` | Homebrew LLVM 22, `-std=gnu++20 -fno-exceptions -fno-rtti -Wall -Wextra -Wconversion -Wswitch-enum -Werror -O1`, ASan + UBSan + LeakSanitizer | the main run: memory errors, leaks, undefined behaviour |
| `make test-hostlike` | the machine's `g++` (Apple clang) with the flags of an ESPHome host build: no `-O`, RTTI on | the third configuration. Coroutine frames are largest here |
| `make test-observer` | LLVM 22, `-Os -DVCORE_OBSERVER=1` | observer mode builds and runs, and the binary has no `transmit` symbol |
| `make test-lean` | as `test-san`, with the lean variant of the settings table | the lookup without display text, against the same expectations |
| `make test-riscv` | riscv32-esp-elf GCC 14.2, `-Os`, same warnings, bare-metal under `qemu-system-riscv32` | the only run-time check of GCC's coroutine code before hardware. 32-bit frame sizes |
| `make noheap` | `llvm-nm -u` on the core's objects | the core asks for no allocator, exception or RTTI symbol |
| `make map-rodata` | `size -A` on the riscv32 objects | the settings table is read-only data of the size the generator reported, with no code. Table and lookup have no `.data`, no `.bss` and nothing that runs before `main` |
| `make negcompile` | clang and the riscv32 GCC, `-fsyntax-only` | each `negcompile/neg_*.cpp` breaks one rule and must be refused for the stated reason. `control.cpp` must compile |
| `make tidy` | clang-tidy, the two coroutine checks | all sources clean, and `tidy/banned.cpp` still gives exactly two findings |

Every pipeline of a suite sets `pipefail` itself. The make that macOS ships ignores
`.SHELLFLAGS`, and without it a failed check did not fail its target.

Not part of `make test`:

```sh
make mutants     # plants one mistake at a time in a copy of the core. Every one must be caught
make tsan        # the HTTPS worker hand-off under ThreadSanitizer (tsan/)
make tcp-link    # the TCP client adapter against a local echo server (tcp/)
make mapgen-test # the generator's own tests (tools/mapgen/README.md)
make make-selftest  # a failing step fails its target; the split of the reference check works
```

`make tsan` builds the adapter's real source, `components/visonic/va_https.cpp`, with the
core and `tsan/driver.cpp`, which plays the loop thread: 400 jobs, some cancelled by id
while the worker is still in its transport call, some timed out, offers while busy, and
completions that start the next job and then read their own reply again (review finding
2). ESPHome is replaced by three small headers in `tsan/shim/`. ThreadSanitizer runs with
`ignore_interceptors_accesses=0`: on macOS it otherwise ignores what `recv`, `send` and
`memcmp` do to a buffer, and the reply buffer would be outside what it watches (review
finding 5). Two controls must each be reported, or the target fails: one lock taken out of
a copy of the adapter (a race on a flag), and the two reply buffers made one (a race on
the bytes of a reply). Two of the job kinds are about time: a far end slower than the
job's own limit, and a connect that is never answered. Each must end with a timeout from
the worker itself, in time, with the worker free for the next job.

THE ESP32 HAND-OFF HAS NEVER EXECUTED. `make tsan` builds the `USE_HOST` half of
`va_https.cpp` (a thread, a mutex, a TCP stand-in on loopback). The half that ships on the
device (two FreeRTOS queues, a static task, esp-tls and its job limit) is compiled by
`make size` and has never run anywhere, here or on a board. The same is true of the ESP32
serial adapter and of the store on NVS. They are first run on the bench.

THE ESP32 `tx_idle()` HAS NEVER EXECUTED. The rule for changing baud (`vc_ports.h`, "THE RULE
FOR CHANGING BAUD": `set_baud` answers `kBusy` until the transmit has drained) runs on host
(`make panel-link` asserts `baud_refused_busy=1` on the real host adapter) and in the native
stubs. The ESP32 serial adapter's `tx_idle()` (`va_serial_esp32.cpp`, the driver's
"transmit done" wait with a zero timeout) is compiled by `make size` and nothing more. The
mock panel's TCP server holds a BAUD record until the master's bytes have left the wire and
counts one that came early (`baud record while the transmit was busy`): that is the host
model of the contract, not a test of the device.

`make tcp-link` builds `components/visonic/va_tcp.cpp` the same way, under AddressSanitizer
and UBSan, with `tcp/driver.cpp` as the loop thread and `tcp/echo_server.py` as the far
end on 127.0.0.1: the local-only guard, an echo of 200,000 bytes, back-pressure against a
far end that does not read, an orderly close, a reset, a refused connect, the connect
timeout, a close of our own, and a reconnect after each. A second build has the connect
timeout taken out and must fail.

The ESPHome builds and the tests that need them are described in `components/README.md`
(`make host`, `make validate`, `make layout-proof`, `make size`, `make observer-builds`).
`make check` runs everything. It took 8 min 32 s on 17 Dec 2026, on a machine that was busy with other work.

Each suite ends with `N tests, M checks, F failures`. Output goes to
`tests/native/build/<configuration>/out.txt`. Everything built lands under `build/`, which
git ignores.

## What is in this directory

| File | What |
|---|---|
| `vt.h`, `vt.cpp` | the framework: `VT_TEST(name) { ... }` and `VT_CHECK(condition)` |
| `vt_stubs.h/.cpp` | test doubles for every interface: `VirtualClock`, `SeqRandom`, `RecordingLog`, `MemStore`, `ScriptedSerial`, `ScriptedHttps` |
| `vt_rig.h/.cpp` | `Rig`: a `Core` wired to the doubles, and the adapter's loop on virtual time. `check_at_rest` |
| `vt_sweep.h/.cpp` | the cancel sweep, the generic test every operation gets |
| `vt_jsonl.h/.cpp` | the reader for the repo's fixture format (flat JSON Lines), and `FixtureCheck`: what a file of each kind must hold |
| `vt_trace.h/.cpp` | the trace walker: replays a recorded scenario against a component and compares by the parity levels |
| `test_trace.cpp` | the walker's proof: the replay stand-in on every committed scenario, the wrong stand-ins, an empty Core |
| `test_records.cpp` | the four store records |
| `test_tcp.cpp` | the TCP client interface against the scripted link |
| `tcp/` | the TCP client adapter against real sockets. Not part of the suite binary |
| `test_map.cpp` | the settings table: built-in tests, the `smap` vector families, and every row against the reference |
| `tsan/` | the ThreadSanitizer run of the HTTPS worker. Not part of the suite binary |
| `test_*.cpp` | the tests, one file per core module |
| `test_stall.cpp` | the stall test, native form, with its negative control |
| `negcompile/`, `tidy/` | code that must not compile, and code clang-tidy must flag |
| `riscv/` | start-up code, system calls and linker script for the bare-metal run |
| `fixtures/` | sample fixture files for the reader's own test, one for each kind that has no committed file elsewhere (bench trace, recording, mock cloud transcript and verdict) |
| `mutants.py` | the mutation check |

## The test doubles

- **`ScriptedSerial`** models the panel line. Bytes arrive at baud pacing (ten bit times
  per byte) whether or not anybody reads, and collect in a 2048 byte ring like the UART
  driver's. A byte that does not fit is dropped and counted in `dropped`. `stream()`
  schedules a paced burst, `inject()` a short reply. Transmits are recorded, can be refused
  (`refuse_tx`, `link_up`) and are shown to a tap.
- **`ScriptedHttps`** is the worker. `plan(duration, status, reply)` says what the next
  job does. It keeps the request, and so the leases, until that time. `set_inline` makes
  the job block the loop instead, which is the stall test's negative control.
- **`ScriptedTcp`** is one outbound TCP connection whose far end is an echo. `connect_ms`
  and `connect_fails` script the connect, `window` is how many bytes the link still takes
  (back-pressure), `peer_close_at()` makes the far end close. Events reach the core from
  `deliver_due()`, never from inside `connect`, `send` or `close`.
- **`ScriptedHttps`** also keeps the request's whole-job limit, as the real worker does: a
  planned time past `job_timeout_ms` ends at the limit with `kTimeout`.
- **`MemStore`** behaves like ESPHome preferences: a value comes back only when the
  requested length equals the stored one, a write is durable only after `sync()`, nothing
  checks integrity. `crash()`, `flip_bit()`, `truncate()`, `plant()` make the bad cases.
- **`Rig`** runs the loop the way the adapter does: read the clock once, deliver serial
  bytes, then TCP events, then HTTPS completions, tick. `step()` jumps to the next instant anything is
  due. `run_cadence()` ticks every 16 ms. `block(ms)` lets time pass with no loop pass.

A tap or a completion in a test may script the doubles. It must not call a `Core` entry
point: that is the re-entry the core refuses.

## Rules for a package that adds a module

1. **Sources.** Put the module in `components/visonic_core/` as `vc_<name>.h/.cpp`. The
   directory is flat. No ESPHome include, no heap, no exceptions, no RTTI. The Makefile
   picks new files up by itself.
2. **Tests.** Add `tests/native/test_<name>.cpp`. Use `VT_TEST` and `VT_CHECK`. No heap,
   no files (except under `#if !defined(VT_BAREMETAL)`), no sleeping, no real clock.
3. **Every configuration.** The module and its tests must pass `make test` whole: that
   means `-Wconversion` under clang and GCC, the 32-bit run, and observer mode. Wrap tests
   that need `transmit` in `#if !VCORE_OBSERVER`.
4. **An operation (a coroutine)** gets a `SweepCase` per scenario and goes through
   `run_sweep` (`test_selftest.cpp` is the model). The at-rest check must hold after every
   cancelled run: nothing in hand, no timer armed, no frame in use, nothing sent with no
   operation in hand. Add scenario checks through the case's `at_rest` hook.
5. **A long-lived role (a state machine)** is tested by scripting the doubles and
   stepping the rig. It gets no frame from the pool.
6. **A new compile-time rule** gets a probe in `negcompile/` (first line
   `// EXPECT: <regex>`), and its allowed form goes into `negcompile/control.cpp`.
7. **A new `Status`** is appended to the enum, named in `vc_result.cpp` and added to the
   list in `test_basics.cpp`.
8. **A new stored record** takes a new `RecordId`, a `kSpec`, and a `fallback()` that is
   safe. Its tests cover blank, corrupt, old version and a failed sync.
9. **Frame sizes.** The sweep prints the largest coroutine frame of each build. On the
   riscv32 run it must stay under the 256 byte block. A frame that grows past it shows as
   `kNoMemory` in every test of that operation: move the buffer out of the coroutine.
10. **Mutants.** Add two or three to `mutants.py` for the mistakes that would hurt most,
    and make sure the suite catches them.
11. **Fixtures.** Read vectors and traces with `vt_jsonl.h`. Loading a file is
    native-only, so a test that needs a file is skipped on the bare-metal run. Read a file
    a line at a time with `JsonFile` and pass every line through `FixtureCheck`
    (`test_map.cpp` has a small wrapper, `Lines`). A new kind of fixture file gets a
    `FixtureKind`, its rules in `FixtureCheck` and a sample in `fixtures/`. The test
    `every_committed_fixture_file_parses` reads every `*.jsonl` under `tests/vectors`,
    `tests/scenarios` and `fixtures/`.
12. **Integers past 63 bits.** The reader keeps them as digits (`is_big_int`,
    `get_digits`). `smap_setting.jsonl` has three: the bit mask of a setting 64 bits wide
    or more.

## The trace walker

`vt_trace.h` replays a recorded scenario (`tests/scenarios/*.jsonl`,
`docs/design/trace-format.md`) against a component and compares what the component does
with what the trace says the oracle did (`docs/design/parity.md`). It is the harness the
C++ master is dropped into in Phase 3.

| What the walker does with a line | |
|---|---|
| `panel`, `rx`, with `hex` | pushes the frame into the component at its time. Not when `heard` is false or `oracle_only` is true |
| script `host: start the master, saved baud N`, `host: stop the master` | `start()`, `stop()` |
| `host`, `rx`, `command` | `command()`, and compares `result` when the component answers |
| `panel`, `tx`, with `hex` | expects this frame (level 1). `cmp_hex` where a line has it. Not when `oracle_only` |
| `panel`, link `open` and `baud` | expects the UART at that rate: each frame is checked against its `baud`, each change against its time |
| `state`, `master` and `zone` | compares every value the component exposes (level 2), once the instant is over |
| everything else | counted, not compared (host events are not compared yet) |

Timing (level 3) is a window round the oracle's time. The default is `parity.md` T1: not
earlier, up to 20 ms later, and for a change of rate T17: not earlier, up to 100 ms later.
`TraceOptions::window_for` gives each frame the window of its own rule. Phase 3 writes
that function from `parity.md` T1 to T19. The differences of `parity.md` section 4 that
need more than a window (D6, D10, D11) are Phase 3's to encode as well.

The component is a `TraceSubject`: `start`, `stop`, `command`, `on_frame`, `tick`,
`next_wake`, and `state` for what it exposes. It transmits through a `TraceSerial`, which
is a `vcore::SerialPort`. `CoreSubject` in `test_trace.cpp` is the glue for a `vcore::Core`:
copy it, give the Core its master, and fill in `start`, `stop` and `state`.

The first divergence is reported as a `TraceReport`: its kind, the frame's place in the
sequence, the trace's own frame number and line, both times, both byte strings, and one
line of text:

```
MO-04: MISSING frame 67 (trace n=140, line 204), expected at 13.034100 s: 0d0ff00a. It was never sent
MO-04: LATE frame 67 (trace n=140, line 204): expected at 13.034100 s, sent at 13.094100 s, 60 ms late, outside its window: 0d0ff00a
MO-04: CONTENT of frame 67 (trace n=140, line 204) at 13.034100 s differs from byte 2: expected 0d0ff00a, got 0d0fb00a
MO-04: EXTRA frame at place 68, sent at 13.034100 s: 0dee01020a. The trace has no such frame there
MO-01: RATE CHANGE 2 (line 277): expected 38400 baud at 21.861470 s, got no change of rate at 21.861470 s
MO-04: STATE at 17.041900 s (line 230): expected master mode=POWERLINK, got mode=STANDARD
```

Among frames with the same bytes (acknowledgements) one left out cannot always be told
from the next one being late. The walker names it missing when what was sent is on time
for the next frame.

A replay cannot answer a frame the oracle never saw (`trace-format.md` section 5.4). The
live run against the mock is `tests/e2e/`.

To add a scenario: record it with the oracle (`tools/oracle/run.sh record`).
`trace_replay_passes_on_every_committed_scenario` picks up every `mo_*.jsonl` by itself.

## The stall test

`test_stall.cpp` is the native half of the Phase 1 gate. The serial double streams at
38400 baud while an HTTPS job is outstanding for 5 s and for 15 s. Pass: no byte dropped,
every chunk acknowledged within 100 ms plus one tick, no entry point over its budget. The
negative control runs the same job inline. It must fail the same checks, and the test fails
if it does not. When the real frame reader and image path exist, point this test at them
and delete the stand-in consumer in `vc_selftest.*`.
