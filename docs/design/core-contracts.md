# Core contracts

These are the rules every C++ package in this repo builds on. They come from `docs/plan.md`
("Core design contracts"), from `docs/phase0/G0-go-no-go.md` section 2 (binding) and from spike E
(`docs/phase0/E-controlflow.md`). Where a rule is enforced by the compiler, a test or a build
check, the last column or sentence says where. "Deviations" at the end lists every place where
this package did not do what those documents say.

The code is `components/visonic_core/` (namespace `vcore`, files `vc_*`). The ESPHome side is
`components/visonic/` (namespace `esphome::visonic`, files `va_*` and `visonic_hub.*`).

## 1. Execution model

1. **One thread.** Every core function runs on the loop thread. The core has no locks, no
   atomics and no thread of its own.
2. **Entry points.** The core only runs inside these calls on `vcore::Core`:

   | Entry point | When the adapter calls it |
   |---|---|
   | `on_bytes(dir, bytes, at)` | serial bytes were read. `dir` says which way they travelled on the wire |
   | `on_tcp(event, bytes, at)` | the TCP client connected, received or closed (no consumer until Phase 4) |
   | `on_https_done(id, result, at)` | the HTTPS worker finished a job |
   | `tick(now_ms)` | once per pass of the loop, last |

3. **Order in one loop pass.** The adapter reads the clock once, delivers all input that is
   waiting (bytes, then TCP, then HTTPS completions) and then calls `tick` with the same
   time. Timers run only inside `tick`. So a frame that has already arrived is handled before
   any timer, and a reply beats its own timeout even when both are due in the same
   millisecond. The time of an input is the time the loop read it, not the time it reached
   the wire.
4. **Nothing blocks.** No entry point waits for I/O, sleeps or loops on a condition. Sending
   is a non-blocking enqueue that either takes all the bytes or refuses.
5. **Budget: 20 ms per entry point.** The core bounds its work, not its time: one entry point
   runs at most `kMaxTimersPerEntry` timer callbacks and `kMaxStepsPerEntry` coroutine steps
   (`vc_config.h`). Work that is left stays queued and runs in the next `tick`. **Every
   resumption of a coroutine goes through the executor and counts as a step.** No await may
   finish inside the call that suspends: a sleep whose deadline has already passed, a wait on
   an event that is busy and a child that could not get a frame each post the coroutine and
   go back to the executor, like any other wait. So a loop that never really waits, such as
   "busy, try again", is still cut off at the grant and spread over ticks. Until the Phase 1
   review three of the four await outcomes resumed in place and escaped the count (core
   review, finding 1). `Core::stats()`
   reports the largest counts seen. The adapter measures the wall time of every loop pass on
   host. The 20 ms figure itself is unverified until hardware.
6. **A request never completes inside the call that makes it.** Starting an operation
   returns a ticket. Its first step runs from a timer in a later `tick`. Completions are
   delivered between coroutine steps, never from inside one, exactly once per accepted request.
7. **Cleanup is synchronous and cannot fail.** Releasing anything (a session, an exclusive
   mode, a lent buffer) is a plain call that returns at once, because it runs from a
   destructor when an operation is cancelled. Anything that needs time after a release is a
   timestamp that the next attempt checks.
8. **Cancel is destruction between steps.** Cancelling an operation destroys its suspended
   coroutine. A cancel that arrives while a coroutine is running is carried out as soon as
   that step has returned.
9. **No re-entry.** An entry point called from inside another one (for example from a
   transmit function) is ignored and counted in `Core::stats().reentered`. The hub logs it
   as a bug. Adapters and test doubles queue, they never call back.
10. **Requests between loop passes** (an API action, for example) see the time of the last
    entry point. A deadline set then can start up to one loop interval early.

## 2. Threading: the one worker

The only other thread is the HTTPS worker, and it lives in the adapter. The core sees it
through `vcore::HttpsJobs` and `Core::on_https_done`.

1. `HttpsJobs::submit(request, id)` is called on the loop thread. On `kOk` the adapter has
   taken the request (it is moved from). On any other status the request is untouched.
2. **One job in flight.** While the worker holds a job, `submit` returns `kBusy`. The worker
   cannot be interrupted, so a job that was given up still occupies it until its transport
   call returns.
3. **The request body is moved to the adapter.** `HttpsRequest` is move-only. Its bytes are
   `Lease`s: loans of core-owned static buffers. The core must not write to a lent buffer.
   The loan ends when the `Lease` is destroyed, and the adapter destroys it on the loop
   thread only, after the worker has finished with it. The worker only ever reads the bytes.
4. **Completion.** The adapter calls `on_https_done(id, result, at)` on the loop thread
   only, after it has ended the loans. `result.reply` points into an adapter buffer and is
   valid for the length of the call. **The reply buffer belongs to the callback until it
   returns.** The callback may start the next job, and the worker still does not write that
   buffer before `on_https_done` has returned: a job started from inside the callback begins
   its work after the return, or receives into another buffer. Which of the two the adapter
   does is its own business. Until the Phase 1 review the worker could fill the buffer while
   the callback was still reading it (core review, finding 2).
5. **Cancel means the completion is dropped by id.** `vcore::HttpsSlot` holds the id of the
   job it is waiting for. Giving a job up (cancel, timeout, reset) forgets the id. A
   completion whose id is not the current one is counted and dropped. Ids are never reused,
   so a late completion after a reset or a timeout is harmless.
6. Results cross the thread boundary through a queue of depth one (FreeRTOS queue on
   esp32, a mutex-guarded flag and a condition variable on host). The job and the reply
   buffer are handed over with it: the loop thread writes the job only while the worker is
   idle, the worker writes the reply only while it runs and never during a completion
   callback (item 4). Nothing else is shared.
7. On esp32 the worker is a FreeRTOS task with a static 8 KB stack (it counts as static
   RAM) at priority 0, below the loop task, so it cannot take the CPU from the loop.
8. **There is no cancel call on `HttpsJobs`.** A job that was given up still holds the
   worker, and the buffers lent to it, until the worker lets it go. Two limits bound that:
   the I/O timeout of each transport call (`HttpsRequest::io_timeout_ms`, default 10 s) and
   the limit for the whole job (item 9). Cancel stays what item 5 says: the completion is
   dropped by id.
