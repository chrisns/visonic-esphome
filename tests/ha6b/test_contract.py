"""Phase 6b: a real Home Assistant adopts the host program, and the surface is what
docs/design/ha-surface.md says it is.

The host program runs the fake panel model (components/visonic/vh_fake_panel.*): zones 1 and
2 magnets, 4 a motion detector, 5 shock with contact, the rest of the 8 slots empty. Test
actions (`test_*`) drive it. By design the
standard arm and disarm services stay, and two calls are dropped by ESPHome's base class
without a word: an arm while the alarm is not disarmed, and a disarm while it is unknown.
The tests below measure both and show that nothing else is dropped.
"""

from __future__ import annotations

import asyncio
import json
import urllib.request

import pytest
from homeassistant.core import Event, HomeAssistant
from homeassistant.exceptions import HomeAssistantError
from homeassistant.helpers import entity_registry as er

import node as hostnode
from conftest import adopt, wait_for

FN = "vcore_ha"
NODE = "vcore_ha_host"
ALARM = f"alarm_control_panel.{FN}_alarm"

# The manifest: name as compiled -> (domain, device class, entity category). ha-surface.md
# sections 2, 2.3 and 3, for this build (8 slots, every zone entity, bypass, config on,
# cloud off, the panel event entity) and these zones.
PANEL = {
    "Alarm": ("alarm_control_panel", None, None),
    "Panel state": ("sensor", None, None),
    "Ready": ("binary_sensor", None, None),
    "Alarm type": ("sensor", None, None),
    "Last event": ("sensor", None, None),
    "Alarm cause": ("sensor", None, None),
    "Alarm source": ("sensor", None, None),
    "Alarm zone": ("sensor", None, None),
    "Panel link": ("binary_sensor", "connectivity", "diagnostic"),
    "Panel mode": ("sensor", None, "diagnostic"),
    "Limited mode reason": ("sensor", None, "diagnostic"),
    "Code mismatch": ("binary_sensor", "problem", "diagnostic"),
    "Panel trouble": ("binary_sensor", "problem", "diagnostic"),
    "Last command": ("sensor", None, "diagnostic"),
    "Store reset": ("binary_sensor", "problem", "diagnostic"),
    "Restart needed": ("binary_sensor", None, "diagnostic"),
    "Safe to update": ("binary_sensor", None, "diagnostic"),
    "Capture active": ("binary_sensor", None, None),
    "Captures queued": ("sensor", None, None),
    "Capture zone": ("sensor", None, None),
    "Last capture": ("sensor", None, "diagnostic"),
    "Refresh panel config": ("button", None, "config"),
    "Keypad beeps volume": ("select", None, "config"),
    "Chime volume": ("select", None, "config"),
    "Exit⁄entry beeps volume": ("select", None, "config"),
    "Confirmation beeps volume": ("select", None, "config"),
    "Trouble beeps volume": ("select", None, "config"),
    "Voice volume": ("select", None, "config"),
    "Voice prompts": ("switch", None, "config"),
    "Squawk": ("switch", None, "config"),
    "Panel event": ("event", None, None),
}


def zone_entities(slot: int, shape: str) -> dict:
    p = f"Zone {slot:02d}"
    out = {
        f"{p} bypass": ("switch", None, "config"),
        f"{p} battery low": ("binary_sensor", "battery", "diagnostic"),
        f"{p} trouble": ("binary_sensor", "problem", "diagnostic"),
        f"{p} tamper": ("binary_sensor", "tamper", "diagnostic"),
    }
    if shape in ("contact", "contact_trigger"):
        out[p] = ("binary_sensor", "window", None)
    if shape in ("trigger", "contact_trigger"):
        out[f"{p} trigger"] = ("event", None, None)
    return out


EXPECTED = dict(PANEL)
for _slot, _shape in ((1, "contact"), (2, "contact"), (4, "trigger"), (5, "contact_trigger")):
    EXPECTED.update(zone_entities(_slot, _shape))


