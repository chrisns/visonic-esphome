#!/usr/bin/env python3
"""The whole esp32 image under Espressif's QEMU, with everything it talks to: emu-full.

    run_emu_full.py [--emulated-s S] [--seconds S] [--clock C] [--out DIR] [--smoke]

The board-only code (lwIP, esp_http_server, esp-tls, the IDF UART driver, NVS, FreeRTOS) runs
nowhere else. This run drives the image of tests/esphome/vcore-emu-net.yaml (the user's shape:
the master, the API, the cloud uplink, the capture spool and its endpoint) as one system:

    QEMU (machine esp32)
      UART0 -> a file: the firmware's log and emu_probe's readings
      UART1 -> the bridge of run_emu.py -> the mock panel (firmware profile, every rule judged)
      Ethernet (OpenCores MAC) -> QEMU's user network, restrict=on
        127.0.0.1:<api>     -> guest 6053  (aioesphomeapi: arm home, disarm, the events)
        127.0.0.1:<http>    -> guest 8080  (the capture endpoint)
        10.0.2.100:5001     -> nc 127.0.0.1 <mock cloud session port>
        10.0.2.100:8443     -> nc 127.0.0.1 <mock cloud HTTPS port>

What must hold, by the end of --emulated-s of guest time (600 by default):
  * PowerLink: the mock panel says its master enrolled, and never lost it; the panel's
    keep-alives were answered (the panel's own count); no rule of the panel broken;
  * arm home and disarm through the API: the alarm panel entity and the panel both reach
    armed home, then both reach disarmed, and the panel accepted both commands;
  * a capture: the panel sends one picture and its clip, the firmware fires
    esphome.visonic_capture_file for each, and each file fetched over the endpoint (through
    the port forward) is byte for byte what the panel sent;
  * the cloud: a session with a hello, HTTPS polls (the keep-alive) every one good, no TLS
    failure, no finding of the mock cloud;
  * no reset: one boot banner, no watchdog, panic or abort line, QEMU still running at the end;
  * run_emu.py's gates unchanged: lowest free heap (less Wi-Fi's share) over the floor,
    largest block, every task's stack, the loop's gap after settling, no hub pass over budget.

The clock (--clock). The mock panel runs on the wall clock. With QEMU's -icount and sleep=off
(run_emu.py's choice) the guest's clock jumps ahead whenever the guest idles, so the panel's
timings mean nothing to the guest (emu_endpoint.py: a capture tried that way ended with 14 mock
violations). "wall" runs -icount with sleep=on: the guest's clock follows the host's while the
guest idles, so both ends of the panel line keep the same time, and one instruction is still
2^shift ns while it runs.

Run under a Python with aioesphomeapi (make passes HA6_PY). Exit 0 pass, 1 fail, 2 set-up error.
Loopback only: it never contacts the ESP32 or anything off this machine.
"""

from __future__ import annotations

import argparse
import asyncio
import json
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import run_emu  # noqa: E402  the bridge, the flash image, the loopback guard, the probe's gates

REPO = run_emu.REPO
TOOLS = run_emu.TOOLS
sys.path.insert(0, str(TOOLS))
from mock_panel import images  # noqa: E402  what the panel sends, to compare the fetched files with

LOOPBACK = run_emu.LOOPBACK
BUILD = REPO / "tests/esphome/.esphome/build/vcore-emu-net/build"
CLOUD_IN_GUEST = "10.0.2.100"   # tests/esphome/vcore-emu-net.yaml, cloud.host
SESSION_PORT_IN_GUEST = 5001
HTTPS_PORT_IN_GUEST = 8443
ENDPOINT_IN_GUEST = 8080
NC = shutil.which("nc") or "/usr/bin/nc"

# Fixtures (tests/esphome/dummy_secrets.sh and docs/design/INDEX.md section 12): not secrets.
def _api_key() -> str:
    """The dummy API key of tests/esphome/vcore-emu.yaml (a fixture), read from there."""
    text = (REPO / "tests/esphome/vcore-emu.yaml").read_text()
    return re.search(r'^\s+key: "([^"]+)"', text, re.M).group(1)


API_KEY = _api_key()
USER_CODE = "1234"
TOKEN = "dummy-capture-token-0123456789"

