"""The strict mock panel (tools/mock_panel) on a virtual clock, driven line by line over
stdin and stdout by tests/phase5/cfg_mock.cpp, which runs the C++ config engine and the line
scheduler. The bytes the panel judges are the bytes the C++ wrote.

One command per line, times in microseconds since the start of the run:

    w <t_us> <hex>   the master wrote this frame at t_us (it reaches the panel at 38400 baud)
    r <t_us>         run the panel to t_us; answers `f <t_us_end> <hex>` per frame it sent, then `.`
    s                the panel's state: `s <status byte> <flags> <arm> <session> <installer>`
    a <mode>         arm from the keypad (home or away); `d` disarms
    m <addr> <hex>   poke the memory image; `p <addr> <n>` answers `p <hex>`
    v                `v <count>`, then one `x <rule> <detail>` line per violation, then `.`
    k                counts: `k <logins> <writes> <devices>`
    c <switch> <n>   set a fault switch of the mock (busy_next, ignore_login_next, ...)
    q                quit

The panel uses the firmware profile (docs/design/mock-panel.md section 3c), the settings map
of the reference tree (its path is the first argument), and is enrolled before the run
starts, as a PowerLink master would have done at its boot. Loopback is not used: pipes only.
With `--keep-start-rule` the rule start_login_max stays on for the whole run (see below).
"""

from __future__ import annotations

import heapq
import os
import sys
from typing import Any, Callable

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), os.pardir, os.pardir, "tools"))

from mock_panel import MockPanel, PanelConfig, TxFrame, wire  # noqa: E402

NS = 1_000_000_000


class _Handle:
    def __init__(self) -> None:
        self.cancelled = False

    def cancel(self) -> None:
        self.cancelled = True


class Sched:
    def __init__(self) -> None:
        self.t = 0
        self._q: list[tuple[int, int, _Handle, Callable[..., None], tuple[Any, ...]]] = []
        self._n = 0

    def now_ns(self) -> int:
        return self.t

    def call_at_ns(self, when_ns: int, fn: Callable[..., None], *args: Any) -> _Handle:
        h = _Handle()
        self._n += 1
        heapq.heappush(self._q, (max(when_ns, self.t), self._n, h, fn, args))
        return h

    def run_to(self, until: int) -> None:
        while self._q and self._q[0][0] <= until:
            when, _n, h, fn, args = heapq.heappop(self._q)
            self.t = when
            if not h.cancelled:
                fn(*args)
        self.t = max(self.t, until)


def main() -> int:
    map_dir = sys.argv[1] if len(sys.argv) > 1 and not sys.argv[1].startswith("--") else ""
    cfg = PanelConfig().firmware()
    cfg.settings_map_dir = map_dir
    cfg.exit_delay_s = 2
    sched = Sched()
    out: list[TxFrame] = []
    panel = MockPanel(sched, cfg, on_tx=out.append)
    baud = cfg.baud
    master_free = 0

    def master_write(t_ns: int, data: bytes) -> None:
        nonlocal master_free
        start = max(t_ns, master_free)
        end = start + len(data) * wire.byte_ns(baud)
        master_free = end
        sched.call_at_ns(end, panel.rx_bytes, data, baud, start, end)

    # Enrolled before the run, as the master's boot would have left it.
    master_write(0, wire.frame(bytes.fromhex("ab 0a 00 00" + cfg.download_code + "00 00 00 00 00 43"), True))
    sched.run_to(NS)
    out.clear()
    if not panel.enrolled:
        sys.stdout.write("! the master's enrol was not taken\n")
        return 1
    # The rule start_login_max counts the logins of one start of the master, from its port
    # opening to its enrol (docs/design/mock-panel.md, R11). Since the integration the mock
    # stops counting at the enrol, so the rule stays on for the whole run; login_budget
    # (thirty in any hour) judges every login. --keep-start-rule is kept and changes nothing.
    t0 = NS  # the C++ clock's zero is one second into the panel's life

    for line in sys.stdin:
        parts = line.split()
        if not parts:
            continue
        cmd = parts[0]
        if cmd == "w":
            sched.run_to(t0 + int(parts[1]) * 1000)
            master_write(t0 + int(parts[1]) * 1000, bytes.fromhex(parts[2]))
            continue  # no answer: the next `r` carries what follows
        if cmd == "r":
            sched.run_to(t0 + int(parts[1]) * 1000)
            for f in out:
                sys.stdout.write(f"f {(f.end_ns - t0) // 1000} {f.data.hex()}\n")
            out.clear()
            sys.stdout.write(".\n")
        elif cmd == "s":
            snap = panel.snapshot()
            sys.stdout.write(f"s {panel.status_byte()} {panel._flags()} {snap['arm']} {snap['session']} {int(snap['installer'])}\n")
        elif cmd == "a":
            panel.keypad_arm(parts[1])
            sys.stdout.write("ok\n")
        elif cmd == "d":
            panel.keypad_disarm()
            sys.stdout.write("ok\n")
        elif cmd == "m":
            data = bytes.fromhex(parts[2])
            panel.memory[int(parts[1]):int(parts[1]) + len(data)] = data
            sys.stdout.write("ok\n")
        elif cmd == "p":
            addr, n = int(parts[1]), int(parts[2])
            sys.stdout.write(f"p {bytes(panel.memory[addr:addr + n]).hex()}\n")
        elif cmd == "v":
            sys.stdout.write(f"v {len(panel.violations)}\n")
            for v in panel.violation_log:
                detail = str(v.get("detail", "")).replace("\n", " ")
                sys.stdout.write(f"x {v['rule']} {detail}\n")
            sys.stdout.write(".\n")
        elif cmd == "k":
            logins = sum(1 for c in panel.commands if c["what"] == "login")
            writes = sum(1 for c in panel.commands if c["what"] == "write")
            devices = sum(1 for c in panel.commands if c["what"] == "device")
            sys.stdout.write(f"k {logins} {writes} {devices}\n")
        elif cmd == "c":
            # A fault switch of the mock, by name (docs/design/mock-panel.md section 3): an integer.
            if not hasattr(cfg, parts[1]):
                sys.stdout.write(f"? {parts[1]}\n")
            else:
                setattr(cfg, parts[1], int(parts[2]))
                sys.stdout.write("ok\n")
        elif cmd == "q":
            return 0
        else:
            sys.stdout.write(f"? {cmd}\n")
        sys.stdout.flush()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
