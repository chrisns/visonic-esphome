---
title: Apple Home and the board's own page
nav: Apple Home
order: 6.5
description: Use the alarm from Apple Home and from a page on the board, with no Home Assistant at all.
---

The board can be an Apple Home accessory by itself, and can serve a small page of its own for everything Apple Home has no place for, such as the panel's settings. Use either, both, or both beside Home Assistant.

```mermaid
flowchart LR
  P["Panel"] <-->|"serial"| E["ESP32"]
  E <-->|"HomeKit"| A["Apple Home"]
  E <-->|"web page"| B["Browser"]
  E <-.->|"optional"| H["Home Assistant"]
```

> [!WARNING]
> This is new. On a real PowerMaster-30, arming to home, disarming, sensors, bypass and camera pictures work in Apple Home. Arming to away and the page have so far been tried only on a real board with a pretend panel inside. Do not make it the only way to disarm your alarm.

## What you get

| | Apple Home | The page |
|---|---|---|
| Arm home, arm away, disarm | yes | yes |
| Alarm sounding, entry and exit | yes | yes |
| Doors, windows, motion, smoke, water and other sensors | yes | yes |
| Low battery, tamper and faults | yes | yes |
| Bypass a zone | yes, a switch on each zone | yes |
| Camera pictures | yes | yes |
| Ask a camera for a new picture | yes, a switch on each camera | yes |
| Mute the siren | no | yes |
| Change the panel's settings | no | yes |
| Add or remove a device | no | yes |
| Panic or siren | never | never |

## What you need

- For pictures, a board with PSRAM, such as an ESP32-S3 "N16R8". Without cameras, a classic ESP32 does.
- An iPhone or iPad on the same network as the board.
- A home hub (Apple TV or HomePod) to use it away from home, for notifications and for automations. That is Apple's rule for every accessory.

## Set it up

1. Copy [`examples/visonic-standalone.yaml`](https://github.com/chrisns/visonic-esphome/blob/main/examples/visonic-standalone.yaml) and the `examples/common/` folder. Set your panel's model and your two pins.
2. In `secrets.yaml`, set `visonic_home_setup_code` and `visonic_web_password`. Make both up yourself. Quote both.
3. Flash the board over USB and wire it to the panel, as on the [install page](install.md).
4. Open `http://visonic.local/` and sign in with the password. The page is there at once. The zones appear when the panel has been read, a few minutes later.
5. In Apple Home, choose **Add Accessory**, then **More options**, then **Alarm** (or the `name` you gave it). Type the setup code. Apple warns that the accessory is not certified: that is right, choose **Add Anyway**.

The alarm starts in Apple Home only once the zones have been read, so that everything is there when you pair.

## Options

Both blocks go inside `visonic:`. Every flag has to be written out, as in the rest of the configuration.

| `apple_home:` | Default | Meaning |
|---|---|---|
| `setup_code` | required | 8 digits as `XXX-XX-XXX`, through `!secret`. Apple refuses easy ones, and so does the build. |
| `name` | `Alarm` | What you look for when you add it, and the name of the alarm in Apple Home. Another accessory of the same name on your network makes this one show as "Alarm-2". |
| `port` | `51827` | |
| `allow_arm`, `allow_disarm`, `allow_bypass` | write them | `allow_disarm: false` gives an alarm that Apple Home can only arm. |
| `allow_pictures` | write it | Needs `psram:`. |
| `allow_capture_request` | write it | A switch on each camera that takes a new picture. Needs `allow_pictures`. |

| `web:` | Default | Meaning |
|---|---|---|
| `password` | required | 12 to 64 characters, through `!secret`. |
| `port` | `80` | |
| `allow_arm`, `allow_disarm`, `allow_bypass`, `allow_mute`, `allow_pictures`, `allow_capture_request` | write them | As above. |
| `allow_write` | write it | Change the panel's settings. Needs `config.allow_write`. |
| `allow_enrol` | write it | Add and remove devices. Needs `config.allow_enrol`. |

These flags are separate from Home Assistant's. One never opens the other.

## Names

Apple Home shows each zone by the location name it has in the panel, such as "Kitchen", or as "Zone 7" when there is none. Many zones often share a location, so give them names of your own before you pair:

```yaml
visonic:
  zones:
    names:
      1: Front Door
      7: Kitchen Door
```

Use letters, digits, spaces and apostrophes. Apple Home reads the names when it pairs. After that, change a name in Apple Home itself: it may ignore a new one from the board. Home Assistant's names are not touched.

## What stays in the YAML

The page changes the settings **of the panel**. Settings of the board stay in the YAML and need a new build: Wi-Fi, the panel's codes, the setup code, the page's password and every `allow_` flag. That is on purpose: a flag that a web page could turn on would protect nothing.

## Cameras

A PIR camera of the panel has no live video. It takes a few pictures when there is an alarm, or when it is asked, and sends them by radio over half a minute or so.

- The tile and the live view in Apple Home both show the **newest picture the board holds**. In the live view, the time it reached the board is written on it, in UTC. That can be half a minute after the camera took it. If the board does not know the time, it writes the age of the picture. The tile has neither.
- Opening Apple Home never makes a camera take a picture, because that would drain its battery. Use the camera's switch.
- Pictures are kept in memory only, one for each camera, until a newer one comes or the board restarts. After a restart the tile says "No picture yet".
- There is no sound.
- HomeKit Secure Video is not supported.

## Things to know

- **Disarming in Apple Home asks for no code.** Everyone you share your home with can do it, if you allow it. The phone has to be unlocked.
- **"No Response"** in Apple Home means the board or its link with the panel is down. It never shows an old state as if it were true.
- **Wi-Fi only.** With an [LTE backup](lte.md), Apple Home and the page are not reachable over LTE.
- **Bypass** works while the panel is disarmed, and only if the panel's own setting allows it. The board may first ask the panel whether it is still disarmed, so give it a few seconds.
- **Up to 16 people or home hubs** can be paired.

## The page's security

The page is plain HTTP, because no browser trusts a certificate that a board made for itself. So:

- the password never crosses the network: the browser proves that it knows it;
- every request after that is signed, and can be used once, so it cannot be copied, changed or sent again;
- after five wrong passwords, one try every 10 seconds;
- somebody who records a sign-in can try passwords against it at home, so **use a long random password**;
- **what you see is not hidden** from somebody who can listen on your network: zone names, settings and pictures. Codes are never shown.

A person who can change traffic on your network could still change the page itself. Keep the board on a network you trust.

## If something does not work

| You see | Try |
|---|---|
| Apple Home does not find it | The phone and the board have to be on the same network, and it has to let mDNS through. Wait until the page shows your zones. |
| "Accessory already added", or pairing fails after a reset of Apple Home | On the page, **Forget Apple Home**, then pair again. |
| A zone is missing | Add it on the page or at the panel, then restart the board. |
| A sensor has the wrong kind | The kind comes from the panel's own zone type and sensor. Restart the board after you change it there. |
| Reading or saving a setting is refused because of the login budget | The board limits how often it signs in to the panel, so that it can never be locked out. It saves up one sign-in every two minutes, and starts with none. Reading every setting can take many, and each new try spends what was saved. What was read is kept, so on a new board read once, then wait about half an hour before you save a change. |
| Settings are empty | Choose a kind and press **Read from panel**. The panel has to be disarmed. |
