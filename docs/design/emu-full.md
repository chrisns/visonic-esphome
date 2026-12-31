# emu-full: the whole esp32 image under QEMU (20 Dec 2026)

The board-only code (lwIP, esp_http_server, esp-tls, the IDF UART driver, NVS, FreeRTOS) runs
on no host build. `make emu-full` runs the image of `tests/esphome/vcore-emu-net.yaml` (the
user's shape: master, API, cloud uplink, capture spool and endpoint, Ethernet in place of
Wi-Fi) in Espressif's QEMU with everything it talks to, on 127.0.0.1 only:

| Guest side | Host side |
|---|---|
| UART0 | `uart0.log`: the firmware's log and emu_probe's readings |
| UART1 (9600 baud) | the bridge of `run_emu.py`, then the mock panel, firmware profile, every rule judged |
| 6053 (API) | hostfwd: aioesphomeapi with the fixture key (arm home, disarm, the events) |
| 8080 (capture endpoint) | hostfwd: plain HTTP GETs with the fixture token |
| 10.0.2.100:5001 and :8443 | guestfwd, one `nc 127.0.0.1` per connection, then the mock cloud (`stay_up`) |

The runner is `tests/emu/run_emu_full.py`. It needs aioesphomeapi, so make runs it with
`HA6_PY`.

## 1. Two passes, two clocks

The mock panel runs on the wall clock. QEMU's `-icount shift=3,sleep=off` (the clock of
`run_emu.py`) makes guest time jump ahead whenever the guest idles: 100 s of guest time passes in
under a wall minute, so the panel's timings mean nothing to the guest. `camera-emu` met this as
a capture with 14 mock violations.

* **wall** (`-icount shift=3,sleep=on`): while the guest idles its clock follows the host's, so
  both ends of the panel line keep the same time. Measured: 561 s of guest time in 600 s of wall
  time. This pass drives the steps below. Its idle time is the host's, so a host that runs QEMU
  late shows as a loop that stood still: on the shared machine (load average over 100) the
  settled gap read 58 ms. The settled-gap gate is therefore not judged on this pass.
* **jump** (`-icount shift=3,sleep=off`): run_emu.py's clock. Busy time and idle time are both
  counted in instructions, so the loop gap does not depend on the host. This pass judges the
  settled loop gap (50 ms). The panel's verdict is not judged here.

The hub logs only its first slow pass. Any slow pass fails either run: until 30 Dec 2026 the first
one was D1 and was excused, which hid later ones.

Both passes judge, unchanged from `run_emu.judge`: the lowest free heap less Wi-Fi's 54,000
bytes against 25 KB, the largest block against 20 KB, every task's stack, the hub's 20 ms pass
budget (busy time, so the same on both clocks), the API port, bytes from the panel. Both also
require: 600 s of guest time by the probe's clock, one boot banner, no watchdog, panic, abort,
canary or assert line, QEMU still running at the end (it runs with `-no-reboot`), the mock
cloud's hello, two good HTTPS polls or more, no TLS failure, no finding, no failed step.

## 2. The steps of the wall pass

1. **powerlink**: the mock panel says its master enrolled and no download session is open. It
   takes about 5 minutes: the image boots with a blank store, so the login budget is empty (D2)
   and the master waits for two tokens. The mock cloud starts only now, because the cloud link
   pauses while the master enrols and a script run across that is a test of the boot (`emu-net`
   covers it). Until then the guest's dials reach a closed port and end as "closed by the far
   end". The cloud's script is status reads only: a download login from the cloud would wait for
   a token too, and the mock calls that silent.
2. **api**: aioesphomeapi connects through the port forward, lists the alarm panel entity and
   subscribes to states and Home Assistant events.
3. **arm_home**: sent once the entity shows disarmed (right after the download it shows the
   installer state, and ESPHome's base panel drops an arm unless it shows disarmed: seen as
   "Cannot arm when not disarmed"). Done when the entity and the panel both show armed home.
4. **disarm**: sent once the entity shows armed home. Done when both show disarmed.
5. **capture**: the panel starts a capture of zone 4, one picture and its clip (1500 and 600
   bytes). Done when `esphome.visonic_capture_file` came for both, `esphome.visonic_capture`
   came, and each file fetched from the endpoint at the event's `path` is byte for byte what the
   panel sent (`mock_panel/images.py`).

At the end the panel must still hold PowerLink (never lost) and have no violation. The panel
sends its keep-alive (`AB 03`) without asking for an answer, so its `ack_missing` rule does not
cover it: the runner reads the panel's record and requires two keep-alives or more, each answered: within 4 s the
master owes the panel no ack at all. The panel may send another frame before the ack arrives, and an ack
does not name its frame, so one ack for two frames fails (a keep-alive in the record's last 4 s is not
counted). The panel's limit on the gap between two frames is 75 ms here, not 100: its clock is the
host's, and a busy guest runs ahead of it. The board's own 150 ms are held by the native tests. Zone 2 then opens and closes
every 7 s until 600 s of guest time.

The run does not stop while a request of the mock cloud waits for its answer: stopping there would
end it as `link_lost` and fail the run for nothing. It waits up to 30 s, and an answer that never
comes still fails.

The control: the wall pass's saved facts judged again against an impossible heap floor must
fail. Then `tests/logscan/scan.py` reads both logs for the fixture codes.

## 3. What differs from the host build

