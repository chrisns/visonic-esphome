"""Give each zone sub-device ("Zone NN", zones: sub_devices) the name and area of the old
integration's device for that zone, found through the swapped entity's X_old twin.
Then clear the area of every entity on such a device when it equals the device's own area.
Home Assistant 2026.12 leaves the device name out of a name when the entity has an area of its
own, so a dashboard would show "Zone 12" and not "Bedroom window Zone 12". The entity stays in
the room through its device. An entity in a different room from its device is left alone.

Run after live.py --apply. Idempotent; touches name_by_user and area_id only. The area pass does
not need the X_old entities, so it can be run on an installation that was migrated earlier.

  python3 tools/ha_migrate/name_subdevices.py --url URL --token-file FILE [--only ENTITY_ID]

--only limits the area pass to one entity, to try it first.
"""
import argparse
import re

from hass_ws import Hass, read_token

ZONE = re.compile(r"Zone \d\d")


def clear_areas(h, only: str | None = None) -> int:
    """Clear the area of each zone entity that only repeats its sub-device's area."""
    devs = {d["id"]: d for d in h.ws({"type": "config/device_registry/list"})}
    n = 0
    for e in h.ws({"type": "config/entity_registry/list"}):
        d = devs.get(e.get("device_id") or "")
        if e["platform"] != "esphome" or not d or not ZONE.fullmatch(d.get("name") or ""):
            continue
        if not e.get("area_id") or e["area_id"] != d.get("area_id") or (only and e["entity_id"] != only):
            continue
        h.ws({"type": "config/entity_registry/update", "entity_id": e["entity_id"], "area_id": None})
        n += 1
    return n


def main(argv: list[str] | None = None) -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--url", required=True)
    ap.add_argument("--token-file", required=True)
    ap.add_argument("--only")
    opts = ap.parse_args(argv)
    h = Hass(opts.url, read_token(opts.token_file))
    ents = {e["entity_id"]: e for e in h.ws({"type": "config/entity_registry/list"})}
    devs = {d["id"]: d for d in h.ws({"type": "config/device_registry/list"})}
    done = set()
    for eid, e in sorted(ents.items()):
        d = devs.get(e.get("device_id") or "")
        if e["platform"] != "esphome" or not d or not ZONE.fullmatch(d.get("name") or "") or d["id"] in done:
            continue
        old = ents.get(eid + "_old")
        od = devs.get((old or {}).get("device_id") or "")
        if not od:
            continue
        name = od.get("name_by_user") or od.get("name")
        area = od.get("area_id") or e.get("area_id")
        upd = {"type": "config/device_registry/update", "device_id": d["id"], "name_by_user": name}
        if area:
            upd["area_id"] = area
        h.ws(upd)
        done.add(d["id"])
        print(f"{d['name']} -> {name} ({area})")
    print(f"cleared the area of {clear_areas(h, opts.only)} entities (their device has the same one)")
    h.close()


if __name__ == "__main__":
    main()
