# Components

Two ESPHome components make the firmware. The contracts they follow are in
`docs/design/core-contracts.md`. Read that first.

| Directory | What | Rules |
|---|---|---|
| `visonic_core/` | the portable core, namespace `vcore`, files `vc_*` | C++20. No ESPHome include, no heap, no exceptions, no RTTI. Flat directory |
| `visonic/` | the ESPHome adapter, namespace `esphome::visonic`, files `va_*` and `visonic_hub.*` | the only code that includes ESPHome headers. Flat directory |

`visonic` loads `visonic_core` with `AUTO_LOAD`. A device YAML names only `visonic:`. Both
directories must stay flat: ESPHome copies only the files directly in a component directory.

## The core, file by file

| File | What |
|---|---|
| `vc_config.h` | build flags and caps: observer mode, frame pool size, work budget per entry point |
| `vc_result.h/.cpp` | `Status`, `Result<T>`, `status_name` |
| `vc_time.h` | `ms_t` (64-bit monotonic milliseconds), `WallTime` |
| `vc_bytes.h` | `ByteView`, `ByteBuf<N>`, `FixedVec<T, N>`, `Ring<T, N>` |
| `vc_timers.h/.cpp` | intrusive `Timer`, `Timers`, and the core's "now" |
| `vc_coro.h/.cpp` | `FramePool`, `Executor`, `Root`, `Task<T>`, `SleepUntil`, `Event<T>`, the parameter rule |
| `vc_ops.h/.cpp` | `OpTable`: tickets, start from a timer, cancel, completion |
| `vc_log.h` | `Log`, `RedactedFrame`, `Redactor` |
| `vc_ports.h/.cpp` | the interfaces: `Clock`, `Random`, `Store`, `SerialPort`, `TcpClient`, `HttpsJobs`, `Lease`, `HttpsRequest`. `is_loopback_ipv4` |
| `vc_store.h/.cpp` | records over the raw store: version, checksum, stated default |
| `vc_records.h` | the four records the firmware keeps: `zone_table`, `msgid`, `baud`, `login_budget`, each with its default for a blank or damaged store |
| `vc_https.h/.cpp` | `HttpsSlot`: one job in hand, completions taken by id |
| `vc_selftest.h/.cpp` | the self-test operation, the stall test's stream consumer, one job, one store round trip, the TCP echo run |
| `vc_map.h/.cpp` | the settings table: lookup, the gate for codes, values to bytes and back, an option by its name |
| `vc_bearer.h/.cpp` | `BearerPolicy`: Wi-Fi or LTE for the control centre's traffic, and when to move |
| `vc_lte_guard.h/.cpp` | what may cross the LTE link, and the resolver's messages |
| `vc_core.h/.cpp` | `Core`: the entry points and `tick` |

## The adapter, file by file

| File | What |
|---|---|
| `__init__.py` | schema, the build rules (final validation), code generation, sdkconfig |
| `visonic_hub.h/.cpp` | the component. `loop()` is one loop pass: clock, input, tick |
| `va_basics.h/.cpp` | `EspClock`, `EspRandom`, `EspLog` |
| `va_store.h/.cpp` | `PrefStore` over ESPHome preferences |
| `va_serial.h`, `va_serial_esp32.cpp`, `va_serial_host.cpp` | `UartSerial` on esp32, `TcpSerial` on host |
| `va_https.h/.cpp` | `HttpsWorker`: the worker thread or task, the stand-in transports, the whole-job time limit |
| `va_tcp.h/.cpp` | `TcpLink`: the TCP client. POSIX sockets on host (loopback only), lwIP sockets on esp32 |
| `va_lte.h/.cpp` | `LteLink`: the LTE link on ESPHome's `modem:`, with the guard on its interface. Built by `cloud: lte:` (`docs/lte.md`) |
| `va_selftest.h/.cpp` | host only: the stall test on real threads, the link and panel self-tests, the stall gate's stand-in |

## Configuration

The schema is `docs/design/yaml-schema.md` section 3, as far as the build rules need it.
An option whose feature belongs to a later phase is checked and recorded in the build
summary, and nothing reads it yet.

