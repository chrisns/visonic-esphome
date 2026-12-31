"""An independent HomeKit controller (aiohomekit, the one Home Assistant uses) for the tests
of our server. It pairs by address, because neither slirp nor a loopback test has mDNS."""

import asyncio

from aiohomekit.characteristic_cache import CharacteristicCacheMemory
from aiohomekit.controller.ip.controller import IpController
from aiohomekit.controller.ip.discovery import IpDiscovery
from aiohomekit.model.categories import Categories
from aiohomekit.model.feature_flags import FeatureFlags
from aiohomekit.model.status_flags import StatusFlags
from aiohomekit.zeroconf import HomeKitService


def controller():
    return IpController(char_cache=CharacteristicCacheMemory(), zeroconf_instance=None)


def service(device, port, host="127.0.0.1"):
    return HomeKitService(
        name="test", id=device.lower(), model="Test", feature_flags=FeatureFlags(0), status_flags=StatusFlags.UNPAIRED,
        config_num=1, state_num=1, category=Categories.BRIDGE, protocol_version="1.1", type="_hap._tcp.local.",
        address=host, addresses=[host], port=port)


async def pair(ctl, device, port, code, alias="a", host="127.0.0.1"):
    found = IpDiscovery(ctl, service(device, port, host))
    try:
        finish = await found.async_start_pairing(alias)
        return await finish(code)
    finally:
        await found.close()


class Values:
    """What the server says, by (aid, iid), and what it told us without being asked."""

    def __init__(self, pairing):
        self.pairing, self.events = pairing, []
        pairing.dispatcher_connect(self.events.append)

    async def get(self, *ids):
        return await self.pairing.get_characteristics(ids)

    async def put(self, aid, iid, value):
        return await self.pairing.put_characteristics([(aid, iid, value)])

    async def event(self, aid, iid, value, seconds=5.0):
        for _ in range(int(seconds / 0.05)):
            if any(e.get((aid, iid), {}).get("value") == value for e in self.events):
                return
            await asyncio.sleep(0.05)
        raise AssertionError(f"no event {aid}.{iid} = {value}; heard {self.events}")
