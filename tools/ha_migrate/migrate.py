#!/usr/bin/env python3
"""Migrate from the davesmeghead "visonic" Home Assistant integration to this firmware's
entities (the migration map section 4).

It reads an export of Home Assistant's entity registry (and, if given, the device
registry), maps every entity of the Visonic integration to its successor in the firmware's
surface by the zone number in the old unique id, and writes three files:

    plan.json       every old entity: its successor, whether the id is kept, and what is
                    carried over (name, area, labels, Assist exposure, device class, icon,
                    disabled and hidden flags). Plus the losses.
    step_b.json     the second step of the two-step rename, as Home Assistant websocket
                    commands (config/entity_registry/update): the firmware's new entity
                    takes the old entity id and the old settings. Run after step A (the
                    Visonic integration removed), never before: the migration map 4.2.
    reverse.json    the same commands backwards: every renamed entity goes back to its
                    default id, which frees the old ids for a rollback to the bridge.

THE DRY RUN NEVER TOUCHES HOME ASSISTANT. It reads files and writes into --out. It prints
counts only: no entity id, no name and no area, because the exports are private.

    migrate.py dry-run --registry ents.json [--devices devs.json] --mac AA:BB:.. --fn visonic --out DIR

The live swap against a running Home Assistant (dry run unless --apply; --rollback undoes):

    migrate.py live --url URL --token-file F [--refs FILE] [--config DIR] [--apply --journal FILE]
    migrate.py live --url URL --token-file F --rollback FILE [--apply]

See live.py for the order of the swap and how to roll it back.
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from collections import Counter
from pathlib import Path

ZONE_UID = re.compile(r"^visonic_z(\d{2})_(.+)$")

# Old zone suffix -> (new name pattern, new domain, how the id fares). the migration map 4.1.
# "kept": the new entity takes the old id. "domain": the domain changes, so the id cannot be
# kept. "none": no successor.
ZONE_MAP = {
    "status": ("Zone {nn}", "binary_sensor", "kept"),
    "contact": ("Zone {nn}", "binary_sensor", "kept"),
    "battery": ("Zone {nn} battery low", "binary_sensor", "kept"),
    "problem": ("Zone {nn} trouble", "binary_sensor", "kept"),
    "tamper": ("Zone {nn} tamper", "binary_sensor", "kept_if_built"),
    "missing": (None, None, "none"),
    "inactive": (None, None, "none"),
    "oneway": (None, None, "none"),
    "select": ("Zone {nn} bypass", "switch", "domain"),
    "sensor_image": (None, None, "none"),
    "request_image": (None, None, "none"),
    # Since 7 Dec 2026 the trigger is an event entity. Before, a binary sensor (and the
    # shock of a shock-and-contact zone another one): those change domain.
    "trigger": ("Zone {nn} trigger", "event", "kept"),
    "shock": ("Zone {nn} trigger", "event", "kept"),
}
PANEL_MAP = {
    "visonic_alarm_main_panel": ("Alarm", "alarm_control_panel", "kept"),
    "visonic_alarm_image_download_active": ("Capture active", "binary_sensor", "kept"),
    "visonic_alarm_problem": ("Panel trouble", "binary_sensor", "kept"),
}


def slug(text: str) -> str:
    """Home Assistant's slug of a name, for the ASCII names of this surface."""
    out = re.sub(r"[^a-z0-9]+", "_", text.lower().replace("⁄", "_")).strip("_")
    return out


