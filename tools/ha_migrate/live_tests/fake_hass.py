"""A fake Home Assistant on 127.0.0.1 for the live migration tool: websocket and REST on one port.

It is built from a made-up registry snapshot of this shape:

    {"old_visonic_platform": [{entity_id, unique_id, name, id}, ...],
     "new_esphome_alarm_device": [{entity_id, unique_id, name, id}, ...]}

and enforces what Home Assistant 2026.12 enforces in config/entity_registry/update (read in
homeassistant/components/config/entity_registry.py and helpers/entity_registry.py of the 6b
virtualenv): "Entity not found", "Entity with this ID is already registered" (registry or
state machine), "New entity ID should be same domain". A rename moves the entity's state, as
sync_restored_state does. It records every message and request, so a test can prove a dry run
sent no update and no POST.

Websocket: auth, config/entity_registry/list, config/entity_registry/update,
config/device_registry/list, config/device_registry/update, config_entries/get, lovelace/dashboards/list, lovelace/config,
lovelace/config/save. REST: GET /api/states, GET /api/states/<id>, GET and POST
/api/config/automation/config/<id> and /api/config/script/config/<id>.

    python3 fake_hass.py SNAPSHOT [PORT]     serve a snapshot by hand (127.0.0.1 only)
"""

from __future__ import annotations

import base64
import copy
import hashlib
import json
import re
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from hass_ws import recv_message, send_frame  # noqa: E402

TOKEN = "fixture-token-5678-not-real"
VISONIC_ENTRY = "01FIXTUREVISONICENTRY00000"
ESPHOME_ENTRY = "01FIXTUREESPHOMEENTRY00000"
ALARM_DEVICE = "fixturealarmdevice0000000000000a"
GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"


