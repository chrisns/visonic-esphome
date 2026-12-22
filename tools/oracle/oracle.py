"""Command line of the master oracle.

    oracle.py list
    oracle.py run NAME [--out FILE] [--log FILE]
    oracle.py check [NAME ...] [--all]        run twice in fresh processes and compare
    oracle.py record [NAME ...] [--all]       check, then write tests/scenarios/NAME.jsonl and the table of what is not copied
    oracle.py verify [--against DIR]          run every scenario afresh and compare with the committed traces, byte for byte
    oracle.py pinned                          the pyvisonic source the oracle imports is the source inside the pinned wheel
    oracle.py sensitivity [NAME ...] [--all]  start offsets and the reversed tie rule
    oracle.py attribute [NAME ...] [--all]    which strict rule of the mock changes the master's frames
    oracle.py selftest                        determinism, hash seeds, a second Python, a negative control
    oracle.py inventory [FILE ...]            states and frame classes the recorded traces exercised
    oracle.py stats [FILE ...]                acknowledgement lateness and gaps in the recorded traces
    oracle.py show FILE [--frames]            a trace as text for a person

Use run.sh, which picks the interpreter. Exit 0 means everything asked for passed.
"""

from __future__ import annotations

import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
SCENARIO_DIR = os.path.join(ROOT, "tests", "scenarios")


def _worker(argv: list[str]) -> int:
    """Run one scenario in this process. Importing the harness pins the process first."""
    import argparse

    sys.path.insert(0, HERE)
    import harness  # noqa: PLC0415

    ap = argparse.ArgumentParser(prog="oracle.py run")
    ap.add_argument("name", choices=sorted(harness.SCENARIOS))
    ap.add_argument("--out", default=None)
    ap.add_argument("--log", default=None, help="pyvisonic's debug log with virtual time stamps")
    ap.add_argument("--disable", default="", help="negative control: leave out a patch (clock, order, random)")
    ap.add_argument("--start-offset-us", type=int, default=0)
    ap.add_argument("--chunked", action="store_true", help="deliver panel frames to the master in two pieces")
    ap.add_argument("--set", action="append", default=[], metavar="SWITCH=VALUE", help="override a panel switch (not for recorded traces)")
    args = ap.parse_args(argv)
    out = args.out or os.path.join(_tmp(), f"{args.name}.jsonl")
    disable = frozenset(x for x in args.disable.split(",") if x)
    overrides = {}
    for pair in args.set:
        key, _eq, text = pair.partition("=")
        overrides[key] = {"True": True, "False": False}.get(text, text)
        if isinstance(overrides[key], str):
            try:
                overrides[key] = float(text) if "." in text else int(text)
            except ValueError:
                pass
    return harness.OracleRun(args.name, out, args.log, disable, args.start_offset_us, args.chunked, overrides).run()


def _tmp() -> str:
    path = os.environ.get("ORACLE_TMP") or os.path.join(HERE, "out")
    os.makedirs(path, exist_ok=True)
    return path


def _names(argv: list[str]) -> list[str]:
    sys.path.insert(0, HERE)
    sys.path.insert(0, os.path.join(ROOT, "tools"))
    from scenarios import SCENARIOS  # noqa: PLC0415

    if "--all" in argv or not [a for a in argv if not a.startswith("-")]:
        return list(SCENARIOS)
    names = [a for a in argv if not a.startswith("-")]
    for n in names:
        if n not in SCENARIOS:
            raise SystemExit(f"unknown scenario {n!r}")
    return names


def _file_name(name: str) -> str:
    """mo_NN_name.jsonl, numbered in the order of scenarios.py. The other packages use ls_ and fs_."""
    sys.path.insert(0, HERE)
    from scenarios import SCENARIOS  # noqa: PLC0415

    return f"mo_{list(SCENARIOS).index(name) + 1:02d}_{name}.jsonl"


