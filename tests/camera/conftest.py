"""Fixtures of the camera end-to-end test: Home Assistant 2026.11.0 from the 6b virtualenv
adopts the camera host program (the real core against the mock panel and the mock cloud),
over 127.0.0.1 only. The shims and the adoption are the 6b contract's own (tests/ha6b).
"""

from __future__ import annotations

import importlib.util
import shutil
import sys
from pathlib import Path

import pytest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(ROOT / "tests" / "ha6b"))

import ha_shims  # noqa: E402

ha_shims.install()  # before Home Assistant imports its esphome integration

_spec = importlib.util.spec_from_file_location("ha6b_conftest", ROOT / "tests" / "ha6b" / "conftest.py")
ha6b = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(ha6b)
wait_for = ha6b.wait_for

import rig as camrig  # noqa: E402

NODE = "vcore_camera_host"  # actions are esphome.<node>_<name>
FN = "vcore_camera"        # entity ids start with the friendly name
ALARM = f"alarm_control_panel.{FN}_alarm"
MEDIA = camrig.BUILD / "media"
TOKEN_FILE = camrig.BUILD / "capture_token"


@pytest.fixture(autouse=True)
def _loopback_sockets():
    """Sockets on, but only towards 127.0.0.1."""
    import pytest_socket

    pytest_socket.enable_socket()
    pytest_socket.socket_allow_hosts(["127.0.0.1"])


@pytest.fixture
def media() -> Path:
    shutil.rmtree(MEDIA, ignore_errors=True)
    for sub in ("frames", "stills", "clips"):
        (MEDIA / sub).mkdir(parents=True, exist_ok=True)
    TOKEN_FILE.write_text(f"X-Capture-Token: {camrig.CAPTURE_TOKEN}\n")
    TOKEN_FILE.chmod(0o600)
    return MEDIA


async def adopt(hass):
    return await ha6b.adopt(hass, port=camrig.API_PORT, title="Vcore camera")


def package_text(media: Path, token_file: Path = TOKEN_FILE, port: int = camrig.CAPTURE_PORT) -> str:
    """ha-package/visonic_capture.yaml with its placeholders filled in for this rig."""
    text = (ROOT / "ha-package" / "visonic_capture.yaml").read_text()
    for old, new in (
        ("VISONIC_NODE", NODE),
        ("VISONIC_ADDRESS", "127.0.0.1"),
        ("VISONIC_CAPTURE_PORT", str(port)),
        ("VISONIC_MEDIA", str(media)),
        ("/config/.visonic_capture_token", str(token_file)),
        ("binary_sensor.visonic_", f"binary_sensor.{FN}_"),
        ("sensor.visonic_", f"sensor.{FN}_"),
        ("alarm_control_panel.visonic_alarm", ALARM),
    ):
        text = text.replace(old, new)
    return text
