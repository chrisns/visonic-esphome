"""One run of the camera end-to-end rig: the mock panel, the mock cloud behind the TLS shim,
and the host program (the real core with the Home Assistant API and the capture endpoint),
all on 127.0.0.1, all in one process group that the e2e guardian ends however the test ends.

The host program is started under the loopback guard of tests/ha6b (loopback_only.c): the
stock API server binds every interface otherwise. Every process is stopped by its pid.
"""

from __future__ import annotations

import json
import os
import socket
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "tests" / "e2e"))
sys.path.insert(0, str(ROOT / "tools"))

import runner  # noqa: E402  the e2e runner: its process group, its guardian, its control client

BUILD = HERE / "build"
GUARD = BUILD / "loopback_only.dylib"
NODE = "vcore-camera-host"
PROGRAM = ROOT / f"tests/esphome/build/.esphome/build/{NODE}/.pioenvs/{NODE}/program"
API_PORT = 6790
CAPTURE_PORT = 6791
HOST = "127.0.0.1"
CAPTURE_TOKEN = "dummy-capture-token-0123456789abcdef"
FIXTURE_CODES = ("1234", "5678")
# The mock panel's camera: zone 4, a PIR camera (tools/mock_panel/model.py).
CAMERA_ZONE = 4
# The panel's timing, cut so that a capture fits a test. The firmware profile (every file
# sent three times, as seen live) is kept. Pictures of 6000 bytes, as the real camera's.
PANEL_SET = {
    "image_first_s": 1.0,
    "image_next_after_ack_s": 1.0,
    "image_resend_after_s": 3.0,
    "image_jpeg_bytes": 6000,
    "image_audio_bytes": 3000,
}


def port_open(port: int) -> bool:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.settimeout(0.2)
        return s.connect_ex((HOST, port)) == 0


