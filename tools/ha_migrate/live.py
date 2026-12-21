#!/usr/bin/env python3
"""Move the old Visonic integration's entity ids to the ESPHome firmware's entities, live.

Run it once the firmware is adopted by Home Assistant and the old integration is no longer
the one in use. It talks to Home Assistant over its websocket API (the entity registry,
dashboards) and its REST API (states, the automation and script editors). For every zone
entity that has a successor of the same domain (and the alarm panel), it does:

    1. the old entity X is renamed X_old         (frees the id; its history stays with it)
    2. the firmware's entity takes the id X     (automations, scripts and dashboards that
                                                 name X now see the firmware, unedited)

Then it rewrites integration_entities('visonic') in UI automations, UI scripts and storage
dashboards to device_entities('<the ESPHome alarm device>'), because after the swap the
integration's entities are the parked *_old ones.

DRY RUN BY DEFAULT. Without --apply it reads and prints the plan, and sends no update.
With --apply it needs --journal FILE (a new file): each step is written there as soon as it is
done, so a stop half way can still be undone. --rollback FILE undoes a journal, last step
first (again a dry run unless --apply). Every action is printed.

    live.py --url URL --token-file F [--refs FILE] [--config DIR]
    live.py --url URL --token-file F --apply --journal FILE [--armed-ok]
    live.py --url URL --token-file F --rollback FILE [--apply]

--refs reads `count entity_id` lines (the ids your config uses) and prints the fate of each.
--config reads a copy of the config folder (never written) for the YAML the API cannot edit:
packages that use integration_entities('visonic'), names of the ids the swap moves, and the
old camera package, superseded by ha-package/visonic_capture.yaml.

Exit status: 0 done (or nothing to do), 1 a refusal or a failed step, 2 usage.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from hass_ws import Hass, HassError, read_token  # noqa: E402

PARK = "_old"
ZONE_UID = re.compile(r"^visonic_z(\d{2})_(.+)$")
C1 = re.compile(r"integration_entities\(\s*(['\"])visonic\1\s*\)")
SUPERSEDED = "packages/visonic_alarm_video_notify.yaml"

# Old zone suffix -> (domain, the firmware's entity name) for a swap, or the text of what
# replaces it. the migration map 4.1.
ZONE_SWAP = {
    "status": ("binary_sensor", "Zone {nn}"),
    "contact": ("binary_sensor", "Zone {nn}"),
    "battery": ("binary_sensor", "Zone {nn} battery low"),
    "problem": ("binary_sensor", "Zone {nn} trouble"),
    "trigger": ("event", "Zone {nn} trigger"),
}
ZONE_NONE = {
    "tamper": "none: the build has no tamper entities (zones.entities). A tamper still shows in "
              "Last event and in the panel event",
    "select": "switch.{fn}_zone_{nn}_bypass by hand (domain change, on = bypassed; rule E7)",
    "sensor_image": "camera.{fn}_<camera name>, the local_file camera of ha-package/visonic_capture.yaml "
                    "(domain change; rule E5)",
    "request_image": "action esphome.<node>_request_capture zone: {z} frames: 1 (rule E6)",
    "missing": "none",
    "inactive": "none",
    "oneway": "none",
}
# Panel-level entities. None of these is swapped: each replacement id is already named by the
# HA package (ha-package/) or by dashboards made for the firmware, so it must keep its id.
PANEL = {
    "visonic_alarm_main_panel": ("swap", "alarm_control_panel", "Alarm"),
    "visonic_alarm_image_download_active": ("text", "binary_sensor.{fn}_capture_active, by the scanner's "
                                            "YAML rewrite (rule E4); not swapped, the capture package uses that id"),
    "visonic_alarm_problem": ("text", "binary_sensor.{fn}_panel_trouble (rename references by hand)"),
    "visonic_alarm_connection": ("text", "binary_sensor.{fn}_panel_link (rename references by hand)"),
    "visonic_alarm_cloud_uplink_connected": ("text", "binary_sensor.{fn}_cloud_link (rename references by hand)"),
    "visonic_alarm_cloud_uplink_state": ("text", "sensor.{fn}_cloud_state (other words: check the values tested)"),
    "visonic_alarm_panel_activity": ("text", "the bus event esphome.{fn}_panel_event (rule PA)"),
}
# Panel settings the firmware also offers. Not swapped: they are rarely referenced, and
# the option words may differ. Point a reference at the firmware's entity by hand.
for _uid, _new in (("kp_beeps_volume", "select.{fn}_keypad_beeps_volume"), ("chime_volume", "select.{fn}_chime_volume"),
                   ("exit_entry_beeps_volume", "select.{fn}_exit_entry_beeps_volume"),
                   ("confirm_beeps_volume", "select.{fn}_confirmation_beeps_volume"),
                   ("trouble_beeps_volume", "select.{fn}_trouble_beeps_volume"),
                   ("voice_volume", "select.{fn}_voice_volume"), ("voice_prompts", "switch.{fn}_voice_prompts"),
                   ("squawk", "switch.{fn}_squawk")):
    PANEL[f"visonic_alarm_cfg_{_uid}"] = ("text", _new + " (by hand; check the option words)")
DEVICE_UID = re.compile(r"^visonic_(?:s|kp|kf|du)\d{2}_(.+)$")


def log(line: str) -> None:
    print(line, flush=True)


# ------------------------------------------------------------------ reading Home Assistant

def registry(hass: Hass) -> list[dict]:
    entries = hass.ws({"type": "config/entity_registry/list"})
    # The list leaves out device_class (the user's own, such as door): fetch it for the zones.
    for e in entries:
        if e.get("platform") == "visonic" and ZONE_UID.match(e.get("unique_id") or ""):
            try:
                got = hass.ws({"type": "config/entity_registry/get", "entity_id": e["entity_id"]})
            except HassError:
                continue  # an HA without the command: the class is not carried
            if isinstance(got, dict) and got.get("device_class"):
                e["device_class"] = got["device_class"]
    return entries


def by_reg_id(entries: list[dict]) -> dict[str, dict]:
    return {e["id"]: e for e in entries}


def alarm_device(entries: list[dict], mac: str | None) -> tuple[str, str]:
    """(device id, unique id prefix) of the firmware's alarm node."""
    found = [e for e in entries if e.get("platform") == "esphome" and e["entity_id"].startswith("alarm_control_panel.")
             and e.get("unique_id", "").endswith("/alarm_control_panel/Alarm")
             and (mac is None or e["unique_id"].upper().startswith(mac.upper() + "/"))]
    if len(found) != 1:
        raise SystemExit(f"migrate: found {len(found)} ESPHome alarm panels; give --mac")
    uid = found[0]["unique_id"]
    return found[0].get("device_id") or "", uid[: -len("alarm_control_panel/Alarm")]


