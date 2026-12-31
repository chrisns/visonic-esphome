# Apple Home and the board's own page: how it is built

For users: [`site/content/apple-home.md`](../site/content/apple-home.md). This file is for whoever changes the code.

## Where things are

| Folder or file | What | Knows |
|---|---|---|
| `components/visonic_home/` | a HomeKit accessory server, a signed web page, the camera stream. Namespace `vhome` | nothing of ESPHome or of the panel |
| `components/visonic/va_home.{h,cpp}` | `HomeLink`: joins it to the alarm | both |
| `components/visonic/va_picture.{h,cpp}` | a JPEG onto a video frame, with the decoder in the chip's ROM | both |
| `components/visonic/__init__.py`, `ha_codegen.py` | options, build rule R26 | |

The HomeKit server was written from the public protocol, with Monocypher for the cryptography. No code was taken from Espressif's SDK or other projects, whose terms do not fit this one.

```mermaid
flowchart LR
  N["Phone or browser"] <-->|"TCP"| T["Server task"]
  T <-->|"shared state, one lock"| L["Loop thread"]
  L --> D["Command desk"]
  D --> P["Panel"]
```

## Two threads

The servers have a task of their own (`visonic_home`, core 0, priority 1), since a pairing is seconds of arithmetic. The panel belongs to the loop thread. They share members of `HomeLink` under one lock, and **the loop thread only ever tries that lock**, so a slow phone can never hold up the panel.

- The loop builds the picture of the panel ten times a second and takes one posted request at a time.
- A command goes through `Surface::act_command`, the same path, gates and jobs as an action of Home Assistant, with the origin `kHome` or `kWeb` (gate G-N26).
- A write to flash stops the board for up to 80 ms. The pairing record is therefore written on the loop thread, when the panel's line has been quiet for 300 ms, and never inside a session or a picture. After 3 s it is written all the same.
- With PSRAM, the servers' 30 KB of buffers live there. TLS, Wi-Fi and LTE need the internal memory.

## Starting

The page opens at once. Apple Home opens when the panel's zones have been read, and 5 s after the last session of the start: an iPhone keeps the list of accessories it saw when it paired. The kind of each zone is kept in flash, so later starts do not wait.

Both listen on the address of Wi-Fi or Ethernet, never on that of LTE (`tests/native/test_lte_guard.cpp` checks both ports against the guard too). When the address changes, both close and open again.

## Accessories

| Number | Accessory |
|---|---|
| 1 | the board |
| 2 | the alarm |
| 100 + zone | one for each zone, by its kind: contact, motion, smoke, water, carbon monoxide, camera |

A zone has a bypass switch when bypass is allowed. A camera also has a switch that takes a picture. The numbers never change, so names and automations in Apple Home survive an update. When the shape of the list changes, the configuration number goes up and phones read it again.

When the link with the panel is down, every read answers `-70402`, which Apple Home shows as "No Response".

## The page's sign-in

`hm_web.h` has the protocol. In short: PBKDF2 on both sides, a proof each way, then every request signed with a counter that only rises. The answers are not encrypted. Somebody who records a sign-in can try passwords against it at leisure, so the password should be long and random.

## The camera

A panel camera sends a few JPEG pictures and no video. HomeKit wants a live stream in H.264, and there is no encoder on this chip. So `hm_h264.cpp` sends the picture uncompressed inside H.264 (`I_PCM`): exact, legal for every decoder, and a few lines long.

- The whole picture goes out at the start, when it changes, and every 4 s, for whoever lost a part. It costs about 116 KB. Five times a second in between, a frame of a few bytes says "as before".
- A whole picture is one slice, and the short frame is 18 bytes. Apple's receiver refuses a frame of many slices, and one of less than 12 bytes. FFmpeg takes both, so the test phone checks these two rules itself.
- It is cut into RTP packets and protected with SRTP, with the keys that the phone gave.
- One phone watches at a time. Another is told that the camera is in use.
- It stops when the phone closes its connection, or sends no report for 30 s.
- The camera lists six sizes, up to 1280 by 720. A home hub, for an iPhone away from home, asked for 640 by 360. A Mac at home asked for 1280 by 720, then changed to 640 by 360. The stream is 320 by 240 whatever was asked, and Home shows it in its true shape.
- A microphone is listed beside the camera, and no sound is ever sent. Without the microphone, with one size only, and with stream answers in the reply to the write, Home never asked the board for a picture. I changed the three together, so I do not know which one it was.
- Only the phone that asked for a stream can read the answer, which has its keys.
- The time the picture reached the board is drawn on it, in UTC, so nobody takes it for live. The camera's radio is slow: that is some 20 s after it was taken. A board that does not know the time draws the picture's age.

The still tile gets the panel's own JPEG.

The decoder in the chip's ROM takes baseline JPEGs of three components, sampled 4:4:4, 4:2:0 or 4:2:2 (2x1). Real cameras were seen to send 320 by 240 in the last two. It refuses a grey (one component) JPEG: the tile would still show that picture, and the stream a plain dark frame with no age.

## Tests

| Command | What it shows | Time |
|---|---|---|
| `make home-san` | pairing, tampered and replayed requests, sign-in, and the stream decoded by FFmpeg and by Apple's decoder to the exact picture. Under ASan and UBSan. The cryptography against other implementations | 1 min |
| `make home-component` | the real component with the fake panel: commands, refusals, zones, settings, pictures, a lost link, a restart | 2 min |
| `make emu-home` | the real ESP32 image, emulated, against the strict mock panel | about 25 min |
| `make validate` | build rule R26 | |
| `make ha6-mutants` | gate G-N26 taken out: a test must fail | |

They need a Python with `tests/home/requirements.txt` (`HOME_PY`) and FFmpeg.

**Seen on a real board** (an ESP32-S3 with a pretend panel, December 2026): an iPhone paired, armed and disarmed, bypassed a zone and put it back, and showed the live view over 5G, which goes through a home hub. Home on a Mac did the same, with the live view straight from the board for 80 s. It sent its commands through the hub, which arms and disarms with a timed write. The number of such a write is random and uses all 64 bits: the first version refused half of them.

**Seen on a real panel** (an ESP32-S3 in a PowerMaster-30, 31 December 2026), with Home on a Mac: the zones with their names and states, arming to home and disarming, a bypass on and off again, and a real camera's picture in the tile and in the live view. The first live view took more than 20 s to start, a later one less than 12 s. The bypass found a fault that a pretend panel could not show: a real one reports its state only every 15 s or so, and the board refused a bypass on an older state. It now asks first.

**Not seen yet:** arming a real panel to away from Apple Home, an alarm of a real panel in it, and the board's own page on a real panel.
