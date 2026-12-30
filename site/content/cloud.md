---
title: Cloud uplink
nav: Cloud
order: 7
description: Using visonic-esphome with the Visonic PowerManage cloud and the Visonic app.
---

Turn this on if you want to keep using the **Visonic app**. The ESP32 then talks to Visonic's PowerManage cloud the way a PowerLink3 module does. Home Assistant does not need it.

```mermaid
flowchart LR
  App["Visonic app"] <--> PM["PowerManage cloud"]
  PM <-->|"PowerLink session, port 5001"| E["ESP32"]
  E -->|"keep-alives and clips, HTTPS 8443"| PM
  E <-->|"serial"| P["Panel"]
```

## Before you start

You need two values, both from your installer or monitoring company:

- **The PowerManage server** your panel's account is on. If you are replacing a PL3.1 module, it is the server the module talked to. Put it in `secrets.yaml` as `visonic_cloud_host`.
- **The panel id**: 6 hex digits, the id the app knows the panel by. Put it in `secrets.yaml` as `visonic_panel_id`.

Remove the PL3.1 module. The cloud will see the ESP32 as the module.

## Turn it on

Add this to your YAML, then flash:

```yaml
visonic:
  panel:
    download_code: !secret visonic_download_code
    user_code: !secret visonic_user_code
    panel_id: !secret visonic_panel_id
  cloud:
    enabled: true
    host: !secret visonic_cloud_host
    port: 5001
    https_port: 8443
    tls_verify: none
    allow_arm: true          # arm and disarm from the app
    allow_mute: false
    allow_write: false
    allow_download: false
    allow_images: true       # camera clips in the app
    allow_code_reads: false
```

Write every allow flag out. Turn on only what you use: each flag is a door the cloud can open.

**You should see:** `Cloud link` comes on. Arm from the app, and `Last command` starts with `cloud:`.

> [!TIP]
> `cloud.dry_run: true` runs the whole cloud side without opening a connection, and logs what it would send.

## What the cloud can do

> [!WARNING]
> The PowerLink session on port 5001 has **no authentication**. Whoever can answer as the cloud gets what the flags allow: the real service, or anyone who can redirect the ESP32's connection.

- **With every flag off**, the cloud can still read the panel state and zones, read settings that hold no code, and ask a camera for pictures.
- `allow_arm`: arm and disarm.
- `allow_mute`: silence a sounding siren.
- `allow_write`: change settings. It also lets the cloud send panic, siren and bypass.
- `allow_download`: read the panel's whole memory, user codes included.
- `allow_code_reads`: read settings that hold codes.
- `allow_images`: receive camera pictures.

A PL3.1 module has the same exposure, and gives you no way to turn any of it off.

Whatever the flags say, the firmware still checks every cloud request:

- it passes only known frame types;
- it uses only the codes in your build, and never guesses a code;
- it changes settings only while the panel is disarmed and idle.

See [Safety and security](security.md).

## Accepted risks

These match the official module. I accept them, and you should know about them:

- **The encryption does not prove who sent a message.** The optional encrypted link, `encryption_key`, hides the content. It does not authenticate it, so a recorded message could be replayed.
- **`tls_verify: none`** is what the PL3.1 does on the HTTPS side. `tls_verify: ca` with one pinned root certificate is there, but I have not tested whether the service then answers.

## If broadband fails

On a classic ESP32 the uplink runs over Wi-Fi only, so a broadband failure cuts the app off, as it does with a PL3.1 module. With an ESP32-S3 and an LTE modem it moves to the mobile network by itself: see [LTE backup](lte.md).

## If it does not connect

See [Troubleshooting](troubleshooting.md#the-cloud-does-not-connect).