def plan(entries: list[dict], devices: list[dict], states: set[str], fn: str, mac: str | None) -> dict:
    device_id, prefix = alarm_device(entries, mac)
    # ESPHome's unique_id is MAC/<device id>/<domain>/<name>: 0 for the main device, a hash for
    # a sub-device (zones: sub_devices). Match on MAC, domain and name, whatever the device.
    mac_part = prefix.rsplit("/", 2)[0] + "/"
    new_by_uid = {}
    for e in entries:
        uid = e.get("unique_id", "")
        if e.get("platform") == "esphome" and uid.startswith(mac_part):
            rest = uid[len(mac_part):].split("/", 1)
            if len(rest) == 2:
                new_by_uid[prefix + rest[1]] = e
    device_area = {d["id"]: d.get("area_id") for d in devices}
    registered = {e["entity_id"] for e in entries}
    taken = registered | states
    swaps, other, problems = [], [], []
    for old in sorted((e for e in entries if e.get("platform") == "visonic"), key=lambda e: e["entity_id"]):
        uid = old.get("unique_id") or ""
        domain = old["entity_id"].split(".")[0]
        want = None
        match = ZONE_UID.match(uid)
        if match:
            nn, suffix = match.group(1), match.group(2)
            if suffix in ZONE_SWAP and ZONE_SWAP[suffix][0] == domain:
                want = ZONE_SWAP[suffix][0], ZONE_SWAP[suffix][1].format(nn=nn)
            else:
                text = ZONE_NONE.get(suffix, "none (a zone setting of the integration)" if suffix.startswith("cfg_")
                                     else "none")
                other.append({"old": old["entity_id"], "unique_id": uid, "fate": text.format(fn=fn, nn=nn, z=int(nn))})
                continue
        elif uid in PANEL:
            kind, *rest = PANEL[uid]
            if kind == "swap":
                want = rest[0], rest[1]
            else:
                other.append({"old": old["entity_id"], "unique_id": uid, "fate": rest[0].format(fn=fn)})
                continue
        else:
            device = DEVICE_UID.match(uid)
            if "_cfg_" in uid:
                text = "none (a panel or device setting of the integration)"
            elif device and device.group(1) == "battery":
                text = "none: the firmware has no battery entity for sirens, keypads, fobs or pendants"
            else:
                text = "none"
            other.append({"old": old["entity_id"], "unique_id": uid, "fate": text})
            continue
        new = new_by_uid.get(f"{prefix}{want[0]}/{want[1]}")
        if new is None:
            other.append({"old": old["entity_id"], "unique_id": uid,
                          "fate": f"none: the firmware has no '{want[1]}' {want[0]}"})
            continue
        x = old["entity_id"]
        if x.endswith(PARK) and new["entity_id"] == x[: -len(PARK)]:
            swaps.append({"status": "done", "target": new["entity_id"], "parked": x, "old_reg_id": old["id"],
                          "new_reg_id": new["id"], "new_default": None, "unique_id": uid})
            continue
        if new["entity_id"] == x:
            problems.append(f"{x}: the old and the new entity both claim it")
            continue
        # Registry only: a state with no entry can sit at X (the removal task, a restored state),
        # and must not make a half swap look like a fresh one (that would park X_old at X_old_old).
        half = x.endswith(PARK) and x[: -len(PARK)] not in registered
        if half:
            x = x[: -len(PARK)]  # a run stopped between the two renames: only the second is left
        area = old.get("area_id") or device_area.get(old.get("device_id") or "")
        # The old registry name is not carried: on the alarm device it would read "Visonic Battery".
        carry = {"area_id": area, "labels": sorted(old.get("labels") or []), "icon": old.get("icon"),
                 "device_class": old.get("device_class")}  # the user's own class (door, garage_door)
        carry = {k: v for k, v in carry.items() if v not in (None, []) and v != new.get(k)}
        restore = {k: (sorted(new.get(k) or []) if k == "labels" else new.get(k)) for k in carry}
        row = {"status": "todo", "target": x, "parked": x + PARK, "old_reg_id": old["id"], "new_reg_id": new["id"],
               "new_default": new["entity_id"], "unique_id": uid, "carry": carry, "restore": restore, "half": half}
        if x + PARK in taken and not half:
            problems.append(f"{x}: {x + PARK} is taken")
        if x.endswith(PARK):
            problems.append(f"{x}: would be parked at {x + PARK}; finish or undo the earlier run by hand")
        swaps.append(row)
    return {"device_id": device_id, "prefix": prefix, "swaps": swaps, "other": other, "problems": problems}


