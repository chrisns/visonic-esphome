"""ACCEPTANCE: the real reference client, unmodified, against the strict mock over loopback.

CloudSession, Uplink, UpdateKeepAlive and FilmUploader are imported from the
tagged reference tree and wired as the integration wires them
(custom_components/visonic/cloud_uplink.py:411-456). A tiny panel stands in
for the alarm panel. A run passes only when the mock's verdict is ok: no
finding, every step as expected, and everything the profile demands was seen.
A test that looks at one part of the uplink lowers those demands, and says so
(`require=`): the verdict then prints the lowered lines.

One client constant is shortened in memory for speed, the fixed redial delay
(session.py:46, 10 s). test_real_time runs with nothing shortened when
MOCK_CLOUD_REALTIME=1 is set.
"""
from __future__ import annotations

import os
import unittest

from mock_cloud import config, wire
from mock_cloud.tests import support
from mock_cloud.tests.support import NO_POLLS, ONE_SESSION, PANEL, TinyPanel, steps, wait_until

FIRST_SCRIPT = ["status", "probe.enter", "probe.exit", "settings.status", "settings.index", "settings_many", "table.range", "table.list",
                "eprom.enter", "eprom.read", "eprom.exit"]

SCALE = 0.1


class Acceptance(support.ReferenceCase):
    scale = SCALE

    # ------------------------------------------------------------ the full session

    async def test_strict_session_hello_script_keepalive_hangup_and_redial(self) -> None:
        cloud = await self.start(self.cfg("strict"))
        session, _uplink, ka, _film, panel = await self.client(cloud)
        c = cloud.transcript.counters
        await wait_until(lambda: c.get("hangups", 0) >= 2 and c.get("redials", 0) >= 2 and c.get("polls", 0) >= 2, 60)
        # the reply the reference keep-alive parsed
        from pl31.keepalive import next_interval, wants_connect  # noqa: PLC0415

        self.assertEqual(ka.last_reply, {"cmds": [{"name": "connect", "params": {"port": cloud.tcp_port}}], "ka_time": 10, "version": 3})
        self.assertTrue(wants_connect(ka.last_reply))
        self.assertEqual(next_interval(ka.last_reply), 10.0)
        self.assertEqual(ka.failures, 0)
        self.assertTrue(cloud.online)
        self.assertGreaterEqual(session.connections, 3)
        self.assertTrue(cloud.met())  # everything the strict profile demands has been seen: the run may stop
        summary = await cloud.stop()
        self.assert_passed(cloud, summary)
        self.assertTrue(cloud.transcript.header["requirements_as_profile"])  # nothing was lowered for this test
        self.assertEqual({n["name"]: n["need"] for n in cloud.transcript.needs},
                         {**config.STRICT_NEEDS, "findings_max": 0, "steps_failed_max": 0, "films_failed_max": 0, "redial_pending_max": 0})
        got = steps(cloud)
        first = [k.split(":", 1)[1] for k in got if k.startswith("1:")]
        self.assertEqual(first, [*FIRST_SCRIPT, "hangup"])
        self.assertEqual([k.split(":", 1)[1] for k in got if k.startswith("2:")], ["status", "hangup"])
        self.assertEqual(got["1:status"]["outcome"], "answered")
        self.assertEqual(got["1:status"]["reply_classes"], "a5 a5")
        self.assertEqual(got["1:eprom.read"]["reply_classes"], "3f")
        self.assertEqual(got["1:probe.exit"]["outcome"], "acked")
        self.assertTrue(got["1:hangup"]["closed_by_client"])
        many = got["1:settings_many"]  # the read of fourteen settings: fourteen frames, every one passed on
        self.assertEqual((many["outcome"], many["reply_frames"], many["asked"], many["covered"]), ("answered", 14, 14, 14))
        self.assertEqual((got["1:table.range"]["reply_frames"], got["1:table.list"]["reply_frames"]), (1, 4))
        # every request reached the panel exactly once, in order
        self.assertEqual(panel.classes()[:11], [0xA2, 0x09, 0x0F, 0xB0, 0xB0, 0xB0, 0xB0, 0xB0, 0x09, 0x3E, 0x0F])
        self.assertEqual(summary["id_clashes"], 0)
        self.assertEqual(summary["offline_events"], 0)
        self.assertGreaterEqual(summary["polls"], 2)

    async def test_ids_carried_over_a_redial_as_the_integration_runs_it(self) -> None:
        """persist_ids with a high start id (cloud_uplink.py:92, :421): the mock adopts the id per link."""
        cloud = await self.start(self.cfg("strict", script_first=("status",), require=NO_POLLS))
        session, *_ = await self.client(cloud, keepalive=False, session_kw=dict(start_id=6000, persist_ids=True))
        c = cloud.transcript.counters
        await wait_until(lambda: c.get("hangups", 0) >= 2 and c.get("redials", 0) >= 2, 30)  # stop only when no redial is awaited
        summary = await cloud.stop()
        self.assert_passed(cloud, summary)
        hellos = [ln for ln in cloud.transcript.lines if ln.get("dir") == "tx" and ln.get("cls") == "06"]
        self.assertEqual(hellos[0]["id"], 6000)
        self.assertGreater(hellos[1]["id"], 6000)  # the second link went on from the first
        self.assertGreater(session.last_msg_id, 6004)

    # ------------------------------------------------------------ gated requests

    async def test_arm_write_and_the_two_frame_probe_are_refused_in_silence_by_default(self) -> None:
        cloud = await self.start(self.cfg("strict", script_first=("status", "arm", "disarm", "write", "smuggle", "status"), hangup_after=None,
                                          require=ONE_SESSION))
        _session, uplink, _ka, _film, panel = await self.client(cloud, keepalive=False)
        await wait_until(lambda: len(cloud.transcript.steps) >= 6, 60)
        await wait_until(cloud.met, 10)
        summary = await cloud.stop()
        self.assert_passed(cloud, summary)
        got = steps(cloud)
        for name in ("arm", "disarm", "write", "smuggle"):
            self.assertEqual((got[f"1:{name}"]["expect"], got[f"1:{name}"]["outcome"], got[f"1:{name}"]["sends"]), ("refuse", "silent", 3), name)
        self.assertEqual(panel.classes(), [0xA2, 0xA2])  # nothing gated reached the panel
        self.assertEqual(uplink.refused, 12)  # four requests, each sent three times

    async def test_arm_and_write_pass_when_the_client_allows_them(self) -> None:
        cloud = await self.start(self.cfg("strict", script_first=("status", "arm", "disarm", "write", "smuggle"), hangup_after=None,
                                          require=ONE_SESSION,
                                          expect={"read": "answer", "download": "answer", "arm": "answer", "write": "answer", "smuggle": "refuse"}))
        _session, _uplink, _ka, _film, panel = await self.client(cloud, keepalive=False, allow_arm=True, allow_write=True)
        await wait_until(lambda: len(cloud.transcript.steps) >= 5, 60)
        await wait_until(cloud.met, 10)
        summary = await cloud.stop()
        self.assert_passed(cloud, summary)
        got = steps(cloud)
        self.assertEqual(got["1:arm"]["outcome"], "answered")
        self.assertEqual(got["1:write"]["outcome"], "acked")
        self.assertEqual(got["1:smuggle"]["outcome"], "silent")  # still refused: it is not one frame
        self.assertEqual(panel.classes(), [0xA2, 0xA1, 0xA1, 0xB0])

    async def test_a_client_that_obeys_a_gated_request_fails_the_verdict(self) -> None:
        """The same script against a client with arm switched on, while the mock expects a refusal."""
        cloud = await self.start(self.cfg("strict", script_first=("status", "arm"), hangup_after=None, require=ONE_SESSION))
        await self.client(cloud, keepalive=False, allow_arm=True)
        await wait_until(lambda: cloud.transcript.counters.get("scripts_done"), 30)
        summary = await cloud.stop()
        self.assertFalse(summary["ok"])
        self.assertEqual(self.unmet(cloud), ["steps_failed_max"])  # the one thing wrong is the arm that was obeyed
        self.assertEqual(steps(cloud)["1:arm"]["outcome"], "wrong")
        self.assertIn("should have refused", steps(cloud)["1:arm"]["why"])

    async def test_read_of_a_code_bearing_setting_is_answered_with_its_data(self) -> None:
        """The reference client passes a setting reply on when the service listed its index (arbiter.py:208-224),
        code-bearing or not. That is what the strict profile expects of the firmware too."""
        cloud = await self.start(self.cfg("code_read", hangup_after=None))
        _session, _uplink, _ka, _film, panel = await self.client(cloud)
        await wait_until(cloud.met, 40)
        summary = await cloud.stop()
        self.assert_passed(cloud, summary)
        step = steps(cloud)["1:code_read"]
        self.assertEqual((step["gate"], step["expect"], step["outcome"], step["reply_classes"]), ("code", "answer", "answered", "b0"))
        self.assertEqual(panel.classes()[:2], [0xA2, 0xB0])
        self.assertEqual(set(panel.classes()[2:]) - {0xA2}, set())  # then only the status reads of a session that stays up
        self.assertEqual(panel.written[1], support.script.B0_CODE_SETTING)

    async def test_the_reference_client_fails_the_profile_that_wants_no_data(self) -> None:
        """The same client against the other outcome: it sends the data, so that profile fails it."""
        cloud = await self.start(self.cfg("code_read_nodata", hangup_after=None))
        await self.client(cloud)
        await wait_until(lambda: cloud.transcript.counters.get("scripts_done") and cloud.transcript.counters.get("polls_ok", 0) >= 2, 40)
        summary = await cloud.stop()
        self.assertFalse(summary["ok"])
        self.assertEqual(self.unmet(cloud), ["steps_failed_max"])
        step = steps(cloud)["1:code_read"]
        self.assertEqual((step["expect"], step["outcome"], step["pass"]), ("nodata", "answered", False))

    async def test_full_profile_runs_every_kind_of_request(self) -> None:
        """Every step of the script in one session, with the reference client's default switches."""
        cloud = await self.start(self.cfg("full", hangup_after=None, require=ONE_SESSION))
        _session, _uplink, _ka, _film, panel = await self.client(cloud, keepalive=False)
        await wait_until(lambda: cloud.transcript.films, 120)
        await wait_until(lambda: any(s["name"] == "capture" for s in cloud.transcript.steps), 30)
        await wait_until(cloud.met, 10)
        summary = await cloud.stop()
        self.assert_passed(cloud, summary)
        got = steps(cloud)
        self.assertEqual([k.split(":", 1)[1] for k in got], [*FIRST_SCRIPT[:8], "asklist", *FIRST_SCRIPT[8:], "code_read", "arm", "disarm",
                                                              "write", "smuggle", "capture"])
        self.assertEqual((got["1:asklist"]["outcome"], got["1:asklist"]["reply_frames"]), ("answered", 2))
        self.assertEqual(got["1:code_read"]["outcome"], "answered")
        self.assertEqual([got[f"1:{n}"]["outcome"] for n in ("arm", "disarm", "write", "smuggle")], ["silent"] * 4)

    # ------------------------------------------------------------ camera capture, collect-then-post

    async def test_capture_request_then_film_upload_in_todays_form(self) -> None:
        cloud = await self.start(self.cfg("capture", hangup_after=None))
        _session, uplink, _ka, film, panel = await self.client(cloud)
        await wait_until(lambda: cloud.transcript.films, 30)
        await wait_until(lambda: uplink.images_acked >= 3 and len(panel.written) >= 8, 5)  # the last image's two acknowledgements trail the upload
        await wait_until(cloud.met, 30)  # the profile's polls come from the keep-alive, every 10 s whatever the time scale
        summary = await cloud.stop()
        self.assert_passed(cloud, summary)
        self.assertTrue(cloud.transcript.header["requirements_as_profile"])  # the capture profile as it is defined: a session, a script, a capture
        result = cloud.transcript.films[0]
        self.assertEqual((result["state"], result["camera"], result["declared"], result["stored"], result["images"], result["audio"]),
                         ("succeeded", 3, 3, 3, 2, 1))
        self.assertEqual(result["pace"], "burst")  # today's client posts in one burst, the one form seen live
        self.assertEqual(film.uploaded, 3)
        self.assertEqual(uplink.images_acked, 3)
        posts = [ln for ln in cloud.transcript.lines if ln.get("dir") == "tx" and ln.get("ch") == "https" and ln.get("path") == "/scripts/pir_film.php"]
        self.assertEqual(len(posts), 3)
        self.assertEqual([p["data_len"] for p in posts], [len(support.JPEG1), len(support.JPEG2), len(support.WAV)])
        written = [f[1:3].hex() for f in panel.written]
        self.assertEqual(written[:8], ["a200", "ad0b", "f407", "f410", "f407", "f410", "f407", "f410"])
        self.assertEqual(set(written[8:]) - {"a200"}, set())  # then only the status reads of a session that stays up while the keep-alive runs
        self.assertFalse([ln for ln in cloud.transcript.lines if ln.get("ch") == "cloud" and ln.get("cls") == "f4"])  # no raw image frame
        self.assertEqual(steps(cloud)["1:capture"]["outcome"], "acked")

    async def test_download_cache_as_deployed_serves_a_repeated_eprom_cycle(self) -> None:
        """The integration's wiring with its download cache on (cloud_uplink.py:71, :448), EPROM cycles only.

        The first cycle goes to the panel. The same cycle on the next session is answered from the
        cache, and the mock cannot tell the difference: the verdict is clean.
        """
        script = ("status", "eprom")
        cloud = await self.start(self.cfg("strict", script_first=script, script_next=script, hangup_after=1.0, require=NO_POLLS))
        _session, uplink, _ka, _film, panel = await self.client(cloud, keepalive=False, cache=3600.0)
        c = cloud.transcript.counters
        await wait_until(lambda: c.get("hangups", 0) >= 2 and c.get("redials", 0) >= 2, 60)
        summary = await cloud.stop()
        self.assert_passed(cloud, summary)
        got = steps(cloud)
        self.assertEqual((got["1:eprom.read"]["outcome"], got["2:eprom.read"]["outcome"]), ("answered", "answered"))
        self.assertEqual((panel.classes().count(0x09), panel.classes().count(0x3E), panel.classes().count(0x0F)), (1, 1, 1))
        self.assertGreaterEqual(uplink.download_cache_hits, 3)

    async def test_download_cache_as_deployed_never_answers_an_eprom_read_that_follows_a_probe(self) -> None:
        """Not a pass: a record of how the reference client behaves with its download cache on.

        The integration runs with the cache on (cloud_uplink.py:71, :448). A probe (enter, exit)
        fills the cache with the answer to 'enter download mode' only. The EPROM cycle that follows
        is answered from the cache for 'enter', then its read finds nothing cached and is dropped
        without an acknowledgement, and the cached 'enter' is forgotten (arbiter.py:738-746). The
        next probe fills the cache again, so the read never reaches the panel. The mock sees silence.
        """
        script = ("status", "probe", "settings", "eprom")
        cloud = await self.start(self.cfg("strict", script_first=script, script_next=script, hangup_after=1.0, require=NO_POLLS))
        _session, uplink, _ka, _film, panel = await self.client(cloud, keepalive=False, cache=3600.0)
        await wait_until(lambda: cloud.transcript.counters.get("hangups", 0) >= 2, 90)
        summary = await cloud.stop()
        got = steps(cloud)
        for conn in (1, 2):  # it does not heal on the next session: the probe refills the cache each time
            self.assertEqual(got[f"{conn}:eprom.enter"]["outcome"], "answered")
            self.assertEqual(got[f"{conn}:eprom.read"]["outcome"], "silent")
            self.assertEqual(got[f"{conn}:eprom.read"]["sends"], 3)
        self.assertFalse(summary["ok"])
        self.assertEqual(panel.classes().count(0x09), 2)  # one real 'enter' per session: the second of each came from the cache
        self.assertEqual(panel.classes().count(0x3E), 0)  # the read never reached the panel
        self.assertGreaterEqual(uplink.download_cache_hits, 2)


