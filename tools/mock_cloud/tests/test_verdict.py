"""The verdict asks for evidence. A run in which the profile's subject never happened is not ok.

The review of 17 Dec 2026 measured three runs that passed and should not have: no client at
all, a client that said hello and walked away, and one good session with no keep-alive poll
and no redial. Each is a test here, with the other things the verdict now demands: every
profile fails when nothing connects, a fault profile asks only for its own subject, a redial
still awaited at the stop fails the run, and whatever a run lowered is printed in its verdict.
"""
from __future__ import annotations

import asyncio
import json
import os
import signal
import socket
import ssl
import subprocess
import sys
import tempfile
import time

from mock_cloud import PROFILES, MockCloud, config, wire
from mock_cloud.tests import support
from mock_cloud.tests.support import NO_POLLS, ONE_SESSION, RawSession, cfg, client_context, https_raw, update_request, wait_until
from mock_cloud.tests.test_rejection import A5, good_update_body

ALWAYS = ["findings_max", "steps_failed_max", "films_failed_max", "redial_pending_max"]


async def good_poll(cloud) -> None:  # noqa: ANN001
    reply = await https_raw(cloud.https_port, update_request(cloud.https_port, good_update_body()), timeout=20)
    assert json.loads(reply.body)["version"] == 3


async def one_good_session(cloud, close: bool = True) -> RawSession:  # noqa: ANN001
    """Hello, the status read answered, the hang-up acknowledged and the link closed: a perfect session, by hand."""
    s = await RawSession(cloud.tcp_port).open()
    req = await s.hello()
    await s.ack(req.msg_id)
    await s.bba(req.msg_id + 1, A5)
    await s.next()
    if cloud.cfg.hangup_after is not None:
        bye = await s.next(5.0)
        assert bye.payload == wire.HANGUP
        await s.ack(bye.msg_id, wire.ACK_PLAIN)
    if close:
        await s.close()
    return s


class VacuousRuns(support.MockCase):
    """The reviewer's three measurements. Before the fix each of these runs ended `ok: true`."""

    async def test_a_run_with_no_client_at_all_is_not_ok(self) -> None:
        cloud = await self.start(cfg("strict"))
        await asyncio.sleep(0.3)
        summary = await cloud.stop()
        self.assertFalse(summary["ok"])
        self.assertEqual((summary["findings"], summary["steps"], summary["sessions"], summary["polls"]), (0, 0, 0, 0))  # nothing went wrong
        self.assertEqual(self.unmet(cloud), ["hellos_min", "scripts_min", "hangups_min", "redials_min", "polls_min", "poll_gap_max_s"])
        self.assertEqual(summary["requirements_unmet"], 6)

    async def test_hello_and_then_the_client_walks_away_is_not_ok(self) -> None:
        cloud = await self.start(cfg("strict"))
        s = await RawSession(cloud.tcp_port).open()
        await s.hello()
        await asyncio.sleep(0.2)
        await s.close()
        await asyncio.sleep(0.2)
        summary = await cloud.stop()
        self.assertFalse(summary["ok"])
        self.assertIn("scripts_min", self.unmet(cloud))
        self.assertIn("steps_failed_max", self.unmet(cloud))  # the request that was open when the link went is a failed step

    async def test_one_good_session_with_no_poll_and_no_redial_is_not_ok(self) -> None:
        """The session is perfect and the run is stopped inside the redial window, before anything could time out."""
        cloud = await self.start(cfg("strict", script_first=("status",), hangup_after=1.0))
        await one_good_session(cloud)
        await asyncio.sleep(0.3)  # the redial window is 1.5 s at this scale
        summary = await cloud.stop()
        self.assert_clean(cloud)
        self.assertEqual((summary["steps"], summary["steps_failed"], summary["hangups"], summary["redials"], summary["polls"]), (2, 0, 1, 0, 0))
        self.assertFalse(summary["ok"])
        self.assertEqual(self.unmet(cloud), ["hellos_min", "scripts_min", "redials_min", "polls_min", "poll_gap_max_s", "redial_pending_max"])

    async def test_a_failed_tls_handshake_is_no_longer_only_a_counter(self) -> None:
        cloud = await self.start(cfg("strict", script_first=("status",), hangup_after=None, require={**ONE_SESSION, "polls_min": 1}))
        with self.assertRaises(ssl.SSLCertVerificationError):  # a client that checks the stand-in certificate cannot connect
            await https_raw(cloud.https_port, update_request(cloud.https_port, good_update_body()), ctx=ssl.create_default_context(), sni="localhost")
        await wait_until(lambda: cloud.transcript.counters.get("tls_failures"), 3)
        await good_poll(cloud)
        s = await one_good_session(cloud, close=False)
        self.addAsyncCleanup(s.close)
        await wait_until(lambda: cloud.transcript.counters.get("scripts_done"), 5)
        summary = await cloud.stop()
        self.assertEqual(self.unmet(cloud), ["tls_failures_max"])
        self.assertFalse(summary["ok"])


