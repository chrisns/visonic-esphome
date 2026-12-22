"""A small Home Assistant client: the websocket API and the REST API, standard library only.

The websocket side is RFC 6455 as far as Home Assistant needs it: text frames, 16 and 64 bit
lengths, the client's mask, continuation frames, ping and close. The REST side is urllib.
The token is read from a file and never printed.
"""

from __future__ import annotations

import base64
import json
import os
import socket
import ssl
import struct
import urllib.error
import urllib.request
from urllib.parse import urlsplit


class HassError(Exception):
    """A command Home Assistant refused, with its code and message."""

    def __init__(self, code: str, message: str):
        super().__init__(f"{code}: {message}")
        self.code = code
        self.message = message


def read_token(path: str) -> str:
    with open(path, encoding="utf-8") as f:
        token = f.read().strip()
    if not token or "\n" in token:
        raise SystemExit("migrate: the token file must hold one line")
    return token


def send_frame(sock: socket.socket, opcode: int, payload: bytes, mask: bool) -> None:
    head = bytes([0x80 | opcode])
    size = len(payload)
    bit = 0x80 if mask else 0
    if size < 126:
        head += bytes([bit | size])
    elif size < 1 << 16:
        head += bytes([bit | 126]) + struct.pack("!H", size)
    else:
        head += bytes([bit | 127]) + struct.pack("!Q", size)
    if mask:
        key = os.urandom(4)
        payload = bytes(b ^ key[i % 4] for i, b in enumerate(payload))
        head += key
    sock.sendall(head + payload)


def _exact(sock: socket.socket, n: int) -> bytes:
    out = b""
    while len(out) < n:
        chunk = sock.recv(n - len(out))
        if not chunk:
            raise ConnectionError("the websocket closed")
        out += chunk
    return out


def recv_frame(sock: socket.socket) -> tuple[int, bool, bytes]:
    """(opcode, fin, payload), unmasked."""
    b0, b1 = _exact(sock, 2)
    size = b1 & 0x7F
    if size == 126:
        size = struct.unpack("!H", _exact(sock, 2))[0]
    elif size == 127:
        size = struct.unpack("!Q", _exact(sock, 8))[0]
    key = _exact(sock, 4) if b1 & 0x80 else None
    payload = _exact(sock, size)
    if key:
        payload = bytes(b ^ key[i % 4] for i, b in enumerate(payload))
    return b0 & 0x0F, bool(b0 & 0x80), payload


def recv_message(sock: socket.socket, mask_replies: bool) -> str | None:
    """One whole text message; None when the peer closed."""
    parts: list[bytes] = []
    while True:
        opcode, fin, payload = recv_frame(sock)
        if opcode == 0x8:
            return None
        if opcode == 0x9:
            send_frame(sock, 0xA, payload, mask_replies)
            continue
        if opcode == 0xA:
            continue
        parts.append(payload)
        if fin:
            return b"".join(parts).decode("utf-8")


class Hass:
    """One authenticated websocket connection and the REST API of the same instance."""

    def __init__(self, url: str, token: str, timeout: float = 30.0):
        parts = urlsplit(url.rstrip("/"))
        if parts.scheme not in ("http", "https") or not parts.hostname:
            raise SystemExit("migrate: --url must be http://host:port or https://host")
        self.base = f"{parts.scheme}://{parts.netloc}"
        self.token = token
        self.timeout = timeout
        port = parts.port or (443 if parts.scheme == "https" else 80)
        sock = socket.create_connection((parts.hostname, port), timeout=timeout)
        if parts.scheme == "https":
            context = ssl.create_default_context()
            context.minimum_version = ssl.TLSVersion.TLSv1_2  # the token goes over this link
            sock = context.wrap_socket(sock, server_hostname=parts.hostname)
        key = base64.b64encode(os.urandom(16)).decode()
        sock.sendall((f"GET /api/websocket HTTP/1.1\r\nHost: {parts.netloc}\r\nUpgrade: websocket\r\n"
                      f"Connection: Upgrade\r\nSec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n").encode())
        head = b""
        while b"\r\n\r\n" not in head:
            chunk = sock.recv(1)
            if not chunk:
                raise ConnectionError("no websocket handshake")
            head += chunk
        if b" 101 " not in head.split(b"\r\n", 1)[0]:
            raise ConnectionError("the websocket upgrade was refused")
        self.sock = sock
        self.next_id = 1
        hello = self._recv()
        if hello.get("type") != "auth_required":
            raise ConnectionError("no auth_required")
        self._send({"type": "auth", "access_token": token})
        answer = self._recv()
        if answer.get("type") != "auth_ok":
            sock.close()
            raise SystemExit("migrate: Home Assistant refused the token")

    def _send(self, message: dict) -> None:
        send_frame(self.sock, 0x1, json.dumps(message).encode(), mask=True)

    def _recv(self) -> dict:
        text = recv_message(self.sock, mask_replies=True)
        if text is None:
            raise ConnectionError("the websocket closed")
        return json.loads(text)

    def ws(self, message: dict):
        """Send one command, wait for its result; raise HassError when it failed."""
        message = dict(message, id=self.next_id)
        self.next_id += 1
        self._send(message)
        while True:
            answer = self._recv()
            if answer.get("id") == message["id"] and answer.get("type") == "result":
                break
        if not answer.get("success"):
            error = answer.get("error") or {}
            raise HassError(error.get("code", "unknown"), error.get("message", ""))
        return answer.get("result")

    def rest(self, method: str, path: str, body=None):
        """(status, the decoded JSON or None)."""
        data = json.dumps(body).encode() if body is not None else None
        request = urllib.request.Request(self.base + path, data=data, method=method)
        request.add_header("Authorization", f"Bearer {self.token}")
        if data is not None:
            request.add_header("Content-Type", "application/json")
        try:
            with urllib.request.urlopen(request, timeout=self.timeout) as response:
                raw = response.read()
                return response.status, (json.loads(raw) if raw else None)
        except urllib.error.HTTPError as err:
            raw = err.read()
            try:
                return err.code, json.loads(raw)
            except ValueError:
                return err.code, None

    def close(self) -> None:
        try:
            send_frame(self.sock, 0x8, b"", mask=True)
        except OSError:
            pass
        self.sock.close()
