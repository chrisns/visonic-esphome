#!/usr/bin/env python3
"""A stand-in for the host program that breaks a rule of the mock panel on purpose.

The runner's own control (finding M1 of the Phase 1 harness review): a `boot` run used to
pass on one log line, whatever the program did on the panel link. This program speaks the
record framing of the host serial adapter (docs/design/core-contracts.md section 11) to the
mock panel's UART port on 127.0.0.1, does one thing wrong, and then logs the line a boot run
waits for. The runner must fail it, and for the rule it broke.

    VCORE_PANEL_PORT=N rule_breaker.py            an acknowledgement with nothing to answer
    VCORE_BREAK=none rule_breaker.py              the same program, breaking nothing (it must pass)

The runner starts it with --program, inside net_fence. macOS drops DYLD_INSERT_LIBRARIES for
any program that starts through a system path such as /usr/bin/env, so test_runner.py does not
rely on the first line here: it hands the runner a wrapper that names the test's own Python.
It is never run against anything but the mock.
"""

from __future__ import annotations

import os
import socket
import sys
import time

REC_DATA, REC_BAUD = 0x01, 0x02
UNSOLICITED_ACK = bytes.fromhex("0d02fd0a")

def record(kind: int, payload: bytes) -> bytes:
    return bytes([kind]) + len(payload).to_bytes(2, "big") + payload


def main() -> int:
    port = int(os.environ["VCORE_PANEL_PORT"])
    what = os.environ.get("VCORE_BREAK", "ack")
    link = socket.create_connection(("127.0.0.1", port), timeout=5)
    link.sendall(record(REC_BAUD, (9600).to_bytes(4, "big")))  # the rate the mock panel starts at
    time.sleep(0.5)
    if what == "ack":
        link.sendall(record(REC_DATA, UNSOLICITED_ACK))
    time.sleep(0.5)
    print("rule breaker: boot self-test: PASS", flush=True)
    try:
        while True:  # stays up until the runner stops it, as the host program does
            time.sleep(0.2)
    except KeyboardInterrupt:
        return 0


if __name__ == "__main__":
    sys.exit(main())