9. **Every job has a whole-job time limit: `HttpsRequest::job_timeout_ms`** (default 30 s,
   `kDefaultJobTimeoutMs`). It runs from the moment the worker takes the job and covers
   connect, handshake, write and read together. A job still running at its limit ends there
   with `kTimeout`, and the worker is free for the next job. The worker checks the limit
   between transport calls and cuts every wait to what is left of it. A request with a
   limit of 0 is refused with `kBadArgument`. Two times therefore belong to a job, and they
   are not the same thing: the deadline given to `HttpsSlot::start`, at which the core stops
   waiting, and `job_timeout_ms`, at which the worker stops working. The job limits of the
   timing contract (T-K06, T-F02) are meant for both. Three things are left for Phase 4
   (`plan-amendments-phase1.md` section G.5):
   - Nothing sets the limit per job kind yet. Every request has the 30 s default.
   - `io_timeout_ms` is not sized with it. One wait that stalls longer than the I/O timeout
     ends the job at the I/O timeout, before the job limit: with the defaults a reply that
     is 15 s late ends the job after 10 s.
   - On host every wait of the transport, the connect included, is cut to the I/O timeout
     and to what is left of the job, and that is tested. On esp32 the same is written with
     the socket timeouts of esp-tls and has never run.

Tests: `tests/native/test_https.cpp` (core side, scripted stub, the job limit among its
cases), `make tsan` (the adapter's real hand-off: a far end slower than the job limit and a
connect that is never answered must each end with a timeout from the worker), the stall tests
(section 12) with the scenario `gate_job_limit`, and the link self-test on host
(`components/README.md`).

## 3. Clocks

1. Every interval, deadline and timeout uses **64-bit monotonic milliseconds** (`vcore::ms_t`).
   It never wraps and never goes backwards: the core keeps the largest time it has been given.
2. The **wall clock is separate**: `Clock::wall()` returns seconds since 1970 and a `valid`
   flag. Nothing may use it to measure an interval. Code that needs the date must handle
   `valid == false`.
3. **No floating-point time** anywhere.
4. Inside the core, "now" is the time of the current entry point (`Core::now()`). The core
   does not read the monotonic clock itself, so a run is reproducible from its inputs.

## 4. Memory

1. **No heap.** The core does not call `new`, `malloc` or anything that does. `make test`
   checks the core's object files for allocator, exception and RTTI symbols (`noheap`).
2. **Every large buffer is static**, so the linker enforces the RAM cap. A large buffer is a
   file-scope static in a `.cpp`, or a member of an object that the adapter places in static
   storage. ESPHome 2026.10 constructs components in static arrays, so the hub and the
   `Core` inside it are static RAM and show up in the size gate.
3. **Fixed-capacity containers only** (`vc_bytes.h`): `ByteBuf<N>`, `FixedVec<T, N>`,
   `Ring<T, N>`. A full container reports `kOverflow` or `kQueueFull`. It never grows.
4. **Coroutine frames come from `FramePool`**: `VCORE_FRAME_POOL_BLOCKS` blocks (default 8)
   of 256 bytes on 32-bit targets and 768 bytes on 64-bit hosts. That is 2,048 bytes of
   `.bss` on esp32. The cap for the full config engine is set by measurement in Phase 5.
   A frame that does not fit, or an empty pool, is the ordinary error `kNoMemory`.
5. **Nothing large or borrowed lives in a coroutine frame**: no buffers, no references, no
   capturing lambdas (rules in section 6).