Recorded on 20 Dec 2026 against main e7da8cf (the live image is main 194047a; the firmware
code is the same).

* **D1. A store write took one hub pass over its 20 ms budget (gone with ESPHome 2026.12.3).** Every
  nightly run on 2026.10.2 up to 29 Dec 2026 had it, no run on 2026.12.3 has. 27,805 us on the jump clock,
  29,153 and 29,532 us on the wall clock (busy time, counted in instructions, so nearly the same).
  Always right after `preferences: Writing 1 items`, at about 235 s, and right before `master
  mode: STARTING (step initialise)`: the master's first login once a token came. The log does
  not name the record. The likeliest is `save_login_budget` (`vc_records.h`), which syncs up to
  three times in one call on a store with no mark yet (budget, mark, first-boot marker); the
  cloud's id mark (`robustness.md` section 4) is not ruled out. Host builds write a file in
  microseconds. In QEMU flash costs nothing, so this is NVS's own CPU work; the board adds the
  real erase and write with the flash cache off, so it is likely worse there. Only the first slow
  pass is logged (`slow_passes_++ == 0`). It was excused by a narrow
  exception in `run_emu_full.py`, taken out on 30 Dec 2026. The real board's flash has not been
  measured for this write.
* **D2. A blank store means an empty login budget, so minutes with no PowerLink.** The log:
  `master mode: STANDARD (step standard, logins 0)`, `master limited mode reason: 4`
  (`LimitedReason::kNoToken`), `boot hold ended: no_login`, then STARTING at about 235 s and
  POWERLINK at about 290 s with 2 logins (`kLoginRefillMs` is 120 s a token). This is the design
  (`load_login_budget`: only a store holding the first-boot marker is a new device), but the
  host rigs never see it, because `tools/first_boot.py` writes the marker, and no NVS image with
  the marker is built for the ESP32 (`core-contracts.md` section 9, item 10). So a board whose
  flash is erased, or a first flash, waits about 4 minutes before it logs in, and a cloud
  download login meanwhile gets silence.
* **D3. A capture does work under QEMU** on the wall clock: the panel's picture and clip reached
  the spool, both events fired, the capture ended with `files 2, lost 0`, and the panel saw no
  violation. The note in `tests/camera/emu_endpoint.py` (14 violations, no file) holds for the
  jump clock only.
* **D4. An urgent B0 read went out inside an image (not board-only).** In one wall run the
  capture started 2 s after the disarm. The panel's ask-me after the disarm (`B0 03 39`) got the
  master's `B0 01 17 06 01 FF 08 FF 01 24 43` (panel state, 515 ms later, answered), and the same
  read again 2.7 s later, 440 ms after the image header (`F4 03`) and between two `F4 05` data
  frames. The mock judged `b0_during_image: a request broke off an image, 5 frames not sent`
  (rule S4). The capture still ended whole (`files 2, lost 0`). The same repeat shows during the
  exit delay (three reads 1.4 s and 2.4 s apart). The read is `M-URG` (`queue_b0` with
  `Prio::kUrgent` while running), and matrix B (`vc_line_matrix.cpp`) has `M-URG` x `IMAGE` =
  SEND; the deferral in `vc_line.cpp` covers `M-PROBE` only. This is core logic: the host runs it
  too, and only the timing differs. Open: a ruling on M-URG during an image stream. The runner now
  starts the capture 15 s after the disarm (`--capture-after`); `--capture-after 0` tries the
  collision again (timing-dependent, seen once).

## 4. Results

Runs of 20 Dec 2026 on a shared machine (load average 90 to 110). Wall pass: 601 s of guest time
in 686 s; PowerLink after about 370 s of wall time; arm home, disarm and the capture (both files
fetched and byte-identical) passed; panel 0 violations except D4; cloud 1 hello, 30 polls, no TLS
failure; lowest free heap 96,108 bytes (gate 25,600 plus Wi-Fi's 54,000), largest block 106,496;
settled loop gap 65 ms (not judged on this clock, section 1); one boot, no reset. Jump pass:
601 s of guest time in 296 s; settled loop gap 45 ms (gate 50); lowest heap 98,624; cloud 4
hellos, 58 polls; one boot. Both passes: the D1 pass only (27.8 to 31.6 ms).

Final `make emu-full` at 04:31 (capture 15 s after the disarm): passed. Wall: 601 s in 718 s,
all five steps, panel 0 violations, 14 keep-alives sent and none missed, PowerLink never lost;
cloud verdict ok, 30 polls, largest poll gap 23 s; heap lowest 96,208; settled gap 84 ms (not
judged). Jump: 601 s in 233 s, settled gap 45 ms against the gate of 50, which leaves little
margin; heap lowest 98,436. D1 pinned on both (29,771 and 27,805 us). The control failed as it
must; the log scan found no fixture code in either log.

The endpoint leaves the connection open after a response to `Connection: close` (the host
listener closes it). esp_http_server does not close on that header; with `max_open_sockets = 1`
and the LRU purge the next client still gets in (`camera-emu` keepalive). A client that reads to
the end of the stream instead of by Content-Length waits until the purge.

## 5. Names added

Target `emu-full`. File `tests/emu/run_emu_full.py` (options `--clock wall|jump|host`,
`--steps`, `--emulated-s`, `--smoke`, `--rejudge`, `--min-free-heap`). This document.