def _spawn(name: str, out: str, extra: list[str] | None = None, env: dict[str, str] | None = None) -> int:
    import subprocess

    cmd = [sys.executable, "-B", os.path.abspath(__file__), "run", name, "--out", out, *(extra or [])]
    return subprocess.run(cmd, env={**os.environ, **(env or {})}, check=False).returncode


def _same(a: str, b: str) -> bool:
    with open(a, "rb") as fa, open(b, "rb") as fb:
        return fa.read() == fb.read()


def _master_frames(path: str) -> list[tuple[int, str]]:
    import json

    out = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            o = json.loads(line)
            if o.get("ch") == "panel" and o.get("dir") == "tx" and "hex" in o:
                out.append((o["t_us"], o["hex"]))
    return out


def check(names: list[str], keep: bool = False) -> int:
    bad = 0
    for name in names:
        a, b = os.path.join(_tmp(), f"{name}.a.jsonl"), os.path.join(_tmp(), f"{name}.b.jsonl")
        ra, rb = _spawn(name, a), _spawn(name, b)
        same = _same(a, b)
        ok = ra == 0 and rb == 0 and same
        print(f"{'ok  ' if ok else 'FAIL'} {name}: exit {ra}/{rb}, {'identical' if same else 'DIFFERENT'}")
        bad += 0 if ok else 1
        if not keep:
            os.remove(b)
    return 1 if bad else 0


TABLE = os.path.join(SCENARIO_DIR, "parity", "not_copied.jsonl")
# Settings of the environment that change a run. A committed trace is never made with one of them.
OVERRIDES = ("ORACLE_TIE", "ORACLE_EXACT_TIME", "ORACLE_HASHSEED", "PYTHONHASHSEED")


def _plain_environment(what: str) -> None:
    """Refuse to record or verify with a setting that would make another trace than the committed ones."""
    odd = [name for name in OVERRIDES if os.environ.get(name) not in (None, "0" if name.endswith("HASHSEED") else "1" if name == "ORACLE_EXACT_TIME" else None)]
    if odd:
        raise SystemExit(f"{what}: {', '.join(odd)} is set. A committed trace is made with the defaults only: unset it")


def _committed_traces(folder: str) -> list[str]:
    import glob

    return sorted(glob.glob(os.path.join(folder, "mo_*.jsonl")))


def _write_table(folder: str, out: str) -> None:
    sys.path.insert(0, HERE)
    sys.path.insert(0, os.path.join(ROOT, "tools"))
    import not_copied  # noqa: PLC0415

    not_copied.write_table(_committed_traces(folder), out)


def record(names: list[str]) -> int:
    import shutil

    _plain_environment("record")
    os.makedirs(SCENARIO_DIR, exist_ok=True)
    bad = 0
    for name in names:
        if check([name], keep=False):
            bad += 1
            continue
        shutil.copyfile(os.path.join(_tmp(), f"{name}.a.jsonl"), os.path.join(SCENARIO_DIR, _file_name(name)))
    if not bad:
        _write_table(SCENARIO_DIR, TABLE)
    return 1 if bad else 0


def verify(against: str | None = None) -> int:
    """Every scenario, run afresh, must give the committed trace byte for byte, and the table
    of what is not copied must follow from those traces.

    `check` and `record` compare two fresh runs with each other. That says the oracle is
    deterministic. It does not say that the files in tests/scenarios are what the oracle
    and the mock panel produce today: a rule added to the mock, or a scenario edited, leaves
    them stale. This does.
    """
    import shutil
    import tempfile

    _plain_environment("verify")
    committed = against or SCENARIO_DIR
    names = _names(["--all"])
    fresh = tempfile.mkdtemp(prefix="oracle-verify-", dir=_tmp())
    bad: list[str] = []
    try:
        for name in names:
            out = os.path.join(fresh, _file_name(name))
            code = _spawn(name, out)
            have = os.path.join(committed, _file_name(name))
            if code != 0:
                bad.append(f"{name}: the run ended with exit {code}")
            elif not os.path.exists(have):
                bad.append(f"{name}: no committed trace {_file_name(name)}")
            elif not _same(out, have):
                bad.append(f"{name}: the fresh trace differs from the committed {_file_name(name)}")
        wanted = {_file_name(name) for name in names}
        for path in _committed_traces(committed):
            if os.path.basename(path) not in wanted:
                bad.append(f"{os.path.basename(path)}: a committed trace with no scenario")
        table = os.path.join(fresh, "not_copied.jsonl")
        _write_table(fresh, table)
        have = os.path.join(committed, "parity", "not_copied.jsonl")
        if not os.path.exists(have) or not _same(table, have):
            bad.append("parity/not_copied.jsonl does not follow from the traces: record again")
    finally:
        shutil.rmtree(fresh, ignore_errors=True)
    for line in bad:
        print(f"FAIL {line}")
    print(f"oracle verify: {len(names) - len([b for b in bad if not b.startswith('parity')])} of {len(names)} traces regenerate byte for byte"
          + ("" if bad else ", and the table of what is not copied follows from them"))
    return 1 if bad else 0