CAMERA_ZONE = 4
# Small files, so that one picture and the clip fit the two slots and stream quickly.
# The panel's clock is this machine's, and a busy guest runs ahead of it: two frames the board sent 163 ms
# apart by its own clock reached the panel 126 ms apart (30 Dec 2026), and one nightly run lost a frame that
# came just under the panel's 100 ms, then waited minutes for its next login. So the panel's limit is lower
# here. The board's own 150 ms are held on virtual time by tests/native.
PANEL_SET = {"min_gap_ms": 75, "baud": 9600, "image_jpeg_bytes": 1500, "image_audio_bytes": 600, "image_resend_always": "false",
             "image_first_s": 0.5, "image_next_after_ack_s": 0.3}

BOOT_BANNER = re.compile(r"^rst:0x", re.M)
RESET_SIGNS = ("Guru Meditation", "Task watchdog", "task_wdt", "Interrupt wdt", "abort() was called", "Backtrace:",
               "assert failed", "Stack canary", "stack overflow")

# Seconds of quiet line between the disarm and the capture (D4).
CAPTURE_AFTER_S = 15.0

# The steps, in order. Each must be done before the next starts.
STEPS = ("powerlink", "api", "arm_home", "disarm", "capture")


def clock_args(clock: str, shift: int) -> list[str]:
    if clock == "wall":
        return ["-icount", f"shift={shift},sleep=on"]
    if clock == "jump":
        return ["-icount", f"shift={shift},sleep=off"]
    if clock == "host":
        return []
    raise SystemExit(f"run_emu_full: unknown clock {clock}")


def control(port: int, command: str) -> dict:
    with socket.create_connection((run_emu.loopback(LOOPBACK), port), timeout=5) as s:
        s.sendall((command + "\n").encode("ascii"))
        data = b""
        while not data.endswith(b"\n"):
            chunk = s.recv(65536)
            if not chunk:
                break
            data += chunk
    return json.loads(data.decode() or "{}")


def _whole(data: bytes) -> bool:
    """True when `data` holds a whole HTTP response (by Content-Length or the last chunk)."""
    if b"\r\n\r\n" not in data:
        return False
    head, body = data.split(b"\r\n\r\n", 1)
    if b"transfer-encoding: chunked" in head.lower():
        return body.endswith(b"0\r\n\r\n")
    length = next((int(line.split(b":", 1)[1]) for line in head.split(b"\r\n") if line.lower().startswith(b"content-length:")), None)
    return length is not None and len(body) >= length


FETCH_NOTES: list[str] = []


def fetch(port: int, path: str) -> tuple[int, bytes]:
    """One GET of the capture endpoint, with the token, on a new connection. Reads the response
    by its length; then notes whether the server closed the connection as `Connection: close` asks."""
    s = socket.create_connection((run_emu.loopback(LOOPBACK), port), timeout=20)
    try:
        s.sendall(f"GET {path} HTTP/1.1\r\nHost: board\r\nX-Capture-Token: {TOKEN}\r\nConnection: close\r\n\r\n".encode())
        data = b""
        closed = False
        while not _whole(data):
            chunk = s.recv(8192)
            if not chunk:
                closed = True
                break
            data += chunk
        if not closed:
            s.settimeout(3)
            try:
                closed = s.recv(1) == b""
            except socket.timeout:
                closed = False
        FETCH_NOTES.append(f"{path}: {'closed' if closed else 'left open'} by the server after the response")
    finally:
        s.close()
    if b"\r\n\r\n" not in data:
        return 0, b""
    head, body = data.split(b"\r\n\r\n", 1)
    status = int(head.split(b" ", 2)[1])
    if b"transfer-encoding: chunked" in head.lower():
        out = b""
        while body:
            size_line, body = body.split(b"\r\n", 1)
            size = int(size_line.split(b";")[0], 16)
            if size == 0:
                break
            out, body = out + body[:size], body[size + 2:]
        body = out
    return status, body


def expected_file(index: int, kind: str, first_jpeg: bytes) -> bytes | None:
    """What the panel sent as `index` of the capture whose first picture is `first_jpeg`."""
    size = int(PANEL_SET["image_jpeg_bytes"])
    for uid in range(256):
        if images.jpeg(size, CAMERA_ZONE, uid, 1) == first_jpeg:
            break
    else:
        return None
    if kind == "audio":
        return images.wav(int(PANEL_SET["image_audio_bytes"]), CAMERA_ZONE, uid)
    return images.jpeg(size, CAMERA_ZONE, uid, index)