6. `ByteView` is a pointer and a length that the callee may use only until it returns.
7. **The static RAM estimate has one home**: `ha-surface.md` section 11.3 carries the
   running sum for the example build, and `plan-amendments-phase1.md` carries the figure
   that goes into the plan. Two items of this package are static and were on the heap, or
   absent, in spike A's model: the HTTPS worker stack with its task block (8,536 bytes,
   Deviations item 8) and the coroutine frame pool (2,072 bytes). The 144,000 byte gate was
   set with that stack on the heap (`docs/phase0/A-size-ram-ballast.md`, "Where the ballast
   put things"). How the gate should read now was ruling R-45. It was settled by default on
   17 Dec 2026: the gate is 152,500 bytes with the stack static. On 19 Dec 2026 the gate was
   restated from the heap measured on the real board on 18 Dec 2026 (record not published): the
   heap is 331,952 bytes less static RAM; the platform and the API take about 54 KB at their
   worst; one TLS session takes about 30 KB; at least 40 KB must stay free at that moment.
   That allows static RAM up to about 208,000 bytes. The gate is **170,000 bytes**, for
   margin (`tools/size_gate.py`, `MAX_STATIC_BYTES`). Capture slots stay at 16,384 bytes.

## 5. Error handling

1. No exceptions and no RTTI (`-fno-exceptions -fno-rtti`). The ESPHome host build has RTTI
   on. Nothing may depend on it.
2. A function that can fail returns `vcore::Status`, or `Result<T>` when it also returns a
   value. `Result` is `[[nodiscard]]`.
3. **Every Python `raise` becomes one `Status` value.** `Status` is one list for the whole
   core. Later packages append to it and add the name in `vc_result.cpp`. The list is
   append only: a value is never reused or reordered. As it stands in
   `components/visonic_core/vc_result.h` on 17 Dec 2026:

   | Value | Meaning | Added by |
   |---|---|---|
   | `kOk` | success | skeleton |
   | `kTimeout` | a wait ran out of time | skeleton |
   | `kCancelled` | the caller gave the operation up | skeleton |
   | `kNoMemory` | no coroutine frame was to be had | skeleton |
   | `kQueueFull` | a fixed-capacity queue or table is full | skeleton |
   | `kOverflow` | the bytes do not fit the buffer they were meant for | skeleton |
   | `kBadArgument` | the caller broke the function's stated limits | skeleton |
   | `kBusy` | the resource is in use: try again later | skeleton |
   | `kLinkDown` | the transport cannot carry anything right now | skeleton |
   | `kRefused` | a guard said no | skeleton |
   | `kBlank` | store: nothing was ever written under this key | skeleton |
   | `kCorrupt` | store: the record is there and fails its own checks | skeleton |
   | `kOldVersion` | store: a sound record of an earlier layout version | skeleton |
   | `kFailed` | the other side reported an error that has no closer match | skeleton |
   | `kNoMap` | settings: this build holds no map for the panel's type and revision | `vc_map` |
   | `kNotFound` | settings: no setting, device or device class by that key, id or number | `vc_map` |
   | `kSecret` | settings: a code or another secret. It is never read out, shown or logged | `vc_map` |
   | `kDeviceRecord` | settings: part of a device record. Enrol or remove the device instead | `vc_map` |
   | `kBadValue` | settings: a value the map does not allow, or bytes of the wrong size | `vc_map` |
   | `kNotSupported` | settings: a type that cannot be decoded, or cannot be written | `vc_map` |

   The six settings values came with the settings table module `vc_map`. They are the
   core's side of the action error codes `no_map`, `unknown_key`, `sensitive`, `read_only`
   and `invalid` (`ha-surface.md` section 7.3). Which maps to which is fixed in Phase 6.
4. **Every Python `finally` becomes a guard**: an object constructed before the side effect
   it undoes, whose destructor is synchronous, cannot fail, starts nothing and calls no user
   code. Code after the last `co_await` is not cleanup.
5. A `switch` over an enum has no `default` (`-Wswitch-enum -Werror` in the native builds).

## 6. Coroutines

**The hard line.** A coroutine is only for an operation that a caller starts, that ends with
one result, and that the Python writes as `await` after `await` with a `finally`. Today that
is the config engine. A role that lives as long as the firmware, or that must take any frame
at any time, is an explicit state machine: the line scheduler, the PowerLink master and its
receive handlers, the cloud connection role, the frame reader, the HTTPS policy.

| # | Rule | Enforced by |
|---|---|---|
| 1 | Only the awaitables in `vc_coro.h`: `Task<T>`, `SleepUntil`, `Event<T>::wait`. No "all of" or "first of" | review |
| 2 | Only the executor resumes a coroutine. No symmetric transfer. Timers and events post, the executor runs | the runtime; flat-stack test |
| 3 | Frames come from `FramePool`. The test target reports the largest request per toolchain and fails when it exceeds a block | `operator new` in the promise; pool tests |
| 4 | No memory is an error value. No root frame: the request is refused and nothing is sent. No child frame: `kNoMemory` goes up the chain and guards still run | pool exhaustion tests |
| 5 | Parameters are small values and pointers to storage the owner keeps: at most two pointers in size, trivially copyable. No reference parameters, except the object a member coroutine belongs to, whose class derives from `vcore::CoroOwner`. No lambda coroutines | compile error (`std::coroutine_traits` check in `vc_coro.h`); `make negcompile`; clang-tidy |
| 6 | No buffer or array local that lives across a `co_await`. Buffers belong to the owner | block size refuses the frame; review |
| 7 | A `Task` is awaited in the statement that creates it. Nothing is detached except a `Root` held by an `OpTable` slot | `Task` can only be awaited as a temporary; `make negcompile` |
| 8 | Cleanup is a guard (section 5.4) | cancel sweep |
| 9 | Cancel is destruction, by the `OpTable`, between steps. A request starts from a timer event | `OpTable`; cancel sweep |
| 10 | Every `co_await` of a `Task` or an `Event` gives a `Result`, checked before anything else is done | `[[nodiscard]]`; review |
| 11 | Each `co_await` is its own statement or the condition of a `while`. Not inside `?:`, `&&`, a call argument or a braced initialiser | review |
| 12 | Each ported coroutine names its Python `file:line` and keeps the Python's statement order | review |
| 13 | Every operation gets the cancel sweep and the at-rest check, under the sanitizers and under the embedded GCC in QEMU | `tests/native/vt_sweep.h` |

`Event<T>` carries a value of at most 8 bytes to one waiter. `signal` with no waiter drops
the value. A second waiter on the same event gets `kBusy`, delivered through the executor like
every other result (section 1.5).

**An `Event` cannot be destroyed with a waiter and leave it hanging.** When an event is
destroyed while a coroutine waits on it, that wait ends with `kCancelled` through the normal
post, and the waiter never touches the dead event again. The order of members in an owner can
therefore not turn a cancel or a timeout into a use after free. Until the Phase 1 review the
waiter kept a reference to the event and wrote to it after it was gone (core review, finding
3).

## 7. Interfaces (`vc_ports.h`)

| Interface | Shape | Notes |
|---|---|---|
| `Clock` | `now_ms()`, `wall()` | section 3. Only the adapter calls `now_ms()` |
| `Random` | `next_u32()`, helper `between(lo, hi)` | tests use a fixed sequence |
| `Store` | `read(key, out, len)`, `write(key, data, len)`, `sync()` | section 9 |
| `Log` | `text`, `number`, `frame(RedactedFrame)` | section 8 |
| `SerialPort` | `set_baud(baud)`, `transmit(bytes)`, `tx_idle()` | bytes arrive through `Core::on_bytes(dir, ...)`. `transmit` takes all the bytes or returns `kBusy`. With `-DVCORE_OBSERVER=1` the function does not exist, so observer firmware cannot contain a call to it. `set_baud` has one contract on every platform, below |
| `TcpClient` | `connect`, `send`, `close` | non-blocking. Events (`kConnected`, `kData`, `kClosed`) arrive through `Core::on_tcp`, never inside a call. The adapter is `TcpLink` (`va_tcp.*`): a connect that is not answered within 10 s is given up, `send` takes what the socket has room for and says how much, a close of its own is silent, and after any close a new connect works. On host it dials only a dotted address in 127.0.0.0/8. When to dial again is the cloud role's business in Phase 4 |
| `HttpsJobs` | `submit(request, id)` | section 2. `HttpsRequest` carries `io_timeout_ms` and `job_timeout_ms` |

**One `set_baud` contract.** `set_baud` is refused with `kBusy`, and changes nothing, while
the transmitter is not idle: while bytes that `transmit` has taken have not yet left the wire.
`tx_idle()` says whether it is, so the core can ask before it calls. A port that does not say
is never idle, and its caller then never changes rate. Asking for the rate the port is
already at is `kOk` at any time. Nothing makes the receive side safe: a byte that is arriving
while the rate changes is lost, so the caller changes rate at a quiet moment. The contract is the same on host
and on esp32, and the host model is as strict as the device: a rate change never overtakes
bytes that were handed over before it, and the mock panel reads a rate change that falls
inside the wire time of the previous frame as a garbled frame. Until the Phase 1 review the
two platforms disagreed. On host a `BAUD` record queued behind the waiting bytes, so a core
that called `set_baud` straight after `transmit` was right against the mock and would have cut
its own frame on the device, where the driver reconfigures at once (core review, finding 7).
The code is `vc_ports.h`, "THE RULE FOR CHANGING BAUD". `line-scheduler.md` section 7.3 says
how the scheduler uses it for the baud switch.

All seven are members of `vcore::Ports`, which the `Core` is built from: `clock`, `random`,
`store`, `log`, `serial`, `https` and, since 17 Dec 2026, `tcp`. `TcpLink` is in the hub and
is polled on every loop pass, but no role dials with it yet. It has run against real sockets
only in its own harness (`make tcp-link`), and on esp32 it is compiled and linked and has never
run.

The core has no default host, port or panel id. On host, the panel link refuses any
address that is not loopback before it makes a socket call (`vcore::is_loopback_ipv4`,
`va_serial_host.cpp`), and the HTTPS stand-in can only dial `INADDR_LOOPBACK`
(`va_https.cpp`). A build with a non-loopback address is run as a test (`make host`).

## 8. Logging

The `Log` interface has no function that takes bytes. A frame reaches a log only as a
`RedactedFrame`, and only `vcore::Redactor` can build one. In this package the single
factory is `Redactor::length_only`. Phase 2 adds the real redaction rules there.
`Log::frame` is deleted for every other type, so passing a buffer is a compile error
(`make negcompile`). Text and numbers are logged with `text` and `number`. Building a hex
string by hand and passing it to `text` is forbidden and is what the Phase 7 log scan is for.

The build refuses logger levels above DEBUG, UART debug on the panel UART and a
`stream_server` on the same UART (section 10).

## 9. Storage

1. A record is named by a `RecordId`. Its key is fixed: `0x56434F00 | id`. Keys do not
   depend on entity names, so renaming an entity cannot orphan a record.
2. A stored record is at most **255 bytes**: a 3 byte header (magic `0xA7`, layout version,
   payload length), the payload (at most 250 bytes) and a CRC-16 that also covers the key.
   The record does not lean on the backend for integrity. On the ESP32 the backend does
   have a check of its own, and it hides damage: item 10.
3. **The stored size of a key never changes.** ESPHome preferences on host and on esp32 only
   return a value whose stored length equals the requested length, so a record that changed
   size would read as blank. A layout that needs another size takes a new `RecordId`. The
   version byte covers changes that keep the size.
4. `load_record` returns one of four states: `kOk`, `kBlank` (never written), `kCorrupt`
   (bad magic, length or checksum, or a version newer than this firmware knows) and
   `kOldVersion` (sound, older layout; the bytes are returned for migration).
5. **Every record type states its default.** A type used with `load<R>` must provide
   `R::fallback(Status why)`. It does not compile without one. The default must be safe:
   - **allow flags fail closed**: blank, corrupt or old means every flag off;
   - **the enrolment set does not fail closed to "hide everything"**. Its default is
     "unknown", not "empty". Home Assistant deletes entities that disappear, so on an unknown
     set the firmware holds setup until the zone list has been read from the panel.
6. **Sync is explicit.** `save<R>` writes and then calls `Store::sync()`. Nothing is durable
   before `sync` returns `kOk`. On esp32 a sync writes flash on the loop thread and can
   take tens of milliseconds, which is over the 20 ms budget. Save at a quiet moment, never
   inside a panel session or an image stream. How long it really takes is unverified until
   hardware.
7. Codes and keys are never stored (safety rule S6).
8. A record struct has no padding and uses fixed-width integer fields (`uint8_t` for a
   flag, not `bool`). It is stored as it lies in memory. Every target is little-endian.

9. **The four records the firmware keeps are built** (`vc_records.h`, 17 Dec 2026):
   `zone_table` is `RecordId` 2, `msgid` 3, `baud` 4 and `login_budget` 5. 1 is the
   self-test record. Sizes, versions and defaults are in `INDEX.md` section 11. The header
   holds the records only: who writes each one, and when, comes with the role that owns it.
   Since the Phase 1 review there is a sixth, `store_mark`, `RecordId` 6 (item 10). A
   seventh, `job_marker`, is designed and not built: `options-and-state.md` section 6. It
   will be `RecordId` 7. Since the re-review there is an eighth, `first_boot`, `RecordId` 8
   (item 10), written by the first-flash step and never fresh by the firmware.
10. **A damaged or lost `login_budget` record means an empty bucket on the real store.** The
    four states of item 4 are what the core's own check can tell apart. The ESP32 backend
    cannot deliver all four: it verifies each entry itself, erases one that fails and reports
    it as never written, and a store that fails to open is erased whole (core review, finding
    8). So on the device "damaged" arrives as `kBlank`, and a rule that gives a blank budget
    record a full bucket would hand a boot loop with a failing store a login on every boot.
    The fix is two more records. `store_mark` (`StoreMarkRecord`, `RecordId` 6, 1 byte) is
    written once, after the first budget has been synced. `first_boot` (`FirstBootRecord`,
    `RecordId` 8, 1 byte) is the explicit first-boot marker: the first-flash step writes it
    fresh (`kFresh`) before the firmware first runs, the firmware never writes that value, and
    `save_login_budget` spends it (`kSpent`) once the first budget and the mark are durable.
    On host the first-flash step is `tools/first_boot.py` on the preference file. On the ESP32
    it is an NVS image flashed with the factory binary: designed, not built. Until it is, a new
    ESP32 starts with an empty bucket and gets its first token after one refill step (2 min).
    The budget is read only through `load_login_budget`, never by itself:

    | Budget record | `store_mark` | `first_boot` | Meaning | Bucket |
    |---|---|---|---|---|
    | sound | any | any | the count | as stored |
    | damaged, or another layout | any | any | unusable | empty |
    | missing | there, or damaged | any | the store held a budget and has dropped it | empty |
    | missing | missing | sound and fresh | a new device, marked at its first flash | full |
    | missing | missing | missing, damaged or spent | unknown: a store erased whole, one that cannot be opened, or a device nobody marked | empty |

    Read by itself the budget record has no "full": every fallback is an empty bucket. Until
    the re-review of 18 Dec 2026 the last row read as a new device with a full bucket, which
    was the verifier's dead-handle case and the boot loop with a failing store. It is closed:
    nothing the store has lost can make a full bucket, because only a record the firmware never
    writes fresh can. What is left is narrow: a reset after the first budget was synced and
    before the marker was spent, followed by the loss of both the budget and the mark, reads as
    new once more; that is only reachable from the first-flash state. The store double of the
    tests behaves as the real backend does, damage reading as blank, and gate G-N17 is tested
    against it and against the real host preference file (`tests/esphome/run_host.sh`).

Tests: `tests/native/test_store.cpp` with an in-memory store that copies the exact-length
rule, including blank, corrupt, truncated, old-version and wrong-key cases, and
`tests/native/test_records.cpp` for the four records.

## 10. Build layout

1. `components/visonic_core/` is a flat directory with no ESPHome includes. ESPHome copies
   only files directly in a component directory. `visonic` loads it with `AUTO_LOAD`.
2. Core options are compiler flags (`-DVCORE_OBSERVER=1`, `-DVCORE_FRAME_POOL_BLOCKS=n`),
   set with `cg.add_build_flag`. `cg.add_define` writes to `esphome/core/defines.h`, which
   the core does not include.
3. **Generated sources go to the top of the build's `src/` directory.** Measured in this
   package: a file that codegen writes under `src/esphome/components/visonic/` is deleted by
   ESPHome before the first compile, on host and on esp32dev. A file at the top of `src/`
   survives a second compile and is linked. `make layout-proof` repeats the experiment.
4. Three configurations, none a stand-in for another: the firmware flags
   (`-Os -fno-exceptions -fno-rtti`, xtensa GCC), the ESPHome host build (the machine's
   `g++`, no `-O`, RTTI on) and the native test builds (`tests/native/README.md`).
5. **The build rules are R1 to R22 of `yaml-schema.md` section 2, and all 22 are built**
   (17 Dec 2026), in final validation or in the schema. `safety-gates.md` section 5 says
   which are safety gates, and `components/README.md` has one line for each rule as built.
   `make validate` runs `esphome config` on every file in `tests/esphome/validate/`: each
   `bad-*.yaml` must be refused for its stated reason, and the target fails when a rule has
   no refused case or no accepted case. On the day they were built: 62 configurations
   refused, 25 accepted. R21 (core dumps to flash off, check m) and R22 (curve P-256 on when
   the cloud role is on) are also checked on the built sdkconfig by `make layout-proof`,
   R22 on the ELF as well. Two limits of what is built: R14 knows the default UART pins of
   the classic ESP32 only, so a logger moved to other pins by hand is not seen, and R6 does
   not apply on host, where there is no `api:`. There is no per-tag logger rule and none is
   needed (Deviations item 11). After the Phase 1 review four rules changed in
   `yaml-schema.md` and are being rebuilt: R5 and R19 (the built R5 saw only a component
   that names the UART with `uart_id`, and an observer build could still hold a transmit
   pin), R7 (the built rule required an OTA password, which in this ESPHome leaves plaintext
   uploads accepted) and R8.
6. On esp32 the component turns on `CONFIG_UART_ISR_IN_IRAM`, asks for esp-tls and turns on
   dynamic mbedTLS buffers. `make layout-proof` checks the built sdkconfig and the ELF.
7. **Build secrets reach C++ as data in one generated file, `src/visonic_secrets.cpp`**, and
   never as a compiler flag (safety rule S6): the two codes, the panel id, the cloud
   encryption key and the capture token. Each is taken out of the checked configuration as
   soon as its shape has been checked, and `(hidden)` stands in its place, so nothing that
   ESPHome prints or writes from the configuration can hold it. `make secrets-proof`
   generates host and esp32dev twice with two sets of made-up secrets: only that one file
   may differ, and a planted leak must be found. The build directory and the images hold
   the codes. What the proof does not look at (security review, finding M7): anything
   compiled (objects, the ELF, the images, the map), `.esphome/storage/`, a refused
   configuration, the three secrets that are the same in both sets (API key, Wi-Fi
   password, OTA), and the compiler cache of a plain `esphome` build. So it shows that
   generated sources keep the five secrets in one file, not that no build output holds them.

## 11. The host panel link

On host the panel link is a TCP connection from the firmware to `127.0.0.1`, because the
stock host UART cannot change baud. Serial bytes can take any value, so the stream is a
sequence of records, the same in both directions:

```
record  := type (1 byte) length (2 bytes, big-endian) payload (length bytes)
0x01 DATA   payload: 1 to 1024 serial bytes
0x02 BAUD   payload: 4 bytes, big-endian baud rate
```

The firmware is the TCP client. It redials every 500 ms while the link is down. It sends
`BAUD` once when the link comes up (the rate it is at) and again whenever the core calls
`set_baud`. Only the firmware sends `BAUD`. A `BAUD` record states the rate of the master's
own UART. It does not move the panel, which changes rate only on the set-baud command in a
`DATA` record and acknowledges at the old rate. Only 9600 and 38400 are legal. The peer (the
mock panel) paces its bytes at the panel's own rate. If the two rates differ, each side reads the other
as noise (`mock-panel.md` section 5.2). A `DATA` record may carry any
number of bytes from 1 to 1024 and record boundaries mean nothing: the stream of `DATA`
payloads is the serial stream. A receiver skips a record of a type it does not know: the
mock sends a type `0x7E` note before it closes the link, and the firmware skips it. A
length above 1024 is a protocol error and the link is closed. The mock measures the gaps
between the master's frames from the arrival of each `DATA` record, so the adapter writes
one frame per record.

`tools/mock_panel` must speak this framing. `tests/esphome/loopback_peer.py` is a small
working peer.

## 12. The stall test (Phase 1 gate)

| Form | What runs | Pass condition |
|---|---|---|
| Native, virtual time (`tests/native/test_stall.cpp`) | The serial stub streams at 38400 baud into a 2048 byte ring model while an HTTPS job is outstanding for 5 s and for 15 s. The core's chunk consumer acknowledges each chunk | zero bytes dropped, every ack within 100 ms plus one tick, no entry point over its work budget |
| Native negative control | The same with the job run inline: the clock moves 5 s with no loop pass | the test detects dropped bytes. If it did not, `make test` fails |
| Host, real threads (`make stall-host`) | The worker thread sleeps 5 s inside a job while `loop()` consumes a paced byte stream | largest gap between ticks under 50 ms, zero dropped, the job completes |
| Host negative control | The same with the job run on the loop thread | the run must report FAIL with a gap of about 5000 ms |
| Host, against the two real mocks (`make stall-gate`, `tests/e2e/README.md`), since 17 Dec 2026 | The mock panel streams a camera capture at 38400 baud while an HTTPS job is outstanding against a mock cloud that starts its TLS handshake 5 s or 15 s late, or holds its reply back as long. One more scenario lets the job reach its whole-job limit | every byte counted at the adapter and in the core, largest gap between loop passes under 50 ms, no rule of the mock panel broken, the job ended as the scenario says, the mock cloud found nothing wrong. Since Phase 7 no attempt is set aside: the loop thread runs in the real-time class and every attempt counts, and two planted 80 ms stalls must fail (`docs/design/phase7-report.md` section 1) |
| Negative control of that gate (`gate_inline_control`) | The same with the job on the loop thread | FAIL in the host program |

## Measured in this package (17 Dec 2026)

`make check` from clean, on this machine, 4 min 42 s. ESPHome 2026.10.2, ESP-IDF 5.5.6, xtensa and riscv32 GCC
14.2.0, Homebrew LLVM 22.1.8, Apple clang 21. Nothing ran on a device.

| What | Result |
|---|---|
| Native suite, sanitizers | 84 tests, 7,452 checks, 0 failures |
| Native suite, ESPHome host flags | 84 tests, 7,452 checks, 0 failures |
| Native suite, riscv32 GCC under QEMU | 83 tests, 7,440 checks, 0 failures (the one test that reads a file is left out) |
| Native suite, observer mode | 77 tests, 5,157 checks, 0 failures. No `transmit` symbol in the binary |
| Must-not-compile probes | 11 probes, refused by clang and by GCC for the stated reason |
| Mutation check | 24 planted mistakes, 24 caught. The first run caught 22 and showed two holes in the HTTPS tests, now closed |
| Build rules | 13 configurations refused for the stated reason, 10 accepted |
| Observer builds, host and esp32dev | no transmit function in either. The master builds have them |
| esp32dev skeleton, app image | 811,520 bytes: 44.2% of the 1,835,008 byte slot (limit 85%) |
| esp32dev skeleton, static RAM | 57,084 bytes: 31.6% of the 180,736 byte segment (limit 144,000). `.data` 15,716, `.bss` 41,368 |
| of which this package | HTTPS worker stack 8,192 and its task block 344, coroutine frame pool 2,072, the rest of the hub and core about 1 KB |
| Largest coroutine frame (the self-test operation, four waits) | 200 bytes on xtensa and on riscv32 GCC `-Os`. 184 on LLVM `-O1`. 296 on the host build without `-O` |
| Stall test, native, 5 s and 15 s | 0 bytes dropped, worst ack 14 ms after its chunk (limit 116), at most 62 bytes per loop pass |
| Stall test, native negative control | detected: 9,216 of 11,264 bytes dropped, worst ack 4,882 ms |
| Stall test, host threads, 5 s | PASS. Largest gap between ticks 22 to 36 ms over six runs on a busy machine (limit 50), 0 dropped, 159 of 159 acks, longest loop pass under 1 ms |
| Stall test, host negative control | FAIL as required: tick gap about 5,020 ms, about 17,160 bytes dropped |
| Generated sources | under `src/esphome/` deleted before the first compile, at the top of `src/` kept and linked, on host and on esp32dev |

The ESPHome host loop ticked every 17 to 18 ms here, not every 16 ms. "One tick" in a
real-time pass condition should be read as 20 ms.

The table above is the record of the core package and is left as it was measured. The
packages that closed Phase 1 on the same day moved some of its figures. The last full
`make check` took 8 min 32 s on a busy machine. The esp32dev image is 853,936 bytes (46.5% of
the slot) and static RAM is 57,244 bytes, against a gate of 152,500 (ruling R-45). The build
rules are 62 configurations refused and 25 accepted. The stall test also runs against the two
real mocks (section 12). `plan-amendments-phase1.md` section G has the closing figures and who
measured them.

## Deviations

Where this part of the work did not do what the plan, G0 section 2, spike E or the task
description say, and why.

1. **The adapter orders input before `tick`, not the core.** The plan lists entry points
   and G0 says frames are handled before timers "inside one tick". Here input is handled
   in its own entry point, at once, and `tick` runs timers. The core guarantees its half
   (timers run only in `tick`, re-entry is refused). The adapter guarantees the other half
   by calling in the fixed order. The effect is the same and there is no second buffer of
   received bytes inside the core.
2. **A work budget was added.** Spike E's executor ran until nothing was ready, and
   `run_due` until nothing was due. Both are now capped per entry point (32 coroutine
   steps, 16 timers) and the rest runs in the next tick. Without a cap, an operation that
   never waits, or a timer that re-arms itself, would hold the loop for as long as it
   liked. The 20 ms wall-time figure itself is only measured on host.
3. **The core never reads the monotonic clock.** `Clock::now_ms()` exists for the adapter.
   The core takes time from its entry points (section 1.10 is the consequence).
4. **Coroutine rule 5 is stricter than spike E and is enforced by the compiler.** Every
   lambda coroutine is refused, not only capturing ones. A value parameter may be at most
   two pointers in size. A reference is allowed only to a `CoroOwner`. clang-tidy stays as
   a second line of defence for coroutine types that lack the check.
5. **Lifted from spike E without `Mutex`, `Gate` and `Inbox`/`Expect`.** They belong to the
   config engine and nothing here uses them. `Event<T>` is the generic wait: it has no
   predicate and carries at most 8 bytes. Phase 5 needs a reviewed frame-level expect
   (spike E's `Inbox`, with its 266 byte copy of the matched frame owned by the engine) and
   a way to run one operation after another (spike E's `Mutex`). Today two operations in
   the `OpTable` run side by side.
6. **`HttpsJobs` has no cancel.** The task description says "cancel means the completion is dropped by
   id", and that is all cancel can mean: a blocked TLS call cannot be interrupted. So cancel
   lives in `HttpsSlot` only. A given-up job keeps the worker busy and its buffers on loan
   until the transport returns (section 2.8). Phase 4's film design must allow for a
   capture file that stays locked for up to the I/O timeout after a cancel. (Since the
   closure package of 17 Dec 2026 the worker also ends a job at its `job_timeout_ms`,
   section 2.9, so the lock lasts to that limit at most.)
7. **"Request body moved to the adapter" is a loan, not a copy.** A copy would need a
   second buffer the size of a capture file. `HttpsRequest` is move-only and carries
   `Lease`s into core-owned buffers.
8. **The worker's stack is static** (8 KB of `.bss`), not taken from the heap by
   `xTaskCreate` as in spike A. It then counts in the static RAM gate and task creation
   cannot fail. Its priority is 0, below the loop. Spike A used 5, above the loop, which on
   hardware would let a handshake's CPU work delay the loop.
9. **Store: an old record of another size reads as blank, not as "old version".** ESPHome
   preferences return nothing when the stored length differs. So the stored size of a key
   is fixed for life, `kOldVersion` only covers layouts of the same size, and a layout that
   needs another size takes a new `RecordId` (section 9.3). A record written by newer
   firmware reads as corrupt.
10. **The log's `text` function takes a C string.** The compiler stops a buffer being
    passed as a frame. It cannot stop someone formatting bytes into a string first. The
    Phase 7 log scan stays necessary. `RedactedFrame` can only carry a length until Phase 2
    adds the redaction rules.
11. **Build rules.** No per-tag logger check: ESPHome itself refuses a per-tag level above
    the global level, so the check could never fire. Two rules were added (UART ring
    sizes), because without a transmit ring `transmit` cannot be non-blocking and without a
    2048 byte receive ring the stall figures do not hold. `CONFIG_UART_ISR_IN_IRAM` is set
    by the component, not checked (spike A section 13 item 8).
12. **The local-only guard covers this component's own sockets.** The panel link checks
    its address before `socket()`. The HTTPS stand-in dials `INADDR_LOOPBACK` and ignores
    the request's host name. Sockets that stock ESPHome opens are outside the adapters, as
    B2 found: host YAMLs here have no `api:`, and `run_host.sh` checks every run with
    `lsof` and runs it inside `net_fence`. Plan contract 6 says a non-loopback config
    "exits before any socket call". Here the adapter refuses the address, logs an error
    and makes no socket call, and the program keeps running with no panel link. Stopping
    the whole program is ESPHome's business, not an adapter's.
13. **The wall clock is the system clock** with a "has it been set" test (after November
    2023), not a reference to an ESPHome time component. Any time platform sets the system
    clock, so no option is needed.
14. **`set_baud` on esp32 uses `apply_settings_live()`.** It keeps the driver's receive
    ring and loses the bytes inside the hardware FIFOs at that instant. It needs the
    native ESP-IDF UART class. Never run.
15. **A receive overflow is not observable on esp32.** ESPHome's UART API does not report
    dropped bytes. On the target the only signals will be checksum failures in the frame
    reader. The ring-size rule and the stall test are what stand in front of it.
16. **The stall test streams to a stand-in.** There is no frame reader or image path yet,
    so "image ACK on time" is a two byte token per 128 byte chunk from a consumer in
    `vc_selftest.*`. The host form feeds the core from a generator with the ring model,
    not from a UART. Re-point both at the real image path in Phase 3.
17. **`make test` is the native suite only.** The ESPHome builds, the host runs, the build
    rules, the size gate, the observer builds and the mutation check are separate targets,
    and `make check` runs everything. A full `make check` takes about six minutes.
18. **Frame pool: 8 blocks of 256 bytes on 32-bit, provisional.** A coroutine with four
    waits is already 200 bytes under GCC. Phase 5 must measure and will probably need
    larger blocks (384 bytes would cost 1 KB more).
19. Unchanged from spike E and still open: coroutine code compiled for xtensa has never
    run. clang folds a child's frame into its parent's when it optimises and GCC does not,
    so pool use differs between the test compilers and the firmware's.

## Changed in consolidation

End of Phase 1, 17 Dec 2026. Nothing in "Measured in this package" or in "Deviations" was changed.

| Where | Before | Now | Why |
|---|---|---|---|
| Section 11 | "A `BAUD` record applies to both directions from that point in the stream. The peer paces its bytes at the current baud." | A `BAUD` record is about the master's UART only. The panel changes rate only on the set-baud command | `tools/mock_panel` is built and tested that way (`mock-panel.md` section 5.2), and the host adapter only ever sends the record. Read the old way, a firmware that sent `BAUD` without the command would still see a working link |
| Section 2, item 9 | not there | no whole-job time limit in `HttpsJobs` | `film-streaming.md` section 8 assumed one. Deviations item 6 already said a given-up job holds its slot |
| Section 4, item 7 | not there | where the static RAM estimate lives, and the two static items spike A did not count | the estimate in `ha-surface.md` left them out |
| Section 10.5 | listed the built rules only | says which rules of `yaml-schema.md` are built and which are not | R21 (core dumps) was asked for by two documents and is in neither build |

### After the design answers and the settings table package, 17 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| Section 11 | "**A `BAUD` record is about the master's UART only**: it says the rate of that UART, for both its directions, from that point in the stream. It does not change the panel. The panel changes its own rate only when it accepts the set-baud command inside a `DATA` record, as on a real wire" | "A `BAUD` record states the rate of the master's own UART. It does not move the panel, which changes rate only on the set-baud command in a `DATA` record and acknowledges at the old rate. Only 9600 and 38400 are legal" | the wording asked for by the settings table package. It adds that the acknowledgement leaves at the old rate and which rates are legal, as the mock panel has it |
| Section 5, item 3 | no list of `Status` values | the twenty values, six of them added with `vc_map` | the list grew, and the documents named only ten of them |
| Section 4, item 7 | the gate "is ruling R-45" | settled by default: 152,500 | no answer was given |
| Section 10.5 | rules R1 to R21 | R1 to R22. R22 is the P-256 check | the TLS probe of 17 Dec 2026 (mock-cloud.md; record not published) |

### After the closure packages, 17 Dec 2026

The firmware closure package (build rules, secrets, TCP adapter, store records, trace walker,
live runner, stall gate against the mocks) changed no design document. These sections were
brought up to what it built, from `components/README.md`, `tests/native/README.md` and
`tests/e2e/README.md`. "Measured in this package" and "Deviations" are still the core package's
record: one dated sentence was added to Deviations item 6 and one paragraph under the table.
Deviations items 16 and 17 are overtaken in part: the stall test also runs against the real
mocks, still with a stand-in for the frame reader and the image path, and a full `make check`
takes 8 min 32 s.

| Where | Before | Now | Why |
|---|---|---|---|
| Section 2, item 8 | "The transport's own I/O timeout ... is what bounds that" | two limits bound it: the I/O timeout and the whole-job limit | `HttpsRequest::job_timeout_ms` |
| Section 2, item 9 | "There is no whole-job time limit in the interface ... Phase 4 must either add a deadline for the whole job to `HttpsRequest`, or size `io_timeout_ms`" | every job has one, default 30 s, 0 refused. Left for Phase 4: a limit per job kind, sizing the I/O timeout with it, and a first run on esp32 | built on 17 Dec 2026. `make tsan`, `tests/native/test_https.cpp`, `gate_job_limit` |
| Section 7, `TcpClient` | "No adapter yet" | the adapter `TcpLink`, and `tcp` as a member of `Ports` | `va_tcp.*`, `make tcp-link`, `tests/native/test_tcp.cpp` |
| Section 9, item 9 | not there | the four records and their `RecordId` numbers | `vc_records.h`, `tests/native/test_records.cpp` |
| Section 10, item 5 | "Built: R1, R2, R3, R4, the `stream_server` half of R5 and the two ring sizes of R13. Not built yet: the rest" | all of R1 to R22 are built, with a refused and an accepted case for each | `make validate`, `make layout-proof` |
| Section 10, item 7 | not there | how build secrets reach C++ | `make secrets-proof`. Asked for by R-03 |
| Section 12 | four forms of the stall test | two more rows: the gate against the two real mocks and its negative control | `make stall-gate` |

## 13. The sensitive-setting gate

The settings table module `vc_map` holds the one test for "this setting, or this address
range, is secret": the 16 sensitive indexes and the sensitive address ranges of the panel's
memory, the download code and every user and installer code among them. Gates G-K02, G-K03,
G-K05 and G-C24 of `safety-gates.md` rest on it. After the Phase 1 review (core review,
finding 6) it has two properties that it did not have.

1. **The gate is total.** It gives an answer for every input, and whatever it cannot place is
   secret. That covers a range that runs past the top of the panel's 16 bit address space, an
   address above it, a length of zero, and a panel for which the build holds no map. It never
   answers "not secret" because it did not know. Until the review a read that addressed the
   same memory another way, from above 0x10000 or across the top, was passed.
2. **A lookup needs a capability from the gate.** The address of a setting, and a page of
   settings, can be had only through a value that the gate hands out once it has ruled. A
   caller cannot reach a secret setting's address by looking the setting up by key, id or
   name and reading a field. A listing leaves secret settings out unless the caller holds the
   capability for them. A lookup that fails yields a setting that reads as secret, never a
   null that the next call dereferences.

In the code the capability is `SecretPass`. It has no public constructor, and
`SecretGate::grant(Reason)` is the one place that hands one out. Every call names its reason,
so every place in the firmware that reaches a secret is one line that can be searched for,
and `make negcompile` fails when a file that is not on its list asks. Today there is one
reason, `kTableCheck`: the table checks itself and nothing leaves the function that asked. A
new reason is added there and nowhere else, with the gate of `safety-gates.md` that allows
it. Phase 4 will need exactly one: the cloud's own code read, in a build with
`cloud.allow_code_reads` on (gate G-C24). The config engine never gets one. The gate treats
panel memory as 16 bits wide (`kMapAddressSpace`), and an index past 16 bits as secret
(`map_gate_index`).

## 14. Open points that another document settles

Two rulings that this package's code will have to follow are open on 18 Dec 2026. Both are
being settled in `parity.md`, by the package that owns the judge of a replay.

| Point | The question | Where it stands here |
|---|---|---|
| Acknowledgement causality | How the judge ties each acknowledgement to the frame it answers, how early one may be and how late (harness review, finding M3). A window that is open on the early side passes a master that acknowledges before the frame has arrived | `line-scheduler.md` section 3 states the two properties the firmware has in any case: never before the last byte of the frame, never more than are owed |
| Damaged frames | Whether a known frame type with a bad checksum is acknowledged, and what a damaged image file must not be answered with (harness review, finding M4, design review, finding 13). pyvisonic acknowledges the frame. The config engine's link does not | `line-scheduler.md` section 2, step 2: acknowledged, as runs live. Ruling R-33, settled 18 Dec 2026; unverified until the bench capture. A damaged image file: `parity.md` D20 |

### Changed after the Phase 1 review, 18 Dec 2026

The core review (`docs/reviews/phase1/core.md`) found faults in three primitives and four
contracts. The code is being fixed by the code package at the same time. This table brings the
contracts into line with those fixes, with the names the code package had landed by the end
of the pass: `tx_idle()`, `store_mark`, `SecretPass` and `SecretGate`. "Measured in this package" and "Deviations" are left as
the record of the core package.

| Where | Before | Now | Why |
|---|---|---|---|
| Section 1, item 5 | the budget counts "coroutine steps" | every resumption goes through the executor and counts | core review, finding 1: a `kBusy` retry loop ran 50,000,000 times inside one step |
| Section 2, items 4 and 6 | the reply "is valid for the length of the call", and the callback may start the next job | the buffer belongs to the callback until it returns | core review, finding 2 |
| Section 6, `Event` | "A second waiter on the same event gets `kBusy` at once" | through the executor. An event destroyed with a waiter ends the wait with `kCancelled` | core review, findings 1 and 3 |
| Section 7, `SerialPort` | `set_baud(baud)`, `transmit(bytes)` | one `set_baud` contract, and `tx_idle()` | core review, finding 7 |
| Section 9, item 2 | "The backend has no integrity check of its own" | the ESP32 backend has one, and it hides damage | core review, finding 8 |
| Section 9, item 10 | not there. `INDEX.md` section 11 had "blank: full. Corrupt: empty" | a damaged or lost budget record is an empty bucket on the real store. The record `store_mark` tells a lost budget from a new device | the same |
| Section 13 | not there | the gate is total, and a lookup needs a capability: `SecretPass` from `SecretGate::grant` | core review, finding 6 |
| Section 14 | not there | the two open points that `parity.md` settles | harness review, findings M3 and M4 |

Named by the core review and left to the code package, because each is a choice inside the
adapter and not a rule that other documents build on: a ticket of one byte is reused after 255
operations (minor 10). A reply over 512 bytes is cut and reported `kOk` (minor 13). An I/O
timeout is `kTimeout` on host and `kLinkDown` on esp32 (minor 14). A timeout of 2^31 ms or
more is no timeout (minor 12). `PrefStore` has eight slots and no log line when they run out
(minor 17). Phase 4 must not build a retry rule on any of these before they are settled.

### Changed after the re-review, 18 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| Section 9, items 4 and 10 | a store that lost both records read as a new device, full bucket, stated as a limit | empty, unless the explicit first-boot marker `first_boot` (`RecordId` 8) says new | re-review, core finding 8 |
