# Robustness: where the board is not the host (19 Dec 2026)

Written after the live cutover of 19 Dec 2026. Three lessons came from it: lwIP's sockets are
not the host's (getpeername answers mid-connect, fixed in 7207ab6), a 64-bit time stamp wrapped
in the line scheduler, and ESPHome's base alarm panel drops a disarm when not armed. Host tests
could not see the first. This package makes the esp32 code of the adapters testable where it
can be, runs the real adapter on the real lwIP under QEMU, and adds the failure modes the
hardware showed.

Targets (mk/robust.mk):

| target | what it runs | time |
|---|---|---|
| `make lwip-model` | `va_tcp.cpp` built with `USE_ESP32` against a model of lwIP (`tests/native/lwip`), under ASan and UBSan, then the control without the writability check of 7207ab6, which must fail | about 30 s |
| `make uart-model` | `va_serial_esp32.cpp` built with `USE_ESP32` against a model of the IDF UART driver (`tests/native/uart`), then a control without the receive ring check, which must fail | about 15 s |
| `make emu-net` | the esp32 image `tests/esphome/vcore-emu-net.yaml` under Espressif's QEMU, its cloud uplink against the mock cloud on 127.0.0.1 through QEMU's user network (`tests/emu/run_emu_net.py`) | build about 1 min incremental, run up to 15 min |
| `make failure-modes` | now also reads both models' output and `tests/native/test_robust.cpp` | |

`make check` runs both models. `make robust` runs them and `emu-net`.

## 1. Audit: host POSIX against ESP-IDF lwIP and newlib

Each row: where, what differs, the risk, and what was done. Sources are ESP-IDF 5.5.6's lwIP
(`components/lwip/lwip/src`). "Model" means a check in `tests/native/lwip/driver.cpp`.

### 1.1 TCP client (`components/visonic/va_tcp.cpp`)

