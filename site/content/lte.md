---
title: LTE backup
nav: LTE backup
order: 7.5
description: Keep the Visonic app and the monitoring link working over a mobile network when broadband fails.
---

With an ESP32-S3 and a small LTE modem, the firmware reports to the PowerManage cloud over Wi-Fi, and moves to the mobile network when Wi-Fi cannot reach it. It moves back by itself. This is what a PL3.1 module and a separate GSM module do together.

```mermaid
flowchart TD
  P["Panel"] <-->|"serial"| E["ESP32-S3"]
  E <-->|"Wi-Fi"| H["Home Assistant"]
  E <-->|"Wi-Fi"| C["PowerManage cloud"]
  E <-->|"serial"| M["LTE modem"]
  M <-.->|"backup"| C
```

> [!NOTE]
> It has run on my PowerMaster-30 since 29 December 2026, with an A7670E modem. [What has been tested](#what-has-been-tested) lists what is proven and what is not.

## What you need

- **An ESP32-S3 board with 16 MB of flash and 8 MB of octal PSRAM** (an N16R8). A classic ESP32 has too little free memory for the panel, TLS and a mobile connection together.
- **An LTE modem board** with a SIMCom A7670 or SIM7670 and serial pins at 3.3 V or less. Pick the version for your region: an A7670E is for Europe. An "LTE Cat 1" SIM is what it needs, not LTE-M or NB-IoT.
- **A mobile aerial** that covers your network's bands.
- **A SIM** with its PIN turned off, and its APN.
- **A 5 V supply for both boards**, 2 A or more: see [Power](#power).
- **The [cloud uplink](cloud.md) turned on.** LTE carries nothing else.

## Wiring

| From | To | Notes |
|---|---|---|
| Panel TX | an ESP32-S3 pin (`panel_rx_pin`) | crossed over |
| Panel RX | an ESP32-S3 pin (`panel_tx_pin`) | crossed over |
| Modem T (TX) | an ESP32-S3 pin (`modem: rx_pin`) | crossed over |
| Modem R (RX) | an ESP32-S3 pin (`modem: tx_pin`) | crossed over |
| Ground | all three | shared |
| 5 V | both boards | from one supply |

My board uses GPIO11 for the panel's TX, GPIO9 for its RX, GPIO15 for the modem's T and GPIO13 for its R.

> [!WARNING]
> **Never use GPIO26 or GPIO33 to GPIO37 on a board with octal PSRAM**: the memory uses them. Avoid GPIO0, 3, 45 and 46 as well, which the chip reads at start-up. Before you connect the modem, measure its TX pin: 3.3 V or less.

Fit the aerial before you power the modem. The modem should not transmit without one. The aerial connectors are fragile, so press them straight on and fix the cable so that nothing pulls on them.

## Power

A modem takes short bursts of up to 2 A. The panel's 3.75 V pin cannot supply that, so do not use it here.

I run both boards from one 5 V step-down converter, fed by the panel. With the mains unplugged, both stayed up on the panel's battery. Three things to know:

- **It shortens how long the panel lasts in a power cut.** I have not measured by how much yet. Test yours: charge the battery fully, unplug the mains, and see how long it holds.
- **Check which terminal you take the power from**, whether it stays up on battery, and what current it may supply. It differs between panels.
- **Turn the panel fully off, mains and battery, before you touch the wiring.**

## Set it up

1. Start from [`examples/visonic-lte-s3.yaml`](https://github.com/chrisns/visonic-esphome/blob/main/examples/visonic-lte-s3.yaml). Set the pins and the APN.
2. Fill in `secrets.yaml`, as in [Install](install.md), with the cloud values too.
3. Flash over USB, wire it up with the panel off, then power the panel.

The part that matters:

```yaml
modem:
  id: lte_modem
  model: SIM7670        # also for an A7670
  tx_pin: GPIO4         # to the modem's R
  rx_pin: GPIO5         # from the modem's T
  baud_rate: 115200
  apn: "internet"       # your SIM's
  reboot_timeout: 0s    # no mobile network must never restart the alarm

visonic:
  id: alarm_hub
  update_needs_panel: 5min
  cloud:
    enabled: true
    lte: {}
```

**You should see:** `LTE connected` comes on within a minute or so, longer after a cold start. `Control centre path` says `Wi-Fi`.

## When it moves

| What happens | What it does |
|---|---|
| Wi-Fi goes away | moves to LTE after 15 s |
| Wi-Fi is up, but the cloud cannot be reached | moves to LTE after about 75 s |
| Wi-Fi works again | stays on LTE for 5 minutes, checks the cloud over Wi-Fi three times, then moves back |
| It fails again soon after moving back | waits longer each time |

The test is whether the cloud answers, not whether Wi-Fi is connected. So a dead broadband line behind a working router counts as a failure. Home Assistant stays on Wi-Fi throughout.

The three times are options: `link_grace`, `fail_after` and `return_after`, in the [configuration reference](configuration.md#lte-backup).

## Only the cloud can use LTE

LTE carries the PowerManage connection and the lookup of its name, and nothing else. The firmware checks every packet, both ways:

- **Out:** only to the cloud's addresses, on its two ports.
- **In:** only answers to those connections. Nobody can open a connection to the board, or ping it, from the mobile network.
- **Never:** Home Assistant, updates, time, pictures over the capture endpoint, or IPv6.

A build with a `modem:` and without this guard is refused.

## The modem in Home Assistant

[`examples/common/lte-modem.yaml`](https://github.com/chrisns/visonic-esphome/blob/main/examples/common/lte-modem.yaml), which the example includes, gives the modem a device of its own:

| Entity | What it shows |
|---|---|
| `LTE connected` | The mobile link is up and guarded, ready to take over. |
| `LTE signal` | Total received power (RSSI). It can look good when the 4G signal is not. |
| `LTE signal power (RSRP)` | The 4G signal itself. Above -100 dBm is good, below -110 is weak. |
| `LTE signal quality (RSRQ)` | Above -10 dB is good, below -15 is poor. |
| `LTE signal to noise` | Above 10 dB is good, near 0 is poor. |
| `LTE network`, `LTE network type`, `LTE band` | Who it is connected to, and how. |
| `LTE SIM number` | The number printed on the SIM (ICCID). |
| `LTE data used` | Since the last restart, both ways. |
| `LTE last used` | When the cloud link last moved to LTE. Kept over a restart. |
| `LTE packets blocked` | What the guard stopped. |
| `Restart LTE modem` | A button. The alarm and Wi-Fi carry on. |

`Control centre path`, on the main device, says `Wi-Fi` or `LTE`.

[`ha-package/visonic_network.yaml`](https://github.com/chrisns/visonic-esphome/blob/main/ha-package/visonic_network.yaml) sends a push when LTE has been down for 15 minutes, and when broadband itself is off. A backup that fails quietly is no backup.

## Updates that undo themselves

`update_needs_panel: 5min` puts a firmware installed over Wi-Fi on trial. It is kept once it is talking to the panel. If that does not happen in 5 minutes, or it crashes first, the previous firmware comes back by itself. It works without LTE too: see the [configuration reference](configuration.md#updates-on-trial).

## What has been tested

On 29 December 2026, with an A7670E, a UK mobile SIM and the real PowerManage service, first on a spare panel and then on the PowerMaster-30 in use:

| Test | Result |
|---|---|
| Internet cut at the router, Wi-Fi still up | on LTE after 83 to 111 s in five runs |
| Wi-Fi off for 150 s | on LTE, and Home Assistant came back with Wi-Fi |
| Return to Wi-Fi | 5 minutes after the move, 10 after a second outage |
| Panel mains unplugged | both boards stayed up on the panel's battery, and the move to LTE worked |
| Restart, three times | cloud back in 23 s, LTE in about 40 s, panel within 60 s. Once, after a power-up, LTE took 3.5 minutes |
| LTE modem restarted on its own | LTE back in 17 s, the alarm unaffected |
| Outbound only | 22 of 22 probes blocked or allowed as they should be |
| Disarm from the Visonic app, over LTE | worked, on the spare panel |
| Update over Wi-Fi, on trial | kept once it reached the panel |
| Update with no panel attached | undone by itself when the time ran out |

Not tested yet: arming from the app over LTE, how long the panel's battery lasts with both boards on it, and months of running.

## If LTE does not connect

- **`LTE network type` says `No service`**: check the aerial, then the SIM in a phone.
- **It finds a network but never connects**: check the APN. New SIMs often need activating first, and some IoT SIMs are not allowed on every network.
- **`SIM not ready` in the log**: the SIM is not seated, or its PIN is on.
- **It connects, but drops**: look at RSRP and signal to noise, and move the aerial away from the panel's metal and battery.
- **Nothing from the modem at all**: check T and R are crossed, and that the supply holds 5 V when the modem transmits.
