"""Give each zone sub-device ("Zone NN", zones: sub_devices) the name and area of the old
integration's device for that zone, found through the swapped entity's X_old twin.
Run after live.py --apply. Idempotent; touches name_by_user and area_id only.

  python3 tools/ha_migrate/name_subdevices.py --url URL --token-file FILE
"""
import argparse

from hass_ws import Hass, read_token


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--url", required=True)
    ap.add_argument("--token-file", required=True)
    opts = ap.parse_args()
    h = Hass(opts.url, read_token(opts.token_file))
    ents = {e["entity_id"]: e for e in h.ws({"type": "config/entity_registry/list"})}
    devs = {d["id"]: d for d in h.ws({"type": "config/device_registry/list"})}
    done = set()
    for eid, e in sorted(ents.items()):
        d = devs.get(e.get("device_id") or "")
        if e["platform"] != "esphome" or not d or not (d.get("name") or "").startswith("Zone ") or d["id"] in done:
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
    h.close()


if __name__ == "__main__":
    main()
