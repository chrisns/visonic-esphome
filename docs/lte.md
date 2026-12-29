# LTE as a backup for the control centre

> **Not proven yet.** The failover logic, the guard and the rollback are tested. No build has
> reported to a control centre over a real mobile connection. Do not rely on it.

With `cloud: lte:` the module reports to the control centre over Wi-Fi, and over an LTE modem
when Wi-Fi cannot reach it.

## What it needs

* An ESP32-S3 with 16 MB of flash and PSRAM. A classic ESP32 has too little free memory for
  the panel, TLS and a mobile connection together.
* ESPHome 2026.12 or later, for its `modem:` component.
* A modem that component supports, on its own 5 V supply (2 A or more). **Do not power it from
  the panel.** Check that its TX pin is at 3.3 V or less before you connect it.
* A SIM with the PIN turned off, and its APN.

See [examples/visonic-lte-s3.yaml](../examples/visonic-lte-s3.yaml).

[examples/common/lte-modem.yaml](../examples/common/lte-modem.yaml) gives the modem a device of its
own in Home Assistant: connected, signal, 4G power, quality and signal to noise, network, band, SIM
number, data used since the last restart, when LTE was last used, and a button that restarts the
modem. Judge the reception by RSRP and signal to noise: the plain signal can look good when they are not.

## What may use LTE

The control centre's traffic, and nothing else. This is enforced on every packet, both ways:

| | Allowed | Dropped |
|---|---|---|
| Out | TCP to the control centre's addresses on its two ports; the lookup of its name | everything else: Home Assistant, updates, time, mDNS, ping |
| In | answers to those connections | every new connection, from anyone, and every other packet |

Home Assistant, updates and the capture endpoint cannot be reached over the mobile network,
and they are not reachable at all while Wi-Fi is down. IPv6 is dropped on LTE. The build is
refused if a `modem:` is present without this guard.

## When it moves

| Setting | Default | Meaning |
|---|---|---|
| `link_grace` | 15 s | Wi-Fi itself gone for this long: LTE takes over |
| `fail_after` | 75 s | Wi-Fi up, but the control centre failing for this long: LTE takes over |
| `return_after` | 5 min | the least time on LTE. Wi-Fi must then reach the control centre three times in a row |

A Wi-Fi that keeps failing after a return is given longer each time. If neither network works
they take turns, more slowly each time. A silent panel is never taken for a network fault.

## Going back after a bad update

`update_needs_panel: 5min` puts a firmware installed over the network on trial. It is kept once
it is talking to the panel. If that does not happen in time, or if it crashes first, the
previous firmware comes back by itself. It needs:

```yaml
safe_mode:
  boot_is_good_after: 10min
  boot_is_good_on_shutdown: false
visonic:
  update_needs_panel: 5min
```

Starting another update ends the trial and keeps the firmware that is running.

"Has the panel" means full PowerLink. Do not use this with a panel that only ever reaches
Standard or Standard Plus mode: every update would be taken back.