def rewrite(value, device_id: str):
    """(the value with C1 replaced in every string, how many)."""
    if isinstance(value, str):
        new, n = C1.subn(lambda m: f"device_entities({m.group(1)}{device_id}{m.group(1)})", value)
        return new, n
    if isinstance(value, list):
        out, total = [], 0
        for item in value:
            new, n = rewrite(item, device_id)
            out.append(new)
            total += n
        return out, total
    if isinstance(value, dict):
        out, total = {}, 0
        for key, item in value.items():
            new, n = rewrite(item, device_id)
            out[key] = new
            total += n
        return out, total
    return value, 0


def template_targets(hass: Hass, device_id: str, seen: list[dict]) -> list[dict]:
    """Every UI automation, UI script and storage dashboard with C1 in it: kind, key, before, after.
    Every dashboard read goes into `seen` as well."""
    out = []
    status, states = hass.rest("GET", "/api/states")
    if status != 200:
        raise SystemExit(f"migrate: GET /api/states gave {status}")
    for state in sorted(states, key=lambda s: s["entity_id"]):
        domain, object_id = state["entity_id"].split(".", 1)
        if domain == "automation":
            key = (state.get("attributes") or {}).get("id")
            if not key:
                continue
            path = f"/api/config/automation/config/{key}"
        elif domain == "script":
            key, path = object_id, f"/api/config/script/config/{object_id}"
        else:
            continue
        code, config = hass.rest("GET", path)
        if code != 200 or not isinstance(config, dict):
            continue  # not in automations.yaml or scripts.yaml: YAML only, see --config
        after, n = rewrite(config, device_id)
        if n:
            out.append({"kind": domain, "key": key, "path": path, "count": n, "before": config, "after": after})
    dashboards = [None] + [d.get("url_path") for d in hass.ws({"type": "lovelace/dashboards/list"})
                           if d.get("mode", "storage") == "storage"]
    for url_path in dashboards:
        try:
            config = hass.ws({"type": "lovelace/config", "url_path": url_path})
        except HassError:
            continue  # the default dashboard is auto-generated, or a YAML one
        after, n = rewrite(config, device_id)
        seen.append({"kind": "dashboard", "key": url_path, "config": config})
        if n:
            out.append({"kind": "dashboard", "key": url_path, "count": n, "before": config, "after": after})
    return out