def pinned() -> int:
    """The oracle imports third_party/pyvisonic-4.1.6/src. The checksum that is kept is of the
    wheel beside it. This ties the two: the wheel has that checksum, and every Python file of
    the package in the wheel is the same bytes as the file the oracle imports."""
    import hashlib
    import zipfile

    base = os.path.join(ROOT, "third_party", "pyvisonic-4.1.6")
    bad: list[str] = []
    with open(os.path.join(base, "SHA256SUMS"), encoding="utf-8") as f:
        sums = dict(reversed(line.split()) for line in f if line.strip())
    wheels = [name for name in sums if name.endswith(".whl")]
    if len(wheels) != 1:
        raise SystemExit("pinned: SHA256SUMS must name exactly one wheel")
    wheel = os.path.join(base, wheels[0])
    with open(wheel, "rb") as f:
        if hashlib.sha256(f.read()).hexdigest() != sums[wheels[0]]:
            bad.append(f"{wheels[0]} does not have the checksum in SHA256SUMS")
    seen = 0
    with zipfile.ZipFile(wheel) as z:
        inside = {name: z.read(name) for name in z.namelist() if name.startswith("pyvisonic/") and not name.endswith("/")}
    src = os.path.join(base, "src", "pyvisonic")
    on_disk = {f"pyvisonic/{os.path.relpath(os.path.join(d, name), src)}" for d, _dirs, names in os.walk(src) for name in names
               if "__pycache__" not in d and not name.endswith(".pyc")}
    for name in sorted(set(inside) | on_disk):
        seen += 1
        path = os.path.join(base, "src", name)
        if name not in inside:
            bad.append(f"{name} is imported by the oracle and is not in the wheel")
        elif name not in on_disk:
            bad.append(f"{name} is in the wheel and not under src/")
        else:
            with open(path, "rb") as f:
                if f.read() != inside[name]:
                    bad.append(f"{name} under src/ differs from the wheel")
    for line in bad:
        print(f"FAIL {line}")
    print(f"oracle pinned: {seen - len(bad)} of {seen} files under src/ are the files of the wheel whose checksum is kept")
    return 1 if bad or seen < 30 else 0


def sensitivity(names: list[str]) -> int:
    """Two diagnostics for knife-edges. Neither is a pass or fail test: the output is a table."""
    print("scenario | master frames | moved by a 137 us later start | moved by a 3.3 ms later start | moved under the reversed tie rule | largest move ms | bytes and order same")
    for name in names:
        base = os.path.join(_tmp(), f"{name}.base.jsonl")
        _spawn(name, base)
        ref = _master_frames(base)
        cells = []
        same_bytes = True
        worst = 0
        for label, extra, env, shift in (
            ("137us", ["--start-offset-us", "137"], {}, 137),
            ("3300us", ["--start-offset-us", "3300"], {}, 3300),
            ("lifo", [], {"ORACLE_TIE": "lifo"}, 0),
        ):
            out = os.path.join(_tmp(), f"{name}.{label}.jsonl")
            _spawn(name, out, extra, env)
            got = _master_frames(out)
            moved = 0
            if [h for _, h in got] != [h for _, h in ref]:
                same_bytes = False
            for (t0, _h0), (t1, _h1) in zip(ref, got):
                d = abs((t1 - shift) - t0)
                if d > 0:
                    moved += 1
                    worst = max(worst, d)
            moved += abs(len(ref) - len(got))
            cells.append(str(moved))
            os.remove(out)
        os.remove(base)
        print(f"{name} | {len(ref)} | {cells[0]} | {cells[1]} | {cells[2]} | {worst / 1000:.1f} | {'yes' if same_bytes else 'NO'}")
    return 0


