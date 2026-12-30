---
title: Roadmap
nav: Roadmap
order: 10
description: What is planned for visonic-esphome.
---

In rough order. Test reports from panels other than the PowerMaster-30 help most.

## Hardware

- **A carrier board**: ESP32-S3, the panel connector, a proper regulator from the panel's 12 V supply, and the LTE modem ([LTE backup](lte.md) works today with separate boards).
- Newer ESP32 chips beyond the S3.

## Home Assistant

- **An optional PIN**, stored hashed and checked before any arm or disarm from Home Assistant, so voice assistants and wall tablets ask for one.
- **Zone devices only for enrolled zones**, named from the panel's zone labels.
- **Life-safety and maintenance sensors**: fire, gas, flood and panic alarms; mains power, panel battery, panel tamper and jamming.
- **The right zone class at boot**, from the sensor type.
- **A `Bypassed zones` sensor**, and a one-tap arm mode select.
- **A camera entity** for the last capture, instead of the Home Assistant package.
- **Partitions**: one alarm entity per partition.
- The panel event log, PGM and X10 outputs, and arm night.

## Without Home Assistant

[Apple Home and the board's own page](apple-home.md) work today. Next:

- **Proof on more iPhones, home hubs and panels.**
- HomeKit doorbell style alerts with a picture when the alarm sounds.

## Firmware

- Tagged releases with release notes, so builds can pin a version.
- Verified support for the PowerMaster-10 and -33.