```yaml
visonic:
  uart_id: panel_uart      # esp32: required. The UART the panel is on
  mode: master             # or observer: the transmit function is compiled out
  panel:
    type: powermaster_30
    maps: [pmax_8_63]
    map_variant: full
    download_code: !secret visonic_download_code   # required unless observer. 4 hex digits
    user_code: !secret visonic_user_code           # required unless observer. 4 digits
    panel_id: !secret visonic_panel_id             # required when cloud.enabled. 6 hex digits
    baud: auto
  boot: {hold: 20s, hold_zone_list: 90s}
  zones: {slots: 36}
  captures:
    slots: 2
    slot_size: 16384
    endpoint: {enabled: false, port: 8080, token: !secret visonic_capture_token}
  home_assistant: {allow_arm: false, allow_disarm: false, allow_bypass: false, allow_mute: false,
                   allow_panic: false, allow_siren: false, allow_capture_request: false}
  cloud: {enabled: false, dry_run: false, host: ..., port: ..., https_port: ..., tls_verify: none,
          allow_arm: false, allow_write: false, allow_download: false, allow_images: false,
          allow_code_reads: false, allow_mute: false}   # the last two gate nothing until Phase 4
  config: {enabled: false, allow_write: false, allow_enrol: false}
  advanced: {bench: true, ack_policy: spaced, image_ack: two_step}   # bench work only
  # host only:
  host_serial: {address: 127.0.0.1, port: 6570}
  https_stub_port: 6571
  self_test: true
```

Not in the schema yet, each with its phase: `zones.entities` and the other zone options,
`cloud.keepalive_path`, `film_path`, `module`, `start_id`, `session_keepalive` and
`film_connection`, `config.entities`, the other `captures` options, `actions`,
`diagnostics`, `entities`, `timing`.

### Build rules

Every rule of `docs/design/yaml-schema.md` section 2 is enforced, in final validation or
in the schema. `tests/esphome/validate/` holds an accepted and a refused YAML for each,
tagged with its rule, and `make validate` fails when a rule has no case on either side.

| Rule | Refused when |
|---|---|
| R1 | `api` has a `reboot_timeout` other than `0s` |
| R2 | `wifi` has no `reboot_timeout` written in the YAML |
| R3 | the logger level is above DEBUG |
| R4 | the panel UART has `debug:` |
| R5 | anything else names the panel UART: a component (`uart_id:`), the stock action `uart.write` (`id:`), or a lambda (by `id(...)` or by its bare name); or the panel UART sets `allow_other_uses` on a pin, so that a second UART (with `debug:`, or a `stream_server`) could share it |
| R6 | `api` has no `encryption: key:` (not on host) |
| R7 | the `ota` entry of platform `esphome` has no `encryption:` block. With one the firmware refuses a plaintext upload. Its key is the API key: ESPHome keeps one key per device, so whoever holds the API key can update the firmware |
| R8 | two of the API key, the capture token and an OTA password (where one is still written, for the install that migrates a device) are the same value |
| R9 | `api` lacks `custom_services: true` or `homeassistant_services: true` |
| R10 | `captive_portal`, `web_server`, `esp32_improv`, `improv_serial`, or `ap` under `wifi` is present. Also refused with R1 and R2: `mqtt` with a `reboot_timeout` other than `0s`, and `deep_sleep` |
| R11 | retired |
| R12 | `esphome: friendly_name:` is not set |
| R13 | the panel UART is not 9600 baud 8N1, or its receive ring is under 2048 bytes, or (not for an observer) its transmit ring is under 512 |
| R14 | the serial log goes out on the pins of the panel UART, or the panel UART is on GPIO1 (the boot ROM prints there at every reset, logger or not) |
| R15 | the framework on esp32 is not esp-idf |
| R16 | `visonic:` is a list |
| R17 | `cloud.encryption_key` is set and there is no `time:` component |
| R18 | on host: a value comes from a secrets file or `!env_var`, or `cloud.host` is not a loopback address. The rule stops the build if ESPHome no longer keeps the record it reads |
| R19 | `mode: observer` with an allow flag on, with `cloud.enabled`, or with a `tx_pin` on the panel UART (an observer has no wire to the panel, so nothing in the build can send to it) |
| R20 | on a device build: an allow flag of a block in use is not written in the YAML (`home_assistant` always, `cloud` and `config` when enabled). An observer is exempt: R19 fixes its flags |
| R21 | `CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH` is turned on. The component also writes it off, and `make layout-proof` checks the built sdkconfig |
| R22 | `cloud.enabled` with `CONFIG_MBEDTLS_ECP_DP_SECP256R1_ENABLED` turned off. The component turns it on, and `make layout-proof` checks the built sdkconfig and the ELF |
| R23 | on a device build: a build secret (either code, the panel id, the key, the token) is not written as `!secret <name>`. A literal, a substitution or `!env_var` is refused. New here, not yet in `docs/design/yaml-schema.md` |
| R24 | `modem:` without `cloud: lte:` (only that builds the guard which keeps LTE to the control centre), `cloud: lte:` without `modem:`, `wifi:` or `cloud.enabled`, or a modem `reboot_timeout` other than `0s` |
| R25 | `update_needs_panel` where something would keep the new firmware before it has the panel: `safe_mode` off, its `boot_is_good_after` not longer, its `boot_is_good_on_shutdown` not `false`, or the bootloader's rollback off |