def _normal(path: str) -> list[str]:
    """A trace with everything dropped that the hash seed is allowed to change."""
    import json

    out = []
    with open(path, encoding="utf-8") as f:
        for n, line in enumerate(f):
            if n == 0:
                continue
            o = json.loads(line)
            if "cmp_hex" in o:
                o["hex"] = o.pop("cmp_hex")
            if o.get("ch") == "panel" and o.get("dir") == "tx":
                o.pop("note", None)
            if o.get("k") == "log":
                continue
            out.append(json.dumps(o, sort_keys=True))
    return out


def selftest() -> int:
    """Checks on the harness itself. Each line of output is one claim and whether it held."""
    import shutil
    import subprocess

    names = ["cold_start_9600_to_38400", "entry_delay_expiry_alarm", "image_requested", "standard_mode_arm_and_disarm"]
    bad = 0

    def claim(ok: bool, text: str) -> None:
        nonlocal bad
        print(f"{'ok  ' if ok else 'FAIL'} {text}")
        bad += 0 if ok else 1

    for name in names:
        base = os.path.join(_tmp(), f"{name}.base.jsonl")
        again = os.path.join(_tmp(), f"{name}.again.jsonl")
        _spawn(name, base)
        _spawn(name, again)
        claim(_same(base, again), f"{name}: two fresh processes give the same bytes")
        for seed in ("1", "2", "3"):
            other = os.path.join(_tmp(), f"{name}.seed{seed}.jsonl")
            _spawn(name, other, env={"ORACLE_HASHSEED": seed})
            claim(_normal(other) == _normal(base), f"{name}: hash seed {seed} changes nothing but the tag order inside a B0 request")
            os.remove(other)
        chunked = os.path.join(_tmp(), f"{name}.chunked.jsonl")
        _spawn(name, chunked, ["--chunked"])
        claim(_same(base, chunked), f"{name}: panel frames delivered in two pieces give the same trace")
        os.remove(chunked)
        for py in (shutil.which("python3.15"), shutil.which("python3.14")):
            if py and os.path.exists(py) and os.path.realpath(py) != os.path.realpath(sys.executable):
                other = os.path.join(_tmp(), f"{name}.otherpy.jsonl")
                subprocess.run([py, "-B", os.path.abspath(__file__), "run", name, "--out", other], check=False, stderr=subprocess.DEVNULL)
                claim(_same(base, other), f"{name}: {os.path.basename(py)} gives the same bytes as {os.path.basename(sys.executable)}")
                os.remove(other)
        os.remove(again)
        os.remove(base)
    # Negative control: with the clock patch left out the comparison must be able to fail.
    a, b = os.path.join(_tmp(), "control.a.jsonl"), os.path.join(_tmp(), "control.b.jsonl")
    for out in (a, b):
        subprocess.run([sys.executable, "-B", os.path.abspath(__file__), "run", names[0], "--out", out, "--disable", "clock"],
                       check=False, stderr=subprocess.DEVNULL)
    claim(not _same(a, b), "negative control: without the clock patch two runs differ")
    os.remove(a)
    os.remove(b)
    return 1 if bad else 0