def successor(entity: dict, opts: argparse.Namespace) -> dict:
    """What becomes of one old entity."""
    uid = entity.get("unique_id", "")
    domain = entity["entity_id"].split(".")[0]
    match = ZONE_UID.match(uid)
    if match:
        nn, suffix = match.group(1), match.group(2)
        name, new_domain, fate = ZONE_MAP.get(suffix, (None, None, "none"))
        zone = int(nn)
    else:
        name, new_domain, fate = PANEL_MAP.get(uid, (None, None, "none"))
        nn, zone = None, None
    if name is None:
        return {"fate": "lost", "zone": zone, "suffix": match.group(2) if match else uid}
    if fate == "kept_if_built":
        fate = "kept" if opts.tamper else "lost"
        if fate == "lost":
            return {"fate": "lost", "zone": zone, "suffix": "tamper (not built)"}
    name = name.format(nn=nn)
    # An old binary-sensor trigger keeps its id only as the pulse, with zones.trigger_pulse.
    if new_domain == "event" and domain == "binary_sensor":
        if opts.trigger_pulse and match and match.group(2) == "trigger":
            name, new_domain = f"Zone {nn}", "binary_sensor"
        else:
            fate = "domain"
    if new_domain != domain:
        fate = "domain"
    return {"fate": fate, "zone": zone, "name": name, "domain": new_domain,
            "default_id": f"{new_domain}.{opts.fn}_{slug(name)}"}  # fmt: skip


def carried(entity: dict, devices: dict, main: bool = True) -> dict:
    """The user's settings that go to the successor."""
    device = devices.get(entity.get("device_id") or "", {})
    area = entity.get("area_id") or device.get("area_id")
    options = entity.get("options") or {}
    exposed = (options.get("conversation") or {}).get("should_expose")
    out = {
        # The device's name goes to the zone's main entity only. The others keep their own
        # name, if the user gave one: Home Assistant puts the device name in front anyway.
        "name": entity.get("name") or (device.get("name_by_user") if main else None),
        "area_id": area,
        "labels": sorted(entity.get("labels") or []),
        "icon": entity.get("icon"),
        "disabled_by": entity.get("disabled_by"),
        "hidden_by": entity.get("hidden_by"),
        "device_class": entity.get("device_class") or entity.get("original_device_class"),
    }
    if exposed is not None:
        out["should_expose"] = exposed
    return {k: v for k, v in out.items() if v not in (None, [])}


def plan(entities: list[dict], devices: list[dict], opts: argparse.Namespace) -> dict:
    by_device = {d["id"]: d for d in devices}
    visonic = [e for e in entities if e.get("platform") == "visonic"]
    rows, step_b, reverse = [], [], []
    taken: set[str] = set()
    for entity in sorted(visonic, key=lambda e: e["entity_id"]):
        fate = successor(entity, opts)
        row = {"old_entity_id": entity["entity_id"], "old_unique_id": entity.get("unique_id"), **fate}
        if fate["fate"] in ("kept", "domain"):
            row["carry"] = carried(entity, by_device, main=fate["name"] in ("Alarm",) or re.fullmatch(r"Zone \d\d", fate["name"]) is not None)
            if fate["default_id"] in taken:
                # Two old entities for one successor (a zone's status and contact): the first keeps it.
                row["fate"] = "lost"
                row["note"] = "another old entity already maps to this successor"
            else:
                taken.add(fate["default_id"])
        rows.append(row)
        if row["fate"] == "kept":
            command = {"type": "config/entity_registry/update", "entity_id": fate["default_id"],
                       "new_entity_id": entity["entity_id"]}  # fmt: skip
            for key in ("name", "area_id", "labels", "icon", "disabled_by", "hidden_by", "device_class"):
                if key in row["carry"]:
                    command[key] = row["carry"][key]
            if "should_expose" in row["carry"]:
                command["options_domain"] = "conversation"
                command["options"] = {"should_expose": row["carry"]["should_expose"]}
            step_b.append(command)
            reverse.append({"type": "config/entity_registry/update", "entity_id": entity["entity_id"],
                            "new_entity_id": fate["default_id"]})  # fmt: skip
        elif row["fate"] == "domain":
            # A new id in the new domain, with the old object id: select.x_arm_mode -> switch.x_bypass.
            object_id = entity["entity_id"].split(".", 1)[1]
            object_id = re.sub(r"_(arm_mode|select)$", "_bypass", object_id)
            new_id = f"{fate['domain']}.{object_id}"
            row["new_entity_id"] = new_id
            step_b.append({"type": "config/entity_registry/update", "entity_id": fate["default_id"],
                           "new_entity_id": new_id, **{k: v for k, v in row["carry"].items()
                                                       if k in ("name", "area_id", "labels", "icon")}})  # fmt: skip
            reverse.append({"type": "config/entity_registry/update", "entity_id": new_id,
                            "new_entity_id": fate["default_id"]})  # fmt: skip
    counts = Counter(r["fate"] for r in rows)
    return {
        "schema": 1,
        "kind": "ha_migration_plan",
        "mac": opts.mac,
        "fn": opts.fn,
        "visonic_entities": len(visonic),
        "counts": dict(sorted(counts.items())),
        "rows": rows,
        "step_b": step_b,
        "reverse": reverse,
        "order": [
            "step 0: against today's integration, rewrite device-bound blocks and registry-id references, "
            "add the not_from guards, delete the code fields; run a week",
            "step A: remove the Visonic integration (frees the ids, keeps their history)",
            "bring up the firmware, panel disarmed; restart once if Store reset or Restart needed is on",
            "step B: run step_b.json",
            "rewrite services, events, attribute triggers and integration_entities templates",
        ],
    }


