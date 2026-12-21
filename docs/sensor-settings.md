# Per-device sensor settings

Some PowerMaster detectors have settings of their own: the reed switch of a door contact with
a wired input, the sensitivity of a shock sensor, the alarm LED of a PIR. The panel keeps them
in its memory, one byte per zone, and sends them to the device. This firmware can read and
change them from Home Assistant, as config entities or through the `set_setting` and
`get_setting` actions.

Everything here goes through the configuration engine, so the usual rules hold:

- a change, and a read too, is only made while the panel is **disarmed and idle** (no
  alarm, no delay, no test): these settings are read in a download session, and a session
  never opens on an armed panel. Armed, the job is refused with `not_disarmed`;
- these settings have no B0 index, so every read and every write is a **download session**:
  one installer login, a few seconds of installer mode and an entry in the panel's log. A
  change is three sessions (read, write, read back). People's jobs may use at most 16 logins
  an hour;
- every write is **read back**. If the panel does not hold the new value the job ends with
  `verify_failed`;
- a value is shown only once it has been **read from the panel**. Nothing is optimistic.

## What can be set

Each setting has a short name (an alias). Which zones it applies to depends on the class of
device enrolled in the zone, which the firmware learns from the panel's own zone records
(the map's `EE_ZONE_SUBTYPE` byte) during the start-up download.

| Alias | Kind | Values | Device classes (PowerMaster-30 map) |
|---|---|---|---|
| `reed_switch` | switch | Enable, Disable | Contact with aux input (42); Shock with contact (52, 53, 54) |
| `alarm_led` | switch | ON, OFF | Motion (1, 3, 4, 6, 7, 8, 10); Contact (41, 42); Shock (51 to 54) |
| `aux_input` | select | Disabled, EOL, Normally open, Normally closed | Contact with aux input (42) |
| `shock_aux_input` | select | Disabled, End of line, Normally open, Normally closed, Double EOL | Shock with aux input (51, 53) |
| `shock_sensitivity` | select | 1 to 19 | Shock (51 to 54) |
| `shock_accumulated` | switch | Enable, Disable | Shock (51 to 54) |
| `motion_sensitivity` | select | HIGH sensitive, LOW sensitive (the PIR event counter) | Motion (1, 4, 6, 7) |
| `pir_sensitivity` | select | LOW sensitive, HIGH sensitive, One Region | Outdoor motion (8); Outdoor camera (10) |

The numbers are the panel's device class bytes. The SD-304 PG2 shock and contact sensor is one
of the shock classes. Other panel maps may list fewer of these rows; a setting the map does
not have answers `unknown_key`.

The aliases are written once, in `tools/mapgen/facts.py` (`ZONE_ALIASES`). The table
generator turns that list into the firmware's alias table, and the YAML schema reads the same
list, so the two cannot drift; `make validate` checks that nobody has written a second copy.

### A contact keeps an input

A contact with an aux input (class 42) has two inputs: its reed switch and its wired input.
With both off it reports nothing at all, so the firmware refuses the write that would do it:

- turning `reed_switch` off while `aux_input` is known to be Disabled, or setting `aux_input`
  to Disabled while `reed_switch` is known to be off, answers `no_input` and sends nothing;
- turning one of them off while the other has not been read yet answers `not_ready`: read
  the other first (`get_setting`, or **Refresh panel config**), then try again. Turning an
  input on never needs the other one.

The same check applies to a write by raw map key. A shock device keeps its shock sensor
whatever its reed switch does, so its reed switch is not guarded.

### What cannot be set

**Glass-break sensitivity.** No PowerMaster map has a setting for it: the GB-501 and GB-502
have nothing to tune over PowerLink. Change them on the device itself.

PIR range and camera options are in the maps but have no alias yet.
They can still be read and written by their raw map key (see below).

## Config entities

Opt in per zone under `config:`. None are built by default, so a build without them costs
nothing.

```yaml
visonic:
  zones:
    sub_devices: true          # optional: puts each entity on its zone's device page (no devices: list needed)
  config:
    enabled: true
    allow_write: true
    zone_entities:
      5: [reed_switch, alarm_led, aux_input]
      7: [shock_sensitivity, reed_switch, shock_accumulated]
      12: [motion_sensitivity]
```

Each alias becomes one entity named "Zone 05 reed switch" (object id
`visonic_zone_05_reed_switch`), in the config category. With `zones.sub_devices: true` on a
fresh install, Home Assistant prefixes the zone device's name instead of the node's, so the
entity id reads `zone_05_zone_05_reed_switch` (friendly name "Zone 05 Zone 05 reed switch");
an install that turned `sub_devices` on later keeps the `visonic_` ids. Either can be renamed
in Home Assistant's entity settings. Rules the build checks:

- `config.enabled` must be on; `allow_write` must be on for the entities to change anything
  (off, a change is refused with `gate_off` and the entity snaps back);
- the zone must be within `zones.slots`, and an alias may appear once per zone;
- panel and zone config entities together: at most 32.

An entity stays **unknown** until its value has been read: press **Refresh panel config**
(it reads every config entity whose device has the setting, in as few sessions as the
addresses allow: one setting for several zones is one table, so usually one session per
alias; a press opens at most 6 sessions and the next press reads the rest), or use one of
the actions. The firmware does not read them by itself after a boot, so they cost no logins
until you ask. An entity whose zone holds a device without
that setting stays unknown for good, and the boot does not guess.

### What they cost

Each zone config entity costs **68 bytes of static RAM** on an ESP32, a switch or a select
alike. Measured on the default `examples/panels/powermaster-30.yaml` build for esp32dev
(ESPHome 2026.10.2, every PowerMaster-30 map), with `tools/size_gate.py`:

| Build | Static RAM (.data + .bss) | Change |
|---|---|---|
| No zone entities (the example as it is) | 165,772 bytes | |
| 12 zone switches (`reed_switch`, `alarm_led` on six zones) | 166,588 bytes | +816 |
| 12 zone switches and 12 zone selects (`aux_input`, `shock_sensitivity` too) | 167,404 bytes | +1,632 |

All of it is `.bss`; `.data` does not move. The image grows by about 110 bytes of flash per
entity. With no `zone_entities` no zone entity is built and none of this is spent. The build prints its own estimate on the "visonic Home Assistant surface" line, at
68 bytes per config entity.

## Actions

`set_setting` and `get_setting` take the alias in the key, as `zone:<n>:<alias>`, so an
automation never needs the panel's irregular map keys:

```
action: esphome.<node>_set_setting
data:
  key: "zone:7:shock_sensitivity"
  value: "12"
```

A select value may be the option's number or, in builds made with the map's display text
(the default), its label (`"LOW sensitive"`). A switch takes `1` or `0`.

The raw map key still works (for example `EE_DET_CONT_REED_SWITCH_N1+4` for zone 5), and the
same device class check applies to a write by raw key: a byte the device is known not to use is never written. While the class is not known, a raw key write goes ahead as it always did, except that the contact input guard below still applies to it.

## Answers

| Code | When |
|---|---|
| `not_applicable` | the device in that zone has no such setting (a plain contact has no reed switch setting) |
| `no_input` | the write would leave a contact with no input: its reed switch and its wired input both off |
| `not_ready` | a read or write by alias, and the zone's device class is not known yet (the start-up download has not finished, or the zone is empty) |
| `not_disarmed` | the panel is armed, or in alarm, a delay or a test |
| `invalid` | the value is not one the map allows (shock sensitivity 20, say) |
| `unknown_key` | no such alias, zone number out of range, or the panel's map does not have the row |
| `budget` | the login budget for the hour is spent |

`not_applicable`, `no_input`, `not_ready` (for an unknown class or an unread input), `invalid` and `unknown_key` are given
before any frame is sent to the panel. `not_disarmed` is checked before every session too.

## Not yet confirmed on a real panel

I have tested the reads, the writes and every refusal against the simulated panel, not against
a real one. One thing in particular still needs a live test: whether a PowerG device picks up
a changed setting at its next supervision message or straight away. Until that is tested,
expect a change to reach the device some minutes after the panel accepts it.
