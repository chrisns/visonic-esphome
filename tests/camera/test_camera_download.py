"""A capture that comes while the master's start-up download is under way (camera-e2e.md, open
issue 1). The files must reach Home Assistant whole, and the panel line must keep every rule
(no frame into the master's download session, no login while a capture is on its way)."""

from __future__ import annotations

from pathlib import Path

import pytest
from homeassistant.core import HomeAssistant

import rig as camrig
from conftest import ALARM, FN, adopt, wait_for
from test_camera_e2e import expected_file, listen, no_violations, setup_package, state


@pytest.mark.parametrize("expected_lingering_timers", [True])  # the 04:15 clean-up trigger (P10)
async def test_a_capture_during_the_startup_download_keeps_its_files(hass: HomeAssistant, media: Path) -> None:
    rig = camrig.Rig("download")
    try:
        await hass.async_add_executor_job(rig.start)
        await hass.async_add_executor_job(rig.wait_api, 90)
        await adopt(hass)
        notified = await setup_package(hass, media)
        files = listen(hass, "esphome.visonic_capture_file")
        clips = listen(hass, "visonic_camera_clip")
        await wait_for(lambda: state(hass, f"sensor.{FN}_panel_mode") == "download", 120, "the start-up download")
        assert (await hass.async_add_executor_job(rig.control, f"capture {camrig.CAMERA_ZONE} 3"))["ok"]
        await wait_for(lambda: state(hass, f"sensor.{FN}_panel_mode") == "powerlink", 300, "PowerLink")
        await wait_for(lambda: len(clips) == 1, 200, "the clip event")
        frames = media / "frames"
        capture_id = files[0].data["capture_id"]
        first = (frames / f"{capture_id}_01.jpg").read_bytes()
        assert len(files) == 4, [e.data for e in files]
        for e in files:
            n = int(e.data["index"])
            name = f"{capture_id}_{n:02d}.{'wav' if e.data['type'] == 'audio' else 'jpg'}"
            assert (frames / name).read_bytes() == expected_file(camrig.CAMERA_ZONE, n, e.data["type"], first), name
        assert state(hass, ALARM) == "disarmed"
        await wait_for(lambda: len(notified) == 1, 20, "the phone notification")
        await hass.async_add_executor_job(no_violations, rig)
    finally:
        await hass.async_add_executor_job(rig.stop)