def scan_config(config: Path, swaps: list[dict], device_id: str) -> list[str]:
    """Findings in a read-only copy of the config folder."""
    lines = []
    if (config / SUPERSEDED).is_file():
        lines.append(f"SUPERSEDED  {SUPERSEDED}: replaced by ha-package/visonic_capture.yaml. Remove it when the "
                     "capture package goes in; its integration_entities, image.* and visonic.alarm_sensor_image "
                     "uses die with the integration")
    moved = {s["new_default"]: s["target"] for s in swaps if s["status"] == "todo"}
    pattern = re.compile("|".join(re.escape(k) + r"(?![a-z0-9_])" for k in moved)) if moved else None
    for path in sorted(config.rglob("*.y*ml")):
        rel = path.relative_to(config)
        if any(p.startswith(".") for p in rel.parts) or rel.name == "secrets.yaml" or path.is_symlink():
            continue
        if rel.parts and rel.parts[0] in ("custom_components", "deps", "backups"):
            continue
        try:
            text = path.read_text(encoding="utf-8")
        except (OSError, UnicodeDecodeError):
            continue
        for number, line in enumerate(text.splitlines(), 1):
            if C1.search(line) and str(rel) in ("automations.yaml", "scripts.yaml"):
                lines.append(f"EDITOR  {rel}:{number}  integration_entities('visonic'): the editor API rewrites it "
                             "if a 'template' line above names its automation or script; if none does, by hand")
            elif C1.search(line):
                lines.append(f"MANUAL  {rel}:{number}  integration_entities('visonic') -> "
                             f"device_entities('{device_id}') (YAML outside the editors: by hand)")
            if pattern:
                for m in pattern.finditer(line):
                    lines.append(f"MOVED  {rel}:{number}  {m.group(0)} -> {moved[m.group(0)]} (the swap gives "
                                 "the firmware's entity the old id)")
    return lines


# ------------------------------------------------------------------ the journal

class Journal:
    def __init__(self, path: Path, meta: dict):
        self.path = path
        self.data = {"schema": 1, "kind": "visonic_ha_swap_journal", **meta, "steps": []}
        self.save()

    def add(self, step: dict) -> None:
        self.data["steps"].append(step)
        self.save()

    def save(self) -> None:
        tmp = self.path.with_name(self.path.name + ".tmp")
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(self.data, f, indent=1)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, self.path)


def rename_command(entity_id: str, new_entity_id: str, fields: dict | None = None) -> dict:
    command = {"type": "config/entity_registry/update", "entity_id": entity_id, "new_entity_id": new_entity_id}
    command.update(fields or {})
    return command


def send_rename(hass: Hass, command: dict, retries: int) -> None:
    """One registry update. An id just freed can stay taken for a moment: Home Assistant removes
    the renamed entity's state in a task. So "already registered" is retried, a second apart."""
    for attempt in range(retries + 1):
        try:
            hass.ws(command)
            return
        except HassError as err:
            if "already registered" not in err.message or attempt == retries:
                raise
            time.sleep(1.0)


def digest(value) -> str:
    """A hash of a config, so that the journal holds no copy of it."""
    return hashlib.sha256(json.dumps(value, sort_keys=True, separators=(",", ":")).encode()).hexdigest()[:16]


