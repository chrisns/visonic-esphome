# LTE as a backup for the control centre: how it works

To buy, wire, set up and use it, read the
[LTE backup page](https://chrisns.github.io/visonic-esphome/lte.html) (`site/content/lte.md`).
This file is for someone who changes the code.

## The parts

| File | What |
|---|---|
| `components/visonic_core/vc_bearer.h/.cpp` | `BearerPolicy`: which network carries the control centre's traffic, and when it moves. No socket and no clock of its own |
| `components/visonic_core/vc_lte_guard.h/.cpp` | what may cross the LTE link, packet by packet, and the resolver's messages |
| `components/visonic_core/vc_cloud_side.cpp` | feeds the policy once per tick and moves the cloud link and the HTTPS jobs when the answer changes |
| `components/visonic/va_lte.h/.cpp` | `LteLink`: the policy's `BearerPort` on ESPHome's `modem:`; puts the guard on the PPP interface, looks the cloud's name up over LTE, probes Wi-Fi, counts bytes and drops |
| `components/visonic/va_tcp.h/.cpp`, `va_https_esp32.cpp` | bind each connection to the chosen interface |
| `components/visonic/visonic_hub.cpp` | the update trial (`update_needs_panel`) |
| `components/visonic/__init__.py` | the options, and the build rules R24 and R25 |
| `examples/common/lte-modem.yaml` | the modem's own device in Home Assistant. YAML only: no component code |

## When it moves

```mermaid
stateDiagram-v2
  [*] --> WiFi
  WiFi --> LTE: Wi-Fi link gone for link_grace
  WiFi --> LTE: link up, no answer for fail_after, and 3 failed attempts
  LTE --> WiFi: return_after has passed, and 3 probes in a row got through
  LTE --> WiFi: at once, if LTE itself is gone or fails the same way
```

* **Silence is not an outage.** Only failed attempts count. When the panel is silent the cloud role
  is paused and makes none, so a panel fault never moves the link.
* **75 s is chosen against the cloud's offline timer**, about 240 s.
* **Flapping.** Leaving Wi-Fi within 10 minutes of a return doubles the least stay on LTE, up to an
  hour. With both networks failing, they take turns and the patience doubles, up to 10 minutes.
* **A move redials at once** and forgets the old backoff. It does not wake a paused link.

## What may cross LTE

The rule is that LTE serves the control centre and nothing else, outbound only. It is enforced on
packets, not on sockets, so it holds whatever else a build listens on.

| | Allowed | Dropped |
|---|---|---|
| Out | TCP to the control centre's addresses, on its two ports; the one DNS query for its name | everything else, ping included |
| In | TCP from those addresses and ports that is not a new connection; the answer to that query | every new connection, every other packet |

Also dropped both ways: IPv6, fragments, broadcast and anything too short to read. The rules start
empty, so nothing passes before the address is known except the query. LTE is never the default
route while Wi-Fi is up, and what other code sends that way when Wi-Fi is down is dropped.

R24 refuses a build with `modem:` and without `cloud: lte:`, because only the latter builds the guard.

## The update trial

`update_needs_panel` uses the bootloader's rollback. ESPHome's `safe_mode` turns it on, and would
mark a new image good by itself after `boot_is_good_after`, or at a clean shutdown. R25 therefore
wants the first to be longer than the trial, and the second to be off. The hub marks the image good
when `Panel mode` first reaches `powerlink`, and restarts into the previous image when the time runs
out. A reset during the trial goes back too. Starting another update marks the running image
good first, because the bootloader refuses an update while an image is unproven.

## Traps

* The octal PSRAM of an N16R8 board takes GPIO33 to 37, and the PSRAM and flash share GPIO26. A build
  that uses one of them crashes or loses the PSRAM.
* `modem.send_at` only logs the answer. `lte-modem.yaml` picks it up in `logger: on_message`, and one
  `interval` parses it. A log line can end in a colour code, so the parser cuts there.
* `AT+CPSI?` gives the band and the signal to noise, `AT+CESQ` the RSRP and RSRQ. RSSI is total
  power: it was "good" on a link whose RSRP was -107 dBm.
* After the modem starts, the first attempt at PPP often fails once and the component resets the
  modem. It connects on the next.
* The LTE build needs ESPHome 2026.12 for `modem:`, and pins ESP-IDF 5.5.6.

## What tests it

| Where | What |
|---|---|
| `tests/native/test_bearer.cpp` | the policy on a virtual clock: moves, returns, flapping, both networks dead, LTE lost in use, a wrapped counter |
| `tests/native/test_lte_guard.cpp` | every kind of packet in both directions, the empty rules, damaged DNS answers |
| `tests/native/test_fixt.cpp`, `lte_cloud_side_moves_redials_and_returns` | the whole failover through `CloudSide` |
| `tests/esphome/validate/` | `bad-lte-*`, `bad-update-trial-*`: each refused for its own reason. `ok-cloud-lte.yaml`, `ok-update-needs-panel.yaml` |
| CI, job `examples` | compiles `examples/visonic-lte-s3.yaml` |

Neither the emulator nor CI has a modem. That part was tested by hand on 28 and 29 December 2026,
first on a test panel and then on a PowerMaster-30 in use. The
[results are on the site](https://chrisns.github.io/visonic-esphome/lte.html#what-has-been-tested).

To repeat the hand test after a change to any of these files:

1. Block the board's internet access at the router and leave Wi-Fi up. `Control centre path` must
   say `LTE` within 2 minutes.
2. Unblock it. It must say `Wi-Fi` again after `return_after`.
3. Turn Wi-Fi off for 3 minutes. The cloud must stay connected, and Home Assistant must come back.
4. Install an update with the panel's TX wire off. The old firmware must come back.
5. Do all of it disarmed.

## Not proven

* An arm from the app over LTE. A disarm worked.
* How long the panel's battery carries the board and the modem.
* Weeks of running.
* Any modem other than an A7670E.
