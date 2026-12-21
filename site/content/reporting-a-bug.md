---
title: Reporting a bug
nav: Report a bug
order: 9.5
description: How to report a bug in visonic-esphome, and how to get the redacted debug dump to attach.
---

Use the **Bug report** form on [the issues page](https://github.com/chrisns/visonic-esphome/issues/new/choose). It asks for:

- the debug dump (below);
- your ESPHome and firmware versions;
- your panel model;
- a log from when the bug happened.

Bug reports are public.

> [!WARNING]
> Anything that could help someone disarm, blind or impersonate an alarm is a vulnerability, not a bug. Report it privately, as [SECURITY.md](https://github.com/chrisns/visonic-esphome/blob/main/SECURITY.md) says.

## Get the debug dump

The board serves a text file at `/visonic/dump`, on the capture endpoint.

1. **Turn on the endpoint** in your YAML and flash:

   ```yaml
   visonic:
     captures:
       endpoint:
         enabled: true
   ```

   It needs `api:` and the token in `secrets.yaml` (`visonic_capture_token` in the example).

2. **Fetch the dump** from a machine on the same LAN, with your token:

   ```sh
   curl -H 'X-Capture-Token: <your token>' -o visonic-dump.txt http://<board address>:8080/visonic/dump
   ```

   The address is the board's IP or `<node>.local`. The port is `captures.endpoint.port`.

3. **Read the file** before you attach it.

4. **Turn the endpoint off** again if you do not use captures.

The token goes in the header, never in the URL, because URLs end up in logs.

From Home Assistant (the Terminal or SSH add-on), if you set up the capture package, its token file already holds the header:

```sh
curl -H @/config/.visonic_capture_token -o /config/visonic-dump.txt http://<board address>:8080/visonic/dump
```

| Reply | Meaning |
|---|---|
| `401` | The token is wrong or missing. |
| `404` | The build has no endpoint. |
| `503` | Busy with another request. Try again in a second. |

## What the dump holds

- Firmware and ESPHome versions, and every allow flag as `true` or `false`.
- Uptime, free memory and the reason for the last reset.
- Panel type and software revision, the matching settings map, and the firmware's counters.
- One line per zone with its type and sensor kind. No names.
- A few bytes of panel memory the firmware already holds: delays, bell time, bypass setting and zone records. They appear only when the build has the map for your exact panel, and pass the same redaction as the logs.

Fetching the dump never starts a panel download.

## What it never holds

User codes, the installer or download code, phone numbers, account numbers, cloud keys, zone and user names, Wi-Fi details or the capture token. The panel id reads `REDACTED`. Redaction happens on the board, before anything leaves it.

It still describes your system: which zones exist, which features are on and the panel's state. Remove anything you are not happy to publish.

## Logs

Logs help most when they cover the moment the bug happened. Run `esphome logs <your yaml>` while you reproduce it, or copy the log from the ESPHome dashboard. At `INFO` and `DEBUG` the firmware masks codes and the panel id. Read the log before you post it anyway, and check it for your Wi-Fi name and addresses.

If you add your YAML, remove every secret first.