# The master's two acknowledgements, whole: session traffic, and everything else (registry.py L08).
ACKS = (bytes.fromhex("0d02fd0a"), bytes.fromhex("0d0243ba0a"))
ACK_WITHIN_MS = 4000  # the panel's own ack_deadline_s


def keepalives_answered(record: Path) -> tuple[int, int]:
    """(keep-alives the panel sent, how many the master acknowledged), from the mock panel's
    record. The panel sends its keep-alive (AB 03) without asking for an answer (reply=False), so
    its own ack_missing rule does not cover it.
    An ack does not name its frame, and the panel may send another frame before the ack of the
    keep-alive arrives. So a keep-alive counts as answered only when the master owes the panel
    nothing within ACK_WITHIN_MS of it: one ack for two frames leaves a debt, and fails.
    A keep-alive in the record's last ACK_WITHIN_MS is not counted: the run may have ended before the ack."""
    try:
        rows = [json.loads(line) for line in record.read_text().splitlines() if line.strip()]
    except (OSError, ValueError):
        return 0, 0
    end = max((int(r.get("t_ms", 0)) for r in rows), default=0)
    owed = sent = answered = 0
    waiting: list[int] = []
    tail = b""
    for r in rows:
        data = str(r.get("hex") or "")
        if r.get("ch") != "panel" or not data:
            continue
        now = int(r.get("t_ms", 0))
        if r.get("dir") == "rx":
            if data[:4] in ("0d02", "0df4"):  # an ack, and an image frame, which has acks of its own
                continue
            owed += 1
            if data.startswith("0dab03") and now <= end - ACK_WITHIN_MS:
                sent += 1
                waiting.append(now)
        elif r.get("dir") == "tx":
            # The master's bytes come in pieces: an ack may be cut anywhere.
            tail += bytes.fromhex(data)
            while found := [(at, ack) for ack in ACKS if (at := tail.find(ack)) >= 0]:
                at, ack = min(found)
                tail = tail[at + len(ack):]
                owed = max(0, owed - 1)
                if owed == 0:
                    answered += sum(now - t <= ACK_WITHIN_MS for t in waiting)
                    waiting.clear()
            tail = tail[-(max(map(len, ACKS)) - 1):]
    return sent, answered


def last_t_ms(log_path: Path) -> int:
    try:
        text = log_path.read_bytes().decode("utf-8", "replace")
    except OSError:
        return 0
    found = re.findall(r"EMU heap t_ms=(\d+)", text)
    return int(found[-1]) if found else 0


