---
title: Home Assistant
nav: Home Assistant
order: 6
description: The entities, events, actions and blueprints visonic-esphome gives Home Assistant.
---

The firmware uses Home Assistant's built-in **ESPHome integration**. Once the device is adopted (see [Install](install.md#step-8-add-it-to-home-assistant)), there is nothing else to install.

This page lists what you get. The examples assume your node is called `visonic`. Actions follow your node's name: `alarm-panel` gives `esphome.alarm_panel_arm`.

## Quick start

- **Arm and disarm** with the `Alarm` entity on a dashboard, or in automations with the `arm` and `disarm` actions.
- **Get notified** by importing the [blueprints](#blueprints).
- **Watch the link** with `Panel link` and `Panel mode`. `powerlink` is what you want.

## What happens when you arm

```mermaid
sequenceDiagram
  participant HA as Home Assistant
  participant E as ESP32
  participant P as Panel
  HA->>E: esphome.visonic_arm, mode away
  E->>E: Is allow_arm on?
  E->>P: Arm away, with the user code
  P-->>E: Exit delay started
  E-->>HA: Alarm entity shows arming
  P-->>E: Armed away
  E-->>HA: Alarm entity shows armed_away
```

If the flag is off, or the panel refuses, the alarm does not change. `Last command` shows the result, and `esphome.visonic_command_failed` fires for a refusal. Disarm works the same way, with `allow_disarm`.

## Entities

### The alarm

| Entity | What it shows |
|---|---|
| `Alarm` | The alarm control panel: `disarmed`, `arming`, `armed_home`, `armed_away`, `pending` (entry delay) or `triggered`. Asks for no PIN. |
| `Panel state` | The panel's own word, such as `arming_away`, `armed_home_instant` or `entry_delay`. |
| `Ready` | The panel is ready to arm: no open zones. |
| `Alarm type` | `none`, `intruder`, `tamper`, `panic`, `fire`, `emergency`, `gas` or `flood`. |
| `Alarm cause`, `Alarm source`, `Alarm zone` | What caused the last alarm. Kept until the next one. |
| `Last event` | The panel's last event in English, such as `Zone 05: Alarm`. |

### Zones

One set per slot, up to `zones.slots`. Slots with no device enrolled are hidden at boot.

| Entity | What it shows |
|---|---|
| `Zone NN` | Open or closed. Class from `zones.device_class` and `zones.overrides`. |
| `Zone NN trigger` | An event when a motion, shock, glass-break, smoke, flood or gas zone trips. |
| `Zone NN battery low` | The device's battery is low. |
| `Zone NN trouble` | Trouble, tamper, missing, inactive or one-way. |
| `Zone NN tamper` | Only with `tamper` in `zones.entities`. |
| `Zone NN bypass` | A switch. Only with `allow_bypass`. |

`Zone NN` shows on every enrolled zone, motion sensors included. The kind of sensor is in `sensor_type` in the events and in `get_zones`.

### Diagnostics

| Entity | What it shows |
|---|---|
| `Panel link` | Frames are arriving from the panel. Off after 60 s of silence. |
| `Panel mode` | `starting`, `download`, `powerlink`, `standard_plus`, `standard`, `problem` or `observer`. |
| `Limited mode reason` | Why it is not in full PowerLink, if it is not. |
| `Code mismatch` | The panel refused a code. See [Troubleshooting](troubleshooting.md#code-mismatch-is-on). |
| `Panel trouble` | The panel reports trouble of its own. Turn on `Trouble detail` for the list. |
| `Last command` | The last command as `origin:command:result`, such as `ha_action:arm_away:ok`. |
| `Safe to update` | Disarmed and idle for 30 s: an update now is safe. |
| `Restart needed`, `Store reset` | Housekeeping flags. |
| `Capture active`, `Captures queued`, `Capture zone`, `Last capture` | Camera captures. |
| `Cloud link`, `Cloud state` | With the cloud uplink only. |

### Panel settings

With `config.enabled` you get a `Refresh panel config` button. You also get a switch or select for each of eight panel settings: keypad, chime, exit and entry, confirmation, trouble and voice volumes, voice prompts and squawk. They are read-only unless `config.allow_write` is on.

Per-device settings, such as a door contact's reed switch or a shock sensor's sensitivity, work the same way: see [sensor settings](https://github.com/chrisns/visonic-esphome/blob/main/docs/sensor-settings.md).

## Events

Events go to the Home Assistant event bus. Every field is text. Names do not change when you rename the node.

An event fired while Home Assistant is disconnected is lost, so everything that matters also updates an entity.

| Event | When | Main fields |
|---|---|---|
| `esphome.visonic_panel_event` | Every panel event | `event`, `name`, `zone`, `category`, `restore` |
| `esphome.visonic_alarm_event` | Arm, disarm, delays, alarm, siren | `type`, `state`, `from`, `mode`, `seconds` |
| `esphome.visonic_zone_trigger` | A motion or similar zone trips | `zone`, `kind` |
| `esphome.visonic_command_failed` | A command was refused or failed | `origin`, `command`, `reason` |
| `esphome.visonic_capture_file` | A picture is ready to fetch | `capture_id`, `zone`, `index`, `path` |
| `esphome.visonic_capture` | A capture finished | `capture_id`, `zone`, `files`, `lost` |
| `esphome.visonic_job_done` | A long action finished | `job_id`, `op`, `result`, `error` |

Some field values:

- `alarm_event` `type`: `exit_delay`, `entry_delay`, `armed`, `disarmed`, `triggered`, `alarm_cancelled`, `siren_on`, `siren_off`.
- `zone_trigger` `kind`: `motion`, `shock`, `glass`, `sound`, `smoke`, `flood`, `gas`, `other`.
- `command_failed` `origin`: `ha_entity`, `ha_action`, `cloud`.
- `panel_event` also carries `event_code`, `sensor_type` and `time`.

## Actions

Actions appear as `esphome.<node>_<action>`, for example `esphome.visonic_arm`.

```yaml
action: esphome.visonic_arm
data:
  mode: away
```

In automations, use these actions rather than the alarm entity. They return a result you can check, and ESPHome does not filter them (see [Known limits](#known-limits)).

| Action | Arguments | Needs |
|---|---|---|
| `arm` | `mode`: `home`, `away`, `home_instant`, `away_instant` | `allow_arm` |
| `disarm` | none | `allow_disarm` |
| `panel_command` | `command`: `mute`, `panic`, `trigger` | `allow_mute`, `allow_panic`, `allow_siren` |
| `set_bypass` | `zone`, `bypass` | `allow_bypass` |
| `request_capture` | `zone`, `frames` (1 to 10) | `allow_capture_request` |
| `capture_index` | none | `captures.endpoint.enabled` |
| `status` | none | nothing |
| `zone_info` | `first` | nothing |
| `job_status` | `job_id` | nothing |
| `get_settings`, `get_setting`, `refresh_start` | see the design notes | `config.enabled` |
| `set_setting` | `key`, `value` | `config.allow_write` |
| `enrol_start`, `remove_start` | see the design notes | `config.allow_enrol` |

An action whose flag is off is not registered, so Home Assistant reports it as unknown. Two exceptions:

- `panel_command` exists while any of its three flags is on. A command whose own flag is off is refused with `gate_off`.
- `request_capture` always exists, and is refused while `allow_capture_request` is off.

A refused command fires `esphome.visonic_command_failed`. The arguments of the settings and enrol actions are in [`docs/design/ha-surface.md`](https://github.com/chrisns/visonic-esphome/blob/main/docs/design/ha-surface.md).

## Blueprints

Import these with one click. The badge opens my.home-assistant.io, which hands the blueprint to your own Home Assistant. Each asks for your phone and the firmware's entities when you create an automation from it. They need Home Assistant 2024.10 or later. [blueprints/README.md](https://github.com/chrisns/visonic-esphome/blob/main/blueprints/README.md) says which entity to pick for each input.

<!-- BLUEPRINTS -->

## Known limits

Several are on the [roadmap](roadmap.md).

- **ESPHome drops some alarm entity calls** before the firmware sees them, and Home Assistant shows no error. It drops an arm while the entity is not `disarmed` (home to away, or during an exit delay), a disarm while it reads `unknown`, and a Trigger while disarmed. Use the `arm`, `disarm` and `panel_command` actions instead, as the blueprints do.
- **No PIN.** The alarm entity never asks for a code. With `allow_disarm` on, anyone who can use your Home Assistant can disarm: users, long-lived tokens, wall tablets and voice assistants. Leave `allow_disarm` off if that is not acceptable.
- **Fire, gas, flood, panic and emergency alarms do not make the alarm entity `triggered`.** Only an intruder alarm or the siren does. Watch `Alarm type` and `esphome.visonic_alarm_event` for life-safety alarms.
- **Partitions**: arm, disarm and status only, with the alarm entity following partition 1. See [Scope](scope.md#not-supported-yet).
- **A motion zone trip is an event** (`Zone NN trigger`), not a sensor that stays on for a while.

## Zone sub-devices

With `zones.sub_devices: true`, each zone gets its own device in Home Assistant. That makes areas and dashboards easier.

Things to know:

- **Every slot gets a device**, enrolled or not, because ESPHome fixes devices at build time. Disable the empty ones in Home Assistant. Disabling survives reconnects; deleting does not.
- **Entity ids repeat the zone name** on a fresh install, such as `binary_sensor.zone_01_zone_01`. An install that turns `sub_devices` on later keeps its old ids. Rename them in Home Assistant if you prefer.
- **No `esphome: devices:` list is needed.** The component declares `visonic_zone_01_device` to `visonic_zone_NN_device` itself. An existing list still works, and removing it keeps every device, entity and automation where it was. If your list gave a zone a name other than `Zone NN`, keep that entry or rename the device in Home Assistant.

## Camera captures

With `captures.endpoint.enabled`, the ESP32 serves pictures at `http://<node>:<port>/capture/<capture_id>/<index>` to requests that carry the `X-Capture-Token` header. `esphome.visonic_capture_file` says when one is ready.

The repository's [`ha-package/`](https://github.com/chrisns/visonic-esphome/tree/main/ha-package) folder has a Home Assistant package that fetches the pictures, keeps the last still per zone as a camera and builds a clip. Pictures live in the ESP32's RAM only and are cleared after use.