def unrewrite(value, device_id: str):
    """C1 backwards: device_entities('<the alarm device>') -> integration_entities('visonic')."""
    back = re.compile(r"device_entities\(\s*(['\"])" + re.escape(device_id) + r"\1\s*\)")
    if isinstance(value, str):
        return back.sub(lambda m: f"integration_entities({m.group(1)}visonic{m.group(1)})", value)
    if isinstance(value, list):
        return [unrewrite(v, device_id) for v in value]
    if isinstance(value, dict):
        return {k: unrewrite(v, device_id) for k, v in value.items()}
    return value


def describe(command: dict) -> str:
    extra = {k: v for k, v in command.items() if k not in ("type", "entity_id", "new_entity_id")}
    return f"{command['entity_id']} -> {command['new_entity_id']}" + (f" {json.dumps(extra, sort_keys=True)}" if extra else "")


# ------------------------------------------------------------------ the three modes

def print_plan(result: dict, refs: list[str]) -> None:
    todo = [s for s in result["swaps"] if s["status"] == "todo"]
    done = [s for s in result["swaps"] if s["status"] == "done"]
    for s in done:
        log(f"done      {s['target']} is already the firmware's entity (old one at {s['parked']})")
    for s in todo:
        log((f"finish    {s['target']} is parked at {s['parked']} already; then " if s["half"] else
             f"swap      {s['target']} -> {s['parked']}; then ") + f"{s['new_default']} -> {s['target']}"
            + (f" carry {json.dumps(s['carry'], sort_keys=True)}" if s["carry"] else ""))
    if refs:
        swap_of = {s["target"]: s for s in result["swaps"]}
        swap_of.update({s["parked"]: s for s in done})
        other_of = {o["old"]: o for o in result["other"]}
        for ref in refs:
            if ref in swap_of:
                s = swap_of[ref]
                log(f"ref       {ref}: kept; becomes the firmware's {s['new_default'] or s['target']}"
                    + (" (done)" if s["status"] == "done" else ""))
            elif ref in other_of:
                log(f"ref       {ref}: no swap; {other_of[ref]['fate']}")
            else:
                log(f"ref       {ref}: not an entity of the old integration")
    for problem in result["problems"]:
        log(f"PROBLEM   {problem}")
    log(f"plan: {len(todo)} swap(s) to do, {len(done)} done, {len(result['other'])} old entities with no swap, "
        f"{len(result['problems'])} problem(s)")


def preflight(hass: Hass, armed_ok: bool) -> list[str]:
    refusals = []
    try:
        entries = hass.ws({"type": "config_entries/get", "domain": "visonic"})
    except HassError as err:
        entries = []
        refusals.append(f"cannot read the Visonic config entries: {err}")
    for entry in entries or []:
        if entry.get("disabled_by") is None:
            refusals.append(f"the Visonic config entry {entry.get('entry_id')} is enabled: two masters. Disable it first")
    return refusals + not_disarmed(hass, armed_ok)


ARMED = ("armed_home", "armed_away", "armed_night", "armed_vacation", "armed_custom_bypass", "arming", "pending",
         "triggered")


def not_disarmed(hass: Hass, armed_ok: bool, rollback: bool = False) -> list[str]:
    """The apply wants a disarmed alarm. The rollback refuses only a known armed state: in
    rollback level 2 it runs after the bridge flash, when the firmware's panel is unavailable."""
    status, alarm = hass.rest("GET", "/api/states/alarm_control_panel.visonic_alarm")
    value = (alarm or {}).get("state") if status == 200 else None
    if (value in ARMED if rollback else value != "disarmed") and not armed_ok:
        return [f"alarm_control_panel.visonic_alarm is {value!r}, not disarmed: zone automations may fire "
                "while ids move. Disarm, or give --armed-ok"]
    return []


def gather(hass: Hass, opts) -> tuple[dict, list[dict]]:
    entries = registry(hass)
    devices = hass.ws({"type": "config/device_registry/list"})
    status, states = hass.rest("GET", "/api/states")
    names = {s["entity_id"] for s in states} if status == 200 else set()
    result = plan(entries, devices, names, opts.fn, opts.mac)
    seen: list[dict] = []
    templates = template_targets(hass, result["device_id"], seen)
    result["stale"] = stale_names(hass, result["swaps"], seen)
    return result, templates


