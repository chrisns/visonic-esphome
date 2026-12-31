"""Apple Home and the board's page in the real component, on the host platform with the fake
panel (vcore-home-host.yaml): what a phone and a browser do reaches the panel by the same path
as an action of Home Assistant, with its own origin, and what the panel does comes back.

  HOME_PROGRAM=<program> test_component.py        (make home-host)

Loopback only: node.py starts the program under the loopback guard and refuses without it.
"""

import asyncio
import os
import re
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "ha6b"))
import node  # noqa: E402

from aioesphomeapi import APIClient  # noqa: E402

from dummies import PAGE_LOGIN, SETUP_CODE
from hap_client import Values, controller, pair  # noqa: E402
from web_client import Web  # noqa: E402

CODE, PASSWORD = SETUP_CODE, PAGE_LOGIN
API, HOME, WEB = 6592, 6595, 6596
NOW, WANT = (2, 11), (2, 12)
node.PROGRAM = node.ROOT / "tests/esphome/build/.esphome/build/vcore-home-host/.pioenvs/vcore-home-host/program"
node.API_PORT = API
ZONES = {"VCORE_FAKE_ZONES": "1=magnet,2=motion,3=smoke,6=camera,7=repeater"}


ZONE_1 = "Robin's Café Window"  # zones.names in the YAML: an apostrophe and a letter of two bytes


def short(kind):
    """0000003E-0000-1000-8000-0026BB765291 or 3E: 3E."""
    return kind.split("-")[0].lstrip("0")


async def until(what, check, seconds=15):
    begun = time.monotonic()
    end = begun + seconds
    while time.monotonic() < end:
        got = await check()
        if got:
            print(f"  {what}: {time.monotonic() - begun:.1f} s")
            return got
        await asyncio.sleep(0.1)
    raise AssertionError(f"never: {what}")


async def main():
    n = node.Node("home")
    n.wipe()
    n.start(ZONES)
    api = APIClient("127.0.0.1", API, None)
    try:
        await run(n, api)
    except BaseException:
        print(n.log()[-6000:])
        raise
    finally:
        n.stop()
    print("component: ok")


