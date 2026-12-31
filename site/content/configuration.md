---
title: Configuration reference
nav: Configuration
order: 5
description: Every option of the visonic ESPHome component, with defaults and the build rules it enforces.
---

Most people need only the example YAML from [Install](install.md), with their panel model set. Use this page when you want to change something.

## Minimal build

A complete build in one file. It is the same as the example, without the optional blocks and the `packages:` split.

```yaml
substitutions:
  name: visonic
  friendly_name: Visonic

esphome:
  name: ${name}
  friendly_name: ${friendly_name}

esp32:
  board: esp32dev
  framework:
    type: esp-idf

external_components:
  - source: github://chrisns/visonic-esphome@main
    components: [visonic, visonic_core, visonic_home]
    refresh: 1d

logger:
  level: INFO

wifi:
  ssid: !secret wifi_ssid
  password: !secret wifi_password
  reboot_timeout: 0s

api:
  reboot_timeout: 0s
  encryption:
    key: !secret api_encryption_key
  custom_services: true
  homeassistant_services: true

ota:
  - platform: esphome
    encryption: {}

time:
  - platform: homeassistant
    timezone: Europe/London

uart:
  id: panel_uart
  rx_pin: GPIO17
  tx_pin: GPIO16
  baud_rate: 9600
  rx_buffer_size: 2048
  tx_buffer_size: 512

visonic:
  uart_id: panel_uart
  run_master: true
  panel:
    download_code: !secret visonic_download_code
    user_code: !secret visonic_user_code
  zones:
    slots: 36
  home_assistant:
    allow_arm: true
    allow_disarm: true
    allow_bypass: true
    allow_mute: true
    allow_panic: false
    allow_siren: false
    allow_capture_request: true
```

## Full `visonic:` block

Every everyday option, at its default unless the comment says otherwise. The tables below explain each one.

```yaml
visonic:
  uart_id: panel_uart
  mode: master
  run_master: true
  time_sync: false
  panel:
    type: powermaster_30
    maps: [pmax_8_63]          # default for powermaster_30 only
    map_variant: full
    download_code: !secret visonic_download_code
    user_code: !secret visonic_user_code
    # panel_id: !secret visonic_panel_id    # cloud only
    baud: auto
    # exit_delay: 30s
    # entry_delay: 30s
  boot:
    hold: 20s
    hold_zone_list: 90s
  zones:
    slots: 36
    entities: [state, trigger, battery_low, trouble]
    device_class: window
    sub_devices: false
    overrides:
      7: {device_class: door}  # example
  home_assistant:              # every allow flag must be written out
    allow_arm: false
    allow_disarm: false
    allow_bypass: false
    allow_mute: false
    allow_panic: false
    allow_siren: false
    allow_capture_request: false
    arm_home_instant: false
    arm_away_instant: false
  cloud:
    enabled: false             # see the Cloud page before turning it on
  config:
    enabled: false
    allow_write: false
    allow_enrol: false
  captures:
    slots: 2
    slot_size: 16384
    endpoint:
      enabled: false
      port: 8080
      token: !secret visonic_capture_token
  actions:
    response_size: 4096
    inline_wait: 20s
  diagnostics:
    extra_entities: []
  timing:
    panel_quiet: 60s
```

Options marked *secret* must come from `secrets.yaml` as `!secret name`. Durations take ESPHome's usual forms, such as `20s` or `2min`.

## Top level

| Option | Default | What it does |
|---|---|---|
| `uart_id` | required | The `uart:` bus wired to the panel: 9600 baud, 8N1, `rx_buffer_size` 2048 or more, `tx_buffer_size` 512 or more. |
| `run_master` | `true` on an ESP32 | Take the PowerLink link. With `false` the master, the cloud uplink and panel settings are not built, and the firmware does not talk to the panel. |
| `mode` | `master` | `observer` listens only. It has no transmit code, needs no codes, and every allow flag must be off. Its UART has no `tx_pin`. |
| `time_sync` | `false` | Set the panel's clock. Needs a `time:` component. |

## `panel:`

| Option | Default | What it does |
|---|---|---|
| `type` | `powermaster_30` | Your model: `powermaster_10`, `powermaster_30`, `powermaster_33`, `powermaster_360` or `powermaster_360r`. |
| `maps` | `[pmax_8_63]` for a PowerMaster-30, otherwise none | Settings maps to build in. Copy your model's list from `examples/panels/`. No map means no panel settings. |
| `map_variant` | `full` | `lean` drops labels and option names to save flash. |
| `download_code` | *secret*, required | 4 hex digits. Never `0000`. |
| `user_code` | *secret*, required | 4 digits. Used to arm and disarm. |
| `panel_id` | *secret* | 6 hex digits. Needed for the cloud. |
| `baud` | `auto` | `9600` keeps the line at 9600 instead of moving to 38400. |
| `exit_delay`, `entry_delay` | unset | Your panel's delays (0 to 255 s). Only passed to Home Assistant, for countdown cards. |

