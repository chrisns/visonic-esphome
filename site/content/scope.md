---
title: Scope and supported panels
nav: Scope
order: 2
description: Which Visonic panels visonic-esphome supports, and which it does not.
---

visonic-esphome is for **Visonic PowerMaster panels** that take a PowerLink3 module, at panel firmware 17 or above. It replaces that module. It does not support the older PowerMax family.

## Panels

| Panel | Status |
|---|---|
| PowerMaster-30 (G2) | **Supported, tested live** since 19 December 2026 |
| PowerMaster-10 (G2) | Expected to work, untested. It takes PowerLink or GSM, not both. |
| PowerMaster-33 (G2) | Possible, untested |
| PowerMaster-360 / 360R | Probably not. PowerLink is built in, and the only external link may be USB to a PC. |
| PowerMax family | **Out of scope**. Use the [visonic integration](https://github.com/davesmeghead/visonic). |
| Any PowerMaster below firmware 17 | Out of scope. PowerLink3 needs version 17 or above. |

If you try an untested panel, please report back with a [bug report](reporting-a-bug.md), even if it works.

Each model has its own example build:

<!-- PANELS -->

## One PowerLink device per panel

A PowerMaster panel talks to one PowerLink device on its serial port. With visonic-esphome, that device is the ESP32. **Remove the PL3.1 module**, if one is fitted. The two cannot share the link, and neither can the visonic integration on the same serial port.

## Not supported yet

Some of these are on the [roadmap](roadmap.md).

- **Partitions**, beyond the basics. Arm, disarm and status work, with one alarm entity that follows partition 1. Panel settings, enrol and remove need partitions turned off at the panel; until then they answer `partitions`. After you turn partitions off, restart the ESP32 so it reads the change.
- **PGM and X10 outputs**, the panel event log, arm night, a siren entity, and fire and emergency commands.
- **Entities for keyfobs, keypads, sirens and repeaters.** Their battery and tamper reports show in `Trouble detail` and in panel events.
