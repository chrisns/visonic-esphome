"""The stock capture package (ha-package/visonic_capture.yaml) against a stand-in endpoint on
127.0.0.1 that can cut a response short or say it is busy, as the firmware's endpoint does
(a pin that runs out cuts the body; a second client gets 503 on the host listener, and the
ESP32 server hands back 503 when its loop thread does not answer in a second). No node runs:
the events the firmware fires are fired on Home Assistant's own bus.

VISONIC_PACKAGE_DIR points the tests at another copy of the package, to show them failing on
an older one.
"""

from __future__ import annotations

import os
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

import pytest
from homeassistant.core import HomeAssistant
from homeassistant.helpers import device_registry as dr, entity_registry as er
from homeassistant.setup import async_setup_component
from homeassistant.util.yaml import parse_yaml
from pytest_homeassistant.common import MockConfigEntry, async_mock_service

import conftest
import rig as camrig
from mock_panel import images

CAPTURE_ID = "5a5a0001"
PICTURE = images.jpeg(6000, 4, 7, 1)
PACKAGE_DIR = Path(os.environ.get("VISONIC_PACKAGE_DIR", str(conftest.ROOT / "ha-package")))


class Endpoint:
    """A capture endpoint that serves one picture with the token, in the way it is told to."""

    def __init__(self, port: int = 0) -> None:
        self.plan: list[str] = []   # per request: ok, cut, busy
        self.requests = 0
        endpoint = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *args) -> None:  # noqa: ANN002
                pass

            def do_GET(self) -> None:  # noqa: N802
                endpoint.requests += 1
                how = endpoint.plan.pop(0) if endpoint.plan else "ok"
                if self.headers.get("X-Capture-Token") != camrig.CAPTURE_TOKEN:
                    self.send_response(401)
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                if how == "busy":
                    self.send_response(503)
                    self.send_header("Retry-After", "1")
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                self.send_response(200)
                self.send_header("Content-Type", "image/jpeg")
                self.send_header("Content-Length", str(len(PICTURE)))
                self.send_header("Connection", "close")
                self.end_headers()
                self.wfile.write(PICTURE if how == "ok" else PICTURE[: len(PICTURE) // 2])
                self.wfile.flush()
                self.close_connection = True

        self.server = ThreadingHTTPServer((camrig.HOST, port), Handler)
        self.port = self.server.server_address[1]
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()

    def stop(self) -> None:
        self.server.shutdown()
        self.server.server_close()


@pytest.fixture
def endpoint():
    e = Endpoint()
    yield e
    e.stop()


def package(media: Path, port: int) -> dict:
    text = (PACKAGE_DIR / "visonic_capture.yaml").read_text()
    for old, new in (
        ("VISONIC_NODE", conftest.NODE),
        ("VISONIC_ADDRESS", "127.0.0.1"),
        ("VISONIC_CAPTURE_PORT", str(port)),
        ("VISONIC_MEDIA", str(media)),
        ("/config/.visonic_capture_token", str(conftest.TOKEN_FILE)),
    ):
        text = text.replace(old, new)
    out = parse_yaml(text)
    for automation in out["automation"]:
        if "cameras" in automation.get("variables", {}):
            automation["variables"]["cameras"] = {4: "testcam"}
    return out


async def fetch_on_event(hass: HomeAssistant, media: Path, port: int) -> None:
    pkg = package(media, port)
    fetch = [a for a in pkg["automation"] if a["id"] == "visonic_capture_fetch"]
    assert await async_setup_component(hass, "shell_command", {"shell_command": pkg["shell_command"]})
    assert await async_setup_component(hass, "automation", {"automation": fetch})
    await hass.async_block_till_done()


async def run_fetch(hass: HomeAssistant, media: Path, endpoint: Endpoint) -> None:
    """One file event, and the fetch automation run to its end."""
    before = endpoint.requests
    hass.bus.async_fire("esphome.visonic_capture_file",
                        {"capture_id": CAPTURE_ID, "zone": "4", "index": "1", "type": "image", "count": "", "size": str(len(PICTURE)),
                         "last": "0", "origin": "panel", "path": f"/capture/{CAPTURE_ID}/1"})  # fmt: skip
    await conftest.wait_for(lambda: endpoint.requests > before, 20, "the fetch")
    # The automation is queued: wait until no run of it is left.
    entity = "automation.visonic_fetch_capture_files"
    await conftest.wait_for(lambda: hass.states.get(entity) is not None and hass.states.get(entity).attributes.get("current", 0) == 0,
                            60, "the fetch automation to finish")  # fmt: skip
    await hass.async_block_till_done()


async def test_a_cut_response_leaves_no_half_picture(hass: HomeAssistant, media: Path, endpoint: Endpoint) -> None:
    await fetch_on_event(hass, media, endpoint.port)
    frame = media / "frames" / f"{CAPTURE_ID}_01.jpg"
    still = media / "stills" / "zone_04.jpg"
    # The pin ran out mid-body: nothing is kept, no still is made from it.
    endpoint.plan = ["cut", "cut", "cut", "cut"]
    await run_fetch(hass, media, endpoint)
    assert not frame.exists(), f"a cut response left {frame.stat().st_size} of {len(PICTURE)} bytes as the picture"
    assert not still.exists()
    assert sorted(p.name for p in (media / "frames").iterdir()) == []
    # A whole fetch, then a repeat that is cut: the whole picture stays.
    endpoint.plan = ["ok"]
    await run_fetch(hass, media, endpoint)
    assert frame.read_bytes() == PICTURE and still.read_bytes() == PICTURE
    endpoint.plan = ["cut", "cut", "cut", "cut"]
    await run_fetch(hass, media, endpoint)
    assert frame.read_bytes() == PICTURE and still.read_bytes() == PICTURE
    assert sorted(p.name for p in (media / "frames").iterdir()) == [frame.name]


async def test_a_busy_endpoint_is_asked_again(hass: HomeAssistant, media: Path, endpoint: Endpoint) -> None:
    await fetch_on_event(hass, media, endpoint.port)
    frame = media / "frames" / f"{CAPTURE_ID}_01.jpg"
    endpoint.plan = ["busy", "ok"]
    await run_fetch(hass, media, endpoint)
    assert frame.exists() and frame.read_bytes() == PICTURE
    assert endpoint.requests == 2


async def test_the_stills_can_be_seeded_for_local_file(hass: HomeAssistant, media: Path) -> None:
    from test_camera_e2e import decodes_as_jpeg

    pkg = package(media, camrig.CAPTURE_PORT)
    assert "visonic_capture_seed" in pkg["shell_command"], "no way to make the still local_file needs before it starts"
    assert await async_setup_component(hass, "shell_command", {"shell_command": pkg["shell_command"]})
    out = await hass.services.async_call("shell_command", "visonic_capture_seed", {"zone": 12}, blocking=True, return_response=True)
    assert out["returncode"] == 0, out
    assert decodes_as_jpeg((media / "stills" / "zone_12.jpg").read_bytes()) == (320, 240)


async def test_the_phone_gets_the_capture_with_its_picture(hass: HomeAssistant, media: Path) -> None:
    entry = MockConfigEntry(domain="esphome", data={})
    entry.add_to_hass(hass)
    device = dr.async_get(hass).async_get_or_create(config_entry_id=entry.entry_id, identifiers={("esphome", "vcore")})
    er.async_get(hass).async_get_or_create("alarm_control_panel", "esphome", "vcore-alarm", device_id=device.id,
                                           suggested_object_id="visonic_alarm")  # fmt: skip
    pkg = package(media, camrig.CAPTURE_PORT)
    clip = [a for a in pkg["automation"] if a["id"] == "visonic_capture_clip"]
    clip[0]["actions"] = [a for a in clip[0]["actions"] if a.get("delay") is None]
    notified = async_mock_service(hass, "notify", "visonic_phone")
    assert await async_setup_component(hass, "persistent_notification", {})
    assert await async_setup_component(hass, "shell_command", {"shell_command": pkg["shell_command"]})
    assert await async_setup_component(hass, "automation", {"automation": clip})
    await hass.async_block_till_done()
    (media / "frames" / f"{CAPTURE_ID}_01.jpg").write_bytes(PICTURE)
    hass.bus.async_fire("esphome.visonic_capture",
                        {"capture_id": CAPTURE_ID, "zone": "4", "origin": "panel", "files": "2", "lost": "0", "reason": "last",
                         "device_id": device.id})  # fmt: skip
    await conftest.wait_for(lambda: len(notified) == 1, 30, "the phone notification")
    note = notified[0].data
    assert note["title"] == "Alarm camera: testcam"
    assert note["message"].startswith("2 files") and "clip ready" in note["message"], note
    assert note["data"] == {"image": "/api/camera_proxy/camera.visonic_testcam", "entity_id": "camera.visonic_testcam"}, note


async def test_a_refused_connection_is_tried_again(hass: HomeAssistant, media: Path) -> None:
    """The endpoint refuses the connection for a moment (its listener's backlog is full, or the
    board is starting it again), then answers: the fetch goes on and the file is kept."""
    import asyncio
    import socket

    with socket.socket() as probe:
        probe.bind((camrig.HOST, 0))
        port = probe.getsockname()[1]
    await fetch_on_event(hass, media, port)
    hass.bus.async_fire("esphome.visonic_capture_file",
                        {"capture_id": CAPTURE_ID, "zone": "4", "index": "1", "type": "image", "count": "", "size": str(len(PICTURE)),
                         "last": "0", "origin": "panel", "path": f"/capture/{CAPTURE_ID}/1"})  # fmt: skip
    await asyncio.sleep(1.5)
    late = Endpoint(port)
    try:
        entity = "automation.visonic_fetch_capture_files"
        await conftest.wait_for(lambda: hass.states.get(entity).attributes.get("current", 0) == 0, 60, "the fetch automation to finish")
        await hass.async_block_till_done()
        frame = media / "frames" / f"{CAPTURE_ID}_01.jpg"
        assert frame.exists() and frame.read_bytes() == PICTURE
    finally:
        late.stop()