class World:
    """The state of the fake: registry, devices, states, editors, dashboards."""

    def __init__(self, snapshot: dict):
        self.lock = threading.Lock()
        self.entities: dict[str, dict] = {}
        self.devices: list[dict] = []
        self.states: dict[str, dict] = {}
        self.automations: dict[str, dict] = {}
        self.scripts: dict[str, dict] = {}
        self.dashboards: dict[str | None, dict] = {}
        self.yaml_automations: dict[str, list[str]] = {}  # package automations: no editor, found by search
        self.visonic_disabled = True
        self.alarm_state = "disarmed"
        self.messages: list[dict] = []
        self.requests: list[tuple[str, str]] = []
        self.fail_on: set[str] = set()  # new_entity_id values whose rename fails
        self.fail_kinds: set[str] = set()  # websocket command types that fail
        self.automation_off: set[str] = set()  # automation entity ids that are off
        self.lose_reply: set[str] = set()  # new_entity_id values renamed, then answered with an error
        self.linger = 0  # a freed id with a state stays taken for this many updates (the removal task)
        self.lingering: dict[str, int] = {}
        self.events: list[tuple] = []  # ("rename", entity_id, new) and ("service", name, ids), in order
        for row in snapshot.get("old_visonic_platform", []):
            self.add(row, "visonic", VISONIC_ENTRY, None, "config_entry")
        for row in snapshot.get("new_esphome_alarm_device", []):
            self.add(row, "esphome", ESPHOME_ENTRY, ALARM_DEVICE, None)
            self.states[row["entity_id"]] = {"entity_id": row["entity_id"], "state": "off", "attributes": {}}
        alarm = "alarm_control_panel.visonic_alarm"
        if alarm in self.states:
            self.states[alarm]["state"] = self.alarm_state
        self.devices.append({"id": ALARM_DEVICE, "area_id": "area_a", "name": "Visonic", "name_by_user": None})

    def add(self, row: dict, platform: str, entry: str, device: str | None, disabled: str | None) -> None:
        self.entities[row["id"]] = {
            "area_id": row.get("area_id"), "categories": {}, "config_entry_id": entry, "config_subentry_id": None,
            "created_at": 1765000000.0, "device_id": row.get("device_id", device), "disabled_by": disabled,
            "entity_category": None, "entity_id": row["entity_id"], "hidden_by": None, "icon": row.get("icon"),
            "id": row["id"], "labels": list(row.get("labels") or []), "modified_at": 1765000000.0,
            "name": row.get("name"), "options": {}, "original_name": None, "platform": platform,
            "translation_key": None, "unique_id": row["unique_id"]}

    def registry_list(self) -> list[dict]:
        return copy.deepcopy(list(self.entities.values()))

    def find(self, entity_id: str) -> dict | None:
        return next((e for e in self.entities.values() if e["entity_id"] == entity_id), None)

    def update(self, msg: dict):
        entry = self.find(msg["entity_id"])
        if entry is None:
            return False, ("not_found", "Entity not found")
        new_id = msg.get("new_entity_id")
        if new_id is not None and new_id != entry["entity_id"]:
            if new_id in self.fail_on:
                return False, ("unknown_error", "injected failure")
            if self.lingering.get(new_id, 0) > 0:
                self.lingering[new_id] -= 1
                return False, ("invalid_info", "Entity with this ID is already registered")
            if self.find(new_id) is not None or new_id in self.states:
                return False, ("invalid_info", "Entity with this ID is already registered")
            if new_id.split(".")[0] != entry["entity_id"].split(".")[0]:
                return False, ("invalid_info", "New entity ID should be same domain")
        for key in ("area_id", "icon", "name", "labels", "device_class", "disabled_by", "hidden_by"):
            if key in msg:
                entry[key] = list(msg[key]) if key == "labels" else msg[key]
        if new_id is not None and new_id != entry["entity_id"]:
            state = self.states.pop(entry["entity_id"], None)
            if state is not None and self.linger:
                self.lingering[entry["entity_id"]] = self.linger
            if state is not None:
                state["entity_id"] = new_id
                self.states[new_id] = state
            entry["entity_id"] = new_id
        entry["modified_at"] += 1.0  # Home Assistant stamps every update: the API cannot restore it
        if new_id in self.lose_reply:
            return False, ("timeout", "injected: done, but the reply was lost")
        return True, {"entity_entry": copy.deepcopy(entry)}

    def ws(self, msg: dict):
        kind = msg.get("type")
        with self.lock:
            self.messages.append(copy.deepcopy(msg))
            if kind in self.fail_kinds:
                return False, ("unknown_error", "injected failure")
            if kind == "config/entity_registry/list":
                return True, self.registry_list()
            if kind == "config/entity_registry/update":
                ok, result = self.update(msg)
                if ok and "new_entity_id" in msg:
                    self.events.append(("rename", msg["entity_id"], msg["new_entity_id"]))
                return ok, result
            if kind == "search/related":
                # automations_with_entity: the entity id named in an automation's config.
                needle = json.dumps(msg["item_id"])[1:-1]
                found = [f"automation.a_{k}" for k, v in self.automations.items()
                         if re.search(re.escape(needle) + r"(?![a-z0-9_])", json.dumps(v))]
                found += [f"automation.yaml_{k}" for k, v in self.yaml_automations.items() if msg["item_id"] in v]
                return True, {"automation": found} if found else {}
            if kind == "config/device_registry/list":
                return True, copy.deepcopy(self.devices)
            if kind == "config/device_registry/update":
                device = next((d for d in self.devices if d["id"] == msg["device_id"]), None)
                if device is None:
                    return False, ("not_found", "Device not found")
                device.update({k: msg[k] for k in ("area_id", "name_by_user") if k in msg})
                return True, copy.deepcopy(device)
            if kind == "config_entries/get":
                if msg.get("domain") == "visonic":
                    return True, [{"entry_id": VISONIC_ENTRY, "domain": "visonic", "title": "Visonic",
                                   "disabled_by": "user" if self.visonic_disabled else None}]
                return True, []
            if kind == "lovelace/dashboards/list":
                return True, [{"url_path": k, "mode": "storage", "title": k} for k in self.dashboards if k]
            if kind == "lovelace/config":
                key = msg.get("url_path")
                if key not in self.dashboards:
                    return False, ("config_not_found", "No config found.")
                return True, copy.deepcopy(self.dashboards[key])
            if kind == "lovelace/config/save":
                self.dashboards[msg.get("url_path")] = copy.deepcopy(msg["config"])
                return True, None
            return False, ("unknown_command", f"Unknown command {kind}")


