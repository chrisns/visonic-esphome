# visonic-esphome

**Connect a Visonic PowerMaster alarm to Home Assistant with an ESP32 and a few wires.**

The ESP32 plugs into the panel's serial connector, where a PowerLink3 (PL3.1) module would go, and takes its place. It gives you an alarm entity, zone sensors, bypass switches, events and actions in Home Assistant through the built-in ESPHome integration. Optionally it keeps the Visonic app working through the PowerManage cloud, with an LTE modem as the backup when broadband fails.

```mermaid
flowchart LR
  P["PowerMaster panel"] <-->|"3.3 V serial and power"| E["ESP32 running visonic-esphome"]
  E <-->|"ESPHome API"| H["Home Assistant"]
  E <-.->|"optional, over Wi-Fi or LTE"| C["Visonic PowerManage cloud and app"]
```

Documentation: **https://chrisns.github.io/visonic-esphome/**

> [!WARNING]
> **It is an alarm.** This is a community project, not a certified product. Test it on your own panel before you rely on it, keep the keypad and fobs as your main controls, and read [Safety and security](https://chrisns.github.io/visonic-esphome/security.html). Not affiliated with Visonic, Tyco or Johnson Controls.

## Scope

| Panel | Status |
|---|---|
| PowerMaster-30 (G2) | **Supported, tested live** since 19 December 2026 |
| PowerMaster-10 (G2) | Expected to work, untested |
| PowerMaster-33 (G2) | Possible, untested |
| PowerMaster-360 / 360R | Probably not |
| PowerMax family | Out of scope: use [davesmeghead/visonic](https://github.com/davesmeghead/visonic) |

Panel firmware 17 or above. More on the [scope page](https://chrisns.github.io/visonic-esphome/scope.html).

## Quick start

1. **Get the parts**: a classic ESP32 (WROOM-32), four wires and a Schottky diode (or a USB supply). See [Hardware](https://chrisns.github.io/visonic-esphome/hardware.html).
2. **Install ESPHome** 2026.10 or later (2026.12 for the LTE backup).
3. **Note the panel's codes** at the keypad: the download code (installer menu, "UL/DL code") and one user code.
4. **Copy** [`examples/visonic-powermaster.yaml`](examples/visonic-powermaster.yaml) and the [`examples/common/`](examples/common/) folder into your ESPHome folder. For a model other than the PowerMaster-30, copy `type` and `maps` from [`examples/panels/`](examples/panels/).
5. **Fill in** `secrets.yaml` from [`examples/secrets.example.yaml`](examples/secrets.example.yaml). Quote every code.
6. **Flash over USB**, with the ESP32 not yet on the panel.
7. **Wire it up** with the panel fully off: panel TX to `GPIO17`, panel RX to `GPIO16`, ground to ground. Power the ESP32 from the panel's 3.75 V pin through a Schottky diode, or from USB. `Panel mode` should reach `powerlink`.
8. **Adopt it** in Home Assistant: Settings, Devices and services, Configure, paste the API key.

> [!WARNING]
> Never wire the panel's 3.75 V pin straight to the ESP32's 3V3 pin: it is above the ESP32's limit and can overheat the board. Fit a Schottky diode, or power from USB. See [Hardware](https://chrisns.github.io/visonic-esphome/hardware.html#power).

The [install page](https://chrisns.github.io/visonic-esphome/install.html) has every step, with what you should see.

## Apple Home, with or without Home Assistant

The board can be an Apple Home accessory by itself: arm, disarm, sensors, bypass and camera pictures. A page on the board does the rest, including the panel's settings. New: it runs on my real panel, where sensors, bypass and camera pictures work in Apple Home. I have not armed the real panel from Apple Home yet, nor used the page on it. Start from [`examples/visonic-standalone.yaml`](examples/visonic-standalone.yaml) and the [Apple Home page](https://chrisns.github.io/visonic-esphome/apple-home.html).

## LTE backup

With an ESP32-S3 and a small LTE modem, the link to the PowerManage cloud moves to the mobile network when Wi-Fi or broadband fails, and moves back by itself. Only that link can use LTE, outbound only. It has run on my own panel since 29 December 2026. Start from [`examples/visonic-lte-s3.yaml`](examples/visonic-lte-s3.yaml) and the [LTE backup page](https://chrisns.github.io/visonic-esphome/lte.html).

## Documentation

- [Hardware and wiring](https://chrisns.github.io/visonic-esphome/hardware.html)
- [Install](https://chrisns.github.io/visonic-esphome/install.html)
- [Configuration reference](https://chrisns.github.io/visonic-esphome/configuration.html)
- [Home Assistant](https://chrisns.github.io/visonic-esphome/home-assistant.html): entities, events, [actions](https://chrisns.github.io/visonic-esphome/home-assistant.html#actions) and [blueprints](https://chrisns.github.io/visonic-esphome/home-assistant.html#blueprints)
- [Apple Home and the board's page](https://chrisns.github.io/visonic-esphome/apple-home.html)
- [Cloud uplink](https://chrisns.github.io/visonic-esphome/cloud.html)
- [LTE backup](https://chrisns.github.io/visonic-esphome/lte.html)
- [Safety and security](https://chrisns.github.io/visonic-esphome/security.html)
- [Troubleshooting](https://chrisns.github.io/visonic-esphome/troubleshooting.html) and [reporting a bug](https://chrisns.github.io/visonic-esphome/reporting-a-bug.html)
- [Roadmap](https://chrisns.github.io/visonic-esphome/roadmap.html)

## Security

Report vulnerabilities privately through [SECURITY.md](SECURITY.md).

I accept these risks, as the official PowerLink module does:

- The cloud link's encryption gives privacy, not authentication, so recorded frames could be replayed.
- `cloud.allow_write` also lets the cloud send panic, siren and bypass.
- The capture endpoint and the debug dump use a static token over plain HTTP. Keep the board on a trusted LAN.

## Development

```sh
make test        # native test suites
make ha6         # Home Assistant surface contract test
make home-san    # Apple Home and the page (needs tests/home/requirements.txt and FFmpeg)
make examples    # compile every example panel build
```

Design notes are in [`docs/design/`](docs/design/), starting with `INDEX.md` and `safety-gates.md`. Never commit a real panel id, code, capture, IP address or live log. Fixtures use the fake panel id `1A2B3C`, and the pre-commit leak check enforces it.

## Credits

Apple Home uses [Monocypher](https://monocypher.org) 4.0.2 by Loup Vaillant, in `components/visonic_home/`, under its own terms.

A C++ port, for ESPHome, of [pyvisonic](https://github.com/davesmeghead/pyvisonic) 4.1.6 and parts of the [visonic](https://github.com/davesmeghead/visonic) Home Assistant integration, both by **davesmeghead**. Files derived from either say so in their header.

Visonic, PowerMaster, PowerMax, PowerLink and PowerManage are trademarks of Visonic Ltd, part of Johnson Controls. This project is not affiliated with, endorsed by or supported by Visonic, Tyco or Johnson Controls.