def manifest(hass: HomeAssistant, entry_id: str) -> dict:
    reg = er.async_get(hass)
    out = {}
    for e in er.async_entries_for_config_entry(reg, entry_id):
        out[e.original_name] = (e.domain, e.original_device_class, e.entity_category.value if e.entity_category else None)
        assert e.has_entity_name
        # Names are identity: the unique id ends with the type and the name as compiled.
        assert e.unique_id.endswith(f"/{e.original_name}"), e.unique_id
    return out


async def call(hass: HomeAssistant, action: str, data: dict | None = None, response: bool = False):
    return await hass.services.async_call(
        "esphome", f"{NODE}_{action}", data or {}, blocking=True, return_response=response
    )


def listen(hass: HomeAssistant, name: str) -> list[Event]:
    seen: list[Event] = []
    hass.bus.async_listen(name, seen.append)
    return seen


def state(hass: HomeAssistant, entity_id: str) -> str | None:
    st = hass.states.get(entity_id)
    return st.state if st else None


async def test_adoption_manifest_boot_and_unknown(hass: HomeAssistant, node) -> None:
    # A blank store: the hold ends when the zone list has been read, the store is written.
    opened_after = node.start()
    addresses = node.listening()
    assert any(a.endswith(f":{hostnode.API_PORT}") for a in addresses), addresses
    entry = await adopt(hass)
    assert opened_after >= 0.25, "the API opened before the fake panel's first answer: no boot hold"
    # The hub's own loop ran while the hold waited: the master can read the panel then.
    import re

    passes = re.search(r"boot hold ended: zone_list, after (\d+) hub loop passes", node.log())
    assert passes and int(passes.group(1)) > 0, "the hub did not loop during the boot hold"

    got = manifest(hass, entry.entry_id)
    assert got == EXPECTED, {"missing": sorted(set(EXPECTED) - set(got)), "extra": sorted(set(got) - set(EXPECTED)),
                             "different": sorted(k for k in got if k in EXPECTED and got[k] != EXPECTED[k])}

    # Boot state: the real one, never the base class's default before it.
    await wait_for(lambda: state(hass, ALARM) == "disarmed", 5, "alarm disarmed")
    assert state(hass, f"sensor.{FN}_panel_state") == "disarmed"
    assert state(hass, f"binary_sensor.{FN}_panel_link") == "on"
    assert state(hass, f"binary_sensor.{FN}_store_reset") == "on"  # this boot read a blank store
    assert state(hass, f"binary_sensor.{FN}_code_mismatch") == "off"
    assert state(hass, f"sensor.{FN}_limited_mode_reason") == "none"
    # Safe to update comes on only after 30 s of disarmed and idle without a break (it flapped
    # live on the cloud's sessions), so a fresh boot reads off first, then on.
    safe = f"binary_sensor.{FN}_safe_to_update"
    assert state(hass, safe) == "off"
    await wait_for(lambda: state(hass, safe) == "on", 60, "safe_to_update on after 30 s steady")
    attrs = hass.states.get(ALARM).attributes
    assert attrs["supported_features"] == 3  # arm home, arm away; no trigger (allow_siren off)
    assert attrs.get("code_format") is None and attrs.get("code_arm_required") is False

    # The node goes away: every entity reads unavailable, never off.
    node.stop()
    await wait_for(lambda: state(hass, ALARM) == "unavailable", 30, "alarm unavailable")
    assert state(hass, f"binary_sensor.{FN}_panel_link") == "unavailable"

    # Next boot: the store holds the zone table, and the panel stays silent. The hold ends
    # at boot.hold (5 s) and the alarm reads `unknown` (the value 100), the link off.
    opened_after = node.start(env={"VCORE_FAKE_START": "silent"})
    assert 4.5 <= opened_after <= 12, opened_after
    await wait_for(lambda: entry.runtime_data.available, 30, "reconnect")
    await wait_for(lambda: state(hass, ALARM) == "unknown", 10, "alarm unknown")
    assert state(hass, f"binary_sensor.{FN}_panel_link") == "off"
    assert state(hass, f"binary_sensor.{FN}_store_reset") == "off"
    assert state(hass, f"sensor.{FN}_panel_state") == "unknown"
    assert state(hass, f"binary_sensor.{FN}_zone_01") == "unknown"

    # Under B: a disarm through the entity while it reads unknown is dropped by the base
    # class. Nothing reaches the firmware: `Last command` does not change.
    before = state(hass, f"sensor.{FN}_last_command")
    await hass.services.async_call("alarm_control_panel", "alarm_disarm", {"entity_id": ALARM}, blocking=True)
    await asyncio.sleep(1.0)
    assert state(hass, f"sensor.{FN}_last_command") == before
    # The action is not dropped: it answers, here with `not_ready` (the line is down).
    with pytest.raises(HomeAssistantError, match="not_ready"):
        await call(hass, "disarm")
    await wait_for(lambda: state(hass, f"sensor.{FN}_last_command") == "ha_action:disarm:not_ready", 3, "last command")