# Each strict rule of the mock and the value that switches it off.
RULE_SWITCHES = [
    ("min_gap_ms", "0"), ("glue_ms", "0"), ("ack_policy", "off"), ("alive_timeout_s", "0"), ("session_gap_s", "0"),
    ("session_timeout_s", "0"), ("session_dies_on_other_class", "False"), ("installer_linger_s", "0"),
    ("drop_arm_in_installer", "False"), ("refuse_login_when_armed", "False"), ("image_ack_order", "False"),
    ("image_breaks_on", "nothing"), ("rx_checksum", "any"), ("installer_event_on_login", "False"),
    ("tx_checksum", "standard"), ("ack_checksum", "standard"),
]


def attribute(names: list[str]) -> int:
    """For each scenario: which strict rule, switched off alone, changes what the master sends."""
    import subprocess

    print("scenario | switch turned off | master frames | first difference at s | frames that differ")
    for name in names:
        base = os.path.join(_tmp(), f"{name}.strict.jsonl")
        _spawn(name, base)
        ref = _master_frames(base)
        for switch, value in RULE_SWITCHES:
            out = os.path.join(_tmp(), f"{name}.{switch}.jsonl")
            cmd = [sys.executable, "-B", os.path.abspath(__file__), "run", name, "--out", out, "--set", f"{switch}={value}"]
            subprocess.run(cmd, check=False, stderr=subprocess.DEVNULL)
            got = _master_frames(out)
            os.remove(out)
            first = next((i for i, (a, b) in enumerate(zip(ref, got)) if a != b), None)
            if first is None and len(ref) == len(got):
                continue
            if first is None:
                first = min(len(ref), len(got))
            differ = sum(1 for a, b in zip(ref, got) if a != b) + abs(len(ref) - len(got))
            at = (ref[first][0] if first < len(ref) else got[first][0]) / 1e6
            print(f"{name} | {switch}={value} | {len(got)} (strict {len(ref)}) | {at:.3f} | {differ}")
        os.remove(base)
    return 0


def _frame_class(direction: str, raw: str) -> str:
    """A short class name for a frame: type, and the sub type where the type has one."""
    b = bytes.fromhex(raw)
    if len(b) < 4 or b[0] != 0x0D:
        return "noise"
    t = b[1]
    if t == 0x02:
        return "02 (5 bytes)" if len(b) == 5 else "02 (4 bytes)"
    if t == 0xB0:
        return f"b0 {b[2]:02x} {b[3]:02x}"
    if t in (0xA5, 0xF4):
        return f"{t:02x} {b[3] if t == 0xA5 else b[2]:02x}"
    if t in (0xAB, 0xAD):
        sub = f"{t:02x} {b[2]:02x}"
        if t == 0xAB and b[2] == 0x0A:
            sub += " (enrol)" if b[4] == 0 else " (init or enrol request)"
        return sub
    if t == 0xA1:
        return f"a1 mode {b[4]:02x}"
    if t == 0xA2:
        return f"a2 mask {b[4]:02x}"
    return f"{t:02x}"