Also refused: a missing code, panel id, cloud address, `tls_verify` or endpoint token
where one is required; a secret of the wrong shape; `advanced:` on a device build without
`bench: true`; `self_test` and the host options on esp32.

R14 knows the default pins of the classic ESP32 (UART0 on GPIO1 and 3, UART1 on 10 and 9,
UART2 on 17 and 16) and of the ESP32-S3 (UART0 on 43 and 44, UART1 on 17 and 18). There the
boot ROM prints on GPIO43. Any other chip is taken as the classic one. A logger moved to other pins by hand is not seen.

### Build secrets

`panel.download_code`, `panel.user_code`, `panel.panel_id`, `cloud.encryption_key` and
`captures.endpoint.token` (safety rule S6).

- A secret is taken out of the configuration BEFORE anything checks it, whatever YAML
  made of it (text, or a number from unquoted digits). `(hidden)` stands in its place. So
  nothing ESPHome prints or writes from the configuration can hold it, accepted or
  refused: not `esphome config`, not the block ESPHome prints under a validation error,
  not the stored `.validated.json`, not the comment block ESPHome puts into `main.cpp`.
  `tests/esphome/secrets_hidden.sh` (run by `make validate`) proves it with made-up
  values written in quotes, without quotes, with a leading zero, as a float, from a
  secrets file and as literals, in YAMLs that are accepted, refused for the secret, and
  refused for something else.
- On a device build every secret is written as `!secret <name>` (rule R23). A host build
  takes literals only (rule R18).
- It reaches C++ as data in one generated file, `src/visonic_secrets.cpp`, and never as
  a compiler flag.
- No message of the component repeats a value. The build summary, the boot log and
  `dump_config` say which secrets are set and nothing more.
- `make secrets-proof` generates host and esp32dev twice with two sets of made-up
  secrets: only `visonic_secrets.cpp` may differ, the build output must be the same.
  Then it compiles both platforms and searches every file the compile left (objects,
  archives, the host program, the ELF, the `.bin` images, the map, `.esphome/storage/`)
  for every secret as text, UTF-16 and raw bytes. A secret may be only in the generated
  source, its object, an archive that holds it, and the linked images. A planted leak
  must be found at each stage.
- `make host` searches every log of the host runs for the fixture codes, and the program
  itself says whether the codes it holds are the ones its YAML gave
  (`build secrets self-test`).

A COMPILED-IN CODE IS RECOVERABLE FROM ANY IMAGE. The codes and the panel id are named
symbols of read-only data (`visonic_generated::USER_CODE` and its fellows). `make
secrets-proof` reads them back out of the host program. Anyone with a copy of the
firmware (the ELF, any `.bin`, an OTA upload) or the board itself has both codes in
minutes: there is no flash encryption. On esp32dev today the linker drops the object,
because nothing reads the codes yet. That ends in Phase 3. Keep the build directory and
every image as you keep the secrets file. ESPHome's own `esphome` command uses ccache when
it is installed, and the cache keeps the compiled secrets object where `esphome clean`
does not reach: `tests/esphome/esphome.sh` turns it off, a build of your own should too
(`CCACHE_DISABLE=1`).

## Building and running

All from the repo root. Nothing here uploads, flashes or reads device logs: the wrapper
`tests/esphome/esphome.sh` lets only `compile` and `config` through, closes every download
route and turns ccache off.