async def test_commands_under_b_actions_and_events(hass: HomeAssistant, node) -> None:
    node.start()
    entry = await adopt(hass)
    await wait_for(lambda: state(hass, ALARM) == "disarmed", 5, "disarmed")
    failed = listen(hass, "esphome.visonic_command_failed")
    triggers = listen(hass, "esphome.visonic_zone_trigger")
    panel_events = listen(hass, "esphome.visonic_panel_event")
    alarm_events = listen(hass, "esphome.visonic_alarm_event")

    # Standard services, no code: arm away, then disarm.
    await hass.services.async_call("alarm_control_panel", "alarm_arm_away", {"entity_id": ALARM}, blocking=True)
    await wait_for(lambda: state(hass, ALARM) == "arming", 3, "arming")
    assert state(hass, f"sensor.{FN}_panel_state") == "arming_away"
    await wait_for(lambda: state(hass, ALARM) == "armed_away", 5, "armed_away")
    # A code sent with the call is ignored (G-H04): the disarm still goes, with the build's code.
    await hass.services.async_call(
        "alarm_control_panel", "alarm_disarm", {"entity_id": ALARM, "code": "9999"}, blocking=True
    )
    await wait_for(lambda: state(hass, ALARM) == "disarmed", 3, "disarmed")
    await wait_for(lambda: state(hass, f"sensor.{FN}_last_command") == "ha_entity:disarm:ok", 3, "last command ok")
    # The pushes' events (ha-surface.md 8.8) through the real native API: every field, in
    # order, as text; who is Home Assistant's entity for all three.
    await wait_for(lambda: len(alarm_events) >= 3, 3, "three alarm events")
    told = [(e.data["type"], e.data["from"], e.data["mode"], e.data["who"], e.data["name"]) for e in alarm_events]
    assert told == [("exit_delay", "disarmed", "away", "ha", "ha_entity"),
                    ("armed", "arming_away", "away", "ha", "ha_entity"),
                    ("disarmed", "armed_away", "", "ha", "ha_entity")], told  # fmt: skip
    assert [k for k in alarm_events[0].data if k != "device_id"] == ["type", "state", "from", "mode", "seconds", "zone", "name", "who",
                                               "cause", "cause_code", "alarm_type", "reason", "time"]  # fmt: skip
    assert state(hass, f"sensor.{FN}_alarm_cause") in ("unknown", "")

    # Under B: home while armed away through the entity is dropped, silently.
    await hass.services.async_call("alarm_control_panel", "alarm_arm_away", {"entity_id": ALARM}, blocking=True)
    await wait_for(lambda: state(hass, ALARM) == "armed_away", 5, "armed_away again")
    before = state(hass, f"sensor.{FN}_last_command")
    await hass.services.async_call("alarm_control_panel", "alarm_arm_home", {"entity_id": ALARM}, blocking=True)
    await asyncio.sleep(1.0)
    assert state(hass, ALARM) == "armed_away"
    assert state(hass, f"sensor.{FN}_last_command") == before
    # The action changes the mode, and answers.
    await call(hass, "arm", {"mode": "home"})
    await wait_for(lambda: state(hass, ALARM) == "armed_home", 5, "armed_home via the action")
    await call(hass, "disarm")
    await wait_for(lambda: state(hass, ALARM) == "disarmed", 3, "disarmed via the action")

    # Gates: the siren is off in this build.
    with pytest.raises(HomeAssistantError, match="gate_off"):
        await call(hass, "panel_command", {"command": "trigger"})
    await wait_for(lambda: len(failed) >= 1, 3, "command_failed")
    assert failed[-1].data["origin"] == "ha_action" and failed[-1].data["reason"] == "gate_off"
    with pytest.raises(HomeAssistantError, match="invalid"):
        await call(hass, "arm", {"mode": "night"})

    # Bypass through the switch, then the panel reports it.
    await hass.services.async_call("switch", "turn_on", {"entity_id": f"switch.{FN}_zone_02_bypass"}, blocking=True)
    await wait_for(lambda: state(hass, f"switch.{FN}_zone_02_bypass") == "on", 3, "bypass on")

    # Data actions.
    status = await call(hass, "status", response=True)
    assert status["panel_state"] == "disarmed" and status["gates"]["allow_siren"] is False
    # haent: the panel trouble names its kind and bits; the cloud verdict (this node has no cloud).
    assert status["trouble"] == {"known": True, "kind": "none", "sources": "none"}
    assert status["cloud"] == {"link": False, "state": "off"}
    assert state(hass, f"binary_sensor.{FN}_panel_trouble") == "off"
    page = await call(hass, "zone_info", {"first": 1}, response=True)
    assert [z["zone"] for z in page["zones"] if z["enrolled"]] == [1, 2, 4, 5] and page["next"] == -1
    settings = await call(hass, "get_settings", {"kind": "panel", "number": 0, "cursor": 0, "detail": 0}, response=True)
    assert len(settings["settings"]) > 10 and settings["next"] > 0
    assert len(json.dumps(settings, separators=(",", ":"), ensure_ascii=False).encode()) < 4096
    with pytest.raises(HomeAssistantError, match="unknown_job"):
        await call(hass, "job_status", {"job_id": 7}, response=True)
    job = await call(hass, "refresh_start", {"scope": "entities"}, response=True)
    assert job["state"] in ("queued", "running")
    done = await call(hass, "job_status", {"job_id": job["job_id"]}, response=True)
    await wait_for(lambda: state(hass, f"select.{FN}_keypad_beeps_volume") not in (None, "unknown"), 5, "config select")
    assert done["job_id"] == job["job_id"]
    value = await call(hass, "get_setting", {"key": "EE_SQUAWK_OPTION"}, response=True)
    assert value["state"] == "done" and value["result"]["key"] == "EE_SQUAWK_OPTION"

    # Events.
    await call(hass, "test_trigger", {"zone": 4})
    await wait_for(lambda: len(triggers) == 1, 3, "zone trigger event")
    assert triggers[0].data["zone"] == "4" and triggers[0].data["kind"] == "motion"
    await wait_for(lambda: state(hass, f"event.{FN}_zone_04_trigger") not in (None, "unknown"), 3, "event entity")
    await call(hass, "test_event", {"event_code": 85, "name_code": 97})
    await wait_for(lambda: len(panel_events) == 1, 4, "panel event")
    assert panel_events[0].data["event"] == "Disarmed" and panel_events[0].data["name"] == "User 01"
    await wait_for(lambda: state(hass, f"sensor.{FN}_last_event") == "User 01: Disarmed", 3, "last event")
    assert panel_events[0].data["category"] == "disarm" and panel_events[0].data["restore"] == "0"
    # The trouble pushes key on these two fields (ha-package/visonic_notify.yaml).
    await call(hass, "test_event", {"event_code": 43, "name_code": 0})
    await wait_for(lambda: len(panel_events) == 2, 4, "AC Fail")
    assert (panel_events[1].data["event"], panel_events[1].data["category"], panel_events[1].data["restore"]) == (
        "AC Fail", "power", "0")
    await call(hass, "test_event", {"event_code": 44, "name_code": 0})
    await wait_for(lambda: len(panel_events) == 3, 4, "AC Restore")
    assert (panel_events[2].data["category"], panel_events[2].data["restore"]) == ("power", "1")

    # The link drops at run time: the alarm reads unknown, a zone reads unknown.
    await call(hass, "test_panel", {"state": "link_down"})
    await wait_for(lambda: state(hass, ALARM) == "unknown", 3, "unknown at run time")
    await wait_for(lambda: state(hass, f"binary_sensor.{FN}_zone_01") == "unknown", 3, "zone unknown")
    # Nothing the program handed out holds a code of the build (G-N14).
    for st in hass.states.async_all():
        if st.entity_id.startswith(("sensor.", "binary_sensor.", "alarm_control_panel.")) and FN in st.entity_id:
            for code in hostnode.FIXTURE_CODES:
                assert code not in str(st.state) and code not in json.dumps(dict(st.attributes), default=str)
    assert entry is not None


