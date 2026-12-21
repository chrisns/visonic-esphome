---
title: Roadmap
nav: Roadmap
order: 10
description: What is planned for visonic-esphome.
---

In rough order. Test reports from panels other than the PowerMaster-30 help most.

## Hardware

- **An LTE modem board for internet failover.** A small add-on with a cellular modem, so the cloud uplink and the Visonic app carry on when broadband fails. The firmware would switch over and back by itself and show which path is in use.
- **A carrier board**: ESP32, the panel connector, a proper regulator from the panel's 12 V supply, and a header for the LTE board.
- Newer ESP32 chips, once RAM use allows.

## Home Assistant

- **An optional PIN**, stored hashed and checked before any arm or disarm from Home Assistant, so voice assistants and wall tablets ask for one.
- **Zone devices only for enrolled zones**, named from the panel's zone labels.
- **Life-safety and maintenance sensors**: fire, gas, flood and panic alarms; mains power, panel battery, panel tamper and jamming.
- **The right zone class at boot**, from the sensor type.
- **A `Bypassed zones` sensor**, and a one-tap arm mode select.
- **A camera entity** for the last capture, instead of the Home Assistant package.
- **Partitions**: one alarm entity per partition.
- The panel event log, PGM and X10 outputs, and arm night.

## Firmware

- Tagged releases with release notes, so builds can pin a version.
- Verified support for the PowerMaster-10 and -33.