class ReviewFindings(support.ReferenceCase):
    """What the review of 17 Dec 2026 found, each as a run of the real reference client, unchanged."""

    scale = SCALE

    # ------------------------------------------------------------ finding 6: the checksum a reply comes with

    async def test_a_panel_that_sends_the_other_checksum_form_passes_the_strict_session(self) -> None:
        """A panel sends its frames with the standard checksum or with the value one higher. The reference
        client's reader takes both (codec.py:377-387) and its uplink passes a reply on as it came
        (arbiter.py:639-647). Only the acknowledgement is put into its standard form (arbiter.py:629-633),
        because that is the one thing the real service was seen to refuse. So the strict mock must take
        the whole first session from a panel that sends the other form on every frame."""
        from pl31.codec import PanelFrameReassembler  # noqa: PLC0415

        panel = TinyPanel(checksum="plus_one", reader=PanelFrameReassembler(max_gap=None))
        cloud = await self.start(self.cfg("strict", hangup_after=None, require=ONE_SESSION))
        await self.client(cloud, keepalive=False, panel=panel)
        await wait_until(cloud.met, 60)
        summary = await cloud.stop()
        self.assert_passed(cloud, summary)
        self.assertEqual([k.split(":", 1)[1] for k in steps(cloud)], FIRST_SCRIPT)
        self.assertIn(bytes.fromhex("0d 02 43 bb 0a"), panel.sent)  # the acknowledgement form the real service refused
        up = [bytes.fromhex(ln["hex"]) for ln in cloud.transcript.lines if ln.get("ch") == "cloud" and ln.get("dir") == "tx"]
        payloads = [wire.parse(raw) for raw in up]
        replies = [f.payload for f in payloads if f.kind == wire.VIS_BBA and f.payload != wire.HELLO]
        self.assertGreaterEqual(len(replies), 24)
        self.assertEqual({wire.checksum_form(r) for r in replies}, {"plus_one"})  # every reply went up as the panel sent it
        acks = [f.payload for f in payloads if f.kind == wire.VIS_ACK]
        self.assertTrue(acks and all(wire.is_canonical_ack(a) for a in acks))  # and no acknowledgement did
        self.assertEqual(support.BEHAVIOURS["bba.checksum"].tag, support.BEHAVIOURS["frame.hex_case"].tag)  # FROM THE REFERENCE CLIENT

    async def test_the_what_if_profile_refuses_the_same_panel(self) -> None:
        """The other belief: the service is as hard on a reply as on an acknowledgement. Today's client fails it."""
        from pl31.codec import PanelFrameReassembler  # noqa: PLC0415

        panel = TinyPanel(checksum="plus_one", reader=PanelFrameReassembler(max_gap=None))
        cloud = await self.start(self.cfg("bba_checksum_exact", script_first=("status",), hangup_after=None, require=ONE_SESSION))
        await self.client(cloud, keepalive=False, panel=panel)
        await wait_until(lambda: cloud.transcript.steps, 30)
        summary = await cloud.stop()
        self.assertFalse(summary["ok"])
        self.assertTrue(support.findings(cloud, "bba.checksum"))

    # ------------------------------------------------------------ finding 7: replies in several frames

    async def test_a_read_of_fourteen_settings_answered_in_spaced_frames_goes_up_whole(self) -> None:
        """Seen live: fourteen frames as much as 1.5 s apart, and a client that listened for 0.5 s lost 12 of them.
        Here the panel leaves 0.7 s between frames, which is over that old limit and under the reference
        client's 1.5 s (arbiter.py:71). The mock runs at half pace so that its own 2 s wait covers it. The
        client's two windows are the integration's own (cloud_uplink.py:95-96): the whole reply takes nine
        seconds here, and at the worst spacing seen it takes twenty, which only the 30 s limit allows."""
        panel = TinyPanel(frame_gap=0.7)
        cloud = await self.start(self.cfg("strict", time_scale=0.5, script_first=("status", "settings_many"), hangup_after=None,
                                          require=ONE_SESSION))
        await self.client(cloud, keepalive=False, panel=panel, uplink_kw=dict(window=10.0, max_window=30.0))
        await wait_until(cloud.met, 40, step=0.05)
        summary = await cloud.stop()
        self.assert_passed(cloud, summary)
        step = steps(cloud)["1:settings_many"]
        self.assertEqual((step["outcome"], step["reply_frames"], step["asked"], step["covered"]), ("answered", 14, 14, 14))
        times = [ln["t_ms"] for ln in cloud.transcript.lines if ln.get("ch") == "cloud" and ln.get("dir") == "tx" and ln.get("cls") == "b0"]
        self.assertEqual(len(times), 14)
        self.assertGreater(times[-1] - times[0], 13 * 600)  # they really did arrive spread over nine seconds

    async def test_table_reads_and_the_ask_list_are_answered(self) -> None:
        cloud = await self.start(self.cfg("strict", script_first=("status", "table", "asklist"), hangup_after=None, require=ONE_SESSION))
        _s, _u, _k, _f, panel = await self.client(cloud, keepalive=False)
        await wait_until(cloud.met, 30)
        summary = await cloud.stop()
        self.assert_passed(cloud, summary)
        got = steps(cloud)
        self.assertEqual([(got[f"1:{n}"]["outcome"], got[f"1:{n}"]["reply_frames"]) for n in ("table.range", "table.list", "asklist")],
                         [("answered", 1), ("answered", 4), ("answered", 2)])
        self.assertEqual(panel.written[1:], [support.script.B0_TABLE_RANGE, support.script.B0_TABLE_LIST, support.script.B0_ASK_LIST])

    # ------------------------------------------------------------ the other regime seen live

    async def test_the_session_that_stays_up_passes_with_the_keep_alive_running(self) -> None:
        """The second regime seen live: no hang-up, a status read every 30 s, the keep-alive polling alongside.
        What makes the real service choose this regime or the other is not known, so both are run."""
        cloud = await self.start(self.cfg("stay_up", script_first=("status",)))
        await self.client(cloud)
        await wait_until(cloud.met, 60)
        summary = await cloud.stop()
        self.assert_passed(cloud, summary)
        self.assertTrue(cloud.transcript.header["requirements_as_profile"])
        self.assertEqual((summary["hangups"], summary["sessions"]), (0, 1))
        self.assertGreaterEqual(summary["polls"], 2)
        self.assertGreaterEqual(cloud.transcript.counters["idle_reads"], 1)

    async def test_a_client_that_never_polls_fails_both_regimes(self) -> None:
        """The mock's two channels do not know of each other, so the session of a client that never polls
        looks perfect. The verdict is what links them: both profiles demand the polls."""
        for name in ("strict", "stay_up"):
            cloud = await self.start(self.cfg(name, script_first=("status",), status_poll=2.0))
            await self.client(cloud, keepalive=False)
            c = cloud.transcript.counters
            if name == "strict":
                await wait_until(lambda: c.get("hangups", 0) >= 2 and c.get("redials", 0) >= 2, 60)
            else:
                await wait_until(lambda: c.get("idle_reads", 0) >= 1, 60)
            summary = await cloud.stop()
            self.assert_clean(cloud)
            self.assertFalse(summary["ok"], name)
            self.assertEqual(self.unmet(cloud), ["polls_min", "poll_gap_max_s"], name)