| # | where | lwIP / newlib behaviour | risk | done |
|---|---|---|---|---|
| T1 | connect progress | `getpeername` answers from SYN_SENT (`api_msg.c` `lwip_netconn_do_getaddr`); `recv` before the SYN-ACK gives ENOTCONN | a connect counted done too early, the first recv resets the link (the cutover bug) | fixed in 7207ab6. Now has a host test: model case `connect_waits_for_the_syn_ack`, and `lwip-model`'s control (7207ab6 reverted) must fail |
| T2 | `SO_ERROR` | read once and cleared (`api_lib.c` `netconn_err`); `send` and `recv` clear it too | a second look at the error sees 0 | the adapter reads it once per pass and acts on it at once. Model checks the race where the reset lands between the `SO_ERROR` read and `select` (`a_reset_while_the_connect_is_looked_at`) |
| T3 | refused connect | an RST in SYN_SENT is ERR_RST, so ECONNRESET, not ECONNREFUSED; the socket is marked writable and readable (`api_msg.c` `err_tcp`) | a refused connect taken for a connected one | never a kConnected for a refused connect, model `a_refused_connect_is_never_connected`; the reason is logged as "connect refused" for both errnos |
| T4 | `fcntl` | `F_SETFL` takes `O_NONBLOCK` alone and refuses anything else with ENOSYS (`sockets.c` `lwip_fcntl`). The adapter did not check the result, and passed `F_GETFL`'s -1 on as a flag set | a blocking connect holds the loop thread for lwIP's whole SYN timeout (`CONFIG_LWIP_TCP_SYNMAXRTX=12`, tens of seconds), and the panel line with it | **fixed**: both results checked, a socket that is not non-blocking is closed and never dialled, logged. Model `a_socket_that_stays_blocking_is_never_dialled`, `a_failed_f_getfl_is_not_passed_on` (both failed before) |
| T5 | `socket()` | ENFILE when all `CONFIG_LWIP_MAX_SOCKETS` are taken (`sockets.c` `alloc_socket`) | silent: the cloud just never came up | **fixed**: counted (`no_socket`), logged "no socket free (errno N)". Model `no_free_socket_is_said_and_recovered_from` (failed before) |
| T6 | DNS start | ERR_VAL with no DNS server set, ERR_MEM with the table full (`dns.c` `dns_gethostbyname_addrtype_n`, `dns_enqueue`) | reported as `kBadArgument`, logged nowhere | **fixed**: `kLinkDown` and "name lookup not possible"; only ERR_ARG is a bad argument. Model `no_dns_server_is_a_link_down`, `a_full_dns_table_is_a_link_down` (both failed before) |
| T7 | DNS answer | the callback comes on the tcpip thread, with NULL on failure or after the retries; `dns_clear_cache` also calls back with NULL | a given-up lookup whose answer never came would hold `kBusy` for good | lwIP calls back on every path, so the latch is safe. Now a wait of over 2 minutes is logged once (`LOOKUP_OUT_TOO_LONG_MS`); the late answer is dropped, never dialled. Model `an_unanswered_lookup_is_given_up_and_said` (failed before on the log line) |
| T8 | core lock | `LwIPLock` is a no-op without `CONFIG_LWIP_TCPIP_CORE_LOCKING` | the lookup would race lwIP's thread | on in every esp32 sdkconfig. Now a build without it fails (`#error`) |
| T9 | no route | `connect` gives EHOSTUNREACH at once (ERR_RTE from `tcp_connect`); a `send` gives it after `tcp_output` fails (`api_msg.c` `lwip_netconn_do_writemore`) | was told as a plain reset | told as "no route"; a dial meanwhile ends in the next pass, not inside the call. Model `a_wifi_drop_ends_the_session_with_no_route_and_it_comes_back` |
| T10 | address change | lwIP aborts the connections of an address that went away (`tcp_netif_ip_addr_changed`): ECONNABORTED | silent | told as "aborted". Model `an_aborted_session_says_so` |
| T11 | `send` with no room | ERR_MEM becomes EWOULDBLOCK for a non-blocking socket (`do_writemore`), partial writes are allowed | none | model `partial_sends_lose_nothing` |
| T12 | `FD_SETSIZE` | newlib's is 64; lwIP's sockets sit at `FD_SETSIZE - CONFIG_LWIP_MAX_SOCKETS` and up (`lwipopts.h` `LWIP_SOCKET_OFFSET`) | `FD_SET` past the set would write out of bounds | cannot happen on the board: every lwIP descriptor is below 64. The model checks `select` is never asked past 64 |
| T13 | errno values | newlib's numbers differ from macOS's | none: the adapter names them, never compares numbers | none |
| T14 | `MSG_NOSIGNAL` | defined and ignored by lwIP | none: there is no SIGPIPE on the board | none |

Every end of a link that is not the firmware's own close is now one line, `link ended: <reason> (errno N)`,
at WARN when the reason differs from the last one and at DEBUG when it repeats (a cloud that
stays away is redialled with backoff, and should not fill the log). The reasons are
`TcpLink::End`: no socket free, socket setup failed, name lookup not possible, name lookup
failed, name lookup timeout, connect refused, no route, connect failed, connect timeout, closed
by the far end, reset, aborted, send or receive failed. `TcpLink::last_end()` and
`last_errno()` hold the last one.

### 1.2 HTTPS worker (`va_https.cpp`, esp32 half)

| # | lwIP / esp-tls behaviour | risk | done |
|---|---|---|---|
| H1 | esp-tls looks a name up with `getaddrinfo`, whose waits are outside any limit | a job that outlives its limit | already bounded: the worker asks lwIP's DNS itself under the core lock with a generation number, and dials the address (fixc). Unchanged |
| H2 | `SO_RCVTIMEO` and `SO_SNDTIMEO` take a `timeval` (`LWIP_SO_SNDRCVTIMEO_NONSTANDARD` is 0) | a wrong type would be read as milliseconds | checked: `timeval` is right |
| H3 | the handshake under QEMU | | `make emu-net` runs esp-tls against the mock cloud's TLS port: TLS 1.2, ECDHE-RSA-AES256-GCM. The worker's stack kept 5,428 bytes unused (emu_probe) |
| H4 | the fallback without core locking skips the bounded lookup | a job could outlive its limit | on in every build; left as it is (it was a decision of fixc) |

### 1.3 UART (`va_serial_esp32.cpp`)