def inventory(paths: list[str]) -> int:
    """What the recorded traces exercised: sequencer states, frame classes each way, host calls."""
    import glob
    import json

    paths = paths or sorted(glob.glob(os.path.join(SCENARIO_DIR, "*.jsonl")))
    states: dict[str, set[str]] = {}
    tx: dict[str, set[str]] = {}
    rx: dict[str, set[str]] = {}
    tx_only: dict[str, set[str]] = {}
    host: dict[str, set[str]] = {}
    events: dict[str, set[str]] = {}
    markers: dict[str, set[str]] = {}
    modes: dict[str, set[str]] = {}
    ha: dict[str, set[str]] = {}
    raw: dict[str, set[str]] = {}
    for path in paths:
        name = os.path.basename(path)[:-6]
        with open(path, encoding="utf-8") as f:
            for line in f:
                o = json.loads(line)
                ch = o.get("ch")
                if "schema" in o:
                    name = o.get("id", name)
                    continue
                if ch == "note" and o.get("k") == "seq":
                    states.setdefault(o["to"], set()).add(name)
                elif ch == "note" and o.get("k") == "marker":
                    markers.setdefault(o["text"], set()).add(name)
                elif ch == "panel" and "hex" in o:
                    if o.get("garbled") and o["dir"] == "rx":
                        continue
                    cls = _frame_class(o["dir"], o["hex"])
                    if o["dir"] == "tx":
                        (tx_only if o.get("oracle_only") else tx).setdefault(cls, set()).add(name)
                    elif o.get("heard", True):
                        rx.setdefault(cls, set()).add(name)
                elif ch == "host" and o["dir"] == "rx":
                    host.setdefault(o["cmd"], set()).add(name)
                elif ch == "host":
                    key = o["ev"] + (" " + str(o.get("cond") or o.get("termination") or o.get("status") or "")).rstrip()
                    events.setdefault(key, set()).add(name)
                elif ch == "state" and o.get("k") == "master":
                    modes.setdefault(o["mode"], set()).add(name)
                    ha.setdefault(o["ha_state"], set()).add(name)
                    if "p0_state" in o:
                        raw.setdefault(o["p0_state"], set()).add(name)

    def table(title: str, data: dict[str, set[str]]) -> None:
        print(f"\n## {title}\n")
        for key in sorted(data):
            names = sorted(data[key])
            where = f"all {len(names)}" if len(names) == len(paths) else (", ".join(names) if len(names) <= 6 else f"{len(names)} scenarios")
            print(f"- `{key}`: {where}")

    print(f"{len(paths)} traces")
    table("Sequencer states entered", states)
    table("Panel modes shown", modes)
    table("Partition states decoded", raw)
    table("Alarm states as Home Assistant would show them", ha)
    table("Frame classes the master sent", tx)
    table("Frame classes the master sent, tagged oracle only", tx_only)
    table("Frame classes the master received", rx)
    table("Host commands", host)
    table("Host events", events)
    table("pyvisonic timer and path markers", markers)
    return 0


def stats(paths: list[str]) -> int:
    """Timing figures from recorded traces, for the windows in docs/design/parity.md."""
    import glob
    import json
    import statistics

    needs_ack = {0x06, 0x07, 0x08, 0x0F, 0x25, 0x3C, 0x3F, 0xA0, 0xA5, 0xA7, 0xAB, 0xAD, 0xB0}
    paths = paths or sorted(glob.glob(os.path.join(SCENARIO_DIR, "*.jsonl")))
    late_all: list[float] = []
    gap_all: list[float] = []
    after_ack_all: list[float] = []
    print("scenario | acks | ack lateness median ms | 90th centile | worst | smallest gap before a command ms | smallest gap from an ack to the next command ms")
    for path in paths:
        waiting: list[int] = []
        late: list[float] = []
        gaps: list[float] = []
        after_ack: list[float] = []
        last_end = None
        last_was_ack = False
        with open(path, encoding="utf-8") as f:
            for line in f:
                o = json.loads(line)
                if o.get("ch") == "host" and o.get("ev") == "connection" and o.get("status") == "CONNECTED":
                    waiting.clear()        # the probe hands over: what it left unacknowledged stays so
                if o.get("ch") != "panel":
                    continue
                if o.get("k") == "link":
                    if o["ctl"] in ("open", "close"):
                        waiting.clear()
                        last_end = None
                    continue
                raw = bytes.fromhex(o["hex"])
                if o["dir"] == "rx":
                    if o.get("heard", True) and not o.get("garbled") and len(raw) > 3 and raw[1] in needs_ack:
                        waiting.append(o["t_us"])
                    continue
                byte_us = 1042 if o["baud"] == 9600 else 260
                if len(raw) > 1 and raw[1] == 0x02:
                    if waiting:
                        late.append((o["t_us"] - waiting.pop(0)) / 1000)
                    last_end, last_was_ack = o["t_us"] + len(raw) * byte_us, True
                    continue
                if last_end is not None and not o.get("oracle_only"):
                    (after_ack if last_was_ack else gaps).append((o["t_us"] - last_end) / 1000)
                last_end, last_was_ack = o["t_us"] + len(raw) * byte_us, False
        late_all += late
        gap_all += gaps
        after_ack_all += after_ack
        if late:
            q = statistics.quantiles(late, n=10)[-1] if len(late) > 9 else max(late)
            print(f"{os.path.basename(path)[:5].upper().replace('_', '-')} | {len(late)} | {statistics.median(late):.0f} | {q:.0f} | {max(late):.0f} | "
                  f"{min(gaps):.1f} | {min(after_ack) if after_ack else 0:.1f}")
    if late_all:
        print(f"ALL | {len(late_all)} | {statistics.median(late_all):.0f} | {statistics.quantiles(late_all, n=10)[-1]:.0f} | {max(late_all):.0f} | "
              f"{min(gap_all):.1f} | {min(after_ack_all):.1f}")
    return 0


