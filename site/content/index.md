---
title: An open-source PowerLink module
nav: Home
order: 1
eyebrow: visonic-esphome
description: ESPHome firmware that makes an ESP32 the PowerLink master for a Visonic PowerMaster alarm panel, with Home Assistant and the PowerManage cloud.
---

**Connect a Visonic PowerMaster alarm to Home Assistant with an ESP32 and a few wires.**

visonic-esphome is firmware for an ESP32. The ESP32 plugs into the panel's serial connector, where the PowerLink3 (PL3.1) module would go, and takes its place.

```mermaid
flowchart LR
  P["PowerMaster panel"] <-->|"3.3 V serial and power"| E["ESP32 running visonic-esphome"]
  E <-->|"ESPHome API"| H["Home Assistant"]
  E <-.->|"optional"| C["Visonic PowerManage cloud and app"]
```

## What you get

- **Home Assistant**, through the built-in ESPHome integration. Nothing else to install. You get an alarm entity, a sensor per zone, bypass switches, events, actions and ready-made automations.
- **The Visonic app**, if you want it. The ESP32 can stand in for the PL3.1 module towards Visonic's PowerManage cloud.
- **Apple Home, and a page of its own**, with or without Home Assistant: see [Apple Home](apple-home.md).
- **An LTE backup** for that link, with an ESP32-S3 and a modem: see [LTE backup](lte.md).
- **Panel settings**: read them and, if you allow it, change them and enrol devices.
- **PIR camera pictures**, fetched from the ESP32 on your network.

> [!WARNING]
> **It is an alarm.** This is a community project, not a certified product. Test it on your own panel before you rely on it. Keep the keypad and fobs as your main controls. Read [Safety and security](security.md) first. It is not affiliated with Visonic, Tyco or Johnson Controls.

## Where to start

1. Check your panel is supported: [Scope](scope.md).
2. Get an ESP32 and wire it: [Hardware and wiring](hardware.md).
3. Build, flash and connect: [Install](install.md).
4. Use it in [Home Assistant](home-assistant.md).

## Status

It has run as the only PowerLink master on my PowerMaster-30 since 19 December 2026. It passes real-life tests: arm and disarm from the keypad, keyfob, Home Assistant and the Visonic app, a Wi-Fi drop, a restart and camera captures. CI runs the native tests, a Home Assistant contract test and an emulated ESP32.

Only the PowerMaster-30 has been tested on a real panel. If you have another model, please try it and report back.

## Where it comes from

The firmware is a C++ port of [pyvisonic](https://github.com/davesmeghead/pyvisonic) 4.1.6 and of parts of the [visonic Home Assistant integration](https://github.com/davesmeghead/visonic), both by davesmeghead. The difference is where it runs: on the ESP32 itself, as the panel's PowerLink module, instead of in Home Assistant through a serial bridge. See [Credits](credits.md).
