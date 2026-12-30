"""The HomeKit server of components/visonic_home against an independent controller.

  test_hap.py <fake_home binary>
"""

import asyncio
import os
import socket
import sys
import tempfile

from aiohomekit.exceptions import AuthenticationError, UnavailableError, UnpairedError

from dummies import PAGE_LOGIN
from hap_client import Values, controller, pair

CODE = "031-45-154"
PASSWORD = PAGE_LOGIN
ALARM_NOW, ALARM_WANT = (2, 11), (2, 12)


class Home:
    def __init__(self, binary, identity):
        self.args = (binary, identity, CODE, PASSWORD)
        self.lines = []

    async def start(self):
        self.p = await asyncio.create_subprocess_exec(*self.args, stdin=-1, stdout=-1)
        self.port = int((await self.p.stdout.readline()).split()[1])
        self.web = int((await self.p.stdout.readline()).split()[1])
        self.id = (await self.p.stdout.readline()).split()[1].decode()
        assert self.port
        self.reader = asyncio.create_task(self.read())
        return self

    async def read(self):
        while line := await self.p.stdout.readline():
            self.lines.append(line.decode().strip())

    async def do(self, line):
        self.p.stdin.write(line.encode() + b"\n")
        await self.saw("done " + line.split()[0])

    async def saw(self, text):
        for _ in range(100):
            if text in self.lines:
                self.lines.remove(text)
                return
            await asyncio.sleep(0.05)
        raise AssertionError(f"not seen: {text}; have {self.lines}")

    async def stop(self):
        self.p.stdin.close()
        assert await self.p.wait() == 0, "the server crashed"
        await self.reader


def raw(port, data):
    with socket.create_connection(("127.0.0.1", port), 5) as s:
        s.settimeout(3)
        out = b""
        try:
            s.sendall(data)
            while part := s.recv(4096):
                out += part
        except (TimeoutError, ConnectionResetError, BrokenPipeError):
            pass
        return out