class Rig:
    def __init__(self, tag: str, panel_set: dict | None = None, cloud_args: list[str] | None = None,
                 cloud_profile: str = "stay_up") -> None:
        self.out = BUILD / "run" / tag
        self.panel_set = {**PANEL_SET, **(panel_set or {})}
        self.cloud_args = cloud_args or []
        self.cloud_profile = cloud_profile
        self.run: runner.Run | None = None
        self.ports: dict = {}

    # ------------------------------------------------------------------ start and stop
    def start(self) -> None:
        assert PROGRAM.exists(), "build it first: make camera-host"
        assert GUARD.exists(), "build it first: make camera-host (the loopback guard)"
        for port in (API_PORT, CAPTURE_PORT):
            assert not port_open(port), f"port {port} is in use: another camera rig is still running"
        if self.out.exists():
            subprocess.run(["rm", "-rf", str(self.out)], check=True)
        (self.out / "prefs").mkdir(parents=True)
        (self.out / "home").mkdir()
        self.run = run = runner.Run(self.out)
        run.start_guardian()
        panel_args = [sys.executable, "-B", "-m", "mock_panel", "serve", "--uart-port", "0", "--control-port", "0",
                      "--record", str(self.out / "panel.jsonl"), "--profile", "firmware"]
        for key, value in self.panel_set.items():
            panel_args += ["--set", f"{key}={value}"]
        run.start("panel", panel_args, runner.TOOLS, stderr_file="panel.err")
        self.ports = run.ready("panel")
        runner.require_loopback(str(self.ports.get("host", "")), "the mock panel's address")
        shim_port = runner.free_loopback_port()
        cloud_args = [sys.executable, "-B", "-m", "mock_cloud", "--profile", self.cloud_profile, "--bind", HOST,
                      "--tcp-port", "0", "--https-port", "0", "--verdict", str(self.out / "cloud-verdict.jsonl"),
                      "--transcript", str(self.out / "cloud.jsonl"), "--set", f"front_ports={shim_port}",
                      "--capture-zone", str(CAMERA_ZONE), *self.cloud_args]
        run.start("cloud", cloud_args, runner.TOOLS, stderr_file="cloud.err")
        cloud = run.ready("cloud", 30)
        runner.require_loopback(str(cloud.get("host", "")), "the mock cloud's address")
        self.ports.update(tcp_port=cloud["tcp_port"], https_port=cloud["https_port"])
        run.start("shim", [sys.executable, "-B", str(runner.HERE / "tls_shim.py"), "--to-port", str(cloud["https_port"]),
                           "--port", str(shim_port)], runner.HERE, stdin=subprocess.PIPE, stderr_file="shim.log")
        self.ports["shim_port"] = run.ready("shim")["port"]
        subprocess.run([sys.executable, "-B", str(ROOT / "tools" / "first_boot.py"), str(self.out / "prefs" / f"{NODE}.prefs")],
                       check=True, stdout=subprocess.DEVNULL)
        env = {
            "PATH": "/usr/bin:/bin",
            "HOME": str(self.out / "home"),
            "ESPHOME_PREFDIR": str(self.out / "prefs"),
            "DYLD_INSERT_LIBRARIES": str(GUARD),
            "VCORE_PANEL_PORT": str(self.ports["uart_port"]),
            "VCORE_HTTPS_PORT": str(self.ports["shim_port"]),
            "VCORE_CLOUD_PORT": str(self.ports["tcp_port"]),
        }
        run.start("firmware", [str(PROGRAM)], self.out, env=env, stdout_file="firmware.raw")
        deadline = time.monotonic() + 10
        while "loopback_only: loaded" not in self.log():
            if time.monotonic() > deadline or run.procs["firmware"].poll() is not None:
                self.stop()
                raise RuntimeError("the loopback guard did not load: refusing to run the program")
            time.sleep(0.02)

    def wait_api(self, timeout: float = 60.0) -> None:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if self.run is None or self.run.procs["firmware"].poll() is not None:
                raise RuntimeError(f"the program exited, see {self.out / 'firmware.raw'}")
            if port_open(API_PORT):
                return
            time.sleep(0.05)
        raise TimeoutError(f"the API port did not open in {timeout} s")

    def stop(self) -> list[str]:
        """Everything, by pid, through the run's own stop. Returns what had to be killed."""
        if self.run is None:
            return []
        try:
            self.panel_facts = {name: self.control(name) for name in ("state", "violations", "counts", "judge", "dropped")}
            (self.out / "panel-verdict.json").write_text(json.dumps(self.panel_facts, indent=1) + "\n")
        except (OSError, ValueError, KeyError):
            self.panel_facts = {}
        killed = self.run.stop_all()
        left = self.run.left_behind()
        (self.out / "firmware.log").write_text(self.log())
        self.run = None
        deadline = time.monotonic() + 5
        while (port_open(API_PORT) or port_open(CAPTURE_PORT)) and time.monotonic() < deadline:
            time.sleep(0.05)
        assert not left, f"processes were left behind: {left}"
        return killed

    # ------------------------------------------------------------------ the mock panel
    def control(self, command: str) -> dict:
        return runner.control(self.ports["control_port"], command)

    def violations(self) -> dict:
        return self.control("violations")

    def log(self) -> str:
        return runner.firmware_log(self.out)

    def cloud_capture(self) -> None:
        """The mock cloud asks for a capture of the camera zone (its SIGUSR1)."""
        import signal

        assert self.run is not None
        self.run.procs["cloud"].send_signal(signal.SIGUSR1)

    def cloud_summary(self) -> dict:
        verdict = self.out / "cloud-verdict.jsonl"
        if verdict.exists() and verdict.read_text().strip():
            return json.loads(verdict.read_text().strip().splitlines()[-1])
        return {}


__all__ = ["Rig", "API_PORT", "CAPTURE_PORT", "CAPTURE_TOKEN", "CAMERA_ZONE", "FIXTURE_CODES", "HOST", "os"]
