"""Command line for the mock cloud.

    cd tools && python3 -B -m mock_cloud --profile strict --verdict /tmp/x/verdict.jsonl

Prints one JSON line with the ports once both are bound, runs until SIGINT or
SIGTERM, prints the verdict summary as one JSON line and exits 0 when the
verdict is ok, 1 when it is not, 2 on a usage error. The verdict is ok only
when the run showed what its profile demands (--list-profiles prints that).
With --until-met the mock stops by itself once everything demanded has been seen.
SIGUSR1 queues the steps given with --on-usr1. SIGUSR2 hangs up the session.
"""
from __future__ import annotations

import argparse
import asyncio
import dataclasses
import json
import signal
import sys

from . import behaviours, sealed
from .config import CONN_FAULTS, DEFAULT_EXPECT, PROFILES, REQUEST_FAULTS, REQUIREMENTS, STEPS, Fault, profile, profile_needs
from .https import describe_offer
from .server import MockCloud


def _csv(text: str) -> tuple[str, ...]:
    return tuple(p.strip() for p in text.split(",") if p.strip())


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(prog="mock_cloud", description="Strict mock of the vendor cloud. Binds 127.0.0.1 only.")
    p.add_argument("--profile", default="strict", help="named profile (see --list-profiles)")
    p.add_argument("--bind", default="127.0.0.1", help="only 127.0.0.1 is accepted")
    p.add_argument("--tcp-port", type=int, default=0, help="session port, 0 picks a free one")
    p.add_argument("--https-port", type=int, default=0, help="HTTPS port, 0 picks a free one")
    p.add_argument("--panel", action="append", help="panel id the service knows (repeatable, default 1A2B3C)")
    p.add_argument("--time-scale", type=float, help="multiply every duration (0.1 runs ten times faster)")
    p.add_argument("--script", help=f"steps of the first session, comma separated: {', '.join(STEPS)}; add :answer, :ack, :refuse, :any or :nodata")
    p.add_argument("--script-next", help="steps of every later session")
    p.add_argument("--expect", help="what the client should do per gate (read, download, code, arm, mute, write, smuggle), e.g. arm=answer,write=refuse,code=nodata")
    p.add_argument("--require", help="change single lines of what the profile demands of the run, e.g. polls_min=1,redials_min=0; "
                                     "NAME=none takes a line away. The verdict prints every line in force (see --list-requirements)")
    p.add_argument("--until-met", type=float, metavar="SECONDS",
                   help="stop by itself as soon as everything demanded has been seen, or after SECONDS (real time) with the verdict as it stands")
    p.add_argument("--hangup-after", help="seconds after the script before the service hangs up, or 'never'")
    p.add_argument("--max-sessions", type=int, help="sessions that get a script; later ones only get the hello acknowledged")
    p.add_argument("--capture-zone", type=int, help="zone the capture step asks for (default 3)")
    p.add_argument("--film-task", action="append", type=int, help="camera number with a capture open from the start (repeatable)")
    p.add_argument("--fault", action="append", default=[], help="CHANNEL[.PATH]@WHEN=NAME[:ARG] (repeatable, see --list-faults)")
    p.add_argument("--set", action="append", default=[], metavar="NAME=VALUE", help="any other setting from config.Config (repeatable)")
    p.add_argument("--aes-key-file", help="file holding a hex key for the sealed variant (needs the 'cryptography' package)")
    p.add_argument("--transcript", help="write the trace here (JSON Lines)")
    p.add_argument("--verdict", help="write the verdict here at exit (JSON Lines, summary last)")
    p.add_argument("--on-usr1", default="capture", help="steps queued on SIGUSR1 (default: capture)")
    p.add_argument("--list-profiles", action="store_true")
    p.add_argument("--list-faults", action="store_true")
    p.add_argument("--list-requirements", action="store_true", help="print every requirement name and what it counts")
    p.add_argument("--profiles-markdown", action="store_true", help="print the profile table for the design document")
    p.add_argument("--assumed-markdown", action="store_true", help="print the table of beliefs and their real tests for the design document")
    p.add_argument("--behaviours", action="store_true", help="print the behaviour table as markdown")
    p.add_argument("--tls-info", action="store_true", help="print what the TLS listener of this profile offers, as JSON")
    return p


# Settings that hold a list of numbers. An empty default cannot tell the reader what its items are.
_INT_LISTS = ("front_ports", "film_tasks", "many_indexes")


def _coerce(current, text: str, name: str = ""):  # noqa: ANN001
    if name in _INT_LISTS:
        return tuple(int(x, 0) for x in _csv(text))
    if isinstance(current, bool):
        return text.lower() in ("1", "true", "yes", "on")
    if isinstance(current, int):
        return int(text, 0)  # 15 and 0x0f are the same setting index
    if isinstance(current, float) or current is None:
        return None if text.lower() in ("none", "never") else float(text)
    if isinstance(current, tuple):
        return tuple(int(x) if x.isdigit() and current and isinstance(current[0], int) else x for x in _csv(text))
    return text


