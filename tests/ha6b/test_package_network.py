"""ha-package/visonic_network.yaml in Home Assistant itself: one push when broadband or LTE
has been down for its time, one when it is back, none for a blip or a restart."""

from __future__ import annotations

from datetime import timedelta
import os
from pathlib import Path

from freezegun import freeze_time
from homeassistant.core import HomeAssistant, ServiceCall
from homeassistant.setup import async_setup_component
from homeassistant.util import dt as dt_util
from homeassistant.util.yaml import parse_yaml
from pytest_homeassistant.common import async_fire_time_changed

ROOT = Path(__file__).resolve().parents[2]
PACKAGE = Path(os.environ.get("VISONIC_PACKAGE_DIR", str(ROOT / "ha-package"))) / "visonic_network.yaml"
PING1, PING2 = "binary_sensor.1_1_1_1", "binary_sensor.8_8_8_8"
LTE = "binary_sensor.lte_modem_lte_connected"


async def test_one_push_down_and_one_back(hass: HomeAssistant) -> None:
    with freeze_time(dt_util.utcnow()) as frozen:
        await _story(hass, frozen)


async def _story(hass: HomeAssistant, freezer) -> None:
    sent: list[str] = []

    async def push(call: ServiceCall) -> None:
        sent.append(call.data["message"])

    async def later(seconds: int) -> None:
        freezer.tick(timedelta(seconds=seconds))
        async_fire_time_changed(hass, dt_util.utcnow())
        await hass.async_block_till_done()

    hass.services.async_register("notify", "visonic_phone", push)
    config = parse_yaml(PACKAGE.read_text())
    for domain in ("input_boolean", "input_datetime", "template", "automation"):
        assert await async_setup_component(hass, domain, {domain: config[domain]}), domain
    await hass.async_block_till_done()
    assert hass.states.get("binary_sensor.broadband").state == "unavailable"  # no ping result yet

    for entity in (PING1, PING2, LTE):
        hass.states.async_set(entity, "on")
    await later(70)
    assert hass.states.get("binary_sensor.broadband").state == "on"
    assert sent == []  # up from the start: nothing to report

    hass.states.async_set(PING1, "off")  # one host down is not an outage
    await later(200)
    assert sent == []
    hass.states.async_set(PING2, "off")
    await later(60)
    hass.states.async_set(PING2, "on")  # a blip
    await later(200)
    assert sent == []

    hass.states.async_set(PING2, "off")
    await later(130)
    assert len(sent) == 1 and "reporting over LTE" in sent[0], sent
    await later(600)
    assert len(sent) == 1
    hass.states.async_set(PING1, "on")
    await later(70)
    assert len(sent) == 2 and sent[1].startswith("Broadband is back. It was lost at "), sent
    lost = hass.states.get("input_datetime.visonic_broadband_lost").state
    assert lost[11:16] in sent[1]

    hass.states.async_set(LTE, "unavailable")  # the board restarts: another alert's business
    await later(1000)
    hass.states.async_set(LTE, "off")
    await later(600)
    assert len(sent) == 2
    await later(400)
    assert len(sent) == 3 and "LTE backup has been down" in sent[2], sent
    hass.states.async_set(LTE, "on")
    await later(70)
    assert len(sent) == 4 and sent[3] == "The alarm's LTE backup is back.", sent

    hass.states.async_set(LTE, "off")
    for entity in (PING1, PING2):
        hass.states.async_set(entity, "off")
    await later(130)
    assert len(sent) == 5 and "LTE is down too" in sent[4], sent

    # Leave no timer running.
    for entity in (PING1, PING2, LTE):
        hass.states.async_set(entity, "on")
    await later(70)