def related_automations(hass: Hass, swaps: list[dict]) -> tuple[list[str], list[str]]:
    """The automations that are on and name an id the swap moves (search/related finds YAML ones too).

    A rename removes a state and adds one with no old state. A state trigger with no from:
    fires on that, and so does not_from: [unknown, unavailable]: an open door would fire its
    "opened" automation, and every event entity its trigger. So these are off while ids move."""
    names: set[str] = set()
    errors: list[str] = []
    for s in swaps:
        if s["status"] != "todo":
            continue
        try:
            found = hass.ws({"type": "search/related", "item_type": "entity", "item_id": s["target"]})
        except HassError as err:
            # Not found means not paused: an --apply on that would rename under live automations.
            errors.append(f"cannot find the automations to pause for {s['target']}: {err}")
            continue
        names.update((found or {}).get("automation") or [])
    status, states = hass.rest("GET", "/api/states")
    if status != 200:
        errors.append(f"cannot find the automations to pause: GET /api/states gave {status}")
    on = {st["entity_id"] for st in states if st.get("state") == "on"} if status == 200 else set()
    return sorted(n for n in names if n in on), errors


def stale_names(hass: Hass, swaps: list[dict], templates_seen: list[dict]) -> list[str]:
    """Warnings: config written against a firmware id that the swap moves away (since the cutover)."""
    lines = []
    for s in swaps:
        if s["status"] != "todo":
            continue
        try:
            found = hass.ws({"type": "search/related", "item_type": "entity", "item_id": s["new_default"]})
        except HassError:
            found = {}
        for kind in ("automation", "script"):
            for name in (found or {}).get(kind) or []:
                lines.append(f"WARN      {name} names {s['new_default']}, which becomes {s['target']}: "
                             "point it at the new id, or it goes dead")
        pattern = re.compile(re.escape(s["new_default"]) + r"(?![a-z0-9_])")
        for seen in templates_seen:
            if seen["kind"] == "dashboard" and pattern.search(json.dumps(seen["config"])):
                lines.append(f"WARN      dashboard {seen['key']} names {s['new_default']}, which becomes "
                             f"{s['target']}: edit it by hand")
    return lines


def automations(hass: Hass, service: str, names: list[str]) -> bool:
    if not names:
        return True
    log(f"{service:9} {', '.join(names)}")
    code, _ = hass.rest("POST", f"/api/services/automation/{service}", {"entity_id": names})
    if code != 200:
        log(f"FAILED    automation.{service}: HTTP {code}")
    return code == 200


def forward(hass: Hass, opts) -> int:
    result, templates = gather(hass, opts)
    refs = [line.split()[-1] for line in Path(opts.refs).read_text().splitlines() if line.strip()] if opts.refs else []
    log("DRY RUN: nothing is sent" if not opts.apply else "APPLY: changing Home Assistant")
    print_plan(result, refs)
    for t in templates:
        log(f"template  {t['kind']} {t['key']}: {t['count']} x integration_entities('visonic') -> "
            f"device_entities('{result['device_id']}')")
    log(f"NOTE      {SUPERSEDED} is superseded by ha-package/visonic_capture.yaml: remove it when that goes in"
        + ("" if opts.config else " (give --config to check for it)"))
    if opts.config:
        for line in scan_config(Path(opts.config), result["swaps"], result["device_id"]):
            log(line)
    for line in result["stale"]:
        log(line)
    paused, pause_errors = related_automations(hass, result["swaps"])
    for name in paused:
        log(f"pause     {name}: names an id the swap moves; off while ids move, then on again")
    for error in pause_errors:
        log(f"PROBLEM   {error}")
    if not opts.apply:
        log("dry run: give --apply --journal FILE to do it")
        return 1 if result["problems"] or pause_errors else 0
    refusals = preflight(hass, opts.armed_ok) + result["problems"] + pause_errors
    for refusal in refusals:
        log(f"REFUSED   {refusal}")
    if refusals:
        return 1
    journal = Journal(Path(opts.journal), {"url": hass.base, "device_id": result["device_id"]})
    journal.add({"op": "pause", "entities": paused})
    if not automations(hass, "turn_off", paused):
        automations(hass, "turn_on", paused)
        journal.add({"op": "resume", "entities": paused})
        return 1
    try:
        code = apply_steps(hass, opts, result, templates, journal)
    finally:
        if paused:
            time.sleep(opts.settle)  # the renamed entities' new states land after the rename returns
        resumed = automations(hass, "turn_on", paused)
        journal.add({"op": "resume", "entities": paused if resumed else []})
    log(f"applied: {len(journal.data['steps'])} step(s), journal {opts.journal}" if code == 0 else
        f"stopped: undo with --rollback {opts.journal} --apply")
    return code if resumed else 1


