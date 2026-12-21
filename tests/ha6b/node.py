"""One run of the 6b host program: started under the loopback guard, with its own
preference folder and a home folder inside the build directory, and stopped by its pid.

The program listens on 127.0.0.1 only. That is the guard's doing (loopback_only.c), and
`listening()` checks it from outside the program, with lsof, every time it starts.
"""

from __future__ import annotations

import os
import re
import shutil
import signal
import socket
import subprocess
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
BUILD = HERE / "build"
GUARD = BUILD / "loopback_only.dylib"
PROGRAM = ROOT / "tests/esphome/build/.esphome/build/vcore-ha-host/.pioenvs/vcore-ha-host/program"
NAME = "vcore-ha-host"
API_PORT = 6590
CAPTURE_PORT = 6591
HOST = "127.0.0.1"
# The fixture values of the repo: the build's codes. Nothing the program hands out may hold them.
FIXTURE_CODES = ("1234", "5678")
CAPTURE_TOKEN = "dummy-capture-token-0123456789abcdef"

_RUNNING: list["Node"] = []


def port_open(port: int) -> bool:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.settimeout(0.2)
        return s.connect_ex((HOST, port)) == 0


def stop_all() -> None:
    for node in list(_RUNNING):
        node.stop()


class Node:
    def __init__(self, tag: str = "main") -> None:
        self.run_dir = BUILD / "run" / tag
        self.prefdir = self.run_dir / "prefs"
        self.log_path = self.run_dir / "program.log"
        self.proc: subprocess.Popen | None = None
        self.started = 0.0

    def wipe(self) -> None:
        shutil.rmtree(self.run_dir, ignore_errors=True)

    def start(self, env: dict[str, str] | None = None, wait: bool = True, timeout: float = 45.0) -> float:
        """Start the program. Returns the seconds from spawn until the API port opened."""
        assert self.proc is None, "already running"
        assert PROGRAM.exists(), "build it first: make ha6-host"
        assert GUARD.exists(), "build it first: make ha6-host (the loopback guard)"
        assert not port_open(API_PORT), f"port {API_PORT} is in use: another program is still running"
        self.prefdir.mkdir(parents=True, exist_ok=True)
        (self.run_dir / "home").mkdir(parents=True, exist_ok=True)
        run_env = {
            "PATH": "/usr/bin:/bin",
            "HOME": str(self.run_dir / "home"),  # the default preference path is under HOME
            "ESPHOME_PREFDIR": str(self.prefdir),
            "DYLD_INSERT_LIBRARIES": str(GUARD),
        }
        run_env.update(env or {})
        with open(self.log_path, "ab") as log:
            log.write(f"\n===== start {time.strftime('%H:%M:%S')}\n".encode())
        self.started = time.monotonic()
        self.proc = subprocess.Popen(
            [str(PROGRAM)],
            stdout=open(self.log_path, "ab"),  # noqa: SIM115: the program owns it until it exits
            stderr=subprocess.STDOUT,
            stdin=subprocess.DEVNULL,
            env=run_env,
            cwd=str(self.run_dir),
        )
        _RUNNING.append(self)
        if not self._guard_loaded(5.0):
            self.stop()
            raise RuntimeError("the loopback guard did not load: refusing to run the program")
        if not wait:
            return 0.0
        return self.wait_port(timeout)

    def _guard_loaded(self, timeout: float) -> bool:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if "loopback_only: loaded" in self.log():
                return True
            time.sleep(0.02)
        return False

    def wait_port(self, timeout: float = 45.0) -> float:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if self.proc is None or self.proc.poll() is not None:
                raise RuntimeError(f"the program exited, see {self.log_path}")
            if port_open(API_PORT):
                return time.monotonic() - self.started
            time.sleep(0.01)
        raise TimeoutError(f"the API port did not open in {timeout} s")

    def listening(self) -> list[str]:
        """Every address the program listens on, from lsof. Raises if any is not loopback."""
        assert self.proc is not None
        out = subprocess.run(
            ["/usr/sbin/lsof", "-nP", "-a", "-p", str(self.proc.pid), "-i"],
            capture_output=True,
            text=True,
            timeout=20,
            check=False,
        ).stdout
        addresses = []
        for line in out.splitlines()[1:]:
            match = re.search(r"(TCP|UDP) (\S+)", line)
            if not match:
                continue
            local = match.group(2).split("->")[0]
            addresses.append(f"{match.group(1)} {local}")
            host = local.rsplit(":", 1)[0]
            if host not in ("127.0.0.1", "[::1]", "localhost"):
                raise AssertionError(f"the program uses a non-loopback address: {line}")
        return addresses

    def log(self) -> str:
        return self.log_path.read_text(errors="replace") if self.log_path.exists() else ""

    def stop(self) -> None:
        """Stop by pid. During the boot hold the program ignores SIGTERM, so SIGKILL follows."""
        if self.proc is None:
            return
        try:
            self.proc.send_signal(signal.SIGTERM)
            self.proc.wait(3)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait(5)
        self.proc = None
        if self in _RUNNING:
            _RUNNING.remove(self)
        deadline = time.monotonic() + 5
        while port_open(API_PORT) and time.monotonic() < deadline:
            time.sleep(0.05)

    @property
    def pid(self) -> int | None:
        return self.proc.pid if self.proc else None


def no_program_left() -> bool:
    """True when no 6b host program runs any more (checked at the end of the run)."""
    out = subprocess.run(["/usr/bin/pgrep", "-f", str(PROGRAM)], capture_output=True, text=True, check=False)
    return out.stdout.strip() == ""


__all__ = ["Node", "stop_all", "no_program_left", "API_PORT", "CAPTURE_PORT", "CAPTURE_TOKEN", "FIXTURE_CODES", "os"]