| # | behaviour | risk | done |
|---|---|---|---|
| U1 | `available()` then `read_array` of exactly that much never waits | none | none |
| U2 | the IDF driver drops bytes on a ring overflow, and ESPHome installs it with no event queue, so nobody hears; framing and parity errors are not surfaced either | a lost byte is seen only as a checksum fault (R20) | **added**: a high water mark, a count of passes that found the ring 7/8 full, and one warning per episode, in dump_config too. `make uart-model` runs `va_serial_esp32.cpp` against a model of the driver; its control (the check removed) must fail |
| U3 | `uart_wait_tx_done(port, 0)` asks without waiting | none | none |

### 1.4 Store (`va_store.cpp`), clock (`va_basics.cpp`), capture endpoint (`va_ha_http_esp32.cpp`)

| # | behaviour | risk | done |
|---|---|---|---|
| S1 | ESPHome also syncs preferences on its own interval, on the loop thread | a flash write in the middle of a panel session holds the loop tens of ms; the UART's 2,048 byte ring covers 0.5 s at 38,400 baud | none needed; noted |
| S2 | a record NVS dropped reads as "not there" | covered by `store_blank_or_corrupt` | none |
| C1 | `millis_64()` is monotonic from `esp_timer` | none | none (the wrap of lesson 2 was in the scheduler, fixed) |
| C2 | the wall clock jumps when SNTP sets it | the cloud link rebases on every valid reading | none |
| E1 | the endpoint's sockets (listener, one client, the control socket) | socket exhaustion | already counted: `visonic.capture` consumes 3, `visonic` 2 (`CONFIG_LWIP_MAX_SOCKETS` 12 in the emulated build) |
| E2 | `httpd_start` failing is not retried | no endpoint until a reboot | open (section 4): no host test can model it |
| E3 | the handler waits at most 1 s for the loop, and withdraws its request under the lock | none found | none |

## 2. QEMU with networking (`make emu-net`)

`tests/esphome/vcore-emu-net.yaml` is `vcore-emu.yaml` with `cloud.host: 10.0.2.100` and a fixed
wall clock (`emu_probe.wall_clock`). `tests/emu/run_emu_net.py` starts the mock panel (through
the UART1 bridge of `run_emu.py`), the strict mock cloud, and QEMU with

    -nic user,model=open_eth,restrict=on,hostfwd=tcp:127.0.0.1:<api>-:6053,
         guestfwd=tcp:10.0.2.100:5001-cmd:nc 127.0.0.1 <session port>,
         guestfwd=tcp:10.0.2.100:8443-cmd:nc 127.0.0.1 <https port>

`restrict=on` keeps the guest off every other address. `cmd:` starts one `nc` per connection
the guest opens, so each redial is a new connection to the mock. The mock is told the guest's
name for it (`server_names=10.0.2.100`, `front_ports=8443`).

What it shows: the real `va_tcp.cpp` on lwIP connects, exchanges session frames, takes the
mock's hang-ups and redials; the real esp-tls completes handshakes and posts the keep-alive.

Three runs (420 to 900 s each, against the strict profile):

| run | sessions | link ends | HTTPS posts | TLS failures | over-budget passes |
|---|---|---|---|---|---|
| 2 (900 s) | 89, 85 redials | all "closed by the far end" | 302, none bad, largest gap 14.4 s | 0 | 1 (27.8 ms) |
| 3 (420 s) | 36 | all "closed by the far end" | all 200 | 0 | 1 |

The worker task `visonic_https` kept 5,428 bytes of its stack unused; loopTask 5,276.

What it cannot show:

- QEMU's user network answers the guest's SYN itself and only then starts the helper, so a
  refused or unanswered SYN cannot be made, and there is no latency. So the control of
  `lwip-model` (7207ab6 reverted) would not fail here: the SYN-ACK is already in when the
  adapter first looks. Those cases are the model's. Wi-Fi is not emulated at all.
- Panel timing. With `-icount` the guest's clock is not the wall clock, and the UART1 bridge
  delivers in clumps, so the mock panel saw 18 frames inside its 100 ms gap in run 3 (some 6 ms
  apart, which the line scheduler cannot write: it keeps 150 ms by its own clock). The panel
  dropped them, and 7 of the cloud's status requests in run 3 got an ack and no answer for
  that reason. This is the bridge, not the firmware; the panel line's timing is judged by the
  host suites and on the hardware.