async def run(n, api):
    await api.connect(login=True)
    _, services = await api.list_entities_services()
    actions = {s.name: s for s in services}

    async def panel(action, **data):
        await api.execute_service(actions[action], data)

    async def log(text):
        return text in n.log()

    await until("ports open", lambda: asyncio.sleep(0, node.port_open(HOME) and node.port_open(WEB)))
    n.listening()  # loopback only, or it raises
    device = re.search(r"Apple Home id (\S+)", n.log()).group(1)
    ctl = controller()
    p = await pair(ctl, device, HOME, CODE)
    v = Values(p)
    listed = await p.list_accessories_and_characteristics()
    assert [a["aid"] for a in listed] == [1, 2, 101, 102, 103, 106], [a["aid"] for a in listed]
    # zones.names goes before the panel's own name, and a zone without one keeps that.
    names = {a["aid"]: next(c["value"] for s in a["services"] for c in s["characteristics"] if short(c["type"]) == "23") for a in listed}
    assert names[101] == ZONE_1, names
    assert names[1] == names[2] == "Test House Alarm", names
    assert names[102] != ZONE_1 and names[102], names
    print("  names:", names)
    await p.subscribe([NOW, WANT, (101, 11), (102, 11), (103, 11), (101, 21)])

    # Arm and disarm, with the origin told apart from Home Assistant's.
    await v.put(*WANT, 1)
    assert (await v.get(WANT))[WANT]["value"] == 1
    await v.event(*NOW, 1, 10)
    await v.put(*WANT, 3)
    await v.event(*NOW, 3, 10)
    await until("the log names Apple Home", lambda: log("apple_home"))
    # What the panel refuses does not stay on the phone's screen.
    await panel("test_panel", state="deny_next")
    await v.put(*WANT, 0)

    async def back():
        got = await v.get(NOW, WANT)
        return got[NOW]["value"] == 3 and got[WANT]["value"] == 3
    await until("back to off", back)

    # Zones: a door, a movement by its trigger, a smoke detector.
    await panel("test_zone", zone=1, field="open", value=True)
    await v.event(101, 11, 1)
    await panel("test_trigger", zone=2)
    await v.event(102, 11, True)
    await panel("test_trigger", zone=3)
    await v.event(103, 11, 1)
    # Bypass, there and back.
    await v.put(101, 21, True)

    async def bypassed(want):
        return (await v.get((101, 21)))[(101, 21)]["value"] is want and (await web("state"))["zones"][0]["bypassed"] is want

    w = Web(WEB)
    assert await asyncio.to_thread(w.login, PASSWORD) == 200

    async def web(action, want=200, **args):
        status, answer = await asyncio.to_thread(lambda: w.call(action, **args))
        assert status == want, (action, status, answer)
        return answer

    await until("bypassed", lambda: bypassed(True))
    assert [z["name"] for z in (await web("state"))["zones"]][0] == ZONE_1
    await web("set_bypass", zone=1, bypass=False)
    await until("not bypassed", lambda: bypassed(False))

    # The page: arm, disarm, a wrong mode, an action it does not have.
    await web("arm", mode="home")
    await v.event(*NOW, 0, 10)
    assert (await web("state"))["mode"] == "stay"
    # An armed panel is not restarted, and its settings are not changed.
    await web("restart", 422)
    await web("disarm")
    await until("disarmed", lambda: is_mode(web, "disarmed"))
    await web("arm", 422, mode="party")
    await web("panic", 422)
    await web("arm", 400, mode=["home"])
    await until("the log names the page", lambda: log("web"))

    # The configuration, from the page alone.
    first = await web("get_settings", kind="panel", number=0, cursor=0, detail=1)
    settings = first["settings"]
    assert settings, first
    change = next(s for s in settings if s.get("writable"))
    print("  a setting:", {k: change[k] for k in list(change)[:8]})
    job = await web("set_setting", key=change["key"], value=str(change["value"]))
    assert job.get("job_id"), job

    for action, args in ((None, {}), ("refresh_start", {"scope": "panel"})):
        started = await web(action, **args) if action else job

        async def finished(job_id=started["job_id"]):
            got = await web("job_status", job_id=job_id)
            return got if got["state"] in ("done", "error") else None
        ended = await until("the job ends", finished, 30)
        print("  its job:", ended)
        assert ended["state"] == "done", ended

    # A picture: none, then the camera's newest, the same on both.
    assert (await asyncio.to_thread(w.picture, 6))[0] == 404
    await panel("test_capture", zone=6, files=2)

    async def pictured():
        status, data = await asyncio.to_thread(w.picture, 6)
        return data if status == 200 and data[:2] == b"\xff\xd8" else None
    data = await until("a picture", pictured, 20)
    await asyncio.sleep(1.5)
    assert await p.image(106, 640, 480) == (await asyncio.to_thread(w.picture, 6))[1]
    print("  a picture of", len(data), "bytes")
    await v.put(106, 31, True)

    # The panel goes quiet: no answer on the phone, and the page says so.
    await panel("test_panel", state="link_down")

    async def silent():
        return (await v.get(NOW))[NOW].get("status") == -70402 and not (await web("state"))["link"]
    await until("no response", silent)
    await panel("test_panel", state="come_up")
    await until("heard again", lambda: is_mode(web, "disarmed"))

    # A restart: the pairing and the accessories are there before the panel has answered.
    await p.close()
    await api.disconnect()
    n.stop()
    before = len(n.log())
    n.start({**ZONES, "VCORE_FAKE_START": "silent"})
    await until("ports open again", lambda: asyncio.sleep(0, node.port_open(HOME)))
    again = ctl.load_pairing("again", dict(p.pairing_data))
    listed = await again.list_accessories_and_characteristics()
    assert [a["aid"] for a in listed] == [1, 2, 101, 102, 103, 106]
    assert (await again.get_characteristics([NOW]))[NOW]["status"] == -70402
    # "Remove every phone" on the page.
    assert await asyncio.to_thread(w.login, PASSWORD) == 200
    assert (await web("state"))["home"]["paired"] == 1
    await web("forget_home")
    assert (await web("state"))["home"]["paired"] == 0
    await again.close()
    fresh = await pair(ctl, device, HOME, CODE, "fresh")
    await fresh.close()
    assert len(n.log()) > before
    for secret in (CODE, CODE.replace("-", ""), PASSWORD):
        assert secret not in n.log(), "a secret in the log"


async def is_mode(web, mode):
    return (await web("state"))["mode"] == mode


if __name__ == "__main__":
    asyncio.run(asyncio.wait_for(main(), 150))