async def main(binary):
    folder = tempfile.mkdtemp()
    home = await Home(binary, os.path.join(folder, "identity")).start()
    ctl = controller()

    # Nothing is told to a client that has not paired.
    for path in ("/accessories", "/characteristics?id=2.11"):
        got = await asyncio.to_thread(raw, home.port, f"GET {path} HTTP/1.1\r\n\r\n".encode())
        assert got.startswith(b"HTTP/1.1 470"), got
    got = await asyncio.to_thread(raw, home.port, b'PUT /characteristics HTTP/1.1\r\nContent-Length: 58\r\n\r\n{"characteristics":[{"aid":2,"iid":12,"value":3},{"aid":1}]')
    assert b"470" in got and not any("command" in x for x in home.lines), got
    for junk in (b"\0" * 50, b"GET\r\n\r\n", b"POST /pair-setup HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n", b"A" * 40000):
        assert b"200" not in await asyncio.to_thread(raw, home.port, junk)

    try:
        await pair(ctl, home.id, home.port, "111-22-333", "bad")
        raise SystemExit("a wrong setup code paired")
    except AuthenticationError:
        pass
    p = await pair(ctl, home.id, home.port, CODE)
    try:
        await pair(ctl, home.id, home.port, CODE, "second")
        raise SystemExit("paired twice")
    except UnavailableError:
        pass

    v = Values(p)
    listed = await p.list_accessories_and_characteristics()
    assert [a["aid"] for a in listed] == [1, 2, 101, 102, 103, 104, 105, 106], listed
    kinds = [[s["type"].split("-")[0].lstrip("0") for s in a["services"]] for a in listed]
    assert kinds[1] == ["3E", "7E"] and kinds[2] == ["3E", "80", "49"] and kinds[7] == ["3E", "85", "49", "49", "110", "112"], kinds
    name = next(c for s in listed[2]["services"] for c in s["characteristics"] if c["iid"] == 5)
    assert name["value"] == 'Zone "1"', name

    got = await v.get(ALARM_NOW, ALARM_WANT, (101, 11), (102, 11))
    assert [got[k]["value"] for k in (ALARM_NOW, ALARM_WANT, (101, 11), (102, 11))] == [3, 3, 0, False], got
    got = await v.get(ALARM_NOW, (999, 1), (101, 99))
    assert got[ALARM_NOW]["value"] == 3 and got[(999, 1)]["status"] == -70409, got

    # Arm: taken at once, armed when the panel says so.
    await p.subscribe([ALARM_NOW, ALARM_WANT, (101, 11), (102, 11), (101, 21), (101, 15), (106, 31)])
    await v.put(*ALARM_WANT, 1)
    await home.saw("command away 0")
    got = await v.get(ALARM_NOW, ALARM_WANT)
    assert got[ALARM_NOW]["value"] == 3 and got[ALARM_WANT]["value"] == 1, got
    await home.do("mode away")
    await v.event(*ALARM_NOW, 1)
    await home.do("mode triggered")
    await v.event(*ALARM_NOW, 4)
    assert (await v.get(ALARM_WANT))[ALARM_WANT]["value"] == 1
    await v.put(*ALARM_WANT, 3)
    await home.saw("command disarm 0")
    await home.do("mode disarmed")
    await v.event(*ALARM_NOW, 3)
    await v.put(*ALARM_WANT, 0)
    await home.saw("command stay 0")
    await home.do("mode stay")
    await v.event(*ALARM_NOW, 0)
    # A home hub arms with a timed write. Its pid is any number of 64 bits.
    for pid, target, word in ((1, 1, "away"), (2**63 - 1, 3, "disarm"), (2**63, 1, "away"), (2**64 - 1, 0, "stay")):
        got = await p.connection.put_json("/prepare", {"ttl": 10000, "pid": pid})
        assert got["status"] == 0, (pid, got)
        one = {"aid": ALARM_WANT[0], "iid": ALARM_WANT[1], "value": target}
        got = await p.connection.put_json("/characteristics", {"characteristics": [one], "pid": pid})
        assert not got, (pid, got)
        await home.saw(f"command {word} 0")
    # Not the number that was prepared, though both are large: nothing is done.
    await p.connection.put_json("/prepare", {"ttl": 10000, "pid": 2**64 - 1})
    got = await p.connection.put_json("/characteristics", {"characteristics": [{**one, "value": 3}], "pid": 2**64 - 2})
    assert got["characteristics"][0]["status"] == -70410, got
    assert (await v.get(ALARM_WANT))[ALARM_WANT]["value"] == 0
    # Night does not exist, and a refusal is told.
    assert (await v.put(*ALARM_WANT, 2))[ALARM_WANT]["status"] == -70410
    await home.do("refuse 1")
    assert (await v.put(*ALARM_WANT, 3))[ALARM_WANT]["status"] == -70401
    await home.saw("command disarm 0 refused")
    assert (await v.get(ALARM_WANT))[ALARM_WANT]["value"] == 0
    await home.do("refuse 0")
    assert (await v.put(*ALARM_NOW, 3))[ALARM_NOW]["status"] == -70404

    # Zones, bypass, a battery.
    await home.do("zone 1 open")
    await v.event(101, 11, 1)
    await home.do("zone 2 open")
    await v.event(102, 11, True)
    await home.do("zone 1 battery")
    await v.event(101, 15, 1)
    await v.put(101, 21, True)
    await home.saw("command bypass_on 1")
    assert (await v.get((101, 21)))[(101, 21)]["value"] is True
    await home.do("zone 1 bypassed")
    await v.put(101, 21, False)
    await home.saw("command bypass_off 1")

    # The camera: a picture when there is one; the button turns itself off again.
    none = await p.image(106, 640, 480)
    assert none[:2] == b"\xff\xd8" and none[-2:] == b"\xff\xd9", "a tile with no picture says so"
    picture = os.urandom(1500)
    await home.do("picture 6 " + picture.hex())
    assert await p.image(106, 640, 480) == picture
    await v.put(106, 31, True)
    await home.saw("command capture 6")
    await v.event(106, 31, False)

    # The panel is not heard: no answer, never an old one.
    await home.do("link 0")
    got = await v.get(ALARM_NOW, (101, 11), (101, 13))
    assert got[ALARM_NOW]["status"] == -70402 and got[(101, 11)]["status"] == -70402 and got[(101, 13)]["value"] == 1, got
    await home.do("link 1")

    # A restart keeps the pairing.
    await p.close()
    await home.stop()
    home2 = await Home(binary, os.path.join(folder, "identity")).start()
    assert home2.id == home.id
    data = dict(p.pairing_data, AccessoryPort=home2.port)
    p = ctl.load_pairing("again", data)
    assert (await p.get_characteristics([ALARM_NOW]))[ALARM_NOW]["value"] == 3

    # A second controller, added by the first, not an admin: it may not list or remove.
    from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
    key = Ed25519PrivateKey.generate()
    secret, public = key.private_bytes_raw().hex(), key.public_key().public_bytes_raw().hex()
    guest_id = "11111111-2222-3333-4444-555555555555"
    await p.add_pairing(guest_id, public, "User")
    assert len(await p.list_pairings()) == 2
    guest = ctl.load_pairing("guest", dict(data, iOSPairingId=guest_id, iOSDeviceLTSK=secret, iOSDeviceLTPK=public))
    assert (await guest.get_characteristics([ALARM_NOW]))[ALARM_NOW]["value"] == 3
    try:
        listed = await guest.list_pairings()
        raise SystemExit(f"a guest listed the pairings: {listed}")
    except UnpairedError:  # aiohomekit's name for the refusal
        pass
    await guest.close()
    await p.remove_pairing(p.pairing_data["iOSPairingId"])
    # The last admin is gone: so is everybody, and the bridge can be paired again.
    again = await pair(ctl, home2.id, home2.port, CODE, "fresh")
    assert len(await again.list_pairings()) == 1
    await again.close()
    await home2.stop()
    print("hap: ok")


if __name__ == "__main__":
    asyncio.run(asyncio.wait_for(main(sys.argv[1]), 120))
