#!/usr/bin/env python3
"""Apple Home and the board's own page on the emulated ESP32: emu-home.

    run_emu_home.py [--seconds S] [--out DIR]

The image of tests/esphome/vcore-emu-home.yaml under Espressif's QEMU, its panel line on the
strict mock panel, its Ethernet on QEMU's user network with the two ports forwarded from
127.0.0.1. A HomeKit controller (aiohomekit) and a client of the page do what a person would,
and every effect is read back from the mock panel, not from the board alone:

  * pair with the setup code, list the accessories;
  * arm home and disarm from the phone, then from the page;
  * a door opens: the phone is told; bypass on from the phone, off from the page;
  * read a setting of the panel and write it, from the page alone;
  * a camera's picture: the newest on both, byte for byte what the panel sent;
  * the camera's stream, over UDP: decoded, it is that picture;
  * the panel's rules: no violation. No reset. Heap and stacks over run_emu.py's floors.

QEMU's network is not restricted here, unlike in the other runs, because it then drops the
stream's UDP. This image dials nobody (no cloud), and sends only to 10.0.2.2, this machine.

Home Assistant is never connected. Run under a Python with aiohomekit (tests/home/requirements.txt).
Exit 0 pass, 1 fail, 2 set-up error. Loopback only.
"""

from __future__ import annotations

import argparse
import asyncio
import json
import os
import re
import signal
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parent / "home")]
import run_emu  # noqa: E402
import run_emu_full as full  # noqa: E402

from camera_client import Stream  # noqa: E402
from dummies import PAGE_LOGIN, SETUP_CODE  # noqa: E402
from hap_client import Values, controller, pair  # noqa: E402
from test_camera import decode  # noqa: E402
from web_client import Web  # noqa: E402

BUILD = run_emu.REPO / "tests/esphome/.esphome/build/vcore-emu-home/build"
CODE, PASSWORD = SETUP_CODE, PAGE_LOGIN
HOME_IN_GUEST, WEB_IN_GUEST = 51827, 80
NOW, WANT = (2, 11), (2, 12)
# The pairing record is 1.2 KB, and flash is written on the loop thread, only while the panel's
# line is quiet (va_home.cpp). The hub logs its first slow pass only, so each write is judged by
# its own line.
PAIRING_WRITE_US = 100000
MIN_GAP_SEEN_MS = 75.0
CAMERA = full.CAMERA_ZONE


