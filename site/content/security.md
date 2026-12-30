---
title: Safety and security
nav: Security
order: 8
description: The safety rules, gates and security model of visonic-esphome.
---

This firmware sits between your alarm and the network. I designed it so that a mistake in the YAML, a hostile cloud peer or a lost Home Assistant connection cannot quietly weaken the alarm. This page explains how, in plain terms. The full list of gates, each with the test that proves it, is in [`docs/design/safety-gates.md`](https://github.com/chrisns/visonic-esphome/blob/main/docs/design/safety-gates.md).

> [!WARNING]
> This is a community project, provided as is, without warranty. It is not certified to any alarm standard and is not a replacement for a professionally maintained system. Test it on your own panel, keep the keypad and fobs as your main controls, and do not rely on it for life safety.

## What you should do

- Keep `secrets.yaml`, your build folder and any firmware files private. A firmware image holds your codes.
- Turn on only the allow flags you use, in Home Assistant and in the cloud.
- Treat access to Home Assistant as access to the alarm.
- Keep the board on a trusted network.

## What the firmware promises

- **Every command needs its flag.** No arm, mute, settings write, download or code read happens unless you turned its flag on. A refusal is never reported as a success.
- **Codes stay secret.** The user code and download code are build secrets. They never reach the flash store, a log, an entity, an event or an action result. Codes the panel sends stay in RAM under the same rule.
- **No guessing.** A refused code is never retried with another, and no code is ever guessed. Logins come from a limited budget, so the panel is never locked out.
- **Settings change only when it is safe.** Writes and downloads wait until the panel is clearly disarmed and idle. Unknown or busy means no.
- **One conversation at a time** on the serial line. An arm waits at most 10 s behind a settings session.
- **Every command is labelled with where it came from**: a Home Assistant entity, a Home Assistant action, Apple Home, the board's page or the cloud. One cannot pass as another.
- **Only known cloud messages** get through: one expected frame type, of the right length and checksum. Anything else is dropped.
- **A clean exit.** Before an update or shutdown, the firmware logs out of the panel, so it is never left with an open session.
- **Unsafe YAML does not build.** See below.

## What the build refuses

The build checks your YAML and stops with a plain message. In short, it insists on:

- an encrypted API and OTA;
- no fallback access point, captive portal, ESPHome web server or Improv;
- no reboot when Home Assistant or Wi-Fi goes away;
- no logs chatty enough to carry codes;
- codes only through `!secret`;
- every allow flag written out.

The full list is in the [configuration reference](configuration.md#what-the-build-refuses).

## Secrets

The download code, user code, panel id, cloud key and capture token are taken out of the configuration before ESPHome sees it. They never appear in `esphome config` output, error messages or logs.

A code compiled into firmware can still be read back from the firmware image. Keep build folders and firmware files as private as the codes.

## The cloud

The cloud's PowerLink session on port 5001 has no authentication. The cloud flags are what stand between your panel and whoever can answer as the cloud. See [Cloud uplink](cloud.md#what-the-cloud-can-do).

I accept these risks, as the official PowerLink module does:

- The cloud link's encryption gives privacy, not proof of sender, so recorded messages could be replayed.
- `cloud.allow_write` also lets the cloud send panic, siren and bypass.

## The mobile link

With an [LTE backup](lte.md), the board has a second way out of the house. Only the cloud's own connection may use it. The firmware checks every packet both ways, drops every new connection from outside, and drops IPv6. Home Assistant, updates and the capture endpoint are not reachable over it. A build with a modem and without this guard is refused.

## The capture endpoint

Capture pictures show the inside of your home. The endpoint:

- is off by default;
- needs a token of 16 to 64 characters, sent in the `X-Capture-Token` header, never in the URL;
- serves plain HTTP, so keep it on a trusted LAN;
- holds pictures in RAM only, for a short time.

The same static token protects the debug dump. Keep it out of anything you share.

## Home Assistant

With `allow_disarm` on, anyone who can act in your Home Assistant can disarm the alarm. The alarm entity asks for no code (see [Known limits](home-assistant.md#known-limits)).

## Apple Home and the page

[Both](apple-home.md) are off unless you write them, have allow flags of their own, and can never send a panic or sound the siren.

- Apple Home's connection is encrypted and needs a pairing with your setup code. After that, everyone you share your home with can do what its flags allow, with no code.
- The page is plain HTTP. The password never crosses the network and every request is signed and works once, but what it shows can be read by somebody who listens on your network.
- Both listen on Wi-Fi or Ethernet only, never on the mobile network.

## Reporting a vulnerability

Report security problems privately, through GitHub's "Report a vulnerability" on the repository, as [SECURITY.md](https://github.com/chrisns/visonic-esphome/blob/main/SECURITY.md) says. Do not open a public issue.