def config_from_args(args: argparse.Namespace):  # noqa: ANN201
    over: dict = {"bind": args.bind, "tcp_port": args.tcp_port, "https_port": args.https_port}
    if args.panel:
        over["panels"] = tuple(args.panel)
    if args.time_scale is not None:
        over["time_scale"] = args.time_scale
    if args.script:
        over["script_first"] = _csv(args.script)
    if args.script_next is not None:
        over["script_next"] = _csv(args.script_next)
    if args.hangup_after is not None:
        over["hangup_after"] = None if args.hangup_after == "never" else float(args.hangup_after)
    if args.max_sessions is not None:
        over["max_sessions"] = args.max_sessions
    if args.capture_zone is not None:
        over["capture_zone"] = args.capture_zone
    if args.film_task:
        over["film_tasks"] = tuple(args.film_task)
    if args.transcript:
        over["transcript"] = args.transcript
    if args.verdict:
        over["verdict"] = args.verdict
    if args.require:
        needs: dict = {}
        for pair in _csv(args.require):
            k, _, v = pair.partition("=")
            if k not in REQUIREMENTS:
                raise ValueError(f"unknown requirement {k!r}; known: {', '.join(REQUIREMENTS)}")
            needs[k] = None if v.lower() == "none" else int(v)
        over["require"] = needs
    cfg = profile(args.profile, **over)
    if args.expect:
        expect = dict(DEFAULT_EXPECT)
        expect.update(cfg.expect)
        for pair in _csv(args.expect):
            k, _, v = pair.partition("=")
            expect[k] = v
        cfg = dataclasses.replace(cfg, expect=expect)
    if args.fault:
        cfg = dataclasses.replace(cfg, faults=cfg.faults + tuple(Fault.parse(f) for f in args.fault))
    for pair in args.set:
        k, _, v = pair.partition("=")
        if not hasattr(cfg, k) or k in ("faults", "expect", "aes_key", "require"):
            raise ValueError(f"unknown setting {k!r}")
        cfg = dataclasses.replace(cfg, **{k: _coerce(getattr(cfg, k), v, k)})
    if args.aes_key_file:
        with open(args.aes_key_file, encoding="ascii") as fh:
            cfg = dataclasses.replace(cfg, aes_key=bytes.fromhex("".join(fh.read().split())))
    cfg.check()
    return cfg


def needs_text(needs: dict[str, int]) -> str:
    return ", ".join(f"{k}={v}" for k, v in needs.items()) or "nothing"


def profiles_markdown() -> str:
    """The profile table for docs/design/mock-cloud.md: what each profile does and what its verdict demands."""
    lines = ["| Profile | What it does | What the verdict demands |", "|---|---|---|"]
    for name, (text, _) in PROFILES.items():
        lines.append(f"| `{name}` | {text} | `{needs_text(profile_needs(name))}` |")
    return "\n".join(lines)


# Asked to stop with a redial still owed, a mock started with --until-met waits this long for it. The client dials about
# 1 s after a hang-up. One that does not come stays unmet in the verdict.
REDIAL_GRACE_S = 5.0


async def _run(cfg, usr1_steps: tuple[str, ...], until_met: float | None = None) -> int:  # noqa: ANN001
    cloud = MockCloud(cfg)
    stop = asyncio.Event()
    loop = asyncio.get_running_loop()
    for sig in (signal.SIGINT, signal.SIGTERM):
        loop.add_signal_handler(sig, stop.set)
    loop.add_signal_handler(signal.SIGUSR1, lambda: [cloud.inject(s) for s in usr1_steps])
    loop.add_signal_handler(signal.SIGUSR2, cloud.hang_up)
    await cloud.start()
    print(json.dumps(cloud.ready_line(), separators=(",", ":")), flush=True)
    try:
        if until_met is None:
            await stop.wait()
        else:
            # Stop at the first moment the run has shown all it must, so that the caller need not guess when that is.
            end = loop.time() + until_met
            while not stop.is_set() and loop.time() < end and not (cloud.met() and cloud.idle()):
                await asyncio.sleep(0.02)
            if stop.is_set():
                await cloud.await_redial(REDIAL_GRACE_S)  # the caller stopped the run just after a hang-up
    finally:
        summary = await cloud.stop()
    print(json.dumps(summary, separators=(",", ":")), flush=True)
    return 0 if summary["ok"] else 1


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    if args.list_profiles:
        for name, (text, _) in PROFILES.items():
            print(f"{name:26} {text}")
            print(f"{'':26} demands: {needs_text(profile_needs(name))}")
        return 0
    if args.list_requirements:
        for name, text in REQUIREMENTS.items():
            print(f"{name:24} {text}")
        return 0
    if args.profiles_markdown:
        print(profiles_markdown())
        return 0
    if args.assumed_markdown:
        print(behaviours.assumed_table())
        return 0
    if args.list_faults:
        print("Per connection (CHANNEL@WHEN=NAME[:ARG]):")
        for name, text in CONN_FAULTS.items():
            print(f"  {name:16} {text}")
        print("Per request (https.update@WHEN=NAME[:ARG] or https.film@...):")
        for name, text in REQUEST_FAULTS.items():
            print(f"  {name:16} {text}")
        print("WHEN is *, N, N-M or everyN, counted from 1.")
        return 0
    if args.behaviours:
        print(behaviours.markdown_table())
        print()
        print(json.dumps(behaviours.counts()))
        return 0
    try:
        cfg = config_from_args(args)
        if args.tls_info:
            print(json.dumps(describe_offer(cfg.tls_versions, cfg.tls_kx, cfg.tls_cert, cfg.tls_curves, cfg.tls_order), separators=(",", ":")))
            return 0
        if cfg.aes_key is not None and not sealed.available():
            print("mock_cloud: the sealed variant is unimplemented on this interpreter (no 'cryptography' package)", file=sys.stderr)
            return 2
        return asyncio.run(_run(cfg, _csv(args.on_usr1), args.until_met))
    except (ValueError, OSError) as ex:
        print(f"mock_cloud: {ex}", file=sys.stderr)
        return 2
