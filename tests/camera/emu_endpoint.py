"""The capture endpoint of the real ESP32 build, in Espressif's QEMU.

The host builds serve captures with their own listener (va_ha_http_host.cpp). The board runs
esp_http_server (va_ha_http_esp32.cpp), which no other test runs. This script boots the emu image
(tests/esphome/vcore-emu.yaml: the user's shape, the endpoint on port 8080, the dummy token of
tests/esphome/dummy_secrets.sh) with a second port forward to the endpoint, and checks:

  refusals   401 with no token or a wrong one, 404 for a capture it does not hold, 405 for POST
  silent     a client that connects and says nothing does not keep the next one out for long
  keepalive  a client that was answered and keeps its connection open, idle, does not keep the
             next one out
  dump       /visonic/dump: 401 with no token, else the whole text, and the server task keeps
             the stack the emulator's gate asks for while it sends it (the handler has a buffer
             on the stack, and no host build runs that task)

A capture is not streamed here. The guest's clock runs on QEMU's instruction count and jumps
ahead while the guest idles, the mock panel runs on the wall clock, and the panel line's
timings mean nothing between the two: a capture tried on 20 Dec 2026 ended with 14 mock
violations and no file. The capture path is proved on host (test_camera_e2e.py).

QEMU's user network runs with restrict=on: nothing leaves the host; the forwards bind 127.0.0.1.
Run it with make camera-emu (after make emu-build). Writes result.json in --out.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import signal
import socket
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
sys.path.insert(0, str(REPO / "tests" / "emu"))
sys.path.insert(0, str(REPO / "tools"))

import run_emu as emu  # noqa: E402  QEMU, the flash, the UART bridge, the loopback guard

ENDPOINT_IN_GUEST = 8080
TOKEN = "dummy-capture-token-0123456789"  # tests/esphome/dummy_secrets.sh: a fixture, not a secret
PANEL_SET = {"baud": 9600, "image_jpeg_bytes": 1500, "image_audio_bytes": 600, "image_resend_always": False,
             "image_first_s": 0.5, "image_next_after_ack_s": 0.3}
# How long a client may wait for the endpoint once the one connection is free or should be: the
# request read limit (kCaptureRequestReadMs, 2 s) and some slack for the emulator.
NEXT_CLIENT_S = 6.0


def request(port: int, path: str, token: str | None = TOKEN, method: str = "GET", timeout: float = 10.0,
            keep: bool = False) -> tuple[int, bytes, socket.socket | None]:
    """One HTTP/1.1 request on a new connection. Returns the status, the body and, with `keep`,
    the open socket (the response read whole, the connection left as the server leaves it)."""
    s = socket.create_connection((emu.loopback(emu.LOOPBACK), port), timeout=timeout)
    head = f"{method} {path} HTTP/1.1\r\nHost: board\r\n"
    if token is not None:
        head += f"X-Capture-Token: {token}\r\n"
    head += "Connection: keep-alive\r\n" if keep else "Connection: close\r\n"
    s.sendall((head + "\r\n").encode())
    data = b""
    status, body = 0, b""
    while True:
        try:
            chunk = s.recv(4096)
        except socket.timeout:
            break
        if not chunk:
            break
        data += chunk
        if b"\r\n\r\n" in data:
            header, rest = data.split(b"\r\n\r\n", 1)
            status = int(header.split(b" ", 2)[1])
            if b"transfer-encoding: chunked" in header.lower():
                if rest.endswith(b"0\r\n\r\n"):
                    body = dechunk(rest)
                    break
            else:
                length = next((int(line.split(b":", 1)[1]) for line in header.split(b"\r\n") if line.lower().startswith(b"content-length:")), None)
                if length is not None and len(rest) >= length:
                    body = rest[:length]
                    break
    if status == 0 and b"\r\n\r\n" in data:
        status = int(data.split(b" ", 2)[1])
    if keep:
        return status, body, s
    s.close()
    return status, body, None


def dechunk(raw: bytes) -> bytes:
    out = b""
    while raw:
        size_line, raw = raw.split(b"\r\n", 1)
        size = int(size_line.split(b";")[0], 16)
        if size == 0:
            break
        out, raw = out + raw[:size], raw[size + 2:]
    return out


def timed(port: int, path: str, token: str | None = TOKEN) -> tuple[int, float]:
    started = time.monotonic()
    try:
        status = request(port, path, token, timeout=NEXT_CLIENT_S + 4)[0]
    except OSError:
        status = 0
    return status, time.monotonic() - started


def log_reports(log: Path) -> int:
    return log.read_text(errors="replace").count("EMU tasks count=")


def httpd_stack_free(log: Path) -> int | None:
    """The least stack the web server's task ever had left, from the probe's last report."""
    found = re.findall(r"EMU task name=httpd stack_free_min=(\d+)", log.read_text(errors="replace"))
    return int(found[-1]) if found else None


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--out", type=Path, default=HERE / "build" / "emu")
    ap.add_argument("--flash-image", type=Path, default=emu.BUILD / "firmware.factory.bin")
    ap.add_argument("--boot-s", type=float, default=900, help="the most time the board may take to serve")
    ap.add_argument("--only", default="", help="comma-separated checks to run (default all)")
    args = ap.parse_args(argv)
    if not emu.QEMU.is_file() or not args.flash_image.is_file():
        print(f"camera-emu: need {emu.QEMU} and {args.flash_image} (make emu-build)", file=sys.stderr)
        return 2
    args.out.mkdir(parents=True, exist_ok=True)
    flash = args.out / "flash.bin"
    emu.make_flash(args.flash_image, flash)
    signal.signal(signal.SIGTERM, lambda *_: (_ for _ in ()).throw(KeyboardInterrupt()))
    env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1")
    procs: list[subprocess.Popen] = []
    results: dict[str, dict] = {}
    only = set(filter(None, args.only.split(",")))
    want = lambda name: not only or name in only  # noqa: E731
    try:
        sets = [f"{k}={str(v).lower() if isinstance(v, bool) else v}" for k, v in PANEL_SET.items()]
        cmd = [sys.executable, "-B", "-m", "mock_panel", "serve", "--uart-port", "0", "--control-port", "0", "--profile", "firmware"]
        for s in sets:
            cmd += ["--set", s]
        panel = subprocess.Popen(cmd, cwd=emu.TOOLS, env=env, stdout=subprocess.PIPE, stderr=open(args.out / "panel.err", "w"),
                                 text=True, start_new_session=True)
        procs.append(panel)
        ready = json.loads(panel.stdout.readline())
        emu.loopback(ready["host"])
        control_port = int(ready["control_port"])
        bridge = emu.Bridge(int(ready["uart_port"]), PANEL_SET["baud"])
        bridge.start()
        api_port, http_port = emu.free_port(), emu.free_port()
        qemu_cmd = [str(emu.QEMU), "-icount", f"shift={emu.ICOUNT_SHIFT},sleep=off", "-machine", "esp32", "-display", "none",
                    "-monitor", "none", "-no-reboot", "-serial", f"file:{args.out / 'uart0.log'}",
                    "-serial", f"tcp:{emu.LOOPBACK}:{bridge.port}", "-drive", f"file={flash},if=mtd,format=raw",
                    "-nic", f"user,model=open_eth,restrict=on,hostfwd=tcp:{emu.LOOPBACK}:{api_port}-:{emu.API_PORT_IN_GUEST},"
                            f"hostfwd=tcp:{emu.LOOPBACK}:{http_port}-:{ENDPOINT_IN_GUEST}"]
        with open(args.out / "qemu.out", "wb") as qemu_out:
            qemu = subprocess.Popen(qemu_cmd, stdin=subprocess.DEVNULL, stdout=qemu_out, stderr=subprocess.STDOUT, start_new_session=True)
            procs.append(qemu)
            started = time.monotonic()
            serving = False
            while time.monotonic() - started < args.boot_s and qemu.poll() is None:
                time.sleep(2)
                try:
                    serving = request(http_port, "/capture/00000000/1", None, timeout=5)[0] == 401
                except OSError:
                    serving = False
                if serving:
                    break
            print(f"camera-emu: endpoint {'serving' if serving else 'never served'} after {time.monotonic() - started:.0f} s")
            if not serving:
                results["boot"] = {"pass": False, "why": "the endpoint never answered 401 to a request with no token"}
                raise SystemExit
            missing = "/capture/0badf00d/1"
            if want("refusals"):
                got = {"none": request(http_port, missing, None)[0], "empty": request(http_port, missing, "")[0],
                       "short": request(http_port, missing, TOKEN[:-1])[0], "long": request(http_port, missing, TOKEN + "0")[0],
                       "right_missing": request(http_port, missing)[0], "post": request(http_port, missing, method="POST")[0]}
                ok = all(got[k] == 401 for k in ("none", "empty", "short", "long")) and got["right_missing"] == 404 and got["post"] in (401, 405)
                results["refusals"] = {"pass": ok, "got": got}
            if want("silent"):
                with socket.create_connection((emu.LOOPBACK, http_port), timeout=5):
                    time.sleep(0.5)
                    status, took = timed(http_port, missing)
                results["silent"] = {"pass": status == 404 and took < NEXT_CLIENT_S, "status": status, "took_s": round(took, 2)}
            if want("keepalive"):
                status1, _, held = request(http_port, missing, keep=True)
                try:
                    status, took = timed(http_port, missing)
                finally:
                    if held is not None:
                        held.close()
                results["keepalive"] = {"pass": status1 == 404 and status == 404 and took < NEXT_CLIENT_S,
                                        "first": status1, "status": status, "took_s": round(took, 2)}
            if want("dump"):
                refused = request(http_port, "/visonic/dump", None)[0]
                before = log_reports(args.out / "uart0.log")
                status, body, _ = request(http_port, "/visonic/dump", timeout=60)
                # The probe reports on its own clock: wait for one that began after the dump.
                limit = time.monotonic() + 120
                while log_reports(args.out / "uart0.log") < before + 2 and time.monotonic() < limit:
                    time.sleep(1)
                free = httpd_stack_free(args.out / "uart0.log")
                (args.out / "dump.txt").write_bytes(body)
                results["dump"] = {"pass": refused == 401 and status == 200 and len(body) > 1000 and TOKEN.encode() not in body
                                   and free is not None and free >= emu.MIN_STACK_FREE_IDF,
                                   "no_token": refused, "status": status, "bytes": len(body), "httpd_stack_free": free,
                                   "gate": emu.MIN_STACK_FREE_IDF}
    except (SystemExit, KeyboardInterrupt):
        pass
    finally:
        for proc in procs:
            if proc.poll() is None:
                try:
                    os.killpg(proc.pid, signal.SIGTERM)
                    proc.wait(timeout=5)
                except (ProcessLookupError, subprocess.TimeoutExpired):
                    os.killpg(proc.pid, signal.SIGKILL)
                    proc.wait()
    (args.out / "result.json").write_text(json.dumps(results, indent=1) + "\n")
    for name, r in results.items():
        print(f"camera-emu: {name}: {'pass' if r['pass'] else 'FAIL'} {json.dumps({k: v for k, v in r.items() if k != 'pass'})}")
    passed = bool(results) and all(r["pass"] for r in results.values())
    print(f"camera-emu: {'passed' if passed else 'FAIL'} (log and result in {args.out})")
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
