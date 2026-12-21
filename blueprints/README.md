# Home Assistant blueprints

Automation blueprints for the visonic-esphome firmware. Each one listens to the events and entities the firmware creates through Home Assistant's built-in ESPHome integration, so nothing else needs installing. Notifications go to a Home Assistant companion app device that you pick when you create the automation.

Click a badge to import a blueprint into your Home Assistant (it opens my.home-assistant.io, which hands the link to your own instance). Or, in Home Assistant, go to **Settings > Automations & scenes > Blueprints > Import blueprint** and paste the raw file link.

Each blueprint needs Home Assistant 2024.10 or later. They are tested against Home Assistant 2026.11 (`tests/ha6b/test_blueprints.py`).

## Arming, armed, disarmed and triggered notifications

A push when the alarm starts its exit delay, is armed or disarmed, starts its entry delay or is triggered, with who did it and the zone.

[![Import blueprint](https://my.home-assistant.io/badges/blueprint_import.svg)](https://my.home-assistant.io/redirect/blueprint_import/?blueprint_url=https%3A%2F%2Fraw.githubusercontent.com%2Fchrisns%2Fvisonic-esphome%2Fmain%2Fblueprints%2Fautomation%2Fvisonic%2Falarm_state_notify.yaml) [Source](automation/visonic/alarm_state_notify.yaml)

## Alarm triggered critical alert

A critical push (sounds on silent on iOS) the moment the alarm is triggered, with the cause and the zone, and a backstop on the alarm entity.

[![Import blueprint](https://my.home-assistant.io/badges/blueprint_import.svg)](https://my.home-assistant.io/redirect/blueprint_import/?blueprint_url=https%3A%2F%2Fraw.githubusercontent.com%2Fchrisns%2Fvisonic-esphome%2Fmain%2Fblueprints%2Fautomation%2Fvisonic%2Falarm_triggered_critical.yaml) [Source](automation/visonic/alarm_triggered_critical.yaml)

## PIR camera capture notification

A push when a PIR camera has sent its pictures, with the latest still from the capture package's Local file camera.

[![Import blueprint](https://my.home-assistant.io/badges/blueprint_import.svg)](https://my.home-assistant.io/redirect/blueprint_import/?blueprint_url=https%3A%2F%2Fraw.githubusercontent.com%2Fchrisns%2Fvisonic-esphome%2Fmain%2Fblueprints%2Fautomation%2Fvisonic%2Fcapture_notify.yaml) [Source](automation/visonic/capture_notify.yaml)

## Motion zone turns on a light

Turns a light on when an alarm motion zone trips and off again after a quiet spell, optionally only after dark and while disarmed.

[![Import blueprint](https://my.home-assistant.io/badges/blueprint_import.svg)](https://my.home-assistant.io/redirect/blueprint_import/?blueprint_url=https%3A%2F%2Fraw.githubusercontent.com%2Fchrisns%2Fvisonic-esphome%2Fmain%2Fblueprints%2Fautomation%2Fvisonic%2Fmotion_light.yaml) [Source](automation/visonic/motion_light.yaml)

## Door or window left open

Warns when the alarm starts arming with a door or window open, and optionally when one has been open too long.

[![Import blueprint](https://my.home-assistant.io/badges/blueprint_import.svg)](https://my.home-assistant.io/redirect/blueprint_import/?blueprint_url=https%3A%2F%2Fraw.githubusercontent.com%2Fchrisns%2Fvisonic-esphome%2Fmain%2Fblueprints%2Fautomation%2Fvisonic%2Fopen_while_arming.yaml) [Source](automation/visonic/open_while_arming.yaml)

## Panel link or board offline

Warns when the firmware loses the panel, the board goes offline or the cloud link drops, and again when it is back.

[![Import blueprint](https://my.home-assistant.io/badges/blueprint_import.svg)](https://my.home-assistant.io/redirect/blueprint_import/?blueprint_url=https%3A%2F%2Fraw.githubusercontent.com%2Fchrisns%2Fvisonic-esphome%2Fmain%2Fblueprints%2Fautomation%2Fvisonic%2Fpanel_link_lost.yaml) [Source](automation/visonic/panel_link_lost.yaml)

## Silence the siren from a notification

A push with a Silence siren button while the siren sounds. Needs `allow_mute: true`.

[![Import blueprint](https://my.home-assistant.io/badges/blueprint_import.svg)](https://my.home-assistant.io/redirect/blueprint_import/?blueprint_url=https%3A%2F%2Fraw.githubusercontent.com%2Fchrisns%2Fvisonic-esphome%2Fmain%2Fblueprints%2Fautomation%2Fvisonic%2Fsiren_silence.yaml) [Source](automation/visonic/siren_silence.yaml)

## Low battery, tamper and trouble alerts

The panel's own trouble events as they happen, a quieter push when each clears, and an optional daily summary.

[![Import blueprint](https://my.home-assistant.io/badges/blueprint_import.svg)](https://my.home-assistant.io/redirect/blueprint_import/?blueprint_url=https%3A%2F%2Fraw.githubusercontent.com%2Fchrisns%2Fvisonic-esphome%2Fmain%2Fblueprints%2Fautomation%2Fvisonic%2Ftrouble_alert.yaml) [Source](automation/visonic/trouble_alert.yaml)

## Which entities to pick

The firmware names its entities after the ESPHome node. With a node called `visonic`:

| Blueprint input | Entity |
|---|---|
| Alarm panel | `alarm_control_panel.visonic_alarm`. Every blueprint that listens to the firmware's `esphome.visonic_*` events asks for it and keeps only events from that board, so another ESPHome node firing the same names is ignored. An automation made from an earlier version of such a blueprint needs this input added. |
| Link sensors | `binary_sensor.visonic_panel_link`, and `binary_sensor.visonic_cloud_link` with the cloud uplink |
| Doors and windows | `binary_sensor.visonic_zone_NN` for each contact zone (its device class comes from `zones.device_class` and `zones.overrides`) |
| Motion | `event.visonic_zone_NN_trigger` for each motion zone |
| Daily summary sensors | `binary_sensor.visonic_zone_NN_battery_low`, `_trouble`, `_tamper` and `binary_sensor.visonic_panel_trouble` |

With `zones.sub_devices: true` the zone entities sit on their own devices; the selectors filter on the integration or the device class, so they still find them. Their entity ids then depend on when the zone devices first appeared:

- **Turned on for an existing install:** Home Assistant moves the entities to the zone devices and keeps the ids above (`binary_sensor.visonic_zone_01`).
- **On from a fresh install:** Home Assistant builds the id from the device name and the entity name, so the zone's device name appears twice: `binary_sensor.zone_01_zone_01`, `event.zone_03_zone_03_trigger`, `binary_sensor.zone_02_zone_02_battery_low`, with friendly names such as "Zone 01 Zone 01 trigger".

Both work. If you prefer the short ids, rename the entity ids in Home Assistant (Settings, Entities, the entity, its settings). The firmware does not rename them for you: the unique id is tied to the compiled name, so a rename in the firmware would make new entities.

## Packages instead

If you prefer plain YAML, `ha-package/` has packages that do the same jobs and more (the capture fetcher, the countdown pushes). They send to `notify.visonic_phone`: make a notify group of that name, or replace it with your phone's notify action.
