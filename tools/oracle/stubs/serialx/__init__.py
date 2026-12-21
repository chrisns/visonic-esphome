"""Stand-in for the `serialx` package, for the master oracle only.

pyvisonic's connection manager opens its serial port through `serialx`. This stub gives it a
port that lives on the virtual-time loop and leads to the mock panel. It is the seam that lets
the unmodified connection manager run its baud probe and its baud change with no real port.

Nothing here can open a device. A URL that the harness has not registered raises.

The names and call shapes follow what pyvisonic 4.1.6 uses
(third_party/pyvisonic-4.1.6/src/pyvisonic/client_connection_test.py:7-13, 146-171 and
client_manage_connection.py:9, 612-636). Only those are provided.
"""

from __future__ import annotations

import asyncio
from enum import Enum
from typing import Any, Protocol


class SerialException(Exception):
    """Raised for anything that a real port would fail on."""


class UnsupportedSetting(Exception):
    """Present because pyvisonic imports the name."""


class Parity(Enum):
    NONE = "N"
    EVEN = "E"
    ODD = "O"


class StopBits(Enum):
    ONE = 1
    TWO = 2


class PortBackend(Protocol):
    """What the harness registers for a URL. The backend owns timing and the far end."""

    def attach(self, transport: "BaseSerialTransport", baud: int) -> None: ...

    def detach(self) -> None: ...

    def master_write(self, data: bytes) -> None: ...

    def master_set_baud(self, baud: int) -> None: ...

    def master_tx_idle_delay(self) -> float: ...


# url -> backend. Filled by the harness before pyvisonic asks for the port.
PORTS: dict[str, PortBackend] = {}


def register_port(url: str, backend: PortBackend) -> None:
    PORTS[url] = backend


class BaseSerialTransport(asyncio.Transport):
    """A serial port on the virtual loop.

    pyvisonic checks `isinstance(transport, BaseSerialTransport)` before a baud change and
    asserts `isinstance(transport, asyncio.Transport)` in `connection_made`, so this one class
    is both.
    """

    def __init__(self, loop: asyncio.AbstractEventLoop, protocol: Any, backend: PortBackend, url: str, baudrate: int) -> None:
        super().__init__()
        self._loop = loop
        self._protocol = protocol
        self._backend = backend
        self._url = url
        self._baud = int(baudrate)
        self._closing = False
        self._closed = loop.create_future()
        self.writes = 0
        self.reconfigures = 0
        backend.attach(self, self._baud)

    # -- asyncio.Transport surface that pyvisonic touches
    def get_protocol(self) -> Any:
        return self._protocol

    def set_protocol(self, protocol: Any) -> None:
        self._protocol = protocol

    def is_closing(self) -> bool:
        return self._closing

    def write(self, data: Any) -> None:
        if self._closing:
            return
        self.writes += 1
        self._backend.master_write(bytes(data))

    def close(self) -> None:
        if self._closing:
            return
        self._closing = True
        self._backend.detach()
        self._loop.call_soon(self._finish_close)

    def abort(self) -> None:
        self.close()

    def _finish_close(self) -> None:
        try:
            self._protocol.connection_lost(None)
        finally:
            if not self._closed.done():
                self._closed.set_result(None)

    def get_extra_info(self, name: str, default: Any = None) -> Any:
        if name == "baudrate":
            return self._baud
        return default

    # -- serial extras
    @property
    def baudrate(self) -> int:
        return self._baud

    async def flush(self) -> None:
        """Return once every byte written so far has left the wire."""
        delay = self._backend.master_tx_idle_delay()
        if delay > 0:
            await asyncio.sleep(delay)

    async def reconfigure_port(self, *, baudrate: int, **_: Any) -> None:
        if self._closing:
            raise SerialException("port is closed")
        if int(baudrate) not in (9600, 38400):
            raise UnsupportedSetting(f"baud {baudrate}")
        self._baud = int(baudrate)
        self.reconfigures += 1
        self._backend.master_set_baud(self._baud)

    async def wait_closed(self) -> None:
        await self._closed

    # -- called by the backend
    def feed(self, data: bytes) -> None:
        """Bytes from the far end. Dropped once the port is closing, as a closed fd would."""
        if not self._closing:
            self._protocol.data_received(data)


async def create_serial_connection(
    loop: asyncio.AbstractEventLoop | None = None,
    protocol_factory: Any = None,
    url: str = "",
    baudrate: int = 9600,
    **_: Any,
) -> tuple[BaseSerialTransport, Any]:
    backend = PORTS.get(url)
    if backend is None:
        raise SerialException(f"serialx stub: no virtual port registered for {url!r}. Real ports cannot be opened here")
    if loop is None:
        loop = asyncio.get_running_loop()
    protocol = protocol_factory()
    transport = BaseSerialTransport(loop, protocol, backend, url, baudrate)
    protocol.connection_made(transport)
    return transport, protocol