def apply_steps(hass: Hass, opts, result: dict, templates: list[dict], journal: Journal) -> int:
    current = by_reg_id(registry(hass))
    for s in [s for s in result["swaps"] if s["status"] == "todo"]:
        old, new = current.get(s["old_reg_id"]), current.get(s["new_reg_id"])
        if not old or not new or old["entity_id"] != (s["parked"] if s["half"] else s["target"]) \
                or new["entity_id"] != s["new_default"]:
            log(f"FAILED    {s['target']}: the registry changed since the plan; stopped. Undo with --rollback {opts.journal}")
            return 1
        steps = [] if s["half"] else [(s["old_reg_id"], rename_command(s["target"], s["parked"]), None)]
        steps.append((s["new_reg_id"], rename_command(s["new_default"], s["target"], s["carry"]), s["restore"]))
        for reg_id, command, restore in steps:
            log(f"rename    {describe(command)}")
            # Journalled before it is sent: a reply lost after Home Assistant did it is still undone.
            # The rollback finds each entity by its registry id, so one that never moved is skipped.
            journal.add({"op": "rename", "reg_id": reg_id, "from": command["entity_id"],
                         "to": command["new_entity_id"], "restore": restore or {}})
            try:
                send_rename(hass, command, opts.retries)
            except (HassError, OSError, ConnectionError) as err:
                log(f"FAILED    {describe(command)}: {err}. Stopped. Undo with --rollback {opts.journal}")
                return 1
    for t in templates:
        log(f"write     {t['kind']} {t['key']}")
        journal.add({"op": t["kind"], "key": t["key"], "path": t.get("path"), "count": t["count"],
                     "before": digest(t["before"]), "after": digest(t["after"])})
        if t["kind"] == "dashboard":
            try:
                hass.ws({"type": "lovelace/config/save", "url_path": t["key"], "config": t["after"]})
            except HassError as err:
                log(f"FAILED    dashboard {t['key']}: {err}. Stopped. Undo with --rollback {opts.journal}")
                return 1
        else:
            code, _ = hass.rest("POST", t["path"], t["after"])
            if code != 200:
                log(f"FAILED    {t['kind']} {t['key']}: HTTP {code}. Stopped. Undo with --rollback {opts.journal}")
                return 1
    return 0


def reverse(hass: Hass, opts) -> int:
    data = json.loads(Path(opts.rollback).read_text())
    if data.get("kind") != "visonic_ha_swap_journal":
        raise SystemExit("migrate: not a swap journal")
    log("DRY RUN (rollback): nothing is sent" if not opts.apply else "APPLY (rollback): changing Home Assistant")
    listed = next((s["entities"] for s in data["steps"] if s["op"] == "pause"), [])
    status, states = hass.rest("GET", "/api/states")
    on = {st["entity_id"] for st in states if st.get("state") == "on"} if status == 200 else set()
    paused = [n for n in listed if n in on]
    stranded: list[str] = []
    if not any(s["op"] == "resume" for s in data["steps"]):
        # The apply stopped between pause and resume (killed): they are off because of it.
        stranded = [n for n in listed if n not in on]
        for name in stranded:
            log(f"resume    {name}: left off by an apply that never finished")
        paused = sorted(set(paused) | set(stranded))
    for name in paused:
        log(f"pause     {name}: off while ids move back, then on again")
    if opts.apply:
        refusals = not_disarmed(hass, opts.armed_ok, rollback=True)
        for refusal in refusals:
            log(f"REFUSED   {refusal}")
        if refusals:
            # No id moves, so the ones a killed apply left off can go back on now (they were on before it).
            if stranded:
                automations(hass, "turn_on", stranded)
            return 1
    if opts.apply and not automations(hass, "turn_off", paused):
        return 1
    try:
        bad = undo_steps(hass, opts, data)
    finally:
        if opts.apply:
            if paused:
                time.sleep(opts.settle)
            if not automations(hass, "turn_on", paused):
                bad = 1
    log(f"rollback: {'done' if opts.apply else 'dry run'}, {bad} step(s) left")
    return 1 if bad else 0


