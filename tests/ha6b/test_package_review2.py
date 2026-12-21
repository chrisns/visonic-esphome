"""fixh: the stock package against Home Assistant's own triggers and templates (config-ha
review F2 and the clip item of F10). No node is needed: the states and events the firmware
would cause are set on Home Assistant's own bus, as it sees them after a restart of the node.

F2: `Store reset`, `Restart needed` and the `interrupted` mark of `Last command` are decided
at boot and reach Home Assistant straight from `unavailable`. Their alerts must fire then.
F10: the clip automation must not hand ffmpeg a zone that is not a plain number, nor act on
an event from another node.
"""

from __future__ import annotations

import os
from pathlib import Path

from homeassistant.core import Event, HomeAssistant
from homeassistant.helpers import device_registry as dr, entity_registry as er
from homeassistant.setup import async_setup_component
from homeassistant.util.yaml import parse_yaml
from pytest_homeassistant.common import MockConfigEntry

ROOT = Path(__file__).resolve().parents[2]
# The package folder can be pointed elsewhere, to show these tests failing on an older copy.
PACKAGE = Path(os.environ.get("VISONIC_PACKAGE_DIR", str(ROOT / "ha-package")))


def _automations(name: str) -> list[dict]:
    return parse_yaml((PACKAGE / name).read_text())["automation"]


def _alerting(automation: dict) -> dict:
    """The automation with its phone notification replaced by an event the test can count."""
    out = dict(automation)
    out["actions"] = [{"event": "fixh_alert", "event_data": {"id": automation["id"]}}]
    return out


async def test_boot_only_alerts_fire_after_a_restart(hass: HomeAssistant) -> None:
    alerts = [_alerting(a) for a in _automations("visonic_alerts.yaml")
              if a["id"] in ("visonic_alert_store", "visonic_alert_interrupted")]  # fmt: skip
    assert len(alerts) == 2
    fired: list[Event] = []
    hass.bus.async_listen("fixh_alert", fired.append)
    hass.states.async_set("sensor.visonic_last_command", "ha_action:enrol_start:ok")
    hass.states.async_set("binary_sensor.visonic_store_reset", "off")
    hass.states.async_set("binary_sensor.visonic_restart_needed", "off")
    assert await async_setup_component(hass, "automation", {"automation": alerts})
    await hass.async_block_till_done()

    # The node restarts: Home Assistant marks its entities unavailable, then the first
    # states of the new boot arrive.
    for entity in ("sensor.visonic_last_command", "binary_sensor.visonic_store_reset",
                   "binary_sensor.visonic_restart_needed"):  # fmt: skip
        hass.states.async_set(entity, "unavailable")
    await hass.async_block_till_done()
    hass.states.async_set("sensor.visonic_last_command", "ha_action:enrol_start:interrupted")
    hass.states.async_set("binary_sensor.visonic_store_reset", "on")
    await hass.async_block_till_done()
    ids = sorted(e.data["id"] for e in fired)
    assert ids == ["visonic_alert_interrupted", "visonic_alert_store"], ids

    # Restart needed raised while running (an enrol went in) alerts too; an ordinary command does not.
    fired.clear()
    hass.states.async_set("binary_sensor.visonic_restart_needed", "on")
    hass.states.async_set("sensor.visonic_last_command", "ha_entity:arm_away:ok")
    await hass.async_block_till_done()
    assert [e.data["id"] for e in fired] == ["visonic_alert_store"]


async def test_an_unconfirmed_enrol_alerts(hass: HomeAssistant) -> None:
    alerts = [_alerting(a) for a in _automations("visonic_alerts.yaml") if a["id"] == "visonic_alert_unconfirmed_change"]
    assert len(alerts) == 1
    fired: list[Event] = []
    hass.bus.async_listen("fixh_alert", fired.append)
    assert await async_setup_component(hass, "automation", {"automation": alerts})
    await hass.async_block_till_done()
    for op, error in (("enrol", "verify_failed"), ("remove", "timeout"), ("enrol", "busy"), ("set_setting", "verify_failed")):
        hass.bus.async_fire("esphome.visonic_job_done", {"job_id": "7", "op": op, "result": "error", "error": error})
    await hass.async_block_till_done()
    assert len(fired) == 2


async def test_the_clip_takes_only_a_numbered_zone_from_the_alarm_node(hass: HomeAssistant) -> None:
    entry = MockConfigEntry(domain="esphome", data={})
    entry.add_to_hass(hass)
    device = dr.async_get(hass).async_get_or_create(config_entry_id=entry.entry_id, identifiers={("esphome", "vcore")})
    other = dr.async_get(hass).async_get_or_create(config_entry_id=entry.entry_id, identifiers={("esphome", "other")})
    er.async_get(hass).async_get_or_create("alarm_control_panel", "esphome", "vcore-alarm", device_id=device.id,
                                           suggested_object_id="visonic_alarm")  # fmt: skip
    clip = next(a for a in _automations("visonic_capture.yaml") if a["id"] == "visonic_capture_clip")
    checked = dict(clip)
    checked["actions"] = [{"event": "fixh_clip", "event_data": {"camera": "{{ 'zone_' ~ trigger.event.data.zone }}"}}]
    built: list[Event] = []
    hass.bus.async_listen("fixh_clip", built.append)
    assert await async_setup_component(hass, "automation", {"automation": [checked]})
    await hass.async_block_till_done()

    def capture(zone, device_id: str) -> None:
        hass.bus.async_fire("esphome.visonic_capture",
                            {"capture_id": "5a000001", "zone": zone, "files": "3", "lost": "0", "device_id": device_id})  # fmt: skip

    # The review's payload: ffmpeg would have written over configuration.yaml.
    capture("1.mp4 -y -f mp4 /config/configuration.yaml -f mp4 /tmp/x", device.id)
    capture("4 ", device.id)
    capture("04", device.id)
    capture("0", device.id)
    capture("65", device.id)
    capture("4", other.id)  # another node may fire esphome.* events too
    await hass.async_block_till_done()
    assert built == []
    capture("4", device.id)
    capture(12, device.id)
    await hass.async_block_till_done()
    assert sorted(e.data["camera"] for e in built) == ["zone_12", "zone_4"]
