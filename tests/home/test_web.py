"""The board's own page (hm_web.*): who gets in, and what a listener can do with what they heard.

  test_web.py <fake_home binary>
"""

import asyncio
import os
import socket
import sys
import tempfile
import time

from test_hap import PASSWORD, Home
from web_client import Web


async def main(binary):
    home = await Home(binary, os.path.join(tempfile.mkdtemp(), "identity")).start()
    await asyncio.to_thread(checks, home)
    assert "web arm {\"mode\": \"home\"}" in home.lines and not any("evil" in x for x in home.lines), home.lines
    await home.stop()
    print("web: ok")


def checks(home):
    w = Web(home.web)
    status, page = w.raw("GET", "/")
    assert status == 200 and b"<title>Alarm" in page and PASSWORD.encode() not in page
    # Unsigned, or signed by nobody: nothing.
    for path in ("state", "arm", "nothing"):
        assert w.raw("POST", f"/api/{path}", b"{}")[0] == 401
    assert w.raw("POST", "/api/arm", b"{}", {"X-Visonic-Auth": "::"})[0] == 401
    assert w.raw("GET", "/etc/passwd")[0] == 404
    assert w.login("wrong password 1") == 401
    assert w.login(PASSWORD) == 200
    # A login that was heard does not work again.
    assert w.raw("POST", "/api/login", w.sent)[0] == 401
    assert w.login(PASSWORD, nonce="0" * 32) == 401

    assert w.call("state")[1]["mode"] == "disarmed"
    assert w.call("arm", mode="home") == (200, {"ok": True})
    # A request that was heard: again, changed, on another path, or with a later number.
    body = b'{"mode": "home"}'
    headers = w.sign("POST", "/api/arm", body)
    assert w.raw("POST", "/api/arm", body, headers)[0] == 200
    assert w.raw("POST", "/api/arm", body, headers)[0] == 401
    headers = w.sign("POST", "/api/arm", body)
    assert w.raw("POST", "/api/arm", b'{"mode": "evil"}', headers)[0] == 401
    assert w.raw("POST", "/api/evil", body, headers)[0] == 401
    assert w.raw("GET", "/api/arm", body, headers)[0] == 401
    sid, n, tag = headers["X-Visonic-Auth"].split(":")
    assert w.raw("POST", "/api/arm", body, {"X-Visonic-Auth": f"{sid}:{int(n) + 1}:{tag}"})[0] == 401
    assert w.call("arm", mode="home")[0] == 200
    assert w.raw("POST", "/api/arm", b"x" * 1100, w.sign("POST", "/api/arm", b"x" * 1100))[0] == 413

    # Somebody who asks and goes away does not block the next one.
    assert w.picture(6)[0] == 404
    slow = Web(home.web, timeout=0.5)
    slow.login(PASSWORD)
    try:
        slow.call("slow")
        raise SystemExit("slow answered")
    except TimeoutError:
        pass
    time.sleep(0.2)
    assert w.call("state")[0] == 200
    # Three clients that say nothing hold every place only for a while; junk is dropped.
    with socket.create_connection(("127.0.0.1", home.web)) as s:
        s.sendall(b"\0\0\r\n\r\n")
        assert s.recv(10) == b""
    assert w.call("sign_out")[0] == 200
    assert w.raw("POST", "/api/state", b"{}", w.sign("POST", "/api/state", b"{}"))[0] == 401

    # Guessing gets slow.
    got = [w.login(f"guess number {i}") for i in range(7)]
    assert got == [401] * 5 + [429] * 2, got
    assert w.login(PASSWORD) == 429


if __name__ == "__main__":
    asyncio.run(asyncio.wait_for(main(sys.argv[1]), 60))