class Driver:
    """The API side and the steps, on one asyncio loop."""

    def __init__(self, api_port: int, http_port: int, control_port: int, out: Path, steps: tuple[str, ...] = STEPS,
                 start_cloud=None) -> None:  # noqa: ANN001
        self.steps = steps
        self.start_cloud = start_cloud
        self.capture_after = CAPTURE_AFTER_S
        self.api_port, self.http_port, self.control_port, self.out = api_port, http_port, control_port, out
        self.client = None
        self.panel_key = None
        self.panel_state = None
        self.events: list[dict] = []
        self.done: dict[str, dict] = {}
        self.step = 0
        self.step_started = time.monotonic()
        self.capture_asked = False
        self.notes: list[str] = []

    async def connect(self) -> bool:
        from aioesphomeapi import APIClient, AlarmControlPanelInfo
        client = APIClient(LOOPBACK, self.api_port, None, noise_psk=API_KEY, client_info="emu-full")
        try:
            await asyncio.wait_for(client.connect(login=True), 30)
        except Exception as err:  # noqa: BLE001  the guest may not listen yet
            self.notes.append(f"api connect: {type(err).__name__}: {err}"[:200])
            try:
                await client.disconnect()
            except Exception:  # noqa: BLE001
                pass
            return False
        entities, _ = await client.list_entities_services()
        panels = [e for e in entities if isinstance(e, AlarmControlPanelInfo)]
        if not panels:
            self.notes.append("api: no alarm control panel entity")
            await client.disconnect()
            return False
        self.panel_key = panels[0].key
        client.subscribe_states(self.on_state)
        client.subscribe_service_calls(self.on_service)
        self.client = client
        return True

    def on_state(self, state) -> None:  # noqa: ANN001
        if getattr(state, "key", None) == self.panel_key and hasattr(state, "state"):
            self.panel_state = state.state.name if hasattr(state.state, "name") else str(state.state)

    def on_service(self, call) -> None:  # noqa: ANN001
        if getattr(call, "is_event", False):
            self.events.append({"event": call.service, **dict(call.data)})

    def finish(self, name: str, **facts) -> None:
        self.done[name] = {"pass": True, "after_s": round(time.monotonic() - self.step_started, 1), **facts}
        self.step += 1
        self.step_started = time.monotonic()

    async def tick(self) -> None:
        """One look at the step in hand; moves on when it is done."""
        if self.step >= len(self.steps):
            return
        name = self.steps[self.step]
        state = control(self.control_port, "state")
        if name == "powerlink":
            if state.get("enrolled") and state.get("session") == "none":
                if self.start_cloud is not None:
                    self.start_cloud()
                self.finish("powerlink", panel_state=state.get("arm"))
        elif name == "api":
            if await self.connect():
                self.finish("api")
        elif name == "arm_home":
            from aioesphomeapi import AlarmControlPanelCommand
            # The base alarm panel drops an arm unless its entity shows disarmed: wait for that
            # (after the download the entity shows the installer state for a moment).
            if not self.done.get("arm_sent") and self.panel_state == "DISARMED" and state.get("arm") == "disarmed":
                self.client.alarm_control_panel_command(self.panel_key, AlarmControlPanelCommand.ARM_HOME, USER_CODE)
                self.done["arm_sent"] = {"pass": True}
            if state.get("arm") == "armed_home" and self.panel_state == "ARMED_HOME":
                self.finish("arm_home", entity=self.panel_state)
        elif name == "disarm":
            from aioesphomeapi import AlarmControlPanelCommand
            if not self.done.get("disarm_sent") and self.panel_state == "ARMED_HOME":
                self.client.alarm_control_panel_command(self.panel_key, AlarmControlPanelCommand.DISARM, USER_CODE)
                self.done["disarm_sent"] = {"pass": True}
            if state.get("arm") == "disarmed" and self.panel_state == "DISARMED":
                self.finish("disarm", entity=self.panel_state)
        elif name == "capture":
            # The capture starts once the line is quiet after the disarm. Started 2 s after it, the
            # master's urgent B0 read that follows the panel's ask-me went out inside the image
            # and the panel judged b0_during_image (D4 of docs/design/emu-full.md); --capture-after
            # 0 tries that again.
            if not self.capture_asked and time.monotonic() - self.step_started >= self.capture_after:
                control(self.control_port, f"capture {CAMERA_ZONE} 1")
                self.capture_asked = True
            files = [e for e in self.events if e["event"] == "esphome.visonic_capture_file"]
            ended = [e for e in self.events if e["event"] == "esphome.visonic_capture"]
            if len(files) >= 2 and ended:
                await self.fetch_capture(files[:2])

    async def fetch_capture(self, files: list[dict]) -> None:
        got = {}
        for e in files:
            status, body = await asyncio.get_running_loop().run_in_executor(None, fetch, self.http_port, e["path"])
            got[e["path"]] = (status, body, e)
        first = next((b for (s, b, e) in got.values() if e.get("type") != "audio"), b"")
        bad = []
        for path, (status, body, e) in got.items():
            want = expected_file(int(e["index"]), e.get("type", ""), first)
            (self.out / ("capture_" + path.strip("/").replace("/", "_"))).write_bytes(body)
            if status != 200 or want is None or body != want:
                bad.append(f"{path}: status {status}, {len(body)} bytes, {'matches' if body == want else 'differs from what the panel sent'}")
        if bad:
            self.done["capture"] = {"pass": False, "why": bad}
            self.step = len(self.steps)
        else:
            self.finish("capture", files=sorted(got))

    async def close(self) -> None:
        if self.client is not None:
            try:
                await asyncio.wait_for(self.client.disconnect(), 5)
            except Exception:  # noqa: BLE001
                pass


def request_open(record: Path) -> bool:
    """True while the mock cloud waits for the outcome of a request it sent."""
    waiting: set[tuple[int, int]] = set()
    for line in record.read_text(errors="replace").splitlines() if record.exists() else []:
        try:
            row = json.loads(line)
        except ValueError:
            continue  # the line being written
        if row.get("ch") == "cloud" and row.get("dir") == "rx" and row.get("step"):
            waiting.add((row.get("conn"), row.get("id")))
        elif row.get("event") == "step":
            waiting.discard((row.get("conn"), row.get("id")))
    return bool(waiting)


