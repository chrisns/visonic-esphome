#!/usr/bin/env python3
"""A tiny TCP peer on 127.0.0.1 for the test of the TCP client adapter (driver.cpp).

Standard library only. It listens on five ports that the system picks, one per behaviour,
and prints them as one JSON line when all are ready:

    echo    sends back every byte it gets
    slow    reads nothing for 1 s, so the client's sends back up, then echoes
    close   reads 1000 bytes, then closes in good order without a word
    reset   reads 1000 bytes, then resets the connection
    hang    bound and not listening: a connect to it is never answered
    dead    a port that was open and is closed again: a connect to it is refused

It binds 127.0.0.1 and nothing else, and it never opens a connection of its own. It stops
when its standard input closes, so it cannot outlive the script that started it.
"""

from __future__ import annotations

import json
import socket
import struct
import sys
import threading
import time

LOOPBACK = "127.0.0.1"


def listener() -> socket.socket:
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind((LOOPBACK, 0))
    sock.listen(8)
    return sock


def echo(conn: socket.socket, wait: float) -> None:
    if wait:
        time.sleep(wait)
    while data := conn.recv(65536):
        conn.sendall(data)


def take(conn: socket.socket, count: int) -> None:
    got = 0
    while got < count:
        data = conn.recv(count - got)
        if not data:
            return
        got += len(data)


def serve(sock: socket.socket, mode: str) -> None:
    while True:
        try:
            conn, _ = sock.accept()
        except OSError:
            return
        try:
            if mode == "echo":
                echo(conn, 0)
            elif mode == "slow":
                echo(conn, 1.0)
            elif mode == "close":
                take(conn, 1000)
            elif mode == "reset":
                take(conn, 1000)
                # Linger on, zero seconds: the close sends a reset, not an orderly end.
                conn.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
        except OSError:
            pass
        finally:
            conn.close()


def main() -> int:
    ports = {}
    for mode in ("echo", "slow", "close", "reset"):
        sock = listener()
        ports[mode] = sock.getsockname()[1]
        threading.Thread(target=serve, args=(sock, mode), daemon=True).start()
    hang = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    hang.bind((LOOPBACK, 0))  # never listens
    ports["hang"] = hang.getsockname()[1]
    dead = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    dead.bind((LOOPBACK, 0))
    ports["dead"] = dead.getsockname()[1]
    dead.close()
    print(json.dumps(ports), flush=True)
    sys.stdin.read()  # until the starter goes away or closes our input
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