async def test_capture_fetch_with_the_token(hass: HomeAssistant, node) -> None:
    node.start()
    await adopt(hass)
    await wait_for(lambda: state(hass, ALARM) == "disarmed", 5, "disarmed")
    files = listen(hass, "esphome.visonic_capture_file")
    ends = listen(hass, "esphome.visonic_capture")
    answer = await call(hass, "request_capture", {"zone": 4, "frames": 2}, response=True)
    assert answer == {"result": "sent", "queued": 0}
    await wait_for(lambda: len(files) >= 1, 5, "first capture file")
    first = files[0].data
    assert first["index"] == "1" and first["count"] == "" and first["origin"] == "ha" and "token" not in json.dumps(first)
    url = f"http://127.0.0.1:{hostnode.CAPTURE_PORT}{first['path']}"

    def fetch(token: str | None) -> tuple[int, bytes]:
        req = urllib.request.Request(url)
        if token is not None:
            req.add_header("X-Capture-Token", token)
        try:
            with urllib.request.build_opener(urllib.request.ProxyHandler({})).open(req, timeout=5) as r:
                return r.status, r.read()
        except urllib.error.HTTPError as err:
            return err.code, b""

    status, body = await hass.async_add_executor_job(fetch, hostnode.CAPTURE_TOKEN)
    assert status == 200 and body[:2] == b"\xff\xd8" and len(body) == int(first["size"])
    assert (await hass.async_add_executor_job(fetch, None))[0] == 401
    assert (await hass.async_add_executor_job(fetch, "dummy-capture-token-wrong-wrong-wr"))[0] == 401
    index = await call(hass, "capture_index", response=True)
    assert index["captures"][0]["capture_id"] == first["capture_id"]
    await wait_for(lambda: len(ends) == 1, 5, "capture end")
    assert ends[0].data["files"] == "2" and ends[0].data["reason"] == "last"
    await wait_for(lambda: (state(hass, f"sensor.{FN}_last_capture") or "").endswith(",4,2,last"), 3, "last capture")