| Command | What it does |
|---|---|
| `make test` | the native suites (`tests/native/README.md`) |
| `make host` | builds `tests/esphome/vcore-host.yaml` and `vcore-host-guard.yaml`, then runs `tests/esphome/run_host.sh` |
| `make validate` | `esphome config` on every file in `tests/esphome/validate/`: each `bad-*.yaml` must be refused for its stated reason, and every rule R1 to R25 must have a case on each side. Then `secrets_hidden.sh` |
| `make secrets-proof` | code generation for host and esp32dev with two sets of secrets (only `visonic_secrets.cpp` differs), then a compile of each and a search of everything it left |
| `make tcp-link` | the TCP client adapter against `tests/native/tcp/echo_server.py`, under the sanitizers, and a control without its connect timeout |
| `make e2e` | the live host runner: its own tests and the stall gate against both mocks (`tests/e2e/README.md`) |
| `make layout-proof` | compiles host and esp32dev twice and shows where generated sources survive and that one core source serves all three builds |
| `make size` | compiles `tests/esphome/vcore-esp32.yaml` (compile only) and runs `tools/size_gate.py`: image at most 85% of the slot, static RAM at most 152,500 bytes (ruling R-45) |
| `make observer-builds` | compiles host and esp32dev with `mode: observer` and checks that neither holds a transmit function, while the master builds do |
| `make check` | all of the above, and the mutation check |

`run_host.sh` runs the host program five ways and then searches every log for the fixture codes, each with preferences under `build/`,
inside `net_fence` (a library that refuses non-loopback socket calls), with a timeout, and
stops it by process id:

1. plain, twice: the boot self-test passes, the generated source is linked, the store
   record survives a restart;
2. `VCORE_SELFTEST=stall`: the stall test on real threads. The verdict is the log line
   `stall self-test RESULT: PASS ...`;
   `VCORE_STALL_MAX_GAP_MS` raises its 50 ms tick-gap limit on a shared CI machine, up to
   250 ms; dropped bytes and late acks still fail it;
3. `VCORE_SELFTEST=stall-inline`: the negative control, which must log `RESULT: FAIL`
   with a tick gap of about 5000 ms;
4. `VCORE_SELFTEST=link` with `loopback_peer.py`: the TCP panel link (record framing,
   baud records) and the HTTPS stand-in transport, end to end over 127.0.0.1;
5. the guard build, whose panel link address is not loopback: it must log the refusal
   and make no socket call.

Host YAMLs have no `api:`. The stock API server binds every interface.

## The host self-test modes

A host build with `self_test: true` takes its mode from `VCORE_SELFTEST` at run time. Each
mode ends with one log line `<name> self-test RESULT: PASS ...` or `FAIL ...`.

| Mode | Driven by | What |
|---|---|---|
| (unset) | `run_host.sh` | boot self-test, store round trip, settings table, build secrets |
| `stall`, `stall-inline` | `run_host.sh` | the stall test on real threads with a made-up stream, and its negative control |
| `link` | `run_host.sh` | serial adapter and HTTPS stand-in against `loopback_peer.py` |
| `panel` | `panel_link.sh` | a script of frames and baud changes against the mock panel |
| `gate`, `gate-inline` | `tests/e2e/runner.py` | the stall gate against the mock panel and the mock cloud, and its negative control |

The gate's result line: `bytes` (counted in the core), `adapter_rx` and `tapped` (counted
at the adapter) and `expected` must be equal. `max_tick_gap_ms` is the longest time
between two loop passes while the job was outstanding. `ring_model_lost` is how many bytes
a 2048 byte UART ring would have lost in the gaps seen. `job` is how the HTTPS job ended,
`job_reported_after_ms` when, and `job_freed_after_ms` when the worker let go of the
request bytes. `probe_worst_late_ms` is the worst lateness of a thread that only sleeps
5 ms at a time: it measures the machine, not the firmware (`tests/e2e/README.md`).
Phase 7 added three fields. `loop_rt` is 1 when the loop thread ran in the real-time class
(`va_realtime.h`); the runner fails a gate run without it. `late_waking` is 1 when
`VCORE_GATE_QOS=utility` gave the program's threads late-waking timers on purpose (the
loaded runs). `planted_stall_ms` is the stall planted on the loop thread by
`VCORE_GATE_STALL_MS` (with `VCORE_GATE_STALL_HOW=sleep` it blocks instead of spinning),
0 when none was. `VCORE_GATE_REALTIME=0` leaves the loop thread time-shared: the A/B only.

`VCORE_PANEL_PORT` and `VCORE_HTTPS_PORT` point the two adapters at ports a test picked.
The address stays 127.0.0.1 and the adapters refuse any other.

## Interfaces added at the end of Phase 1