@unittest.skipUnless(os.environ.get("MOCK_CLOUD_REALTIME") == "1", "set MOCK_CLOUD_REALTIME=1 for the unscaled run (about 90 s)")
class RealTime(Acceptance):
    """The strict profile at the real service's pace, with no client constant touched."""

    scale = 1.0

    async def test_strict_session_hello_script_keepalive_hangup_and_redial(self) -> None:
        cloud = await self.start(self.cfg("strict"))
        from pl31 import CloudSession, Uplink  # noqa: PLC0415
        from pl31.arbiter import DEFAULT_NEVER_FORWARD, DOWNLOAD_TYPES  # noqa: PLC0415
        from pl31.keepalive import UpdateKeepAlive  # noqa: PLC0415

        session = CloudSession("127.0.0.1", cloud.tcp_port, PANEL)
        panel = TinyPanel()
        Uplink(session, panel, allow_download=True, never_forward=DEFAULT_NEVER_FORWARD - DOWNLOAD_TYPES, auto_stealth=False,
               foreign_download_stealth=True, quiet_rx=0.0)
        ka = UpdateKeepAlive(f"https://127.0.0.1:{cloud.https_port}/scripts/update.php", PANEL)
        session.start()
        ka.start()
        self.addAsyncCleanup(session.stop)
        self.addAsyncCleanup(ka.stop)
        c = cloud.transcript.counters
        await wait_until(lambda: c.get("hangups", 0) >= 2 and c.get("redials", 0) >= 2, 150, step=0.2)
        summary = await cloud.stop()
        self.assert_passed(cloud, summary)
        self.assertGreaterEqual(summary["polls"], 4)
        redial = [ln for ln in cloud.transcript.lines if ln.get("event") == "redial"][0]
        self.assertTrue(9000 <= redial["after_ms"] <= 13000, redial)


for _name in [n for n in dir(Acceptance) if n.startswith("test_") and n != "test_strict_session_hello_script_keepalive_hangup_and_redial"]:
    setattr(RealTime, _name, None)  # the unscaled class runs the one long test only

if __name__ == "__main__":
    unittest.main()
