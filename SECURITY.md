# Security policy

This firmware sits between a burglar alarm, your home network and, if you turn it on, the
vendor's cloud. I take reports about it seriously.

## Reporting a vulnerability

Please report it privately through GitHub: on
https://github.com/chrisns/visonic-esphome open the **Security** tab and choose
**Report a vulnerability**. Do not open a public issue for anything that could help someone
disarm, blind or impersonate an alarm.

Include what you found, how to reproduce it (a configuration and the steps), and what an
attacker would need (network position, credentials). Please leave real panel ids, codes,
tokens and captures out of the report, or redact them.

I will acknowledge a report within a week and aim to agree a fix and a disclosure date with
you. This is a spare-time project, so there is no bug bounty.

## Supported versions

Only the latest commit on `main` is supported. Rebuild and update to it before reporting.

## Things to know before you deploy

These are known properties of the design, not vulnerabilities. They are listed so that you
can decide where the board sits on your network.

**The cloud uplink (TCP port 5001).** When `cloud:` is configured the board dials out to the
vendor's PowerManage server as a PowerLink 3.1 module. That protocol is the vendor's own: a
plain TCP session on port 5001 with no server authentication. Frames are only encrypted when
the panel's cloud account uses encryption (`cloud.encryption_key`). Anyone who can see or
redirect that traffic (DNS, your router, your ISP) can read panel events and may be able to
send commands to the panel. The firmware gates what the cloud may do (writes, code reads,
mute) with YAML flags that are off unless you turn them on. Leave `cloud:` out if you do not
use the vendor's app. The board never listens on port 5001.

**The capture endpoint.** With `captures.endpoint.enabled` the board serves PIR camera
pictures over plain HTTP on the LAN (default port 8080): `GET /capture/<id>/<index>` with an
`X-Capture-Token` header. The token (16 to 64 characters, from `secrets.yaml`) is checked in
constant time, an empty token refuses everything, and only one request is served at a time.
There is no TLS, so anyone who can sniff your LAN can read the token and the pictures, which
are pictures of the inside of your home. Put the board on a trusted network segment, keep the
token secret, and remember that every Home Assistant backup holds the token file the HA
package uses.

The same endpoint serves a debug dump at `GET /visonic/dump`, with the same token, for bug
reports. It is redacted on the board (no codes, phone numbers, keys, names, Wi-Fi details or
token; the panel id reads `REDACTED`), but it still describes your system: read it before you
post it.

**Accepted risks.** I accept these, as the official PowerLink module does:

- The cloud link's DC-09 AES encryption gives confidentiality, not authentication. Recorded
  frames could be replayed.
- `cloud.allow_write` also lets the cloud send panic, siren and bypass commands.
- The capture endpoint and the debug dump use one static token over plain HTTP. Keep the
  board on a trusted LAN.

**The ESPHome API and OTA.** Use an API encryption key and an OTA password, as for any
ESPHome device. A firmware image (`firmware.bin`, `.elf`) contains your build secrets: the
user code, the download code, the cloud key and the capture token. Do not share build output.

**The panel codes.** The user code and the panel's download code are compiled in so that the
board can act as the PowerLink master. Anyone with physical access to the board can read
them from its flash.