The one real finding: the loop pass over its budget follows "Writing 1 items" of ESPHome's
preferences every time. It is the cloud link's message id mark (`CloudLink::ensure_mark`,
written on the loop thread, rate-limited by fixc). Under QEMU the flash write is slow; on the
board an NVS write that has to erase a page also takes tens of ms. See section 4.

## 3. Failure modes added (`tests/failure_modes/table.json`)

| row | tests |
|---|---|
| `wifi_drop_rejoin` | `lwip_a_wifi_drop_ends_the_session_with_no_route_and_it_comes_back`, `lwip_an_aborted_session_says_so` |
| `dns_failure` | `lwip_no_dns_server_is_a_link_down`, `lwip_a_full_dns_table_is_a_link_down`, `lwip_a_failed_lookup_ends_with_its_reason`, `lwip_an_unanswered_lookup_is_given_up_and_said` |
| `cloud_ip_change` | `lwip_a_new_address_is_dialled_after_the_cloud_moves` |
| `socket_exhaustion` (an API client flood) | `lwip_no_free_socket_is_said_and_recovered_from` |
| `lwip_connect_semantics` | `lwip_connect_waits_for_the_syn_ack`, `lwip_a_refused_connect_is_never_connected`, `lwip_a_reset_while_the_connect_is_looked_at`, `lwip_a_socket_that_stays_blocking_is_never_dialled`, `lwip_a_failed_f_getfl_is_not_passed_on` |
| `reset_mid_arm` | `fm_reset_mid_arm_the_arm_is_not_sent_twice_and_the_panels_state_is_shown`, `fm_reset_mid_arm_a_queued_arm_dies_with_the_ram` |
| `panel_power_cycle` | `fm_panel_power_cycle_the_master_notices_waits_quietly_and_comes_back` |

| `uart_ring_overflow` | `uart_a_ring_filling_up_is_said_before_bytes_are_lost`, `uart_every_waiting_byte_is_handed_over` |

Store corruption and UART noise had rows already. UART framing errors are not visible to the
firmware as such; a full receive ring now is (U2). Measured in the power-cycle test: PowerLink left 102 s after the power
went (R8), 14 frames to the dead panel in 3 minutes, back in PowerLink 60 s after it returned,
two logins (as many as a boot makes).

Diagnostics added: `link ended: <reason> (errno N)` (TCP adapter), `cloud: disconnected
(<reason>), reason: N` (cloud link; it was a bare number).

## 4. Open

- The cloud link's id mark is written on the loop thread. Under QEMU that pass took 27.8 ms,
  over the hub's 20 ms budget, so `make emu-net` fails today and is not in `make check`. On the
  board, measure it: if an NVS write there also goes over, the write wants to move off the loop
  or be timed between panel frames. `emu-full.md` D1 (20 Dec 2026): the slow pass follows the store
  write just before the master's first login, so the login budget's save (up to three syncs) is
  the likelier record; the id mark is not ruled out. Framing and parity errors stay invisible (U2).
- E2: done on 20 Dec 2026. A failed `httpd_start` is tried again after 1 s, then
  twice as long each time, at most 60 s (`EndpointStartRetry`, `vh_capture.h`; test
  `r2_capture_endpoint_start_is_retried_with_backoff`). The ESP32 glue itself still wants a
  run on the device or in QEMU with a start that fails.
- `va_master.cpp` logs the limited mode reason as a number; `vh_text.cpp` has the names.
- The QEMU run cannot make a refused or silent SYN (section 2).

## 5. Names added

Targets `lwip-model`, `uart-model`, `emu-net-build`, `emu-net`, `robust`. Files
`tests/native/lwip/`, `tests/native/uart/`, `tests/native/test_robust.cpp`,
`tests/emu/run_emu_net.py`, `tests/esphome/vcore-emu-net.yaml`. Option `emu_probe.wall_clock`.
`TcpLink::End`, `last_end()`, `last_errno()`, `Stats::no_socket`, `Stats::name_failures`;
`UartSerial::rx_high_water()`, `rx_near_full()`. Failure-mode rows of section 3. Log lines
`link ended: <reason> (errno N)`, `name lookup not possible`, `could not make the socket
non-blocking`, `panel UART receive ring N of M bytes full`.
