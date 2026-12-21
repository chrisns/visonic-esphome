---
title: Install
nav: Install
order: 4
description: Step by step, from a bare ESP32 to a working Visonic alarm in Home Assistant.
---

This page takes you from a bare ESP32 to your alarm working in Home Assistant. Each step says what you should see when it has worked. Allow an hour or so.

## Before you start

You need:

- an ESP32 board, a USB cable, four wires and a Schottky diode, or a USB supply instead of the diode (see [Hardware and wiring](hardware.md));
- a PowerMaster panel at firmware 17 or above (see [Scope](scope.md));
- the panel's installer code, to read the download code from the installer menu;
- one of the panel's user codes;
- a computer, or Home Assistant with the ESPHome Device Builder add-on.

> [!WARNING]
> Keep the ESP32 off the panel until step 7. Once it runs, the firmware ends any installer session it finds on the panel, which would throw you out of the menu.

## Step 1: Install ESPHome

Use one of these:

- **In Home Assistant**: Settings, Add-ons, add the **ESPHome Device Builder**.
- **On your computer**: `pip install esphome` (Python 3.11 or later), or `brew install esphome` on a Mac.

You need ESPHome 2026.10 or later. Older releases do not work.

**You should see:** the Device Builder dashboard opens, or `esphome version` prints 2026.10 or later.

## Step 2: Note the panel's codes

Do this at the keypad.