def undo_steps(hass: Hass, opts, data: dict) -> int:
    bad = 0
    for step in reversed(data["steps"]):
        if step["op"] in ("pause", "resume"):
            continue
        if step["op"] == "rename":
            entry = by_reg_id(registry(hass)).get(step["reg_id"])
            now = entry["entity_id"] if entry else None
            if now == step["from"]:
                log(f"skip      {step['from']}: already back")
                continue
            if now != step["to"]:
                log(f"LEFT      {step['to']}: the entity is now {now!r}; not touched")
                bad += 1
                continue
            command = rename_command(step["to"], step["from"], step.get("restore"))
            log(f"rename    {describe(command)}")
            if opts.apply:
                try:
                    send_rename(hass, command, opts.retries)
                except HassError as err:
                    log(f"FAILED    {describe(command)}: {err}")
                    bad += 1
        else:
            if step["op"] == "dashboard":
                try:
                    now = hass.ws({"type": "lovelace/config", "url_path": step["key"]})
                except HassError:
                    now = None
            else:
                _, now = hass.rest("GET", step["path"])
            if now is not None and digest(now) == step["before"]:
                log(f"skip      {step['op']} {step['key']}: already back")
                continue
            before = unrewrite(now, data["device_id"]) if now is not None else None
            if now is None or digest(now) != step["after"] or digest(before) != step["before"]:
                log(f"LEFT      {step['op']} {step['key']}: changed since the apply; put it back by hand")
                bad += 1
                continue
            log(f"write     {step['op']} {step['key']} (as before the apply)")
            if opts.apply:
                if step["op"] == "dashboard":
                    hass.ws({"type": "lovelace/config/save", "url_path": step["key"], "config": before})
                else:
                    code, _ = hass.rest("POST", step["path"], before)
                    if code != 200:
                        log(f"FAILED    {step['op']} {step['key']}: HTTP {code}")
                        bad += 1
    return bad


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--url", required=True, help="Home Assistant's base URL. No default, on purpose")
    parser.add_argument("--token-file", required=True, help="a file holding a long-lived access token")
    parser.add_argument("--fn", default="visonic", help="the slug of the node's friendly name")
    parser.add_argument("--mac", help="the board's MAC, if more than one ESPHome alarm panel exists")
    parser.add_argument("--refs", help="a file of 'count entity_id' lines: print the fate of each")
    parser.add_argument("--config", help="a read-only copy of the config folder, for the YAML the API cannot edit")
    parser.add_argument("--apply", action="store_true", help="change Home Assistant (default: dry run)")
    parser.add_argument("--journal", help="with --apply: a new file that records each step, for --rollback")
    parser.add_argument("--armed-ok", action="store_true", help="allow --apply while the alarm is not disarmed")
    parser.add_argument("--settle", type=float, default=5.0,
                        help="seconds to wait after the last rename before automations go back on")
    parser.add_argument("--retries", type=int, default=5, help=argparse.SUPPRESS)
    parser.add_argument("--rollback", help="undo the steps of this journal, last first")
    opts = parser.parse_args(argv)
    if opts.apply and not opts.rollback:
        if not opts.journal:
            parser.error("--apply needs --journal FILE")
        if Path(opts.journal).exists():
            parser.error(f"{opts.journal} exists: give a new name")
    if opts.rollback and opts.journal:
        parser.error("--rollback reads its journal; --journal is for --apply")
    hass = Hass(opts.url, read_token(opts.token_file))
    try:
        return reverse(hass, opts) if opts.rollback else forward(hass, opts)
    finally:
        hass.close()


if __name__ == "__main__":
    sys.exit(main())
