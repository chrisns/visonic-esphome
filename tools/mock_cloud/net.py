"""Loopback socket helpers shared by both channels."""
from __future__ import annotations

import asyncio
import contextlib
import socket
import ssl
import struct

from .config import require_loopback


def make_listener(host: str, port: int, listen: bool = True) -> tuple[socket.socket | None, int]:
    """A listening loopback socket and its port.

    listen=False finds a port, then closes the socket again: nothing listens there, so a dial
    is refused. That is the 'refuse the connection' mode.
    """
    require_loopback(host)
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind((host, port))
    port = sock.getsockname()[1]
    if not listen:
        sock.close()
        return None, port
    sock.listen(64)
    sock.setblocking(False)
    return sock, port


def reset_socket(sock: socket.socket) -> None:
    """Close with a TCP reset, not an orderly close."""
    with contextlib.suppress(OSError):
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
    with contextlib.suppress(OSError):
        sock.close()


def reset_writer(writer: asyncio.StreamWriter) -> None:
    sock = writer.get_extra_info("socket")
    if sock is not None:
        with contextlib.suppress(OSError):
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
    writer.transport.abort()


async def open_stream(sock: socket.socket, ctx: ssl.SSLContext | None = None, handshake_timeout: float = 60.0,
                      limit: int = 1 << 16) -> tuple[asyncio.StreamReader, asyncio.StreamWriter]:
    """Wrap an accepted socket as streams, with a server-side TLS handshake when ctx is given."""
    loop = asyncio.get_running_loop()
    reader = asyncio.StreamReader(limit=limit, loop=loop)
    protocol = asyncio.StreamReaderProtocol(reader, loop=loop)
    kwargs = {"ssl": ctx, "ssl_handshake_timeout": handshake_timeout} if ctx is not None else {}
    fd = sock.fileno()
    try:
        transport, _ = await loop.connect_accepted_socket(lambda: protocol, sock, **kwargs)
    except BaseException:
        retire_orphans(loop, fd)
        raise
    return reader, asyncio.StreamWriter(transport, protocol, reader, loop)


def retire_orphans(loop: asyncio.AbstractEventLoop, fd: int | None = None) -> None:
    """Forget transports the event loop registered but never handed back.

    When a peer resets a connection before asyncio has wrapped the socket, the transport's
    constructor fails (macOS refuses TCP_NODELAY on a reset socket with EINVAL). By then the
    transport is already in the loop's table of descriptors, and nothing removes it. Python
    3.15 also closes the socket at once, so the next socket can get the same number and the
    loop refuses it: "File descriptor N is used by transport". Python 3.14 leaves the socket
    open, and our callers close it themselves, with the same result.

    Call this straight after a failed wrap, with no await in between, so that the number has
    not been given to another socket yet. It drops the transport registered on `fd`, and any
    live transport whose socket is already closed. Each one is marked closed as well, so a
    late close() or abort() on it does nothing to a descriptor that now belongs to someone else.
    Loops without the table (not selector loops) are left alone.
    """
    table = getattr(loop, "_transports", None)
    if table is None:
        return
    for key, transport in list(table.items()):
        if transport.is_closing():
            continue
        sock = getattr(transport, "_sock", None)
        if key != fd and (sock is None or sock.fileno() != -1):
            continue
        table.pop(key, None)
        transport._closing = True  # noqa: SLF001
        transport._conn_lost = max(1, getattr(transport, "_conn_lost", 0))  # noqa: SLF001


async def close_writer(writer: asyncio.StreamWriter, wait: float = 1.0) -> None:
    """Close in good order, and abort the transport when that does not finish within `wait`.

    A TLS close waits for the peer's close_notify. A peer that never answers keeps the
    transport alive for the loop's full shutdown timeout. The caller then closes the raw
    socket, and a live transport would be left holding a closed descriptor number. The next
    socket that gets that number fails in the event loop with "is used by transport". An
    abort ends the transport and its hold on the descriptor at once.
    """
    done = False
    try:
        with contextlib.suppress(Exception):
            writer.close()
        with contextlib.suppress(Exception):
            await asyncio.wait_for(writer.wait_closed(), wait)
            done = True
    finally:
        if not done:
            with contextlib.suppress(Exception):
                writer.transport.abort()