1. **The download code.** Enter installer mode with the installer code and find the "UL/DL code". It is 4 hex digits. Panel defaults are `5650` or `AAAA`. The [installer's guide](https://docs.johnsoncontrols.com/visonic/api/khub/documents/rXaXWxpUWK9fHY7vNtwbnw/content) shows where it is in the menu.
2. **A user code.** Any one of the panel's 4 digit user codes. The firmware arms and disarms with it. I suggest a spare user code set aside for the ESP32, so you can change or remove it later without touching your own.

> [!WARNING]
> If the download code is `0000`, change it at the panel. `0000` turns the download off, and the build refuses it.

**You should see:** two codes written down, and the installer menu closed.

## Step 3: Copy the example

Copy these from the repository into your ESPHome folder. With the Device Builder that is `/config/esphome/`.

- [`examples/visonic-powermaster.yaml`](https://github.com/chrisns/visonic-esphome/blob/main/examples/visonic-powermaster.yaml). Rename it, for example to `visonic.yaml`.
- The [`examples/common/`](https://github.com/chrisns/visonic-esphome/tree/main/examples/common) folder, beside it.

The example includes `common/visonic-base.yaml`. Without the folder the build stops with "Error including file".

> [!TIP]
> To copy one file only, use the commented `packages:` block in the example instead of the `!include` line. It fetches the shared settings from GitHub.

The example fetches the component from GitHub:

```yaml
substitutions:
  visonic_source: github://chrisns/visonic-esphome@main
```

Once releases are tagged, pin one instead of `main` (for example `@v1.0.0`). A rebuild then never picks up a change you did not choose.

**You should see:** `visonic.yaml` and a `common` folder side by side.

## Step 4: Set your panel model

The example is set up for a PowerMaster-30: `type: powermaster_30` and `maps: [pmax_8_63]`.

For any other model, open your model's file in [`examples/panels/`](https://github.com/chrisns/visonic-esphome/tree/main/examples/panels). Copy its `type:` line and its whole `maps:` list into your YAML. The firmware picks the map that matches your panel.

Without a matching map, arming, disarming and zones still work. Panel settings do not.

**You should see:** `type:` and `maps:` in your YAML match your panel.

## Step 5: Fill in secrets

Copy [`examples/secrets.example.yaml`](https://github.com/chrisns/visonic-esphome/blob/main/examples/secrets.example.yaml) to `secrets.yaml` beside your YAML. The Device Builder already has one at `/config/esphome/secrets.yaml`: add the lines to it.

| Secret | What to put |
|---|---|
| `wifi_ssid`, `wifi_password` | Your Wi-Fi |
| `api_encryption_key` | The output of `openssl rand -base64 32` |
| `visonic_download_code` | The download code, for example `"5650"` |
| `visonic_user_code` | The user code, for example `"1234"` |
| `visonic_capture_token` | The output of `openssl rand -hex 16` |

Put every code in quotes. YAML reads `0123` as a number and drops the zero.

The capture token needs a value even if you never use captures, because the example reads it.

> [!NOTE]
> The build refuses the example's placeholders for the codes, the API key and the capture token. It does not check the Wi-Fi name and password. Leave those as placeholders and the board builds, but never joins your network.

**You should see:** no `XXXX` or `your-wifi` text left in `secrets.yaml`.

## Step 6: Flash over USB

Plug the ESP32 into your computer. It is not on the panel yet.

- **Device Builder**: open the device, Install, "Plug into this computer". Or "Manual download", then [ESPHome Web](https://web.esphome.io/).
- **Command line**: `esphome run visonic.yaml` and pick the serial port.

The first build takes several minutes. If the port is not listed, the board may need its USB driver (CP210x or CH340). On Linux you may need to be in the `dialout` group.

**You should see:** the log shows the board joining Wi-Fi and the API starting. `Panel link` stays off. That is right: no panel is connected yet.

## Step 7: Connect the panel

![Wiring overview](assets/wiring-overview.svg "TX, RX and ground, plus 3.75 V through a Schottky diode, or USB power instead")

1. Power the panel fully off: mains and battery.
2. Remove the PowerLink3 (PL3.1) module if one is fitted. The panel takes one PowerLink device.
3. Fit the wires as on [Hardware and wiring](hardware.md).
4. Power the ESP32: from the panel's 3.75 V pin through a Schottky diode, or from USB.
5. Power the panel back on.

> [!WARNING]
> Never wire the panel's 3.75 V pin straight to the ESP32's 3V3 pin: it is above the ESP32's limit and can overheat the board. Fit a Schottky diode, or power from USB. See [Hardware and wiring](hardware.md#power).

The firmware now enrols itself as the panel's PowerLink device, using the download code. On a PowerMaster-10, -30 or -33 this happens on its own: it tries once a minute for about ten minutes. The PowerMaster-360 and 360R have no automatic enrolment.

**You should see:** `Panel link` comes on, and `Panel mode` goes from `starting` through `download` to `powerlink` within a few minutes.

If `Code mismatch` comes on instead, the panel refused a code: see [Troubleshooting](troubleshooting.md#code-mismatch-is-on).

## Step 8: Add it to Home Assistant

Go to Settings, Devices and services. The device should be under Discovered. Press Configure and paste the API encryption key.

If it is not there, add it by hand: Add integration, ESPHome, host `visonic.local` (your node name) or the board's IP address, port `6053`.

You do not need to tick "Allow the device to perform Home Assistant actions".

**You should see:** a Visonic device with an `Alarm` entity showing your panel's state, and a `Zone NN` sensor for each enrolled zone.

## Step 9: Name your zones

Zones arrive as `Zone 01`, `Zone 02` and so on. Rename them in Home Assistant (entity settings, Name), not in the YAML: a compiled name is the entity's identity.

To find which slot is which room, open each door and walk past each detector, and watch which `Zone NN` changes.

The `zone_info` action also lists each slot's sensor type and state. It is named after your node (`esphome.<node>_zone_info`, with `-` as `_`):

```yaml
action: esphome.visonic_zone_info
data:
  first: 1
response_variable: zones
```

Every zone shows as a window by default. Set doors, motion sensors and the rest in the YAML with `zones.overrides`, for example `7: {device_class: door}`, then reflash.

**You should see:** each zone named after its room, with the right icon.

## Optional extras

- **The Visonic app**: turn on the [cloud uplink](cloud.md).
- **Ready-made automations**: import the [blueprints](home-assistant.md#blueprints). To install them by hand, copy [`blueprints/automation/visonic/`](https://github.com/chrisns/visonic-esphome/tree/main/blueprints/automation/visonic) to `/config/blueprints/automation/visonic/` and reload automations.
- **Every option**: the [configuration reference](configuration.md).

## Updating later

Updates go over Wi-Fi, encrypted with your API key: `esphome run visonic.yaml`, or Install, "Wirelessly". If you pinned a release tag, change the tag first and read the release notes.

> [!WARNING]
> Disarm the panel before you update, and wait for `Safe to update` to come on. It stays off while the panel is armed, in alarm or busy with a download. An update restarts the ESP32; the firmware logs out of the panel cleanly first.