The maps live in `third_party/visonic-maps/maps/`. `python3 tools/mapgen/mapgen.py --list` prints them. If the firmware finds no map for your panel, its log names the one it wants.

## `zones:`

| Option | Default | What it does |
|---|---|---|
| `slots` | `36` | Zone slots to build (1 to 64). Every slot costs RAM. 36 is tested. |
| `entities` | `[state, trigger, battery_low, trouble]` | Entities per slot. Add `tamper` if you want it. Must hold `state`. |
| `device_class` | `window` | The class of every `Zone NN` sensor. |
| `overrides` | none | Per slot: `device_class`, `disabled_by_default`. Example: `7: {device_class: door}`. |
| `names` | none | Names for Apple Home and the board's page. Example: `7: Kitchen Door`. See [names](apple-home.md#names). |
| `sub_devices` | `false` | Put each slot on its own Home Assistant device. See [zone sub-devices](home-assistant.md#zone-sub-devices). |

Slots with no device enrolled are hidden at boot. The `Zone NN bypass` switch comes from `home_assistant.allow_bypass`, not from `entities`.

## `home_assistant:`

Every flag is off by default. **Write every allow flag out**, `true` or `false`, so each is a choice you made.

| Option | What it lets Home Assistant do |
|---|---|
| `allow_arm` | Arm home and away. With `allow_disarm` too, change mode while armed. |
| `allow_disarm` | Disarm. |
| `allow_bypass` | Bypass zones. Adds a `Zone NN bypass` switch per slot. |
| `allow_mute` | Mute a sounding siren. |
| `allow_panic` | Raise a panic alarm. |
| `allow_siren` | Sound the siren. |
| `allow_capture_request` | Ask a camera PIR for pictures. |
| `arm_home_instant`, `arm_away_instant` | Not gates: the alarm entity arms with no exit delay. |

## `cloud:`

See [Cloud uplink](cloud.md). With `enabled: true`, `host`, `port`, `https_port` and `tls_verify` are required, and every allow flag must be written out.

| Option | Default | What it does |
|---|---|---|
| `enabled` | `false` | Run the PowerManage uplink. |
| `dry_run` | `false` | Log what it would send, without opening a socket. |
| `host` | required | The PowerManage server. |
| `port` | required | The PowerLink session port (5001). |
| `https_port` | required | The HTTPS port (8443). |
| `tls_verify` | required | `none` (what the PL3.1 does) or `ca`. |
| `ca_certificate` | none | One PEM root certificate, for `tls_verify: ca`. |
| `encryption_key` | *secret* | 32, 48 or 64 hex digits. Turns on the encrypted link. Needs a `time:` component. Untested against the real service. |
| `allow_arm` | `false` | The cloud may arm and disarm. |
| `allow_mute` | `false` | The cloud may mute a siren. |
| `allow_write` | `false` | The cloud may change panel settings. |
| `allow_download` | `false` | The cloud may read the panel's whole memory, user codes included. |
| `allow_images` | `false` | The cloud may receive camera pictures. |
| `allow_code_reads` | `false` | The cloud may read settings that hold codes. |

### LTE backup

`cloud: lte:` turns on the [LTE backup](lte.md). It needs an ESP32-S3 with PSRAM, ESPHome 2026.12 or later, and a `modem:` block with `reboot_timeout: 0s`. Write `lte: {}` for the defaults.

| Option | Default | What it does |
|---|---|---|
| `lte.link_grace` | `15s` | Wi-Fi itself gone for this long: LTE takes over. |
| `lte.fail_after` | `75s` | Wi-Fi up, but the cloud failing for this long: LTE takes over. |
| `lte.return_after` | `5min` | The least time on LTE. Then the cloud must answer over Wi-Fi three times in a row. |

## `config:`

| Option | Default | What it does |
|---|---|---|
| `enabled` | `false` | Read panel settings. Adds the settings actions and entities. Needs a map. |
| `allow_write` | `false` | Change settings. Only while the panel is disarmed and idle. |
| `allow_enrol` | `false` | Enrol and remove devices. |
| `entities` | all eight | Panel settings that get an entity (see below). |
| `zone_entities` | none | Per-device sensor settings as entities (see below). |

The eight panel settings are `EE_KP_BEEPS_VOL_LEVEL`, `EE_CHIME_SIGNAL_VOL_LEVEL`, `EE_EXIT_ENTRY_BEEPS_VOL_LEVEL`, `EE_CONFIRM_BEEPS_VOL_LEVEL`, `EE_TROUBLE_BEEPS_VOL_LEVEL`, `EE_VOICE_VOLUME_VOL_LEVEL`, `EE_VOICE_OPTIONS` and `EE_SQUAWK_OPTION`.

`zone_entities` takes a list of settings per zone, for example `5: [reed_switch, aux_input]`. The names are `reed_switch`, `alarm_led`, `aux_input`, `shock_aux_input`, `shock_sensitivity`, `shock_accumulated`, `motion_sensitivity` and `pir_sensitivity`.

- The zone must be within `zones.slots`.
- Panel and zone entities together: 32 at most.
- Each costs 68 bytes of static RAM.
- A write that would leave a contact with neither its reed switch nor its wired input is refused with `no_input`.

More in [sensor settings](https://github.com/chrisns/visonic-esphome/blob/main/docs/sensor-settings.md).

## `captures:`

| Option | Default | What it does |
|---|---|---|
| `slots` | `2` | Pictures held in RAM: 2 to 8. |
| `slot_size` | `16384` | Bytes per slot (8 to 64 KB). Keep the default unless you have measured. |
| `endpoint.enabled` | `false` | Serve pictures and the debug dump over HTTP. |
| `endpoint.port` | `8080` | The endpoint's port. |
| `endpoint.token` | *secret* | 16 to 64 printable characters, no spaces. Sent as the `X-Capture-Token` header. |

## Updates on trial

`update_needs_panel: 5min`, at the top level of `visonic:`, puts a firmware installed over the network on trial. It is kept once it has full PowerLink. If that does not happen in time, or it crashes first, the previous firmware comes back by itself. It needs:

```yaml
safe_mode:
  boot_is_good_after: 10min        # longer than update_needs_panel
  boot_is_good_on_shutdown: false
```

Starting another update ends the trial and keeps the firmware that is running. Do not use it with a panel that only ever reaches `standard` or `standard_plus`: every update would be undone.

## Smaller blocks

| Option | Default | What it does |
|---|---|---|
| `boot.hold` | `20s` (5 to 60 s) | How long entities wait at boot for the first panel status. |
| `boot.hold_zone_list` | `90s` (30 to 300 s) | How long to wait for the zone list before showing every slot. Not below `hold`. |
| `actions.response_size` | `4096` | Largest action answer in bytes (2048 to 16380). Larger answers are paged. |
| `actions.inline_wait` | `20s` (1 to 25 s) | How long an action waits before it returns a job id instead. |
| `diagnostics.extra_entities` | none | Add `trouble_detail` (a text sensor: why `Panel trouble` is on and which zones are behind it, for example `communication (missing: 12; low battery: 4, 12)`) and `panel_event` (an event entity). |
| `entities` | none | Per hub entity, such as `last_event`: `icon`, `disabled_by_default`, `internal`. |
| `timing.panel_quiet` | `60s` (45 to 240 s) | Silence before `Panel link` goes off. |

The Home Assistant options (`home_assistant:`, `boot:`, `zones:` entities, `actions:`, `diagnostics:`, `entities:`, `timing:` and the config entities) need an `api:` block.

## Options that are refused

These are accepted by name but not built in this version. The build refuses them so they do not silently do nothing:

- `zones.trigger_pulse` and `zones.trigger_hold`. Use the `Zone NN trigger` event entity.
- `zones.device_class: auto`.
- `captures.slots: 0`, `captures.backpressure`, `captures.request_queue` and `captures.fetch_hold`.
- `diagnostics.frame_log` other than `none`.
- `advanced:`, unless it also holds `bench: true`. Leave it out.
- The test-only options `host_serial`, `https_stub_port`, `self_test` and `fake_panel`.

## `apple_home:` and `web:`

Apple Home straight from the board, and a page of its own. Both are off unless you write them. Every option is on the [Apple Home page](apple-home.md#options).

## What the build refuses

The build checks the rest of your YAML too, and stops with a message that says what to change. Each rule protects the alarm:

- **Nothing may reboot the alarm when something else goes away.** `api: reboot_timeout: 0s`. `wifi: reboot_timeout:` written out. `mqtt: reboot_timeout: 0s`, and no `mqtt:` beside `api:`.
- **Encrypted control only.** `api: encryption: key:`. OTA platform `esphome` with an `encryption:` block. `api: custom_services: true` and `homeassistant_services: true`.
- **Separate secrets.** The API key, the capture token and any OTA password must all differ.
- **No back doors.** No `captive_portal`, `web_server`, `prometheus`, Wi-Fi `ap:`, `esp32_improv`, `improv_serial` or `deep_sleep`.
- **No codes in logs.** `logger: level:` at most `DEBUG`. The logger and `debug:` stay off the panel UART, and the panel UART is never on `GPIO1`.
- **Codes from secrets.** Codes, panel id, keys and token only as `!secret`, written as text in quotes.
- **No weak way in.** `apple_home:` and `web:` need a strong setup code or password through `!secret`, and a port of their own.
- **The basics.** ESP32 with the `esp-idf` framework, `esphome: friendly_name:` set, one `visonic:` block, and a `time:` component with `cloud.encryption_key` or `time_sync`.

The full list, with the reason for each rule, is in [`docs/design/yaml-schema.md`](https://github.com/chrisns/visonic-esphome/blob/main/docs/design/yaml-schema.md).