SLOW_PASS = re.compile(r"a loop pass spent (\d+) us in the core: over the 20 ms budget")


def judge(found: dict, log: str, panel: dict, cloud: dict, driver: Driver, emulated_ms: int, qemu_alive: bool,
          api_open: bool, from_panel: int, min_free_heap: int = run_emu.MIN_FREE_HEAP, steps: tuple[str, ...] = STEPS,
          clock: str = "jump") -> list[str]:
    problems = run_emu.judge(found, api_open, from_panel, min_free_heap)
    if clock == "wall":
        # The settled loop gap is judged on the jump clock's pass only. On the wall clock an idle
        # guest's time is the host's, so a host that runs QEMU late (the machine is shared) shows
        # as a loop that stood still. The hub's own budget (busy time, counted in instructions)
        # is judged on both.
        problems = [p for p in problems if not p.startswith("the main loop stood still")]
    for name in steps:
        if not driver.done.get(name, {}).get("pass"):
            why = driver.done.get(name, {}).get("why", "not reached")
            problems.append(f"step {name} did not pass: {why}")
    t_ms = int(found["last"].get("t_ms", 0)) if found["last"] else 0
    if t_ms < emulated_ms:
        problems.append(f"the probe's last report is at {t_ms} ms of guest time, short of {emulated_ms}")
    banners = len(BOOT_BANNER.findall(log))
    if banners != 1:
        problems.append(f"{banners} boot banners in the log: the image reset")
    signs = [s for s in RESET_SIGNS if s in log]
    if signs:
        problems.append(f"the log shows {signs}")
    if not qemu_alive:
        problems.append("QEMU had exited before the end (with -no-reboot a reset ends it)")
    # The panel is judged when the run drives it. Without the powerlink step (the jump clock's
    # pass) the guest's clock runs ahead of the panel's and the panel's timings mean nothing.
    state, counts, violations = panel.get("state", {}), panel.get("counts", {}), panel.get("violations", {})
    if "powerlink" in steps:
        # A control read that failed is stored as {"error": ...}, which would read as no violation.
        for name in ("state", "violations", "counts"):
            if not isinstance(panel.get(name), dict) or "error" in panel[name] or not panel[name]:
                problems.append(f"the mock panel's {name} could not be read at the end: {panel.get(name)}")
    if "powerlink" not in steps:
        state, counts, violations = {"enrolled": True}, {}, {}
    if not state.get("enrolled"):
        problems.append("the mock panel's master was not enrolled at the end")
    if int(state.get("powerlink_lost", 0) or 0):
        problems.append(f"the mock panel lost PowerLink {state.get('powerlink_lost')} times")
    if int(violations.get("count", 0) or 0):
        problems.append(f"the mock panel saw {violations.get('count')} violations: {violations.get('rules')}: {violations.get('first', '')[:300]}")
    # Every keep-alive the panel sends wants an acknowledgement: one missed is an ack_missing
    # violation (counted above), and the panel's alive check ends PowerLink if the master falls silent.
    keepalives = int(counts.get("keepalive_sent", 0) or 0)
    if "powerlink" in steps and keepalives < 2:
        problems.append(f"the panel sent {keepalives} keep-alives, fewer than 2: PowerLink was not held long enough to show")
    ka_sent, ka_answered = panel.get("keepalives_answered", [0, 0])
    if "powerlink" in steps and (ka_sent < 2 or ka_answered != ka_sent):
        problems.append(f"the master acknowledged {ka_answered} of the panel's {ka_sent} keep-alives in the record")
    if not cloud:
        problems.append("the mock cloud wrote no verdict")
    else:
        if int(cloud.get("hellos", 0)) < 1:
            problems.append("the mock cloud saw no hello")
        if int(cloud.get("polls", 0)) < 2:
            problems.append(f"the mock cloud saw {cloud.get('polls')} HTTPS polls, fewer than 2")
        # Without the powerlink step (the jump pass) the panel is out of step with the guest: the
        # master keeps restarting its download and the cloud link pauses with it, so a status
        # read in flight ends as link_lost. The session, the polls and TLS are judged there; the
        # script's steps only on the wall pass.
        keys = ("polls_bad", "tls_failures", "findings", "films_failed") + (("steps_failed", "requirements_unmet") if "powerlink" in steps else ())
        for key in keys:
            if int(cloud.get(key, 0) or 0):
                problems.append(f"the mock cloud's {key} is {cloud.get(key)}")
    ends = re.findall(r"link ended: ([a-z ]+) \(errno (-?\d+)\)", log)
    bad = [f"{why} (errno {err})" for why, err in ends if why != "closed by the far end"]
    if bad:
        problems.append(f"the TCP adapter ended a link for a reason other than the far end's close: {bad[:3]}")
    return problems


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--emulated-s", type=float, default=600, help="guest time to run for, by the probe's clock")
    ap.add_argument("--seconds", type=float, default=1500, help="the most wall-clock time the run may take")
    ap.add_argument("--smoke", action="store_true", help="a short run: 120 s of guest time")
    ap.add_argument("--clock", choices=("wall", "jump", "host"), default="wall")
    ap.add_argument("--icount", type=int, default=run_emu.ICOUNT_SHIFT)
    ap.add_argument("--out", type=Path, default=REPO / "tests/emu/build-full")
    ap.add_argument("--flash-image", type=Path, default=BUILD / "firmware.factory.bin")
    ap.add_argument("--steps", default=",".join(STEPS),
                    help="the steps to drive and require, in order, of " + ",".join(STEPS) + " (empty: none, the cloud starts at boot)")
    ap.add_argument("--capture-after", type=float, default=CAPTURE_AFTER_S, help="seconds from the disarm to the capture")
    ap.add_argument("--rejudge", type=Path, help="judge a finished run's saved facts in this directory again")
    ap.add_argument("--min-free-heap", type=int, default=run_emu.MIN_FREE_HEAP, help="with --rejudge: the heap floor")
    args = ap.parse_args(argv)
    emulated_ms = int((120 if args.smoke else args.emulated_s) * 1000)
    steps = tuple(x for x in args.steps.split(",") if x)
    if any(x not in STEPS for x in steps) or list(steps) != [x for x in STEPS if x in steps]:
        print(f"run_emu_full: --steps must be some of {','.join(STEPS)}, in that order", file=sys.stderr)
        return 2
    if args.rejudge:
        return rejudge(args.rejudge, args.min_free_heap)
    try:
        import aioesphomeapi  # noqa: F401
    except ImportError:
        print("run_emu_full: no aioesphomeapi in this Python: run it with HA6_PY", file=sys.stderr)
        return 2
    for need, what in ((run_emu.QEMU, "QEMU"), (args.flash_image, "image (make emu-net-build)"), (Path(NC), "nc")):
        if not Path(need).is_file():
            print(f"run_emu_full: no {what} at {need}", file=sys.stderr)
            return 2
    args.out = args.out.resolve()  # the mocks run in tools/
    args.out.mkdir(parents=True, exist_ok=True)
    for stale in args.out.glob("*"):
        if stale.is_file():
            stale.unlink()
    flash = args.out / "flash.bin"
    run_emu.make_flash(args.flash_image, flash)
    signal.signal(signal.SIGTERM, lambda *_: (_ for _ in ()).throw(KeyboardInterrupt()))
    env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1")
    procs: list[subprocess.Popen] = []
    log_path = args.out / "uart0.log"
    panel_facts: dict = {}
    qemu_alive = False
    api_open = False
    bridge = None
    driver = None
    started = time.monotonic()
    try:
        cmd = [sys.executable, "-B", "-m", "mock_panel", "serve", "--uart-port", "0", "--control-port", "0",
               "--profile", "firmware", "--record", str(args.out / "panel.jsonl")]
        for k, v in PANEL_SET.items():
            cmd += ["--set", f"{k}={v}"]
        panel = subprocess.Popen(cmd, cwd=TOOLS, env=env, stdout=subprocess.PIPE, stderr=open(args.out / "panel.err", "w"),
                                 text=True, start_new_session=True)
        procs.append(panel)
        ready = json.loads(panel.stdout.readline())
        run_emu.loopback(ready["host"])
        control_port = int(ready["control_port"])
        # The mock cloud starts once the master holds PowerLink (start_cloud below). Until then the
        # guest's dials reach a closed port: nc fails and QEMU closes the guest's connection, which
        # the uplink sees as the far end's close. The image boots with a blank store, so the master
        # downloads the whole panel first (minutes at 9600 baud), and the cloud is paused while it
        # enrols: a script run across that is a test of the boot, which emu-net and the host rigs cover.
        tcp_port, https_port = run_emu.free_port(), run_emu.free_port()
        cloud_box: list[subprocess.Popen] = []

        def start_cloud() -> None:
            cloud = subprocess.Popen([sys.executable, "-B", "-m", "mock_cloud", "--profile", "stay_up", "--bind", LOOPBACK,
                                      "--tcp-port", str(tcp_port), "--https-port", str(https_port),
                                      "--verdict", str(args.out / "cloud-verdict.jsonl"), "--transcript", str(args.out / "cloud.jsonl"),
                                      "--set", f"server_names={CLOUD_IN_GUEST}", "--set", f"front_ports={HTTPS_PORT_IN_GUEST}",
                                      # Status reads only. The image boots with a blank store, so the login
                                      # budget starts empty (vc_records.h, load_login_budget: no NVS image
                                      # with the first-boot marker is built for the ESP32) and the master
                                      # spends what refills. A download login from the cloud then waits for
                                      # a token and the mock calls it silent. Host rigs write the marker
                                      # (tools/first_boot.py) and test the download script.
                                      "--set", "script_first=status"],
                                     cwd=TOOLS, env=env, stdout=subprocess.PIPE, stderr=open(args.out / "cloud.err", "w"), text=True,
                                     start_new_session=True)
            procs.append(cloud)
            cloud_box.append(cloud)
            ready_line = json.loads(cloud.stdout.readline())
            run_emu.loopback(str(ready_line.get("host", LOOPBACK)))
            if int(ready_line["tcp_port"]) != tcp_port or int(ready_line["https_port"]) != https_port:
                raise SystemExit("run_emu_full: the mock cloud did not take the ports given")
        bridge = run_emu.Bridge(int(ready["uart_port"]), int(PANEL_SET["baud"]))
        bridge.start()
        api_port, http_port = run_emu.free_port(), run_emu.free_port()
        net = (f"user,model=open_eth,restrict=on,hostfwd=tcp:{LOOPBACK}:{api_port}-:{run_emu.API_PORT_IN_GUEST},"
               f"hostfwd=tcp:{LOOPBACK}:{http_port}-:{ENDPOINT_IN_GUEST},"
               f"guestfwd=tcp:{CLOUD_IN_GUEST}:{SESSION_PORT_IN_GUEST}-cmd:{NC} {LOOPBACK} {tcp_port},"
               f"guestfwd=tcp:{CLOUD_IN_GUEST}:{HTTPS_PORT_IN_GUEST}-cmd:{NC} {LOOPBACK} {https_port}")
        qcmd = [str(run_emu.QEMU), *clock_args(args.clock, args.icount), "-machine", "esp32", "-display", "none",
                "-monitor", "none", "-no-reboot", "-serial", f"file:{log_path}", "-serial", f"tcp:{LOOPBACK}:{bridge.port}",
                "-drive", f"file={flash},if=mtd,format=raw", "-nic", net]
        (args.out / "qemu.cmd").write_text(" ".join(qcmd) + "\n")
        driver = Driver(api_port, http_port, control_port, args.out, steps, start_cloud if "powerlink" in steps else None)
        driver.capture_after = args.capture_after
        if "powerlink" not in steps:
            start_cloud()
        with open(args.out / "qemu.out", "wb") as qemu_out:
            qemu = subprocess.Popen(qcmd, stdin=subprocess.DEVNULL, stdout=qemu_out, stderr=subprocess.STDOUT, start_new_session=True)
            procs.append(qemu)

            async def drive() -> None:
                nonlocal api_open
                zone_step = 0
                last_zone = time.monotonic()
                full_at = 0.0
                while (time.monotonic() - started < args.seconds and qemu.poll() is None
                       and not any(c.poll() is not None for c in cloud_box)):
                    await asyncio.sleep(1)
                    try:
                        await driver.tick()
                    except (OSError, ValueError) as err:
                        driver.notes.append(f"tick: {type(err).__name__}: {err}"[:200])
                    api_open = api_open or driver.client is not None
                    if not api_open and "api" not in steps and time.monotonic() - started > 30:
                        api_open = await asyncio.get_running_loop().run_in_executor(None, run_emu.api_listening, api_port)
                    # Zone 2 opens and closes now and then, so the panel line carries events throughout
                    # (not during the capture step, which wants the line to itself).
                    if driver.step >= len(steps) and time.monotonic() - last_zone > 7:
                        control(control_port, run_emu.PANEL_STEPS[zone_step % 2])
                        zone_step += 1
                        last_zone = time.monotonic()
                    if driver.step >= len(steps) and last_t_ms(log_path) >= emulated_ms:
                        # Stopping with a request in flight would end it as link_lost. One that
                        # gets no answer in 30 s is the image's fault, and fails the run.
                        full_at = full_at or time.monotonic()
                        if ("powerlink" in steps and time.monotonic() - full_at < 30
                                and request_open(args.out / "cloud.jsonl")):
                            continue
                        break
                await driver.close()

            asyncio.run(drive())
            qemu_alive = qemu.poll() is None
        for name in ("state", "violations", "counts", "judge", "commands", "dropped"):
            try:
                panel_facts[name] = control(control_port, name)
            except (OSError, ValueError) as err:
                panel_facts[name] = {"error": str(err)}
        bridge.running = False
    except KeyboardInterrupt:
        pass
    finally:
        flash.unlink(missing_ok=True)  # 4 MB a run; the disk is shared
        for proc in procs:
            if proc.poll() is None:
                try:
                    os.killpg(proc.pid, signal.SIGTERM)  # the mock cloud writes its verdict on SIGTERM
                    proc.wait(timeout=10)
                except (ProcessLookupError, subprocess.TimeoutExpired):
                    os.killpg(proc.pid, signal.SIGKILL)
                    proc.wait()
    panel_facts["keepalives_answered"] = list(keepalives_answered(args.out / "panel.jsonl"))
    log = run_emu.ANSI.sub("", log_path.read_bytes().decode("utf-8", "replace")) if log_path.exists() else ""
    log_path.write_text(log)
    verdict = args.out / "cloud-verdict.jsonl"
    cloud_summary = json.loads(verdict.read_text().strip().splitlines()[-1]) if verdict.exists() and verdict.read_text().strip() else {}
    facts = {"panel": panel_facts, "cloud": cloud_summary, "steps": driver.done if driver else {},
             "notes": (driver.notes[-20:] if driver else []) + FETCH_NOTES, "events": driver.events[:40] if driver else [],
             "emulated_ms": emulated_ms, "qemu_alive": qemu_alive, "api_open": api_open,
             "uart1_from_panel": bridge.from_panel if bridge else 0, "uart1_to_panel": bridge.to_panel if bridge else 0,
             "clock": args.clock, "steps_wanted": list(steps), "icount": args.icount, "wall_s": round(time.monotonic() - started)}
    (args.out / "facts.json").write_text(json.dumps(facts, indent=1, default=str) + "\n")
    return report(args.out, facts, log, args.min_free_heap)