class Requirements(support.MockCase):
    def test_every_profile_says_what_it_demands(self) -> None:
        for name, (text, over) in PROFILES.items():
            needs = config.profile_needs(name)
            self.assertIn("require", over, f"profile {name} leaves its demands to a default")
            self.assertTrue(needs, name)
            self.assertTrue(set(needs) <= set(config.REQUIREMENTS), name)
            self.assertTrue(any(v > 0 for k, v in needs.items() if k.endswith("_min")) or any(k.endswith("_max") for k in needs), name)
            self.assertEqual(config.profile(name).require, needs)
        with self.assertRaises(ValueError):
            config.profile("strict", require={"no_such_line": 1})
        with self.assertRaises(ValueError):
            config.profile("strict", require={"polls_min": -1})

    def test_every_profile_that_wants_a_session_wants_the_keep_alive_too(self) -> None:
        """Review finding 13: a client that never polls must not pass a profile about the session.
        The only profiles let off are those whose HTTPS port is closed or faulted on every connection."""
        for name in PROFILES:
            c, needs = config.profile(name), config.profile_needs(name)
            https_down = not c.listen_https or any(f.channel == "https" and f.when == config.When() for f in c.faults)
            if needs.get("hellos_min", 0) > 0 and not https_down:
                self.assertGreaterEqual(needs.get("polls_min", 0), 1, name)
                self.assertGreater(needs.get("poll_gap_max_s", 0), 0, name)

    async def test_every_profile_fails_when_nothing_connects_but_the_one_that_wants_nothing(self) -> None:
        for name in PROFILES:
            cloud = MockCloud(cfg(name))
            await cloud.start()
            summary = await cloud.stop()
            self.assertEqual(summary["ok"], name == "no_cloud", f"{name}: {self.unmet(cloud)}")
            self.assertGreaterEqual(summary["requirements"], 5, name)  # the four always demanded, and the profile's own

    async def test_the_profile_for_a_run_that_is_not_about_the_cloud_fails_on_one_connection(self) -> None:
        for port in ("tcp_port", "https_port"):
            cloud = await self.start(cfg("no_cloud"))
            _reader, writer = await support.dial("127.0.0.1", getattr(cloud, port))
            await asyncio.sleep(0.1)
            writer.close()
            summary = await cloud.stop()
            self.assertFalse(summary["ok"], port)
            self.assertEqual(self.unmet(cloud), ["connections_max"])

    async def test_a_stall_profile_asks_for_its_stall_and_its_poll_and_for_no_session(self) -> None:
        """What the end-to-end stall gate runs today: one keep-alive poll through a stall, no session at all.
        The runner demands ok, one poll and at least one fault applied (tests/e2e/runner.py, gate_judge)."""
        for name in ("https_stall_5", "https_stall_15", "tls_slow_5", "tls_slow_15"):
            cloud = await self.start(cfg(name, time_scale=0.02))
            self.assertEqual(config.profile_needs(name), {"faults_min": 1, "polls_min": 1})
            started = time.monotonic()
            await good_poll(cloud)
            self.assertGreaterEqual(time.monotonic() - started, 0.09)  # the stall was real
            summary = await cloud.stop()
            self.assertTrue(summary["ok"], f"{name}: {self.unmet(cloud)}")
            self.assertEqual((summary["polls"], summary["polls_bad"], summary["findings"], summary["tls_failures"], summary["sessions"]), (1, 0, 0, 0, 0))
            self.assertGreaterEqual(summary["faults_applied"], 1)
            idle = await self.start(cfg(name, time_scale=0.02))  # and the same profile with nothing sent is not ok
            self.assertFalse((await idle.stop())["ok"], name)

    async def test_a_job_that_gives_up_during_the_stall_still_meets_the_profile(self) -> None:
        """The gate's job-limit scenario: the reply is held back longer than the client waits. The poll arrived, the fault was applied."""
        cloud = await self.start(cfg("https_stall_15", time_scale=0.05))
        with self.assertRaises(asyncio.TimeoutError):
            await https_raw(cloud.https_port, update_request(cloud.https_port, good_update_body()), timeout=0.3)
        summary = await cloud.stop()
        self.assertTrue(summary["ok"], self.unmet(cloud))
        self.assertEqual((summary["polls"], summary["findings"]), (1, 0))

    async def test_what_a_run_lowered_is_printed_in_its_verdict(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mock-cloud-test-") as tmp:
            path = os.path.join(tmp, "v.jsonl")
            cloud = await self.start(cfg("strict", script_first=("status",), hangup_after=None, verdict=path, require=ONE_SESSION))
            s = await one_good_session(cloud, close=False)
            self.addAsyncCleanup(s.close)
            await wait_until(cloud.met, 5)
            summary = await cloud.stop()
            lines = [json.loads(ln) for ln in open(path, encoding="ascii").read().splitlines()]  # noqa: SIM115
        self.assertTrue(summary["ok"])
        self.assertFalse(lines[0]["requirements_as_profile"])
        needs = [(ln["name"], ln["need"], ln["got"], ln["met"]) for ln in lines if ln["kind"] == "requirement"]
        self.assertEqual(needs, [("hellos_min", 1, 1, True), ("scripts_min", 1, 1, True), ("hangups_min", 0, 0, True), ("redials_min", 0, 0, True),
                                 ("polls_min", 0, 0, True), ("tls_failures_max", 0, 0, True), *((name, 0, 0, True) for name in ALWAYS)])
        self.assertEqual(lines[-1], summary)
        self.assertEqual((summary["requirements"], summary["requirements_unmet"]), (10, 0))
        self.assertEqual(len(summary), 24)  # all that the C++ fixture reader takes on one line
        for ln in lines:
            self.assertLessEqual(len(ln), 24)
            self.assertTrue(all(isinstance(v, (str, int, bool)) for v in ln.values()))
        strict = await self.start(cfg("strict"))
        await strict.stop()
        self.assertTrue(strict.transcript.header["requirements_as_profile"])

    async def test_a_request_cut_off_by_the_stop_is_noted_and_is_not_a_failed_step(self) -> None:
        """Stopping a run must not look like a client's fault. What the run had to show first is what the requirements are for."""
        cloud = await self.start(cfg("stay_up", script_first=("status",), status_poll=1.0, require={**ONE_SESSION, "idle_reads_min": 0}))
        s = await one_good_session(cloud, close=False)
        self.addAsyncCleanup(s.close)
        await wait_until(cloud.met, 5)
        again = await s.next(3.0)  # the service's next status read: left open
        self.assertEqual(again.payload, support.script.STATUS)
        summary = await cloud.stop()
        self.assertTrue(summary["ok"], self.unmet(cloud))
        self.assertEqual((summary["steps"], summary["steps_failed"]), (1, 0))
        cut = [ln for ln in cloud.transcript.lines if ln.get("event") == "unfinished"]
        self.assertEqual([(c["name"], c["acked"]) for c in cut], [("status", False)])

    async def test_a_request_open_when_the_client_drops_the_link_is_still_a_failed_step(self) -> None:
        cloud = await self.start(cfg("stay_up", script_first=("status",), require=ONE_SESSION))
        s = await RawSession(cloud.tcp_port).open()
        await s.hello()
        await s.close()
        await wait_until(lambda: cloud.transcript.steps, 3)
        self.assertEqual((cloud.transcript.steps[0]["outcome"], cloud.transcript.steps[0]["pass"]), ("link_lost", False))
        self.assertFalse((await cloud.stop())["ok"])

    async def test_a_run_stopped_just_after_a_hang_up_waits_for_the_redial_and_only_so_long(self) -> None:
        for redials in (True, False):
            cloud = await self.start(cfg("strict", script_first=("status",), hangup_after=0.5, require={**NO_POLLS, "hellos_min": 1, "scripts_min": 1, "redials_min": 0}))
            await one_good_session(cloud)
            await wait_until(lambda c=cloud: c.transcript.counters.get("hangups") == 1, 3)
            self.assertFalse(cloud.met())
            waiting = asyncio.create_task(cloud.await_redial(0.5 if not redials else 10))
            if redials:
                s = await RawSession(cloud.tcp_port).open()
                self.addAsyncCleanup(s.close)
                await s.hello()
            await asyncio.wait_for(waiting, 5)
            self.assertEqual((await cloud.stop())["ok"], redials)
            self.assertEqual(self.unmet(cloud), [] if redials else ["redial_pending_max"])

    async def test_a_redial_still_awaited_at_the_stop_fails_the_run_even_when_enough_were_seen(self) -> None:
        cloud = await self.start(cfg("strict", script_first=("status",), hangup_after=0.5, require={**NO_POLLS, "hellos_min": 2, "scripts_min": 2}))
        await one_good_session(cloud)
        self.assertFalse(cloud.met())
        await one_good_session(cloud)  # the redial: everything the lowered profile asks for has now been seen ...
        await wait_until(lambda: cloud.transcript.counters.get("hangups") == 2, 3)
        summary = await cloud.stop()  # ... and the second hang-up is still waiting for its redial
        self.assertEqual((summary["hangups"], summary["redials"]), (2, 1))
        self.assertEqual(self.unmet(cloud), ["redial_pending_max"])
        self.assertFalse(summary["ok"])
        ok = await self.start(cfg("strict", script_first=("status",), hangup_after=0.5, require={**NO_POLLS, "hellos_min": 2, "scripts_min": 2}))
        await one_good_session(ok)
        await one_good_session(ok)
        s = await RawSession(ok.tcp_port).open()  # the redial after the second hang-up: nothing is awaited now
        self.addAsyncCleanup(s.close)
        await s.hello()
        await wait_until(ok.met, 3)
        self.assertTrue((await ok.stop())["ok"])

    async def test_polls_too_far_apart_or_stopped_long_ago_fail_the_cadence(self) -> None:
        """The limit is in real seconds: a client paces its polls by the reply's ka_time, which no time scale changes."""
        needs = {**ONE_SESSION, "polls_min": 2, "poll_gap_max_s": 1, "hellos_min": 0, "scripts_min": 0}
        cloud = await self.start(cfg("strict", require=needs))
        await good_poll(cloud)
        await asyncio.sleep(0.2)
        await good_poll(cloud)
        self.assertTrue(cloud.met())
        self.assertTrue((await cloud.stop())["ok"])
        apart = await self.start(cfg("strict", require=needs))
        await good_poll(apart)
        await asyncio.sleep(1.3)
        await good_poll(apart)
        self.assertFalse((await apart.stop())["ok"])
        self.assertEqual(self.unmet(apart), ["poll_gap_max_s"])
        gone = await self.start(cfg("strict", require=needs))
        await good_poll(gone)
        await good_poll(gone)
        await asyncio.sleep(1.3)  # the client stopped polling, and the run was stopped before the offline timer could say so
        self.assertFalse((await gone.stop())["ok"])
        self.assertEqual(self.unmet(gone), ["poll_gap_max_s"])
        self.assertEqual(support.findings(gone, "online.timer"), [])

    async def test_a_client_that_is_served_where_it_had_to_refuse_fails_the_profile(self) -> None:
        """The wrong-root and wrong-certificate profiles are about a client that pins. One that checks nothing is
        served, and until now that run passed."""
        for name in ("https_wrong_cert", "tls_probed_wrong_root", "tls_rsa_kx_only"):
            cloud = await self.start(cfg(name))
            ctx = client_context(ciphers="AES128-GCM-SHA256") if name == "tls_rsa_kx_only" else client_context()
            await https_raw(cloud.https_port, update_request(cloud.https_port, good_update_body()), ctx=ctx)
            summary = await cloud.stop()
            self.assertFalse(summary["ok"], name)
            self.assertEqual(self.unmet(cloud), ["tls_failures_min", "https_requests_max"], name)
        for name, ctx in (("https_wrong_cert", None), ("tls_probed_wrong_root", None),
                          ("tls_rsa_kx_only", client_context(maximum_version=ssl.TLSVersion.TLSv1_2, ciphers="ECDHE+AESGCM"))):
            cloud = await self.start(cfg(name))
            if ctx is None:  # a client that pins what the ready line names
                ctx = ssl.create_default_context(cafile=cloud.ready_line()["root_pem"])
                ctx.check_hostname = False
            with self.assertRaises((ssl.SSLError, ConnectionError)):
                await https_raw(cloud.https_port, update_request(cloud.https_port, good_update_body()), ctx=ctx)
            await wait_until(lambda: cloud.transcript.counters.get("tls_failures"), 3)
            self.assertTrue((await cloud.stop())["ok"], f"{name}: {self.unmet(cloud)}")


class CommandLine(support.MockCase):
    TOOLS = str(support.REPO / "tools")

    async def run_cli(self, *args: str, poll: bool = False, stop_after: float | None = None) -> tuple[int, dict, dict]:
        proc = await asyncio.create_subprocess_exec(sys.executable, "-B", "-m", "mock_cloud", *args, cwd=self.TOOLS,
                                                    stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            ready = json.loads(await asyncio.wait_for(proc.stdout.readline(), 20))
            if poll:
                await https_raw(ready["https_port"], update_request(ready["https_port"], good_update_body()), timeout=20)
            if stop_after is not None:
                await asyncio.sleep(stop_after)
                proc.send_signal(signal.SIGTERM)
            out, _err = await asyncio.wait_for(proc.communicate(), 30)
        finally:
            if proc.returncode is None:
                proc.kill()
                await proc.wait()
        return proc.returncode, ready, json.loads(out.decode().strip().splitlines()[-1])

    async def test_the_strict_profile_with_no_client_exits_1(self) -> None:
        """Measured by the review: exit status 0. A firmware whose uplink never connects passed."""
        status, _ready, summary = await self.run_cli("--profile", "strict", "--time-scale", "0.05", stop_after=0.3)
        self.assertEqual((status, summary["ok"], summary["findings"]), (1, False, 0))
        self.assertEqual(summary["requirements_unmet"], 6)

    async def test_until_met_stops_by_itself_when_the_run_has_shown_what_it_must(self) -> None:
        started = time.monotonic()
        status, _ready, summary = await self.run_cli("--profile", "https_stall_5", "--time-scale", "0.01", "--until-met", "30", poll=True)
        self.assertEqual((status, summary["ok"], summary["polls"]), (0, True, 1))
        self.assertLess(time.monotonic() - started, 15)
        status, _ready, summary = await self.run_cli("--profile", "https_stall_5", "--time-scale", "0.01", "--until-met", "0.5")
        self.assertEqual((status, summary["ok"]), (1, False))  # nothing came: it gives up after the time given, and says not ok

    async def test_require_changes_single_lines_and_the_verdict_shows_them(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mock-cloud-test-") as tmp:
            path = os.path.join(tmp, "v.jsonl")
            status, _ready, summary = await self.run_cli("--profile", "strict", "--time-scale", "0.05", "--verdict", path, "--require",
                                                         "hellos_min=0,scripts_min=0,hangups_min=0,redials_min=0,polls_min=1,poll_gap_max_s=none",
                                                         poll=True, stop_after=0.1)
            lines = [json.loads(ln) for ln in open(path, encoding="ascii").read().splitlines()]  # noqa: SIM115
        self.assertEqual((status, summary["ok"]), (0, True))
        self.assertFalse(lines[0]["requirements_as_profile"])
        self.assertEqual([(ln["name"], ln["need"]) for ln in lines if ln["kind"] == "requirement"][:6],
                         [("hellos_min", 0), ("scripts_min", 0), ("hangups_min", 0), ("redials_min", 0), ("polls_min", 1), ("tls_failures_max", 0)])
        bad = await asyncio.create_subprocess_exec(sys.executable, "-B", "-m", "mock_cloud", "--require", "nonsense=1", cwd=self.TOOLS,
                                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        _out, err = await asyncio.wait_for(bad.communicate(), 20)
        self.assertEqual(bad.returncode, 2)
        self.assertIn(b"unknown requirement", err)

    async def test_the_profile_list_prints_what_each_profile_demands(self) -> None:
        proc = await asyncio.create_subprocess_exec(sys.executable, "-B", "-m", "mock_cloud", "--list-profiles", cwd=self.TOOLS,
                                                    stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        out, _err = await asyncio.wait_for(proc.communicate(), 20)
        text = out.decode()
        for name in PROFILES:
            self.assertIn(name, text)
        self.assertEqual(text.count("demands: "), len(PROFILES))
        self.assertIn("demands: hellos_min=2, scripts_min=2, hangups_min=1, redials_min=1, polls_min=2, poll_gap_max_s=90, tls_failures_max=0", text)
        self.assertIn("demands: connections_max=0", text)


    def test_a_forwarders_port_given_on_the_command_line_is_a_list_of_numbers(self) -> None:
        """The end-to-end runner names the TLS shim's port this way (finding 8). It was read as text and the check then crashed."""
        from mock_cloud import cli
        got = cli.config_from_args(cli.build_parser().parse_args(["--set", "front_ports=4443,4444", "--set", "film_tasks=3"]))
        self.assertEqual((got.front_ports, got.film_tasks), ((4443, 4444), (3,)))
        self.assertEqual(cli.main(["--set", "front_ports=notaport", "--tls-info"]), 2)  # a usage error, not a traceback

    async def test_a_host_header_that_names_the_forwarders_port_is_taken_only_when_the_run_names_it(self) -> None:
        """A host build dials a Python TLS shim, so the Host header carries the shim's port and not the mock's."""
        body = good_update_body()
        for front, status in (((), 405), ((4443,), 200)):
            cloud = await self.start(cfg("strict", front_ports=front))
            port = cloud.https_port
            request = update_request(port, body, headers=[("Host", "127.0.0.1:4443"), ("Accept", "*/*"),
                                                          ("Content-Type", "application/x-www-form-urlencoded"),
                                                          ("Content-Length", str(len(body))), ("Connection", "close")])
            self.assertEqual((await https_raw(port, request)).status, status, front)
            self.assertEqual([f["rule"] for f in support.findings(cloud)], ["http.host"] if status == 405 else [])
            await cloud.stop()


class FailedStart(support.MockCase):
    """The review found the temp folder, with its private keys, left behind when a start failed after the keys were made."""

    async def test_a_start_that_fails_leaves_no_key_and_no_folder_behind(self) -> None:
        taken = socket.socket(socket.AF_INET, socket.SOCK_STREAM)  # something else already listens on the HTTPS port asked for
        taken.bind(("127.0.0.1", 0))
        taken.listen(1)
        self.addCleanup(taken.close)
        with tempfile.TemporaryDirectory(prefix="mock-cloud-test-") as tmp:
            saved, tempfile.tempdir = tempfile.tempdir, tmp
            try:
                for name in ("strict", "tls_probed"):
                    cloud = MockCloud(cfg(name, https_port=taken.getsockname()[1]))
                    with self.assertRaises(OSError):
                        await cloud.start()
                    self.assertEqual(os.listdir(tmp), [], f"{name}: the failed start left files behind")
                    probe = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
                    self.addCleanup(probe.close)
                    self.assertNotEqual(probe.connect_ex(("127.0.0.1", cloud.tcp_port)), 0)  # the session listener it had opened is closed again
                    self.assertFalse((await cloud.stop())["ok"])
                good = MockCloud(cfg("strict"))  # and a good start still cleans up at stop
                await good.start()
                self.assertEqual(len(os.listdir(tmp)), 1)
                await good.stop()
                self.assertEqual(os.listdir(tmp), [])
            finally:
                tempfile.tempdir = saved

    async def test_a_start_that_fails_while_the_keys_are_made_leaves_nothing_either(self) -> None:
        from unittest import mock  # noqa: PLC0415

        with tempfile.TemporaryDirectory(prefix="mock-cloud-test-") as tmp:
            saved, tempfile.tempdir = tempfile.tempdir, tmp
            try:
                cloud = MockCloud(cfg("tls_probed"))
                with mock.patch("mock_cloud.https._sign_to_size", side_effect=subprocess.CalledProcessError(1, "openssl")), \
                        self.assertRaises(subprocess.CalledProcessError):
                    await cloud.start()
                self.assertEqual(os.listdir(tmp), [])
            finally:
                tempfile.tempdir = saved


if __name__ == "__main__":
    import unittest

    unittest.main()