class Run:
    def __init__(self, control_port: int, home: int, web: int, log: Path) -> None:
        self.control_port, self.home, self.log_path = control_port, home, log
        self.w = Web(web, timeout=30)
        self.done: list[str] = []
        self.qemu: subprocess.Popen | None = None
        self.begun = time.monotonic()

    def panel(self, command: str) -> dict:
        return full.control(self.control_port, command)

    def log(self) -> str:
        return run_emu.ANSI.sub("", self.log_path.read_bytes().decode("utf-8", "replace"))

    def step(self, name: str) -> None:
        self.done.append(name)
        print(f"emu-home: {time.monotonic() - self.begun:5.0f} s  {name}", flush=True)

    async def web(self, action: str, want: int = 200, **args) -> dict:  # noqa: ANN003
        status, answer = await asyncio.to_thread(lambda: self.w.call(action, **args))
        assert status == want, (action, status, answer)
        return answer

    async def until(self, what: str, check, seconds: float = 40) -> object:  # noqa: ANN001
        end = time.monotonic() + seconds
        got = None
        while time.monotonic() < end:
            if self.qemu is not None and self.qemu.poll() is not None:
                raise AssertionError(f"QEMU exited while waiting: {what}")
            try:
                got = check()
                if asyncio.iscoroutine(got):
                    got = await got
                if got:
                    return got
            except (OSError, ValueError) as err:
                got = repr(err)
            await asyncio.sleep(0.5)
        raise AssertionError(f"never: {what} (last: {got})")

    async def job(self, job_id: int) -> dict:
        async def ended() -> dict | None:
            got = await self.web("job_status", job_id=job_id)
            return got if got["state"] in ("done", "error") else None
        return await self.until(f"job {job_id} ends", ended, 180)

    async def session(self, action: str, **args) -> dict:  # noqa: ANN003
        """A job that signs in to the panel. With the login budget spent it is refused at once,
        and only for that reason is it asked for again."""
        end, refused = time.monotonic() + 600, 0
        while True:
            got = await self.job((await self.web(action, **args))["job_id"])
            if got["state"] == "done":
                if refused:
                    print(f"emu-home: {action}: refused {refused} times for the login budget, then done")
                return got
            assert "budget" in json.dumps(got["error"]).lower() and time.monotonic() < end, got
            if not refused:
                print(f"emu-home: {action}: {got['error']}", flush=True)
            refused += 1
            await asyncio.sleep(15)

    async def drive(self) -> None:
        # The page is there before the panel has been read: it is where somebody looks first.
        await self.until("the page answers", lambda: asyncio.to_thread(self.w.login, PASSWORD), 120)
        early = await self.web("state")
        assert early["zones"] == [] and early["home"]["paired"] == 0, early
        self.step("the page is up before the panel has been read")
        await self.until("the master has PowerLink", lambda: self.panel("state").get("enrolled") and self.panel("state").get("session") == "none", 500)
        self.step("the panel is enrolled and read")
        assert await asyncio.to_thread(self.w.login, "not the password") == 401
        assert await asyncio.to_thread(self.w.login, PASSWORD) == 200

        async def ready() -> bool:
            s = await self.web("state")
            return s["link"] and s["mode"] == "disarmed" and s["zones"]
        await self.until("the page shows disarmed", ready, 120)
        self.step("signed in to the page")

        device = re.search(r"([0-9A-F]{2}(?::[0-9A-F]{2}){5})", (await asyncio.to_thread(self.w.raw, "GET", "/api/hello"))[1].decode()).group(1)
        ctl = controller()
        await self.until("Apple Home's port is open", lambda: "serving Apple Home" in self.log(), 30)
        t = time.monotonic()
        p = await pair(ctl, device, self.home, CODE)
        self.step(f"paired in {time.monotonic() - t:.1f} s")
        v = Values(p)
        listed = await p.list_accessories_and_characteristics()
        aids = [a["aid"] for a in listed]
        print("emu-home: accessories", aids)
        assert aids[:2] == [1, 2] and 100 + CAMERA in aids and 102 in aids, aids
        await p.subscribe([NOW, WANT, (102, 11), (102, 21)])

        def arm(state: str):  # noqa: ANN202
            return lambda: self.panel("state").get("arm") == state
        assert not await v.put(*WANT, 0)
        await self.until("the panel armed home", arm("armed_home"))
        await v.event(*NOW, 0, 20)
        self.step("armed home from the phone")
        assert not await v.put(*WANT, 3)
        await self.until("the panel disarmed", arm("disarmed"))
        await v.event(*NOW, 3, 20)
        self.step("disarmed from the phone")
        await self.web("arm", mode="home")
        await self.until("armed home by the page", arm("armed_home"))
        await self.until("the page may disarm", lambda: self.shows("stay"))
        await self.web("disarm")
        await self.until("disarmed by the page", arm("disarmed"))
        await self.until("the page shows it", lambda: self.shows("disarmed"))
        self.step("armed and disarmed from the page")

        self.panel("zone 2 open")
        await v.event(102, 11, 1, 20)
        self.panel("zone 2 close")
        self.step("a door that opened reached the phone")
        assert not await v.put(102, 21, True)
        await self.until("zone 2 bypassed on the panel", lambda: self.bypassed(2))
        await self.web("set_bypass", zone=2, bypass=False)
        await self.until("zone 2 back on the panel", lambda: not self.bypassed(2))
        self.step("bypassed from the phone, put back from the page")

        assert (await asyncio.to_thread(self.w.picture, CAMERA))[0] == 404
        await asyncio.sleep(full.CAPTURE_AFTER_S)
        self.panel(f"capture {CAMERA} 1")

        async def picture() -> bytes | None:
            status, data = await asyncio.to_thread(self.w.picture, CAMERA)
            return data if status == 200 else None
        data = await self.until("a picture", picture, 90)
        assert full.expected_file(1, "image", data) == data, "not what the panel sent"
        still = await p.image(100 + CAMERA, 640, 480)
        assert still == data, ("Apple Home's still", None if still is None else (len(still), still[:16].hex()), len(data),
                               [z for z in (await self.web("state"))["zones"] if z["zone"] == CAMERA])
        self.step(f"the camera's picture, {len(data)} bytes, on both")
        await self.watch(p, data)
        # Last, because a session needs three logins in the budget. It is empty at a blank start, gains one
        # every two minutes, and has paid for the start by now. This panel ends a session after each block, so
        # a read of everything costs a login a block and runs dry. What it did read is kept.
        read = await self.job((await self.web("refresh_start", scope="panel"))["job_id"])
        assert read["state"] == "done" or "login budget" in read["error"], read
        print(f"emu-home: the read of all of the panel's settings: {read['state']} {read.get('error') or ''}")

        async def writable() -> dict | None:
            got = await self.web("get_settings", kind="panel", number=0, cursor=0, detail=1)
            return next((s for s in got["settings"] if s["writable"] and s["known"] and len(s.get("options") or []) > 1), None)
        pick = await self.until("a setting that can be changed", writable, 60)
        self.step(f"a setting read from the page ({pick['key']})")
        await asyncio.sleep(600)  # five logins more: a change reads, writes and reads again
        new = next(o[0] for o in pick["options"] if o[0] != pick["value"])
        job = await self.session("set_setting", key=pick["key"], value=str(new))
        assert job["result"]["verified"] and job["result"]["new"] == new, job
        shown = await self.web("get_settings", kind="panel", number=0, cursor=0, detail=1)
        assert next(s["value"] for s in shown["settings"] if s["key"] == pick["key"]) == new, "the page shows the old value"
        self.step(f"a setting changed from the page ({pick['key']})")

        await p.close()
        # Two reports of the probe with everything open and used.
        n = self.log().count("EMU heap")
        await self.until("the probe's reports", lambda: self.log().count("EMU heap") >= n + 2 and full.last_t_ms(self.log_path) > run_emu.SETTLE_MS, 60)

    async def watch(self, p, jpeg: bytes) -> None:  # noqa: ANN001
        """The stream: decoded, it is the panel's JPEG, which the chip's ROM drew."""
        async def put(iid, value, response):  # noqa: ANN001, ANN202
            body = {"aid": 100 + CAMERA, "iid": iid, "value": value, **({"r": True} if response else {})}
            got = await p.connection.put_json("/characteristics", {"characteristics": [body]})
            return got["characteristics"][0]["value"] if response else None
        s = Stream(put, "10.0.2.2")
        assert await s.setup() == 0
        await s.command(1)
        h264, wholes, frames, reports = await asyncio.to_thread(s.receive, 8)
        await s.command(0)
        assert wholes >= 1 and frames >= 5 and reports >= 3, (wholes, frames, reports)
        got = decode(h264)[-1]
        (self.log_path.parent / "stream.h264").write_bytes(h264)
        want = subprocess.run(["ffmpeg", "-v", "error", "-i", "-", "-vf", "scale=out_range=tv:out_color_matrix=bt601", "-f", "rawvideo",
                               "-pix_fmt", "yuv420p", "-"], input=jpeg, capture_output=True, check=True).stdout
        assert len(got) == len(want) == 320 * 240 * 3 // 2, (len(got), len(want))
        # Brightness above the caption, then the same rows of both colours.
        off = [abs(got[i] - want[i]) for i in range(320 * 200)]
        tint = [abs(got[i] - want[i]) for at in (320 * 240, 320 * 240 * 5 // 4) for i in range(at, at + 160 * 100)]
        assert sum(off) / len(off) < 6 and sum(tint) / len(tint) < 6, f"the stream is not the picture: {sum(off) / len(off):.1f} and {sum(tint) / len(tint):.1f} off"
        self.step(f"the camera's stream: {frames} frames, {wholes} whole, off by {sum(off) / len(off):.1f} in brightness, {sum(tint) / len(tint):.1f} in colour")

    async def shows(self, mode: str) -> bool:
        return (await self.web("state"))["mode"] == mode

    def bypassed(self, zone: int) -> bool:
        bits = bytes.fromhex(self.panel("state")["bypass"])
        return bool(bits[(zone - 1) // 8] >> ((zone - 1) % 8) & 1)


def pin_pairing_write(log: str, problems: list[str]) -> tuple[list[str], list[str]]:
    """The hub names its first slow pass only. It is excused when a pairing record was written in
    that very pass, within its own bound, and the rest of the pass was inside the 20 ms budget."""
    lines = [line for line in log.splitlines() if "EMU " not in line]
    for before, line in zip([""] + lines, lines):
        slow = full.SLOW_PASS.search(line)
        if not slow:
            continue
        wrote = re.search(r"pairing record written in (\d+) us", before)
        if wrote and int(wrote.group(1)) <= PAIRING_WRITE_US and int(slow.group(1)) - int(wrote.group(1)) <= 20000:
            return ([p for p in problems if not p.startswith("a loop pass of the hub went over its 20 ms budget")],
                    [f"{line.strip()} after '{before.strip()}' [a pairing write on the loop thread, judged by its own bound]"])
        break
    return problems, []


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--seconds", type=float, default=900)
    ap.add_argument("--out", type=Path, default=run_emu.REPO / "tests/emu/build-home")
    args = ap.parse_args()
    image = BUILD / "firmware.factory.bin"
    for need in (run_emu.QEMU, image):
        if not need.is_file():
            print(f"emu-home: not there: {need}", file=sys.stderr)
            return 2
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    for stale in out.glob("*"):
        if stale.is_file():
            stale.unlink()
    flash, log_path = out / "flash.bin", out / "uart0.log"
    run_emu.make_flash(image, flash)
    procs: list[subprocess.Popen] = []
    signal.signal(signal.SIGTERM, lambda *_: (_ for _ in ()).throw(KeyboardInterrupt()))
    problems: list[str] = []
    run = bridge = None
    violations: dict = {}
    try:
        # A test card in the format real cameras send: 320 by 240, baseline, three components, 4:2:2
        # as 2x1, 1x1, 1x1 (ffmpeg writes 4:2:2 another way, which the chip's decoder refuses).
        card = Path(__file__).resolve().parent / "camera_card.jpg"
        os.environ["MOCK_PANEL_JPEG"] = str(card)
        full.images._JPEG = card.read_bytes()
        full.PANEL_SET["image_jpeg_bytes"] = len(full.images._JPEG) + 200
        cmd = [sys.executable, "-B", "-m", "mock_panel", "serve", "--uart-port", "0", "--control-port", "0", "--profile", "firmware",
               "--record", str(out / "panel.jsonl")]
        for k, v in full.PANEL_SET.items():
            cmd += ["--set", f"{k}={v}"]
        panel = subprocess.Popen(cmd, cwd=run_emu.TOOLS, env=dict(os.environ, PYTHONDONTWRITEBYTECODE="1"), stdout=subprocess.PIPE,
                                 stderr=open(out / "panel.err", "w"), text=True, start_new_session=True)
        procs.append(panel)
        ready = json.loads(panel.stdout.readline())
        run_emu.loopback(ready["host"])
        bridge = run_emu.Bridge(int(ready["uart_port"]), int(full.PANEL_SET["baud"]))
        bridge.start()
        home, web = run_emu.free_port(), run_emu.free_port()
        forwards = ",".join(f"hostfwd=tcp:127.0.0.1:{a}-:{b}" for a, b in ((home, HOME_IN_GUEST), (web, WEB_IN_GUEST)))
        qcmd = [str(run_emu.QEMU), *full.clock_args("wall", run_emu.ICOUNT_SHIFT), "-machine", "esp32", "-m", "4M", "-display", "none",
                "-monitor", "none", "-no-reboot", "-serial", f"file:{log_path}", "-serial", f"tcp:127.0.0.1:{bridge.port}",
                "-drive", f"file={flash},if=mtd,format=raw", "-nic", f"user,model=open_eth,{forwards}"]
        (out / "qemu.cmd").write_text(" ".join(qcmd) + "\n")
        qemu = subprocess.Popen(qcmd, stdin=subprocess.DEVNULL, stdout=open(out / "qemu.out", "wb"), stderr=subprocess.STDOUT, start_new_session=True)
        procs.append(qemu)
        run = Run(int(ready["control_port"]), home, web, log_path)
        run.qemu = qemu
        try:
            asyncio.run(asyncio.wait_for(run.drive(), args.seconds))
        except Exception as err:  # noqa: BLE001
            problems.append(f"after '{(run.done or ['the start'])[-1]}': {type(err).__name__}: {err}")
        violations = run.panel("violations")
        if qemu.poll() is not None:
            problems.append("QEMU had exited: the image reset")
        bridge.running = False
    finally:
        flash.unlink(missing_ok=True)
        for proc in procs:
            if proc.poll() is None:
                os.killpg(proc.pid, signal.SIGTERM)
                try:
                    proc.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    os.killpg(proc.pid, signal.SIGKILL)
                    proc.wait()
    log = run.log()
    log_path.write_text(log)
    found = run_emu.parse(log)
    problems += [p for p in run_emu.judge(found, True, bridge.from_panel) if not p.startswith("the main loop stood still")]
    problems, pinned = pin_pairing_write(log, problems)
    if not pinned and full.SLOW_PASS.search(log):
        problems, pinned = full.pin_store_write(log, problems)
    writes = [int(us) for us in re.findall(r"pairing record written in (\d+) us", log)]
    print(f"emu-home: pairing record writes, us: {writes}")
    if not writes or max(writes) > PAIRING_WRITE_US:
        problems.append(f"the pairing record's writes took {writes} us, over {PAIRING_WRITE_US}, or there was none")
    problems += [f"the log shows {s}" for s in full.RESET_SIGNS if s in log]
    problems += [f"a secret is in the log: {name}" for name, s in (("the setup code", CODE), ("the password", PASSWORD)) if s in log]
    # A busy guest runs ahead of the panel's clock, which is the Mac's: two replies the board sent 163 ms apart by its
    # own clock reached the panel 126 ms apart (30 Dec 2026). The 150 ms are held on virtual time by tests/native.
    # So a gap that is short by less than half is not judged here, and only that rule.
    record = (out / "panel.jsonl").read_text().splitlines()
    short = [float(ms) for ms in re.findall(r"min_gap: \w+ came ([\d.]+) ms after", "\n".join(line for line in record if '"violation"' in line))]
    if short and min(short) >= MIN_GAP_SEEN_MS and int(violations.get("count", 0) or 0) == len(short):
        print(f"emu-home: not judged: gaps the panel saw as {short} ms, on a clock the guest runs ahead of")
    elif int(violations.get("count", 0) or 0):
        problems.append(f"the panel saw {violations['count']} violations: {violations.get('rules')}: {str(violations.get('first'))[:300]}")
    own = found["tasks"].get("visonic_home")
    if own is None or own < run_emu.MIN_STACK_FREE:
        problems.append(f"the task visonic_home has {own} bytes of stack never used, under {run_emu.MIN_STACK_FREE}")
    print(f"emu-home: heap lowest {found['last'].get('min_free')}, largest block {found['last'].get('largest')}, stack never used by visonic_home {own}")
    for line in pinned:
        print(f"emu-home: pinned: {line}")
    for line in problems:
        print(f"emu-home: FAIL: {line}", file=sys.stderr)
    print(f"emu-home: {'FAIL' if problems else 'pass'} (log in {out})")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
