#!/usr/bin/env python3
"""A plain TCP listener on 127.0.0.1 that carries each connection to the mock cloud's HTTPS
port inside TLS.

Why it exists: the host build's HTTPS worker has a stand-in transport that speaks plain
TCP (the real one, esp-tls, only exists on the device), and the mock cloud's HTTPS port
speaks TLS. This shim is the piece between them for end-to-end runs on a host:

    host firmware --plain TCP--> shim --TLS--> mock cloud (HTTPS)

It does the TLS handshake as a client that verifies nothing and sends no server name,
which is what the reference client does. It changes no byte of the request or the reply.
So the mock cloud sees, and judges, exactly the bytes the firmware's worker sent.

What follows from that for a test: when the mock cloud starts its handshake late or holds
its reply back, the firmware's worker is held in its own blocking receive for that long.
The firmware's worker thread, its job hand-over and its time limits are exercised. The
firmware's TLS is not: there is none in a host build.

One thread carries everything (asyncio). An earlier form gave each connection two threads,
one for each direction, on one TLS object. Once in about ten runs the request then never
reached the mock: the write of the request and the read of what a TLS 1.3 server sends
right after the handshake met on that one object.

Loopback only, in code: it listens on 127.0.0.1 and dials 127.0.0.1 and nothing else.
Standard library only. It prints one JSON line with its port when it is ready, and it
ends when its standard input closes or it gets SIGTERM.

    tls_shim.py --to-port 50124 [--port 0]
"""

from __future__ import annotations

import argparse
import asyncio
import contextlib
import json
import os
import signal
import ssl
import sys
import threading
import time

LOOPBACK = "127.0.0.1"
HANDSHAKE_TIMEOUT = 300.0  # the mock may start its handshake very late on purpose


def log(**fields) -> None:
    print(json.dumps({"t_ms": int(time.monotonic() * 1000), **fields}), file=sys.stderr, flush=True)


async def pump(reader: asyncio.StreamReader, writer: asyncio.StreamWriter, counts: dict, key: str) -> None:
    """Bytes one way until that side ends, then tell the other side that it has."""
    with contextlib.suppress(OSError, ssl.SSLError, asyncio.IncompleteReadError):
        while data := await reader.read(16384):
            writer.write(data)
            await writer.drain()
            counts[key] += len(data)
    with contextlib.suppress(OSError, ssl.SSLError, RuntimeError):
        writer.close()


async def carry(plain_reader: asyncio.StreamReader, plain_writer: asyncio.StreamWriter, to_port: int, number: int) -> None:
    """One connection: handshake with the mock, then bytes both ways until either end closes."""
    started = time.monotonic()
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    context.check_hostname = False
    context.verify_mode = ssl.CERT_NONE  # as the reference client: the certificate names nothing dialled
    try:
        # An empty server name: none is sent. The mock answers 405 to a name that is not the address dialled.
        tls_reader, tls_writer = await asyncio.open_connection(LOOPBACK, to_port, ssl=context, server_hostname="",
                                                               ssl_handshake_timeout=HANDSHAKE_TIMEOUT)
    except (OSError, ssl.SSLError, asyncio.TimeoutError) as err:
        log(conn=number, event="handshake_failed", error=str(err) or type(err).__name__, after_ms=int((time.monotonic() - started) * 1000))
        plain_writer.close()
        return
    version = tls_writer.get_extra_info("ssl_object").version()
    log(conn=number, event="handshake", version=version, after_ms=int((time.monotonic() - started) * 1000))
    counts = {"up": 0, "down": 0}
    # When the cloud has answered and closed, the firmware's end is closed too: that is how
    # its worker sees the end of the reply. When the firmware goes first, so does the cloud's end.
    await asyncio.gather(pump(plain_reader, tls_writer, counts, "up"), pump(tls_reader, plain_writer, counts, "down"))
    log(conn=number, event="closed", up=counts["up"], down=counts["down"], after_ms=int((time.monotonic() - started) * 1000))


async def serve(to_port: int, port: int) -> None:
    number = 0

    async def accepted(reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        nonlocal number
        number += 1
        await carry(reader, writer, to_port, number)

    server = await asyncio.start_server(accepted, LOOPBACK, port)  # loopback and nothing else
    listening = server.sockets[0].getsockname()[1]
    print(json.dumps({"tls_shim": 1, "host": LOOPBACK, "port": listening, "to_port": to_port}), flush=True)
    stop = asyncio.Event()
    loop = asyncio.get_running_loop()
    loop.add_signal_handler(signal.SIGTERM, stop.set)
    # The end of standard input is the starter going away, or telling us to end. A thread of
    # its own waits for that, so that nothing in the event loop has to wait for the thread.
    # (It reads the descriptor itself: a buffered read that is still waiting when the
    # program ends would stop the interpreter from shutting down in good order.)
    def input_ended() -> None:
        with contextlib.suppress(OSError):
            while os.read(0, 4096):
                pass
        loop.call_soon_threadsafe(stop.set)

    threading.Thread(target=input_ended, daemon=True).start()
    await stop.wait()
    server.close()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--to-port", type=int, required=True, help="the mock cloud's HTTPS port on 127.0.0.1")
    parser.add_argument("--port", type=int, default=0, help="the port to listen on, 0 picks a free one")
    args = parser.parse_args()
    with contextlib.suppress(KeyboardInterrupt):
        asyncio.run(serve(args.to_port, args.port))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
