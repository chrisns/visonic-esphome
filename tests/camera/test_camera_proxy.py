"""Home Assistant serves the capture through its own HTTP API (round 2, camera2).

The mock panel's PIR camera streams a capture into the host firmware; the stock package
(ha-package/visonic_capture.yaml) fetches it and the stock local_file camera shows the zone's
still. Then Home Assistant's own camera_proxy view, the URL the phone notification carries,
is fetched over HTTP with a real access token: the answer is a JPEG that decodes and is the
capture's last picture byte for byte, not the seeded placeholder. 127.0.0.1 only.
"""

from __future__ import annotations

from pathlib import Path

import pytest
from homeassistant.core import HomeAssistant

import rig as camrig
from conftest import wait_for
from test_camera_e2e import (STILL_CAMERA, decodes_as_jpeg, expected_file, listen, no_violations, setup_package,
                             setup_still_camera, start)


@pytest.fixture
def socket_enabled() -> None:
    """hass_client asks for pytest-socket's fixture, a plugin run.sh does not load. Sockets are
    already on, towards 127.0.0.1 only (conftest._loopback_sockets)."""
    return None


@pytest.mark.parametrize("expected_lingering_timers", [True])  # the 04:15 clean-up trigger (P10)
async def test_home_assistant_serves_the_capture_on_camera_proxy(hass: HomeAssistant, media: Path, hass_client, disable_http_server) -> None:
    rig = camrig.Rig("proxy")
    try:
        # Home Assistant's real HTTP API, before anything registers views on it. Its own server
        # never binds (disable_http_server): the test client serves the same app on 127.0.0.1
        # only. The 6b adoption puts a stand-in on hass.http for the esphome integration's
        # static paths; the real one is put back after it.
        from homeassistant.setup import async_setup_component

        assert await async_setup_component(hass, "http", {"http": {"server_host": "127.0.0.1"}})
        real_http = hass.http
        await start(hass, rig)
        hass.http = real_http
        notified = await setup_package(hass, media)
        await setup_still_camera(hass, media)
        client = await hass_client()
        url = f"/api/camera_proxy/{STILL_CAMERA}"

        # Before the capture: the proxy serves the seeded still (320x240), so a decodable JPEG
        # alone proves nothing. The capture's pictures are 16x8.
        before = await client.get(url)
        assert before.status == 200, before.status
        assert decodes_as_jpeg(await before.read()) == (320, 240)
        # Without a token Home Assistant refuses: the proxy is behind its own auth.
        assert (await client.get(url, headers={"Authorization": "Bearer wrong"})).status == 401

        files = listen(hass, "esphome.visonic_capture_file")
        clips = listen(hass, "visonic_camera_clip")
        assert (await hass.async_add_executor_job(rig.control, f"capture {camrig.CAMERA_ZONE} 3"))["ok"]
        await wait_for(lambda: len(clips) == 1, 150, "the clip event")
        # P7: the notification fires, and its picture is the camera_proxy URL of the still.
        await wait_for(lambda: len(notified) == 1, 20, "the phone notification")
        note = notified[0].data
        assert note["data"]["image"] == url, note
        assert note["data"]["entity_id"] == STILL_CAMERA, note

        capture_id = files[0].data["capture_id"]
        first = (media / "frames" / f"{capture_id}_01.jpg").read_bytes()
        last_picture = expected_file(camrig.CAMERA_ZONE, 3, "image", first)
        # The URL the phone is given, fetched as the companion app does: Home Assistant's own
        # HTTP API with an access token.
        resp = await client.get(note["data"]["image"])
        assert resp.status == 200, resp.status
        assert resp.headers["Content-Type"].startswith("image/jpeg"), resp.headers["Content-Type"]
        body = await resp.read()
        assert decodes_as_jpeg(body) == (16, 8)
        assert body == last_picture, "camera_proxy does not serve the capture's last picture"
        await hass.async_add_executor_job(no_violations, rig)
    finally:
        await hass.async_add_executor_job(rig.stop)