def show(path: str, frames: bool) -> int:
    """Print a trace for a person: events, state changes (changed keys only) and, if asked, frames."""
    import json

    last: dict[str, dict] = {}
    with open(path, encoding="utf-8") as f:
        for n, line in enumerate(f):
            o = json.loads(line)
            if n == 0:
                print(f"# {o.get('id')} {o.get('name')}: {o.get('description')}")
                print(f"# leans on: {o.get('leans_on')} ({o.get('leans_on_tags')})")
                continue
            t = f"{o['t_us'] / 1e6:10.3f}"
            ch = o["ch"]
            if ch == "panel" and "hex" in o:
                if frames:
                    flags = "".join(f" [{k}]" for k in ("oracle_only", "garbled") if o.get(k)) + ("" if o.get("heard", True) else " [not heard]")
                    print(f"{t} {'M>P' if o['dir'] == 'tx' else 'P>M'} {o['hex'][:60]}{'..' if len(o['hex']) > 60 else ''}  {o.get('note', '')}{flags}")
            elif ch == "panel":
                print(f"{t} LINK {o['ctl']} {o['baud']}")
            elif ch == "state":
                kind = o["k"] + (str(o["zone"]) if o["k"] == "zone" else "")
                before = last.get(kind, {})
                changed = {k: v for k, v in o.items() if k not in ("t_ms", "t_us", "ch", "k", "zone") and before.get(k) != v}
                last[kind] = o
                if o["k"] == "internal":
                    changed = {k: v for k, v in changed.items() if k == "seq"}
                if changed:
                    label = f"ZONE {o['zone']}" if o["k"] == "zone" else o["k"].upper()
                    print(f"{t} STATE {label} " + " ".join(f"{k}={v}" for k, v in changed.items()))
            elif ch == "host":
                rest = " ".join(f"{k}={v}" for k, v in o.items() if k not in ("t_ms", "t_us", "ch", "dir", "k"))
                print(f"{t} {'HOST>M' if o['dir'] == 'rx' else 'M>HOST'} {rest}")
            elif o.get("k") in ("script", "marker", "end", "log"):
                rest = " ".join(f"{k}={v}" for k, v in o.items() if k not in ("t_ms", "t_us", "ch", "k"))
                print(f"{t} {o['k'].upper()} {rest}")
    return 0


def main() -> int:
    if len(sys.argv) < 2 or sys.argv[1] in ("-h", "--help"):
        print(__doc__)
        return 0
    cmd, rest = sys.argv[1], sys.argv[2:]
    if cmd == "run":
        return _worker(rest)
    if cmd == "list":
        for name in _names(["--all"]):
            print(name)
        return 0
    if cmd == "check":
        return check(_names(rest))
    if cmd == "record":
        return record(_names(rest))
    if cmd == "verify":
        return verify(rest[rest.index("--against") + 1] if "--against" in rest else None)
    if cmd == "pinned":
        return pinned()
    if cmd == "sensitivity":
        return sensitivity(_names(rest))
    if cmd == "stats":
        return stats(rest)
    if cmd == "inventory":
        return inventory(rest)
    if cmd == "selftest":
        return selftest()
    if cmd == "attribute":
        return attribute(_names(rest))
    if cmd == "show":
        return show(rest[0], "--frames" in rest)
    raise SystemExit(f"unknown command {cmd!r}")


if __name__ == "__main__":
    raise SystemExit(main())