class _Done:
    def __init__(self, done: dict) -> None:
        self.done = done


def report(out: Path, facts: dict, log: str, min_free_heap: int, write: bool = True) -> int:
    found = run_emu.parse(log)
    problems = judge(found, log, facts["panel"], facts["cloud"], _Done(facts["steps"]), facts["emulated_ms"],
                     facts["qemu_alive"], facts["api_open"], facts["uart1_from_panel"], min_free_heap,
                     tuple(facts.get("steps_wanted", STEPS)), facts["clock"])
    result = {"passed": not problems, "problems": problems, **found, **{k: facts[k] for k in ("steps", "clock", "wall_s", "emulated_ms")},
              "cloud": facts["cloud"], "panel_state": facts["panel"].get("state", {})}
    if write:
        (out / "result.json").write_text(json.dumps(result, indent=1, default=str) + "\n")
    last = found["last"]
    if last:
        print(f"emu-full: guest {int(last['t_ms']) / 1000:.0f} s in {facts['wall_s']} s wall ({facts['clock']} clock); heap lowest "
              f"{last['min_free']}, largest block {last['largest']}; loop gap settled {last['loop_max_gap_settled_ms']} ms; "
              f"steps {[k for k, v in facts['steps'].items() if v.get('pass') and not k.endswith('_sent')]}; cloud hellos "
              f"{facts['cloud'].get('hellos')} polls {facts['cloud'].get('polls')}")
    for line in problems:
        print(f"emu-full: FAIL: {line}", file=sys.stderr)
    print(f"emu-full: {'pass' if not problems else 'FAIL'} (log and facts in {out})")
    return 0 if not problems else 1


def rejudge(out: Path, min_free_heap: int) -> int:
    facts = json.loads((out / "facts.json").read_text())
    log = (out / "uart0.log").read_text(errors="replace")
    return report(out, facts, log, min_free_heap, write=False)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