def handler_for(world: World):
    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *args):
            pass

        def reply(self, code: int, body) -> None:
            raw = json.dumps(body).encode()
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

        def authorised(self) -> bool:
            if self.headers.get("Authorization") != f"Bearer {TOKEN}":
                self.reply(401, {"message": "401: Unauthorized"})
                return False
            return True

        def editor(self):
            for prefix, store in (("/api/config/automation/config/", world.automations),
                                  ("/api/config/script/config/", world.scripts)):
                if self.path.startswith(prefix):
                    return store, self.path[len(prefix):]
            return None, None

        def do_GET(self):
            if self.path == "/api/websocket" and self.headers.get("Upgrade", "").lower() == "websocket":
                return self.websocket()
            world.requests.append(("GET", self.path))
            if not self.authorised():
                return
            if self.path == "/api/states":
                with world.lock:
                    states = list(world.states.values())
                    autos = [(f"automation.a_{k}", {"id": k}) for k in world.automations]
                    autos += [(f"automation.yaml_{k}", {}) for k in world.yaml_automations]
                    states += [{"entity_id": e, "state": "off" if e in world.automation_off else "on",
                                "attributes": a} for e, a in autos]
                    states += [{"entity_id": f"script.{k}", "state": "off", "attributes": {}} for k in world.scripts]
                return self.reply(200, states)
            if self.path.startswith("/api/states/"):
                state = world.states.get(self.path[len("/api/states/"):])
                return self.reply(200, state) if state else self.reply(404, {"message": "Entity not found."})
            store, key = self.editor()
            if store is not None:
                with world.lock:
                    if key in store:
                        return self.reply(200, store[key])
                return self.reply(404, {"message": "Resource not found"})
            self.reply(404, {"message": "Not found"})

        def do_POST(self):
            world.requests.append(("POST", self.path))
            if not self.authorised():
                return
            body = json.loads(self.rfile.read(int(self.headers.get("Content-Length", "0"))) or b"null")
            if self.path in ("/api/services/automation/turn_off", "/api/services/automation/turn_on"):
                service = self.path.rsplit("/", 1)[1]
                with world.lock:
                    for entity_id in body["entity_id"]:
                        (world.automation_off.add if service == "turn_off" else world.automation_off.discard)(entity_id)
                    world.events.append(("service", service, tuple(body["entity_id"])))
                return self.reply(200, [])
            store, key = self.editor()
            if store is None:
                return self.reply(404, {"message": "Not found"})
            with world.lock:
                store[key] = body
            self.reply(200, {"result": "ok"})

        def websocket(self):
            accept = base64.b64encode(hashlib.sha1((self.headers["Sec-WebSocket-Key"] + GUID).encode()).digest())
            self.send_response(101)
            self.send_header("Upgrade", "websocket")
            self.send_header("Connection", "Upgrade")
            self.send_header("Sec-WebSocket-Accept", accept.decode())
            self.end_headers()
            self.wfile.flush()
            sock = self.connection

            def send(obj):
                send_frame(sock, 0x1, json.dumps(obj).encode(), mask=False)

            send({"type": "auth_required", "ha_version": "2026.12.0"})
            try:
                auth = json.loads(recv_message(sock, mask_replies=False) or "{}")
                if auth.get("type") != "auth" or auth.get("access_token") != TOKEN:
                    send({"type": "auth_invalid", "message": "Invalid access token or password"})
                    return
                send({"type": "auth_ok", "ha_version": "2026.12.0"})
                while True:
                    text = recv_message(sock, mask_replies=False)
                    if text is None:
                        return
                    msg = json.loads(text)
                    ok, result = world.ws(msg)
                    if ok:
                        send({"id": msg["id"], "type": "result", "success": True, "result": result})
                    else:
                        send({"id": msg["id"], "type": "result", "success": False,
                              "error": {"code": result[0], "message": result[1]}})
            except (ConnectionError, OSError):
                return
            finally:
                self.close_connection = True

    return Handler


class FakeHass:
    def __init__(self, snapshot: dict, port: int = 0):
        self.world = World(snapshot)
        self.server = ThreadingHTTPServer(("127.0.0.1", port), handler_for(self.world))
        self.server.daemon_threads = True
        self.url = f"http://127.0.0.1:{self.server.server_address[1]}"
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)

    def __enter__(self):
        self.thread.start()
        return self

    def __exit__(self, *exc):
        self.server.shutdown()
        self.server.server_close()


if __name__ == "__main__":
    data = json.loads(Path(sys.argv[1]).read_text())
    with FakeHass(data, int(sys.argv[2]) if len(sys.argv) > 2 else 0) as fake:
        print(f"fake Home Assistant on {fake.url}, token {TOKEN}", flush=True)
        try:
            threading.Event().wait()
        except KeyboardInterrupt:
            pass