- **`HttpsRequest::job_timeout_ms`**: the limit for a whole job (default 30 s, 0 is
  refused). The worker keeps it: a job that reaches it ends with `kTimeout` and the
  worker takes the next one. `HttpsSlot::start` still has its own deadline, which is when
  the core stops waiting. On host every wait of the transport, the connect included, is
  cut to the I/O timeout and to what is left of the job. On esp32 the same is written
  with the socket timeouts of esp-tls and has never run.
- **`TcpClient`** has an adapter, `TcpLink`, and is part of `vcore::Ports`. `connect`
  starts and returns: `kConnected` or `kClosed` follows as an event, never inside the
  call. A connect that is not answered within 10 s is given up (`set_connect_timeout`).
  `send` takes what the socket has room for and says how much. A close of our own is
  silent. After any close a new connect works. On host only a dotted address in
  127.0.0.0/8 is dialled. On esp32 a name is looked up without waiting. The retry policy
  (when to dial again) belongs to the cloud role in Phase 4.
- **The four store records** (`vc_records.h`): `RecordId` 2 to 5.

  | Record | `RecordId` | Bytes | Version | Blank | Damaged, or of another version |
  |---|---|---|---|---|---|
  | `zone_table` | 2 | 64 | 1 | every slot shown, shape unknown | the same |
  | `msgid` | 3 | 2 | 1 | `cloud.start_id` | the same |
  | `baud` | 4 | 1 | 1 | 9600 first, then 38400 | the same |
  | `login_budget` | 5 | 1 | 1 | a full bucket | an empty bucket (gate G-N17) |

  `record_was_reset(state)` is what turns `Store reset` on. Who writes each record, and
  when, comes with the role that owns it.
- **`map_option_by_label`**, and text in `map_encode`: a value given as text that is not
  a number is the name of an option, by the reference's rule (letter case and spacing do
  not count, a menu number in front may be left out, a name that fits two options is
  refused). A build made with the lean variant holds no names and takes numbers only.

## Rules for a package that adds to these components

1. **Core module.** `vc_<name>.h/.cpp` in `visonic_core/`. It takes what it needs from
   `Ports` or from other core objects by reference in its constructor, and the `Core`
   owns it. Large buffers are file-scope statics in the `.cpp`. Tests and the other
   rules: `tests/native/README.md`.
2. **A long-lived role is a state machine. An operation that a caller starts and that ends
   is a coroutine** on the `OpTable`. See the hard line in the contracts, section 6.
3. **New input.** A new kind of input is a new `Core` entry point that takes its time as
   an argument, holds the `Entry` bracket and does bounded work. The adapter calls it
   before `tick`, never from inside another entry point.
4. **Sending** goes through `SerialPort::transmit` (or the scheduler that will wrap it)
   and must cope with `kBusy`. Wrap every caller in `#if !VCORE_OBSERVER`.
5. **Logging.** `Log::text` for fixed messages, `Log::number` for values,
   `Log::frame` with a `RedactedFrame` for anything that came off a wire. New ways to
   make a `RedactedFrame` are added to `Redactor` and nowhere else.
6. **Storing.** A new `RecordId`, a record struct with `kSpec` and `fallback()`,
   `load<R>` and `save<R>`. Save at a quiet moment: on esp32 a sync writes flash on the
   loop thread.
7. **Adapter code** goes in `visonic/` as `va_<name>.*`. Platform-specific files wrap
   their whole body in `#ifdef USE_ESP32` or `#ifdef USE_HOST`. A new ESPHome dependency
   is declared in `__init__.py`. A host adapter that opens a socket checks
   `vcore::is_loopback_ipv4` first, or dials `INADDR_LOOPBACK` and nothing else.
8. **A new YAML option** is added to the schema with its default, recorded in the build
   summary, and passed to C++ through a setter or, for the core, a `-DVCORE_` flag that the
   Makefile mirrors. A secret goes through `_secret()` and `visonic_secrets.cpp`, is
   recorded in the summary as "set" and never by value, and is added to
   `tests/esphome/secrets_proof.py`. A new build rule gets a `bad-*.yaml` and an
   `ok*.yaml` case, each with its `# RULE:` line.
9. **After any change:** `make check`. At the end of a phase, the numbers of
   `make size` go into the phase report.

## The skeleton on esp32dev

Measured on this package's last build (`make size`), ESPHome 2026.10.2, ESP-IDF 5.5.6:
see `docs/design/core-contracts.md`, "Measured in this package".
