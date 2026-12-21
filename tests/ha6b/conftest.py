"""Fixtures of the 6b contract test: Home Assistant 2026.11.0, from the test's own
virtualenv, adopts the host program over 127.0.0.1.

The integration's requirements are installed (requirements.txt), so the native API client
is the version Home Assistant pins. Packages that nothing installed are stubbed
(ha_shims.py). Four dependencies of the esphome integration that the
contract does not touch (voice, Bluetooth proxy, ffmpeg proxy, the HTTP server) are set up
as mock components; zeroconf is a fixed fake object, so nothing sends multicast.
"""

from __future__ import annotations

import asyncio
import sys
from pathlib import Path
from unittest.mock import AsyncMock, MagicMock, patch

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))

import ha_shims  # noqa: E402

ha_shims.install()  # before Home Assistant imports its esphome integration

from homeassistant.core import HomeAssistant  # noqa: E402
from pytest_homeassistant.common import MockConfigEntry, mock_component  # noqa: E402

import node as hostnode  # noqa: E402



@pytest.fixture(autouse=True)
def _loopback_sockets():
    """Sockets on, but only towards 127.0.0.1."""
    import pytest_socket

    pytest_socket.enable_socket()
    pytest_socket.socket_allow_hosts(["127.0.0.1"])


@pytest.fixture
def node():
    n = hostnode.Node()
    n.wipe()
    yield n
    n.stop()
    hostnode.stop_all()


async def wait_for(cond, timeout: float = 10.0, what: str = "condition") -> None:
    deadline = asyncio.get_running_loop().time() + timeout
    while asyncio.get_running_loop().time() < deadline:
        if cond():
            return
        await asyncio.sleep(0.05)
    raise AssertionError(f"timed out after {timeout} s waiting for {what}")


async def adopt(hass: HomeAssistant, port: int | None = None, title: str = "Vcore HA") -> MockConfigEntry:
    """An ESPHome config entry for the host program, as a finished config flow makes it.
    `port`: the program's API port, the 6b program's by default (tests/camera has its own)."""
    port = hostnode.API_PORT if port is None else port
    for comp in ("http", "bluetooth", "assist_pipeline", "intent", "ffmpeg", "network"):
        if comp not in hass.config.components:
            mock_component(hass, comp)
    # The board's MAC is in every unique id. Read it from the program, as a config flow does.
    from aioesphomeapi import APIClient

    probe = APIClient("127.0.0.1", port, "")
    await probe.connect(login=True)
    mac = (await probe.device_info()).mac_address.lower()
    await probe.disconnect()
    hass.http = MagicMock()
    hass.http.async_register_static_paths = AsyncMock()
    entry = MockConfigEntry(
        domain="esphome",
        data={"host": "127.0.0.1", "port": port, "password": "", "noise_psk": ""},
        options={"allow_service_calls": False, "subscribe_logs": False},
        unique_id=mac,
        title=title,
    )
    entry.add_to_hass(hass)
    if not hasattr(hass, "_vcore_zc"):
        from zeroconf import Zeroconf

        hass._vcore_zc = MagicMock(spec=Zeroconf)  # noqa: SLF001
        patcher = patch(
            "homeassistant.components.zeroconf.async_get_instance",
            AsyncMock(return_value=hass._vcore_zc),  # noqa: SLF001
        )
        patcher.start()
        hass.bus.async_listen_once("homeassistant_final_write", lambda _e: patcher.stop())
        # The Bluetooth proxy is outside the contract, and the mocked bluetooth component
        # has no manager: the integration's call to forget a scanner is a no-op here.
        bt = patch("homeassistant.components.esphome.manager.bluetooth.async_remove_scanner")
        bt.start()
        hass.bus.async_listen_once("homeassistant_final_write", lambda _e: bt.stop())
    with (
        patch("homeassistant.components.esphome.ffmpeg_proxy.async_setup"),
        patch("homeassistant.components.esphome.assist_satellite.async_setup", AsyncMock()),
    ):
        assert await hass.config_entries.async_setup(entry.entry_id), "the esphome config entry did not set up"
    await wait_for(lambda: entry.runtime_data.available, 20, "the first connection to the host program")
    await hass.async_block_till_done()
    await asyncio.sleep(0.5)
    await hass.async_block_till_done()
    return entry