async def test_package_fetches_with_the_token_kept_out_of_traces(hass: HomeAssistant, node) -> None:
    """The stock package (ha-package/visonic_capture.yaml): its fetch automation (P4) and
    its curl shell command (P3) bring the files of a capture to disk, and the token is in no
    event, no automation trace and no state: only in its file."""
    from homeassistant.const import MATCH_ALL
    from homeassistant.setup import async_setup_component
    from homeassistant.util.yaml import parse_yaml

    media = hostnode.BUILD / "run" / "media"
    token_file = hostnode.BUILD / "run" / "capture_token"
    import shutil

    shutil.rmtree(media, ignore_errors=True)
    for sub in ("frames", "stills", "clips"):
        (media / sub).mkdir(parents=True, exist_ok=True)
    token_file.write_text(f"X-Capture-Token: {hostnode.CAPTURE_TOKEN}\n")
    token_file.chmod(0o600)
    text = (hostnode.ROOT / "ha-package" / "visonic_capture.yaml").read_text()
    for old, new in (
        ("VISONIC_NODE", NODE),
        ("VISONIC_ADDRESS", "127.0.0.1"),
        ("VISONIC_CAPTURE_PORT", str(hostnode.CAPTURE_PORT)),
        ("VISONIC_MEDIA", str(media)),
        ("/config/.visonic_capture_token", str(token_file)),
        ("binary_sensor.visonic_", f"binary_sensor.{FN}_"),
        ("sensor.visonic_", f"sensor.{FN}_"),
        ("alarm_control_panel.visonic_alarm", ALARM),
    ):
        text = text.replace(old, new)
    package = parse_yaml(text)
    fetch_only = [a for a in package["automation"] if a["id"] in ("visonic_capture_fetch", "visonic_capture_poll")]
    fetch_only[0]["variables"] = {"cameras": {4: "testcam"}}
    assert [a["id"] for a in fetch_only] == ["visonic_capture_fetch", "visonic_capture_poll"]

    seen: list[Event] = []
    hass.bus.async_listen(MATCH_ALL, seen.append)
    node.start()
    await adopt(hass)
    await wait_for(lambda: state(hass, ALARM) == "disarmed", 5, "disarmed")
    assert await async_setup_component(hass, "trace", {})
    assert await async_setup_component(hass, "shell_command", {"shell_command": package["shell_command"]})
    assert await async_setup_component(hass, "automation", {"automation": fetch_only})
    await hass.async_block_till_done()

    await call(hass, "request_capture", {"zone": 4, "frames": 2})
    await wait_for(lambda: len(list((media / "frames").glob("*.jpg"))) == 2, 10, "two fetched frames")
    await wait_for(lambda: (media / "stills" / "zone_04.jpg").exists(), 5, "the zone's still")
    for frame in (media / "frames").glob("*.jpg"):
        assert frame.read_bytes()[:2] == b"\xff\xd8"
    # P6: the clip command over the fetched frames (ffmpeg of this machine).
    capture_id = sorted((media / "frames").glob("*.jpg"))[0].name.split("_")[0]
    clip = await hass.services.async_call(
        "shell_command", "visonic_capture_clip",
        {"capture_id": capture_id, "rate": 1, "camera": "testcam", "stamp": "20261218_120000"},
        blocking=True, return_response=True,
    )  # fmt: skip
    assert clip["returncode"] == 0, clip
    assert (media / "clips" / "testcam_20261218_120000.mp4").stat().st_size > 0
    # P10: the clean-up command runs through a shell and must parse there.
    tidy = await hass.services.async_call("shell_command", "visonic_capture_cleanup", {}, blocking=True,
                                          return_response=True)  # fmt: skip
    assert tidy["returncode"] == 0, tidy
    await hass.async_block_till_done()

    from homeassistant.components.trace.const import DATA_TRACE

    traces = json.dumps({k: [t.as_extended_dict() for t in v.all_traces()] for k, v in hass.data[DATA_TRACE].items()},
                        default=str)  # fmt: skip
    assert "visonic_capture_fetch" in traces and "shell_command" in traces
    assert hostnode.CAPTURE_TOKEN not in traces
    assert hostnode.CAPTURE_TOKEN not in json.dumps([e.as_dict() for e in seen], default=str)
    for st in hass.states.async_all():
        assert hostnode.CAPTURE_TOKEN not in str(st.state) + json.dumps(dict(st.attributes), default=str)
