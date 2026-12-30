---
title: Hardware and wiring
nav: Hardware
order: 3
description: What to buy and how to connect an ESP32 to a Visonic PowerMaster panel's serial port.
---

You need an ESP32 board, four wires and a diode. The ESP32 connects where the PowerLink3 module would go. There is no level shifter and no RS-232 adapter: PowerMaster serial is 3.3 V logic and goes straight to the ESP32's pins.

![Wiring overview](assets/wiring-overview.svg "TX, RX and ground, plus 3.75 V through a Schottky diode, or USB power instead")

## What you need

- **A classic ESP32 board** with a WROOM-32 module and 4 MB of flash, such as a DevKitC. The builds target `esp32dev`. No PSRAM is needed. For an [LTE backup](lte.md) you need an ESP32-S3 with PSRAM instead.
- **A USB cable**, for the first flash.
- **Four wires** to the panel's serial connector: Dupont leads, or a cable with the panel's 10-pin connector.
- **A 1 A Schottky diode**, such as a 1N5817 or SS14, to power the board from the panel. Or skip the diode and the power wire, and use a 5 V USB supply.
- **A multimeter**, to check the panel's serial voltage before you connect anything.
- **A PowerMaster panel** at firmware 17 or above (see [Scope](scope.md)).

> [!NOTE]
> On an ESP32-WROVER module, GPIO16 and GPIO17 drive the PSRAM. Wire the panel to two other free pins and set `panel_rx_pin` and `panel_tx_pin` to them. An ESP32-S3 with 16 MB of flash and 8 MB of octal PSRAM works too, on other pins: see [LTE backup](lte.md#wiring). The C3, S2 and C6 are untested, and RAM is already tight on the classic ESP32.

## The wires

![Panel serial connector pinout](assets/wiring-connector.svg "The panel serial connector, from davesmeghead's wiki")

| Panel | ESP32 |
|---|---|
| TX (data out of the panel) | `GPIO17` (UART RX) |
| RX (data into the panel) | `GPIO16` (UART TX) |
| GND | GND |
| 3.75 V supply | `3V3`, through a Schottky diode, band towards the ESP32 ([Power](#power)). Leave off if you use USB power |

TX and RX cross over. You can use other pins, but never `GPIO1`: the ESP32 prints its boot messages there, and the panel would receive them. The build also refuses the logger's pins.

## Where to connect

Connect to the panel's serial link, where the PowerLink3 module plugs in. davesmeghead's wiki has photos and pinouts, and I link to them rather than copy them:

- **[Hardware-Setup](https://github.com/davesmeghead/visonic/wiki/Hardware-Setup)**: the 10-pin "Control / PC / RS232 interface" connector, with a [photo](https://github.com/davesmeghead/visonic/wiki/images/connector-10pin.jpg). Check the cut-out orientation: the panel board may be mounted upside down.
- **[Panel-Stuff](https://github.com/davesmeghead/visonic/wiki/Panel-Stuff)**: the 20-pin "Dual RS-232" header, tested on a PowerMaster-30. Channel 1 is RX pin 5 and TX pin 6, channel 2 is RX pin 7 and TX pin 8, ground is pin 19. Channel 2 TX is tied to the 10-pin connector's TX, so use one or the other, never both.
- **[M5Stack ESP32 PoE unit](https://github.com/davesmeghead/visonic/wiki/Using-M5Stack-ESP32-Ethernet-Unit-with-POE-M5Unit-PoESP32)**: a build powered over PoE, with the supply lead left off.
- **[Wemos and ESPHome](https://github.com/davesmeghead/visonic/wiki/Using-Wemos-and-ESPHome)**: power from the panel's 12 V block through a regulator. Written for a PowerMax Pro, but the power advice applies.

The vendor reference is the **PowerMaster-10/30 G2 Installer's Guide** (D-304828), [from Johnson Controls](https://docs.johnsoncontrols.com/visonic/api/khub/documents/rXaXWxpUWK9fHY7vNtwbnw/content). Appendix F covers the PowerLink3 module.

## Power

The panel's 3.75 V pin is the supply a PowerLink3 module runs from, so it stays up on the panel's battery in a power cut. That makes it the natural choice, with one diode added.

> [!WARNING]
> **Don't connect the 3.75 V pin straight to the ESP32's 3V3 pin.** davesmeghead's Hardware-Setup and NodeMCU guides wire it that way, and it works on my own board. But 3.75 V is above the ESP32's 3.6 V maximum and the board can overheat. One ESP32-C3 died on my bench this way. Fit a diode as below, or power the board from USB.

Power the ESP32 one of three ways:

1. **From the panel's 3.75 V pin through a Schottky diode** (suggested). Put a 1 A Schottky diode such as a 1N5817 or SS14 in series with the supply wire, band towards the ESP32, into the ESP32's **3V3** pin, never 5V. It drops about 0.3 to 0.4 V, so the board sees about 3.35 to 3.45 V, inside its limit. It also stops the board feeding current back into the panel when USB is plugged in for flashing. The ESP32 stays up on the panel's battery, at some cost to battery standby time. The diode fixes the voltage, not the load: nobody has published how much current this pin can supply, so this is still at your own risk.
2. **From its own USB supply.** Simple and safe, but the ESP32 goes down in a power cut, so HA loses the alarm until power returns. The panel itself keeps working.
3. **From a regulator fed by the panel's 12 V block**, if your panel has one. Check whether that output stays up on battery on your panel, and its current budget, before relying on it.

The wiring overview at the top of this page shows the diode in place.

## Before you connect

1. **Power the panel fully off**: mains and battery. Remove the PL3.1 module if one is fitted.
2. **Measure.** With the panel powered and nothing connected, measure each data line against ground. About 3.3 V (2.8 to 3.4 V) is right.
3. **Power the panel off again**, fit the wires, then power the panel.

> [!WARNING]
> If a data line reads above 3.6 V, stop. You may have a 5 V PowerMax panel, or the wrong pins.

## Line settings

The firmware handles these itself. They are here for troubleshooting.

- 8 data bits, no parity, 1 stop bit, no flow control.
- The firmware starts at 9600 baud and follows the panel up to 38400. Panel firmware 17.x runs at 9600, 18.x and above at 38400.
- In the YAML, the `uart:` block is always `baud_rate: 9600`, with `rx_buffer_size: 2048` and `tx_buffer_size: 512` or more.
