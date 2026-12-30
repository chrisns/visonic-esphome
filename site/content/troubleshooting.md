---
title: Troubleshooting
nav: Troubleshooting
order: 9
description: Common problems with visonic-esphome and how to fix them.
---

Find your symptom below. Most problems are wiring, a code, or a line in the YAML. `Panel mode` tells you how far start-up got:

```mermaid
flowchart LR
  S["starting"] --> D["download"]
  D --> PL["powerlink"]
  S --> SP["standard_plus"]
  S --> ST["standard"]
```

`powerlink` is the goal. `standard_plus` and `standard` are limited modes: `Limited mode reason` says why.

## The build stops with a `visonic:` message

The message says what to change. The usual ones:

| The message says | Fix |
|---|---|
| `must come from the secrets file` | Write the value as `!secret name` and put it in `secrets.yaml`. |
| `must be written as text` | Quote it in `secrets.yaml`: `"0123"`, not `0123`. |
| `allow_... is not written in the YAML` | Write every allow flag of that block out, `true` or `false`. |
| `api reboot_timeout must be 0s` | Add `reboot_timeout: 0s` under `api:`. |
| `wifi reboot_timeout must be written out` | Add `reboot_timeout: 0s` under `wifi:`. |
| `needs an encryption: block` | Use `ota: - platform: esphome` with `encryption: {}`. |
| `must not be in this build` | Remove `captive_portal`, `web_server`, `wifi: ap:` or Improv. |
| "Error including file" | Copy the `common/` folder beside your YAML. |

All the rules are in the [configuration reference](configuration.md#what-the-build-refuses).

## `Panel link` stays off

- **Check TX and RX are crossed**: panel TX to ESP RX, panel RX to ESP TX. Swapping them is the most common mistake.
- **Check ground** is shared.
- **Measure the data lines**: about 3.3 V. Nothing at all may mean the wrong connector.
- **Check the YAML**: `run_master` must not be `false`.
- **Check nothing else is on the link**: no PL3.1 module or other device.
- Set the logger to `DEBUG` for a while and look for frames from the panel.

## `Panel mode` stays at `starting` or `standard`

- The panel has to accept the ESP32 as its PowerLink device. This normally happens by itself within a few minutes. If not, power the panel off fully (mains and battery) with the ESP32 connected, then on again.
- `Limited mode reason` says what is missing.
- `standard` still gives you state, arm and disarm, but no download and no cloud.

## `Code mismatch` is on

The panel refused the download code or the user code in your build.

1. Check both codes at the panel's installer menu.
2. Fix `secrets.yaml` and reflash.

The firmware never tries another code by itself, so it never locks the panel out.

An installer menu left open at the keypad during start-up has the same effect. Close it and press the `Restart` button.

Arm, disarm and zones keep working meanwhile.

## Arm or disarm from Home Assistant does nothing

- Check `allow_arm` and `allow_disarm` are `true` in the YAML.
- Look at `Last command`, and watch for `esphome.visonic_command_failed`.
- If you used the alarm card, ESPHome may have dropped the call (arming while already armed, or Trigger while disarmed). Use the `esphome.visonic_arm` and `esphome.visonic_disarm` actions. See [Known limits](home-assistant.md#known-limits).

## Every zone shows as a window

That is the default. Set each zone's class with `zones.overrides`, for example `7: {device_class: door}`, or change `zones.device_class`.

## "Zone NN: Bypass" keeps appearing

Some panels replay an old bypass report at arm and disarm. The firmware ignores the replay, so `Last event` should not show it. If it still does, trust the `Zone NN bypass` switch, which follows the panel's real bypass list, and please [report it](reporting-a-bug.md).

## The cloud does not connect

- Check `cloud.host`, `port`, `https_port` and the panel id.
- `Cloud state` says what the uplink is doing.
- Try `cloud.dry_run: true` to see what it would send.
- Make sure the PL3.1 module is removed. The service will not accept two.

## LTE does not connect

See [LTE backup](lte.md#if-lte-does-not-connect).

## An update went back to the old version

With `update_needs_panel`, an update that does not reach `powerlink` in time is undone. Look at `Limited mode reason` on the new version, or watch its log from the start. A panel that only ever reaches `standard` or `standard_plus` cannot use this option.

## Still stuck

Open an issue with the bug report form. [Reporting a bug](reporting-a-bug.md) says how to get the debug dump it asks for.
