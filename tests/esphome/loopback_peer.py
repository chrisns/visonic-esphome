#!/usr/bin/env python3
"""The far end for the host link self-test: a serial peer and an HTTP stub, on 127.0.0.1 only.

    loopback_peer.py <serial port> <http port>

Serial port: speaks the host panel link framing (docs/design/core-contracts.md, "The host
panel link"): records of type(1) length(2, big-endian) payload. It notes every BAUD record
and answers the self-test's probe byte (0xA5) with the echo byte (0x5A).

HTTP port: reads a request up to the blank line, answers 200 and closes.

Every event is printed as one JSON line, so the caller can check what arrived. It runs until
it is killed. Standard library only. It binds 127.0.0.1 and nothing else.
"""

import asyncio
import json
import sys

HOST = "127.0.0.1"
RECORD_DATA = 0x01
RECORD_BAUD = 0x02
PROBE = 0xA5
ECHO = 0x5A


def say(**event):
    print(json.dumps(event), flush=True)


async def serial_peer(reader, writer):
    say(ch="serial", event="connected")
    try:
        while True:
            header = await reader.readexactly(3)
            kind, length = header[0], int.from_bytes(header[1:3], "big")
            payload = await reader.readexactly(length) if length else b""
            if kind == RECORD_BAUD and length == 4:
                say(ch="serial", event="baud", baud=int.from_bytes(payload, "big"))
            elif kind == RECORD_DATA:
                say(ch="serial", event="data", hex=payload.hex())
                if PROBE in payload:
                    writer.write(bytes([RECORD_DATA, 0, 1, ECHO]))
                    await writer.drain()
            else:
                say(ch="serial", event="unknown_record", kind=kind, length=length)
    except (asyncio.IncompleteReadError, ConnectionError):
        say(ch="serial", event="closed")
    finally:
        writer.close()


async def http_stub(reader, writer):
    try:
        request = await asyncio.wait_for(reader.readuntil(b"\r\n\r\n"), timeout=5)
        say(ch="https", event="request", first_line=request.split(b"\r\n", 1)[0].decode("ascii", "replace"),
            size=len(request))
        writer.write(b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok")
        await writer.drain()
    except (asyncio.IncompleteReadError, asyncio.TimeoutError, ConnectionError) as err:
        say(ch="https", event="error", error=type(err).__name__)
    finally:
        writer.close()


async def main(serial_port, http_port):
    servers = [
        await asyncio.start_server(serial_peer, HOST, serial_port),
        await asyncio.start_server(http_stub, HOST, http_port),
    ]
    say(ch="note", event="listening", host=HOST, serial_port=serial_port, http_port=http_port)
    await asyncio.gather(*(server.serve_forever() for server in servers))


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    try:
        asyncio.run(main(int(sys.argv[1]), int(sys.argv[2])))
    except KeyboardInterrupt:
        pass