def check(result: dict) -> list[str]:
    """What must hold of a plan before anyone runs it."""
    problems = []
    new_ids = [c["new_entity_id"] for c in result["step_b"]]
    if len(new_ids) != len(set(new_ids)):
        problems.append("two commands give the same entity id")
    for forward, back in zip(result["step_b"], result["reverse"]):
        if forward["new_entity_id"] != back["entity_id"] or forward["entity_id"] != back["new_entity_id"]:
            problems.append("the reverse script does not undo step B")
            break
    for row in result["rows"]:
        if row["fate"] == "kept" and row["default_id"].split(".")[0] != row["old_entity_id"].split(".")[0]:
            problems.append("an id is kept across a change of domain")
    return problems


def load_registry(path: Path) -> list[dict]:
    data = json.loads(path.read_text())
    if isinstance(data, dict):
        data = data.get("data", {}).get("entities") or data.get("entities") or []
    return data


def run(args: argparse.Namespace) -> int:
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    registry = Path(args.registry)
    devices = Path(args.devices) if args.devices else None
    entities = load_registry(registry)
    device_rows = json.loads(devices.read_text()) if devices else []
    result = plan(entities, device_rows, args)
    problems = check(result)
    (out / "plan.json").write_text(json.dumps(result, indent=1, sort_keys=True))
    (out / "step_b.json").write_text(json.dumps(result["step_b"], indent=1))
    (out / "reverse.json").write_text(json.dumps(result["reverse"], indent=1))
    counts = ", ".join(f"{k} {v}" for k, v in result["counts"].items())
    print(f"migrate: dry run: {result['visonic_entities']} Visonic entities; {counts}; "
          f"step B {len(result['step_b'])} commands, reverse {len(result['reverse'])}; written to {out}")  # fmt: skip
    for problem in problems:
        print(f"migrate: PROBLEM: {problem}", file=sys.stderr)
    return 1 if problems else 0


def main(argv: list[str] | None = None) -> int:
    argv = sys.argv[1:] if argv is None else argv
    if argv[:1] == ["live"]:
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        import live  # noqa: PLC0415

        return live.main(argv[1:])
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    dry = sub.add_parser("dry-run")
    dry.add_argument("--registry", required=True, help="an export of core.entity_registry")
    dry.add_argument("--devices")
    dry.add_argument("--mac", default="00:00:00:00:00:00", help="the board's MAC: it is in every new unique id")
    dry.add_argument("--fn", default="visonic", help="the slug of the node's friendly name")
    dry.add_argument("--tamper", action="store_true", help="zones.entities holds tamper")
    dry.add_argument("--trigger-pulse", action="store_true", help="zones.trigger_pulse is on")
    dry.add_argument("--out", required=True)
    args = parser.parse_args(argv)
    return run(args)


if __name__ == "__main__":
    sys.exit(main())
