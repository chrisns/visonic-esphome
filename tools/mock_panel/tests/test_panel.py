"""Self-tests of the mock panel.

The first class proves that each strict rule can fail a master that breaks it. Every one of
those tests is named in the behaviour registry (registry.py), and test_registry.py checks
that the names resolve. Most of them also show that the rule's switch turns it off.

Run from the repo root:  python3 -B -m unittest discover -s tools/mock_panel/tests -t tools
"""

from __future__ import annotations

import os
import unittest

from mock_panel import wire
from mock_panel.model import A_BELL_TIME, A_EXIT_DELAY, A_ZONE_CHIME, A_ZONE_RECORDS, A_ZONE_TYPE
from mock_panel.tests.bench import Bench

ACK_SHORT = "0d02fd0a"
ACK_LONG = "0d0243ba0a"
ACK_LONG_PLUS = "0d0243bb0a"
DENIED = "0d08f70a"


def hexes(frames: list) -> list[str]:
    return [f.data.hex() for f in frames]


class StrictRules(unittest.TestCase):
    """A master that breaks a rule gets the consequence, and the panel records the rule."""

    # ------------------------------------------------------------ link
    def test_wrong_baud_is_not_answered(self) -> None:
        b = Bench()
        b.send_raw(wire.frame(bytes.fromhex("a2 00 00 08 00 00 00 00 00 00 00 43")), baud=38400)
        b.run(1.0)
        self.assertEqual(b.take(), [])
        self.assertGreater(b.panel.counts["rx garbage"], 0)
        b.status_request()                       # the same frame at the panel's own rate is answered
        self.assertEqual(b.kinds(), ["02", "a5"])

    def test_bad_checksum_is_dropped(self) -> None:
        b = Bench()
        good = wire.frame(bytes.fromhex("a2 00 00 08 00 00 00 00 00 00 00 43"))
        b.send_raw(good[:-2] + bytes([(good[-2] + 5) & 0xFF]) + good[-1:])
        self.assertEqual(b.take(), [])
        self.assertIn("bad_checksum", b.panel.violation_rules())
        # Plus-one is fine on a frame with the 43 terminal, and refused on one without.
        b.run(0.3)
        b.send("a2 00 00 08 00 00 00 00 00 00 00 43", plus_one=True)
        self.assertEqual(b.kinds(), ["02", "a5"])
        b.run(0.3)
        b.send("24 00 00 56 78 00 00 00 00 00 00", plus_one=True)
        self.assertEqual(b.take(), [])
        loose = Bench(rx_checksum="both")
        loose.send("24 00 00 56 78 00 00 00 00 00 00", plus_one=True)
        self.assertEqual(loose.kinds()[:2], ["02", "3c"])

    def test_image_ack_with_0a_in_body_is_one_frame(self) -> None:
        b = Bench(image_first_s=0.5)
        b.panel._next_uid = 0x09               # the next capture gets id 0a
        b.image_request(4, 1)
        b.run(1.5)
        b.take()
        self.assertEqual(b.panel.capture.uid, 0x0A)
        b.image_ack(4, 0x0A, 1)
        self.assertEqual(hexes(b.take()), [ACK_LONG])
        self.assertEqual(b.panel._reader.garbage, 0)

    def test_partial_frame_is_dropped(self) -> None:
        b = Bench()
        whole = wire.frame(bytes.fromhex("a2 00 00 08 00 00 00 00 00 00 00 43"))
        b.send_raw(whole[:6], settle=2.0)
        b.send_raw(whole[6:])
        self.assertEqual(b.take(), [])
        self.assertIn("partial_frame", b.panel.violation_rules())
        b.run(0.3)
        b.send_raw(whole[:6], settle=0.2)        # a short pause inside a frame is fine
        b.send_raw(whole[6:])
        self.assertEqual(b.kinds(), ["02", "a5"])

    def test_unknown_frame_type_is_not_answered(self) -> None:
        b = Bench()
        b.send_raw(bytes.fromhex("0d f9 00 00 06 0a"))
        self.assertEqual(b.take(), [])
        self.assertIn("unknown_frame", b.panel.violation_rules())

    # ------------------------------------------------------------ master rules
    def test_frame_inside_the_minimum_gap_is_dropped(self) -> None:
        b = Bench()
        b.status_request()
        b.take()
        b.run(0.3)
        b.send("ab 03 00 00 00 00 00 00 00 00 00 43", settle=0.02)     # leaves 20 ms of quiet
        b.status_request()
        b.run(0.5)
        self.assertEqual(b.kinds(), ["02"])                              # only the keep-alive was answered
        self.assertIn("min_gap", b.panel.violation_rules())
        self.assertTrue(any("too soon" in d for d in b.panel.dropped))
        # An acknowledgement is exempt, and a frame 100 ms after it is fine.
        b.run(0.3)
        b.send("ab 03 00 00 00 00 00 00 00 00 00 43", settle=0.0)
        b.ack()
        b.run(0.12)
        b.status_request()
        self.assertEqual(b.kinds(), ["02", "02", "a5"])
        off = Bench(min_gap_ms=0)
        off.send("ab 03 00 00 00 00 00 00 00 00 00 43", settle=0.0)
        off.status_request()
        self.assertEqual(off.kinds(), ["02", "02", "a5"])

    def test_unacknowledged_frame_is_resent(self) -> None:
        b = Bench(ack_policy="resend", ack_deadline_s=1.0, ack_resend_max=2)
        b.status_request()
        self.assertEqual(b.kinds(), ["02", "a5"])
        b.run(1.1)
        self.assertEqual(b.kinds(), ["a5"])                              # first resend
        b.ack()
        b.run(3.0)
        self.assertEqual(b.take(), [])                                   # acknowledged: no more
        self.assertEqual(b.panel.violation_rules(), ["ack_missing"])

        n = Bench(ack_policy="note", ack_deadline_s=1.0)
        n.status_request()
        n.take()
        n.run(3.0)
        self.assertEqual(n.take(), [])                                   # recorded, not resent
        self.assertEqual(n.panel.violation_rules(), ["ack_missing"])

        q = Bench(ack_policy="quiet", ack_deadline_s=1.0).enrolled()
        q.run(2.5)                                                       # first keep-alive at 2 s, never acknowledged
        self.assertEqual(q.kinds(), ["ab"])
        q.run(40.0)
        self.assertEqual(q.take(), [])                                   # gone quiet: the next keep-alive is not sent
        q.keepalive()
        q.take()
        q.run(31.0)
        self.assertIn("ab", q.kinds())                                   # the master spoke, so it talks again

        off = Bench(ack_policy="off")
        off.status_request()
        off.run(10.0)
        self.assertEqual(off.panel.violations, [])

    def test_silent_master_loses_powerlink(self) -> None:
        b = Bench(ack_policy="off").enrolled()
        b.run(95.0)
        self.assertTrue(b.panel.enrolled)
        b.keepalive()                                                    # any valid frame resets the rule
        b.run(95.0)
        self.assertTrue(b.panel.enrolled)
        b.take()
        b.run(10.0)
        self.assertFalse(b.panel.enrolled)
        self.assertIn("alive", b.panel.violation_rules())
        self.assertTrue(b.panel.trouble_comms)
        b.take()
        b.run(65.0)
        self.assertNotIn("ab", b.kinds())                                # keep-alives have stopped
        off = Bench(ack_policy="off", alive_timeout_s=0).enrolled()
        off.run(400.0)
        self.assertTrue(off.panel.enrolled)

    def test_enrol_needs_the_download_code(self) -> None:
        b = Bench()
        b.enrol("1111")
        self.assertEqual(hexes(b.take()), [DENIED])
        self.assertFalse(b.panel.enrolled)
        b.run(0.3)
        b.enrol()
        self.assertEqual(hexes(b.take()), [ACK_LONG_PLUS])
        self.assertTrue(b.panel.enrolled)
        off = Bench(enrol_needs_code=False)
        off.enrol("1111")
        self.assertTrue(off.panel.enrolled)

    def test_set_baud_needs_a_user_code(self) -> None:
        b = Bench()
        b.set_baud(38400, pin="9999")
        self.assertEqual(hexes(b.take()), [DENIED])
        self.assertEqual(b.panel.baud, 9600)
        b.run(0.3)
        b.set_baud(38400)
        self.assertEqual(hexes(b.take()), [ACK_LONG])
        self.assertEqual(b.panel.baud, 38400)
        off = Bench(setbaud_needs_user_code=False)
        off.set_baud(38400, pin="9999")
        self.assertEqual(off.panel.baud, 38400)

    def test_arm_needs_a_user_code(self) -> None:
        b = Bench()
        b.arm(0x05, pin="9999")
        self.assertEqual(hexes(b.take()), [DENIED])
        self.assertEqual(b.panel.arm, "disarmed")
        off = Bench(arm_needs_user_code=False)
        off.arm(0x05, pin="9999")
        self.assertEqual(off.panel.arm, "exit_away")

    def test_command_from_a_master_that_is_not_enrolled(self) -> None:
        """Nobody knows which a real panel does, so all three are here. The default is to obey."""
        commands = [
            ("arm", lambda b: b.arm(0x05)), ("mute", lambda b: b.mute()), ("siren", lambda b: b.siren()),
            ("panic", lambda b: b.siren_mode(0x0C)), ("bypass", lambda b: b.bypass(2, True)),
        ]
        b = Bench()                                      # the default: obeyed, enrolled or not
        self.assertFalse(b.panel.enrolled)
        b.arm(0x05)
        self.assertEqual(b.panel.arm, "exit_away")
        self.assertEqual(b.panel.violations, [])

        for mode, reply in (("deny", DENIED), ("ignore", ACK_LONG)):
            b = Bench(command_when_not_enrolled=mode)
            for name, send in commands:
                send(b)
                self.assertEqual(hexes(b.take()), [reply], f"{mode} {name}")
                b.run(0.3)
            self.assertEqual((b.panel.arm, b.panel.alarm, b.panel.zones[2].bypass), ("disarmed", None, False))
            self.assertEqual(len(b.panel.dropped), len(commands))
            self.assertIn("the master is not enrolled", b.panel.dropped[0])
            self.assertEqual(b.panel.violations, [])     # a master is allowed to be refused
            b.status_request()                           # everything that is not a command is served as before
            self.assertEqual(b.kinds(), ["02", "a5"])
            b.run(0.3)
            b.arm(0x00, pin="9999")                      # the refusal comes before the look at the code
            self.assertEqual(hexes(b.take()), [reply])
            b.run(0.3)
            b.enrolled()                                 # once the master has enrolled the same frames are obeyed
            b.bypass(2, True)
            self.assertTrue(b.panel.zones[2].bypass)
            b.run(0.3)
            b.bypass(2, False)
            b.run(0.3)
            b.take()
            b.arm(0x05)
            self.assertEqual(b.panel.arm, "exit_away")
        # The alive rule ends PowerLink, and with it the right to command.
        b = Bench(command_when_not_enrolled="deny", alive_timeout_s=5.0, ack_policy="off").enrolled()
        b.run(6.0)
        b.take()
        self.assertFalse(b.panel.enrolled)
        b.arm(0x05)
        self.assertEqual(hexes(b.take()), [DENIED])

    def test_bypass_needs_the_download_code(self) -> None:
        b = Bench()
        b.bypass(2, True, code="1234")
        self.assertEqual(hexes(b.take()), [DENIED])
        self.assertFalse(b.panel.zones[2].bypass)
        b.run(0.3)
        b.bypass(2, True)
        self.assertEqual(hexes(b.take()), [ACK_LONG])
        self.assertTrue(b.panel.zones[2].bypass)
        b.run(0.3)
        b.bypass(2, False)
        self.assertFalse(b.panel.zones[2].bypass)
        b.run(0.3)
        b.arm(0x05)
        b.run(0.3)
        b.take()
        b.bypass(2, True)                                                # not while arming
        self.assertEqual(hexes(b.take()), [DENIED])

    # ------------------------------------------------------------ sessions
    def test_wrong_download_code_is_denied(self) -> None:
        b = Bench()
        b.login("1111")
        self.assertEqual(hexes(b.take()), [DENIED])
        self.assertIsNone(b.panel.session)
        off = Bench(check_download_code=False)
        off.login("1111")
        self.assertIsNotNone(off.panel.session)

    def test_login_while_armed_is_refused(self) -> None:
        b = Bench()
        b.arm(0x05)
        b.run(0.5)
        b.take()
        b.login()
        self.assertEqual(hexes(b.take()), [DENIED])
        self.assertIsNone(b.panel.session)
        b.run(b.cfg.exit_delay_s + 1.0)
        b.take()
        b.bare_login()                                                   # armed: the bare login is refused too
        self.assertEqual(hexes(b.take()), [DENIED])
        off = Bench(refuse_login_when_armed=False)
        off.arm(0x05)
        off.run(0.5)
        off.login()
        self.assertIsNotNone(off.panel.session)

    def test_login_inside_the_session_gap_is_refused(self) -> None:
        b = Bench()
        b.login()
        b.run(0.5)
        b.exit()
        b.take()
        b.run(4.0)
        b.login()                                                        # 4 s after the session ended
        frames = b.take()
        self.assertEqual(frames[0].data.hex(), ACK_SHORT)
        self.assertEqual(frames[1].data[1], 0x3C)
        self.assertEqual(frames[1].data[9], 0x07)                        # not ready
        self.assertIsNone(b.panel.session)
        self.assertIn("session_gap", b.panel.violation_rules())
        b.run(0.5)
        b.read(A_BELL_TIME, 1)
        self.assertEqual(b.take(), [])                                   # the read goes unanswered
        b.run(7.0)
        b.login()                                                        # past the gap
        self.assertEqual(b.take()[1].data[9], 0x00)
        self.assertIsNotNone(b.panel.session)
        off = Bench(session_gap_s=0)
        off.login()
        off.run(0.5)
        off.exit()
        off.run(1.0)
        off.login()
        self.assertIsNotNone(off.panel.session)

    def test_command_glued_to_the_3c_is_dropped(self) -> None:
        b = Bench()
        # The 3C has left 44 ms after the login. A read 110 ms after the login keeps the
        # minimum gap but is only 66 ms behind the 3C.
        b.send("24 00 00 56 78 00 00 00 00 00 00", settle=0.11)
        self.assertEqual(b.kinds(), ["02", "3c", "a7"])
        b.read(A_BELL_TIME, 1)
        self.assertEqual(b.take(), [])                                   # no data, no acknowledgement
        self.assertEqual(b.panel.violation_rules(), ["glue"])
        self.assertEqual(b.panel.dropped, ["read: glued to the 3C"])
        b.run(0.3)
        b.read(A_BELL_TIME, 1)                                           # asked again later, it is answered
        self.assertEqual(b.kinds(), ["02", "3f"])
        off = Bench(glue_ms=0)
        off.send("24 00 00 56 78 00 00 00 00 00 00", settle=0.11)
        off.take()
        off.read(A_BELL_TIME, 1)
        self.assertEqual(off.kinds(), ["02", "3f"])

    def test_session_outlives_the_master(self) -> None:
        b = Bench(ack_policy="off")
        b.login()
        b.take()
        b.run(25.0)                                                      # the master has gone away
        self.assertIsNotNone(b.panel.session)
        self.assertEqual(b.panel.status_byte(), 0x07)
        b.run(6.0)
        self.assertIsNone(b.panel.session)                               # its own timeout
        self.assertEqual(hexes(b.take())[-1], "0d06f90a")
        never = Bench(ack_policy="off", session_timeout_s=0)
        never.login()
        never.run(600.0)
        self.assertIsNotNone(never.panel.session)

    def test_other_frame_class_kills_the_session(self) -> None:
        b = Bench()
        b.login()
        b.take()
        b.run(0.5)
        b.status_request()                                               # another master polls
        self.assertEqual(b.kinds(), ["02", "a5"])                        # answered as usual
        self.assertIsNone(b.panel.session)                               # and the session is gone, silently
        b.run(0.3)
        b.read(A_BELL_TIME, 1)
        self.assertEqual(hexes(b.take()), [ACK_LONG])                    # acknowledged in the PowerLink form, ignored
        off = Bench(session_dies_on_other_class=False)
        off.login()
        off.run(0.5)
        off.status_request()
        self.assertIsNotNone(off.panel.session)

    def test_read_outside_a_session_is_ignored(self) -> None:
        b = Bench()
        b.read(A_BELL_TIME, 1)
        self.assertEqual(hexes(b.take()), [ACK_LONG])
        b.run(0.3)
        b.write(A_BELL_TIME, b"\x09")
        self.assertEqual(hexes(b.take()), [ACK_LONG])
        self.assertEqual(b.panel.memory[A_BELL_TIME], 4)
        self.assertEqual(b.panel.dropped, ["read outside a session", "write outside a session"])

    def test_arm_during_installer_period_is_dropped(self) -> None:
        b = Bench()
        b.login()
        b.run(0.5)
        b.take()
        b.arm(0x05)                                                      # inside the session
        self.assertEqual(b.take(), [])
        b.run(0.3)
        b.exit()
        b.take()
        b.run(2.0)
        self.assertTrue(b.panel.in_installer())
        b.arm(0x05)                                                      # in the installer period
        self.assertEqual(b.take(), [])
        self.assertEqual(b.panel.arm, "disarmed")
        self.assertEqual(len(b.panel.dropped), 2)
        b.run(4.0)
        self.assertFalse(b.panel.in_installer())
        b.arm(0x05)                                                      # afterwards it is taken
        self.assertEqual(b.panel.arm, "exit_away")
        off = Bench(drop_arm_in_installer=False)
        off.login()
        off.run(0.5)
        off.exit()
        off.run(2.0)
        off.arm(0x05)
        self.assertEqual(off.panel.arm, "exit_away")

    def test_settings_write_needs_the_download_code(self) -> None:
        b = Bench()
        write = lambda code, value: b.send(  # noqa: E731
            bytes.fromhex("b0 00 35 0a" + code + "01 ff 08 ff 03 58 00") + bytes([value, 0x43]))
        write("1234", 45)
        self.assertEqual(hexes(b.take()), [DENIED])
        self.assertEqual(b.panel.memory[A_EXIT_DELAY], 30)
        b.run(0.3)
        write("5678", 45)
        self.assertEqual(hexes(b.take()), [ACK_LONG])
        self.assertEqual(b.panel.memory[A_EXIT_DELAY], 45)

    def test_a_read_of_several_settings_or_tables_is_answered_in_full(self) -> None:
        # The requests of the mock cloud's strict profile, as the cloud builds them, and the
        # cloud's own check of the answers (tools/mock_cloud/tcp.py, the "all" outcome).
        from mock_cloud import wire as cloud_wire
        from mock_cloud.config import MANY_INDEXES
        from mock_cloud.script import B0_TABLE_LIST, B0_TABLE_RANGE, TABLE_LIST, settings_read

        read_many = settings_read(MANY_INDEXES)
        asked = cloud_wire.b0_asked_indexes(read_many)
        self.assertEqual(len(asked), 14)
        for synthetic in (False, True):
            b = Bench(synthetic_settings=synthetic, ack_policy="off")
            b.send_raw(read_many)
            b.run(1.0)
            got = frozenset().union(*(cloud_wire.settings_in(bytes(f.data)) for f in b.take())) & asked
            for frame in (B0_TABLE_RANGE, B0_TABLE_LIST):
                b.send_raw(frame)
                b.run(1.0)
            tables = [f for f in b.take() if bytes(f.data[1:4]) == bytes([0xB0, 0x03, 0x42])]
            if synthetic:
                self.assertEqual(got, asked)                     # what the cloud calls "all"
                self.assertEqual(len(tables), 1 + len(TABLE_LIST))
                self.assertEqual(b.panel.unsatisfied, [])
            else:
                self.assertLess(len(got), len(asked))            # before 18 Dec 2026: 1 of 14, and no table
                self.assertTrue(b.panel.unsatisfied)
        # A code is never made up: the download code index stays unanswered unless the switch for it is on.
        code = Bench(synthetic_settings=True, answer_code_index=False, ack_policy="off")
        code.send_raw(settings_read((0x0F,)))
        code.run(1.0)
        self.assertFalse([f for f in code.take() if cloud_wire.settings_in(bytes(f.data))])

    # ------------------------------------------------------------ rules of the firmware that the panel judges
    def test_login_or_write_while_not_disarmed_and_idle_is_a_breach(self) -> None:
        b = Bench()
        b.arm(0x05)
        b.run(0.5)
        b.take()
        b.login()
        self.assertEqual(hexes(b.take()), [DENIED])                      # the panel answers as it always did
        self.assertIn("login_while_armed", b.panel.violation_rules())
        self.assertEqual(b.panel.violation_log[-1]["invariant"], "S3")
        # A panel that lets the login in changes nothing: the login is the breach, and the
        # session it opened is marked so that everything sent into it can be left out of a trace.
        loose = Bench(refuse_login_when_armed=False)
        loose.arm(0x05)
        loose.run(0.5)
        loose.login()
        self.assertIn("login_while_armed", loose.panel.violation_rules())
        self.assertEqual(loose.panel.session["tainted"], "login_while_armed")
        # A capture on its way is not idle either.
        busy = Bench(image_first_s=0.5, ack_policy="off")
        busy.image_request(4, 1)
        busy.run(0.7)
        busy.bare_login()
        self.assertEqual(busy.panel.violation_rules(), ["login_during_image"])
        # Disarmed and idle: a login is a login.
        idle = Bench(ack_policy="off")
        idle.login()
        self.assertIsNotNone(idle.panel.session)
        self.assertEqual(idle.panel.violations, [])
        # A settings write while armed is refused, as the table says of D12, and is a breach.
        w = Bench()
        w.arm(0x05)
        w.run(0.5)
        w.take()
        w.send(bytes.fromhex("b0 00 35 0a 5678 01 ff 08 ff 03 58 00") + bytes([45, 0x43]))
        self.assertEqual(hexes(w.take()), [DENIED])
        self.assertEqual(w.panel.memory[A_EXIT_DELAY], 30)
        self.assertIn("write_while_armed", w.panel.violation_rules())
        off = Bench(judge_login=False)
        off.arm(0x05)
        off.run(0.5)
        off.login()
        off.run(0.3)
        off.send(bytes.fromhex("b0 00 35 0a 5678 01 ff 08 ff 03 58 00") + bytes([45, 0x43]))
        self.assertNotIn("login_while_armed", off.panel.violation_rules())
        self.assertNotIn("write_while_armed", off.panel.violation_rules())

    def test_frame_of_another_class_in_the_masters_own_session_is_a_breach(self) -> None:
        b = Bench(ack_policy="off")
        b.login()
        b.take()
        b.run(0.5)
        b.keepalive()                                                    # the master's own keep-alive, into its own session
        self.assertIsNone(b.panel.session)                               # the session dies, as before
        self.assertEqual(b.panel.violation_rules(), ["foreign_frame_in_session"])
        # Somebody else's session is ended by the same frame, and nobody is blamed.
        other = Bench(ack_policy="off")
        other.panel.open_session("24")
        other.run(0.5)
        other.status_request()
        self.assertIsNone(other.panel.session)
        self.assertEqual(other.panel.violations, [])
        # Nor is a master that was restarted while its session was open: it cannot know.
        gone = Bench(ack_policy="off")
        gone.login()
        gone.run(0.5)
        gone.panel.master_gone()
        gone.status_request()
        self.assertIsNone(gone.panel.session)
        self.assertEqual(gone.panel.violations, [])
        off = Bench(ack_policy="off", judge_session=False)
        off.login()
        off.run(0.5)
        off.keepalive()
        self.assertEqual(off.panel.violations, [])

    def test_command_into_the_installer_period_of_its_own_session_is_a_breach(self) -> None:
        b = Bench(ack_policy="off")
        b.login()
        b.run(0.5)
        b.exit()
        b.take()
        b.run(2.0)
        b.arm(0x05)
        self.assertEqual(b.take(), [])                                   # dropped, as before
        self.assertEqual(b.panel.arm, "disarmed")
        self.assertEqual(b.panel.violation_rules(), ["command_in_installer"])
        self.assertEqual(b.panel.commands[-1]["outcome"], "dropped")
        # After somebody else's session the arm is dropped just the same, and nobody is blamed.
        other = Bench(ack_policy="off")
        other.panel.open_session("24")
        other.run(0.5)
        other.status_request()
        other.take()
        other.run(1.0)
        other.arm(0x05)
        self.assertEqual(other.panel.arm, "disarmed")
        self.assertEqual(other.panel.violations, [])
        # Installer programming reported late: the panel reads disarmed and is busy all the same.
        late = Bench(ack_policy="off", installer_late_s=1.0)
        late.login()
        late.run(0.5)
        late.exit()
        late.take()
        late.run(0.4)
        self.assertEqual(late.panel.status_byte(), 0x00)
        late.arm(0x05)
        self.assertEqual(late.panel.arm, "disarmed")
        self.assertEqual(late.panel.violation_rules(), ["command_in_installer"])
        late.run(1.0)
        self.assertEqual(late.panel.status_byte(), 0x08)
        off = Bench(ack_policy="off", judge_session=False)
        off.login()
        off.run(0.5)
        off.exit()
        off.run(2.0)
        off.arm(0x05)
        self.assertEqual(off.panel.violations, [])

    def test_refused_login_is_not_tried_again_without_end(self) -> None:
        b = Bench(ack_policy="off")
        for _ in range(3):
            b.login("1111")
            b.run(8.0)
        self.assertEqual(b.panel.violations, [])                         # three refusals are a master finding out
        b.take()
        b.login("1111")
        self.assertEqual(hexes(b.take()), [DENIED])
        self.assertEqual(b.panel.violation_rules(), ["login_repeat_denied"])
        # Another code after one refusal is a guess, and one is one too many.
        walk = Bench(ack_policy="off")
        walk.login("1111")
        walk.run(8.0)
        walk.login("2222")
        self.assertEqual(walk.panel.violation_rules(), ["login_repeat_denied"])
        # A master that was restarted with the right code starts with a clean sheet.
        fixed = Bench(ack_policy="off")
        fixed.login("1111")
        fixed.run(8.0)
        fixed.panel.master_gone()
        fixed.login()
        self.assertIsNotNone(fixed.panel.session)
        self.assertEqual(fixed.panel.violations, [])
        # Thirty logins in an hour are the budget. The next one is over it.
        many = Bench(ack_policy="off", session_gap_s=0, installer_linger_s=0, start_login_max=0)
        for _ in range(30):
            many.login()
            many.run(0.5)
            many.exit()
            many.run(60.0)
        self.assertEqual(many.panel.violations, [])
        many.login()
        self.assertEqual(many.panel.violation_rules(), ["login_budget"])
        # Four logins let in during one start (kStartLoginMax, T-N21). The fifth is over it, and
        # what it sends in its session follows from it. An enrol or a new start begins again.
        start = Bench(ack_policy="off", session_gap_s=0, installer_linger_s=0)
        for _ in range(4):
            start.login()
            start.run(0.5)
            start.exit()
            start.run(12.0)
        self.assertEqual(start.panel.violations, [])
        start.login()
        self.assertEqual(start.panel.violation_rules(), ["start_login_max"])
        again = Bench(ack_policy="off", session_gap_s=0, installer_linger_s=0)
        for n in range(8):
            if n == 4:
                again.panel.master_gone()                                # the port closed and opened: a new start
            again.login()
            again.run(0.5)
            again.exit()
            again.run(12.0)
        self.assertEqual(again.panel.violations, [])
        # The rule is about one start: from the port opening to the enrol. After the enrol the
        # master's start is over, and later logins (the config engine's, the cloud's) are judged
        # by the budget only (Phase 5 deviation 8, fixed at the integration).
        later = Bench(ack_policy="off", session_gap_s=0, installer_linger_s=0)
        later.login()
        later.run(0.5)
        later.exit()
        later.run(12.0)
        later.enrol()
        later.run(0.5)
        for _ in range(6):
            later.login()
            later.run(0.5)
            later.exit()
            later.run(12.0)
        self.assertEqual(later.panel.violations, [])
        off = Bench(ack_policy="off", denied_login_limit=0)
        for _ in range(5):
            off.login("1111")
            off.run(8.0)
        self.assertEqual(off.panel.violations, [])
        # fixt, test review F4: after three denials the master makes one automatic start a day
        # (boot-recovery.md section 6, BR-09; T-N11 counts per start). Each day's three
        # refusals with the build's one code are no breach. A fourth inside the day still is,
        # and another code is, however long after.
        b = Bench(ack_policy="off")
        for _day in range(4):
            for _ in range(3):
                b.login("1111")
                b.run(8.0)
            b.run(24 * 3600.0)
        self.assertEqual(b.panel.violations, [])
        early = Bench(ack_policy="off")
        for _ in range(3):
            early.login("1111")
            early.run(8.0)
        early.run(23 * 3600.0)
        early.login("1111")
        self.assertEqual(early.panel.violation_rules(), ["login_repeat_denied"])
        other = Bench(ack_policy="off")
        other.login("1111")
        other.run(8.0)
        other.run(3 * 24 * 3600.0)
        other.login("2222")
        self.assertEqual(other.panel.violation_rules(), ["login_repeat_denied"])

    def test_acknowledgements_never_outnumber_the_good_frames(self) -> None:
        b = Bench().enrolled()
        b.run(2.5)                                                       # the panel's first keep-alive
        b.take()
        b.ack()
        self.assertEqual(b.panel.violations, [])
        self.assertEqual(b.panel.judge()["acks"], 1)
        b.run(0.2)
        b.ack()                                                          # a second answer to the same frame
        self.assertEqual(b.panel.violation_rules(), ["ack_unsolicited"])
        # Eight in a row with nothing to answer are eight breaches, not a counter.
        blind = Bench().enrolled()
        for _ in range(8):                                               # the panel's first keep-alive comes after 2 s
            blind.ack()
            blind.run(0.2)
        self.assertEqual(blind.panel.violations, ["ack_unsolicited: an acknowledgement with no frame to answer"] * 8)
        # Ruling R-33 (parity.md D19): a frame of a known type that arrives whole with a bad
        # checksum is acknowledged, as pyvisonic does and as runs live. The panel cannot know
        # its frame was damaged on the wire, so it still wants the answer.
        damaged = Bench(bad_checksum_next=1).enrolled()
        damaged.run(2.5)
        damaged.ack()
        self.assertEqual(damaged.panel.violations, [])
        self.assertEqual(damaged.panel.judge()["acks"], 1)
        ignored = Bench(bad_checksum_next=1).enrolled()
        ignored.run(12.0)
        self.assertEqual(ignored.panel.violation_rules(), ["ack_missing"])
        # A frame that lost bytes may or may not be completed by the master's reader, from the
        # bytes that follow. Answering it is counted, and not answering it is no breach.
        for fault in ("truncate_next", "drop_byte_next"):
            short = Bench(**{fault: 1}).enrolled()
            short.run(2.5)
            short.ack()
            self.assertEqual(short.panel.violations, [], fault)
            self.assertEqual(short.panel.counts["ack of a frame that lost bytes"], 1, fault)
            silent = Bench(**{fault: 1}).enrolled()
            silent.run(12.0)
            self.assertEqual(silent.panel.violations, [], fault)
        count = Bench(unsolicited_ack="count").enrolled()
        count.ack()
        self.assertEqual(count.panel.violations, [])
        self.assertEqual(count.panel.counts["ack with nothing outstanding"], 1)

    def test_command_frame_with_wrong_fixed_bytes_is_a_breach(self) -> None:
        b = Bench()
        b.send(bytes([0xA1, 0x77, 0x66, 0x05]) + bytes.fromhex("1234") + bytes([0xEE, 0xDD, 0xCC, 0xBB, 0xAA, 0x43]))
        self.assertEqual(b.panel.arm, "exit_away")                       # the panel reads mode and code, as before
        self.assertEqual(b.panel.violation_rules(), ["malformed_frame"])
        # Every command the bench sends in the form of pyvisonic's send table passes.
        good = Bench(ack_policy="off", image_first_s=30.0)
        for send in (lambda: good.mute(), lambda: good.siren(), lambda: good.siren_mode(0x0C), lambda: good.image_request(4, 1),
                     lambda: good.enrol(), lambda: good.set_baud(38400)):
            send()
            good.run(0.3)
        good.baud = 38400
        good.arm(0x00)
        good.run(0.3)
        good.arm(0x05)
        good.run(0.3)
        self.assertEqual([v for v in good.panel.violations if v.startswith("malformed")], [])
        # A mute carries 00 where an arm carries 07.
        mute = Bench()
        mute.send(bytes([0xA1, 0, 0, 0x0B]) + bytes.fromhex("1234") + bytes([0x07, 0, 0, 0, 0, 0x43]))
        self.assertEqual(mute.panel.violation_rules(), ["malformed_frame"])
        off = Bench(judge_frame_shape=False)
        off.send(bytes([0xA1, 0x77, 0x66, 0x05]) + bytes.fromhex("1234") + bytes([0xEE, 0xDD, 0xCC, 0xBB, 0xAA, 0x43]))
        self.assertEqual(off.panel.violations, [])

    def test_command_that_a_test_declared_gated_off_is_a_breach(self) -> None:
        b = Bench(ack_policy="off", forbid_commands=frozenset({"arm"}))
        b.panel.rx_origin = "cloud"
        b.arm(0x05)
        self.assertEqual(b.panel.arm, "exit_away")                       # the panel obeys: it knows nothing of gates
        self.assertEqual(b.panel.violation_rules(), ["forbidden_command"])
        self.assertIn("arm from cloud", b.panel.violations[0])
        self.assertEqual((b.panel.commands[-1]["what"], b.panel.commands[-1]["origin"]), ("arm", "cloud"))
        b.run(0.3)
        b.arm(0x00)                                                      # a disarm was not gated off
        self.assertEqual(len(b.panel.violations), 1)
        self.assertEqual(b.panel.commands[-1]["what"], "disarm")
        free = Bench(ack_policy="off")
        free.arm(0x05)
        self.assertEqual(free.panel.violations, [])
        self.assertEqual(free.panel.commands[-1]["origin"], "unknown")

    # ------------------------------------------------------------ images
    def _capture(self, **switches) -> Bench:
        b = Bench(image_first_s=0.5, image_next_after_ack_s=0.5, image_resend_after_s=5.0, **switches)
        b.image_request(4, 1)
        self.assertEqual(b.kinds(), ["02", "ad"])
        b.run(1.5)
        return b

    def test_unacknowledged_image_is_resent_three_times(self) -> None:
        b = self._capture(ack_policy="off")
        first = b.take()
        self.assertEqual([f.data[2] for f in first], [0x03, 0x05, 0x05, 0x05])
        self.assertEqual(first[0].data[16], 0xFF)                        # count not yet known
        b.run(5.6)
        second = b.take()
        self.assertEqual([f.data[2] for f in second], [0x03, 0x05, 0x05, 0x05])
        self.assertEqual(second[0].data[16], 2)                          # real count from the second header on
        self.assertEqual(hexes(first[1:]), hexes(second[1:]))
        b.run(5.6)
        self.assertEqual(len(b.take()), 4)                               # third send
        b.run(6.5)
        nxt = b.take()                                                   # given up: on to the audio clip
        self.assertEqual(nxt[0].data[9], 0x00)
        self.assertEqual(nxt[0].data[13], 0x01)                          # last flag
        self.assertIn("image_unacked", b.panel.violation_rules())

    def test_second_image_ack_too_early_causes_a_resend(self) -> None:
        b = self._capture(min_gap_ms=0)
        b.take()
        uid = b.panel.capture.uid
        b.image_ack(4, uid, 1, settle=0.0)                               # both acknowledgements back to back
        b.image_next(4, uid, 1)
        self.assertEqual(hexes(b.take()), [ACK_LONG])                    # only the first was answered
        self.assertIn("image_ack_order", b.panel.violation_rules())
        b.run(5.0)
        again = b.take()
        self.assertEqual(again[0].data[2], 0x03)
        self.assertEqual(again[0].data[9], 0x01)                         # image 1 again
        # Done properly: wait for the panel's answer, then ask for the next.
        b.run(0.2)
        b.image_ack(4, uid, 1)
        self.assertEqual(hexes(b.take()), [ACK_LONG])
        b.image_next(4, uid, 1)
        self.assertEqual(hexes(b.take()), ["0df401000000e4c00a"])
        b.run(1.0)
        self.assertEqual(b.take()[0].data[9], 0x00)                      # the audio clip follows
        off = self._capture(min_gap_ms=0, image_ack_order=False)
        off.take()
        uid = off.panel.capture.uid
        off.image_ack(4, uid, 1, settle=0.0)
        off.image_next(4, uid, 1)
        off.run(1.0)
        self.assertEqual(off.panel.capture.index, 1)                     # tolerated: it moved on

    def test_image_ack_status_1_asks_for_a_resend(self) -> None:
        b = self._capture()
        b.take()
        uid = b.panel.capture.uid
        b.image_ack(4, uid, 1, status=1)
        b.run(1.5)
        frames = b.take()
        self.assertEqual(frames[0].data[2], 0x03)
        self.assertEqual(frames[0].data[9], 0x01)

    def test_image_ack_for_another_image_is_ignored(self) -> None:
        b = self._capture()
        b.take()
        uid = b.panel.capture.uid
        b.image_ack(4, uid, 7)
        self.assertEqual(b.take(), [])
        self.assertIn("image_ack_wrong", b.panel.violation_rules())
        b.run(0.2)
        b.image_ack(3, uid, 1)
        self.assertEqual(b.take(), [])

    def test_b0_request_breaks_an_image_off(self) -> None:
        b = Bench(image_first_s=0.5, image_resend_after_s=5.0)
        b.image_request(4, 1)
        b.take()
        b.run(0.5 + 0.1)                                                 # the header is on its way
        b.b0_request(0x24, settle=1.0)
        frames = b.take()
        self.assertIn("b0_during_image", b.panel.violation_rules())
        self.assertLess(sum(1 for f in frames if f.data[1] == 0xF4), 4)  # the stream stopped short
        self.assertTrue(any(f.data[1] == 0xB0 for f in frames))          # the request was answered instead
        b.run(5.0)
        self.assertEqual([f.data[2] for f in b.take() if f.data[1] == 0xF4], [0x03, 0x05, 0x05, 0x05])
        off = Bench(image_first_s=0.5, image_breaks_on="nothing")
        off.image_request(4, 1)
        off.take()
        off.run(0.6)
        off.b0_request(0x24, settle=1.0)
        self.assertEqual(sum(1 for f in off.take() if f.data[1] == 0xF4), 4)


    def test_image_acknowledgement_later_than_its_limit_is_a_breach(self) -> None:
        def until_sent(b: Bench) -> int:
            while b.panel.capture.stage != "want_ack":
                b.run(0.01)
            return b.panel.capture.uid

        b = Bench(image_first_s=0.5, image_next_after_ack_s=0.5, image_resend_after_s=5.0, ack_policy="off",
                  image_ack_late_ms=250.0, image_next_late_ms=1500.0)
        b.image_request(4, 1)
        uid = until_sent(b)
        b.run(0.1)
        b.image_ack(4, uid, 1)                                           # about 100 ms after the last byte
        b.image_next(4, uid, 1)
        self.assertEqual(b.panel.violations, [])
        measured = b.panel.judge()
        self.assertTrue(90 <= measured["image_ack_latency_max_ms"] <= 120, measured)
        self.assertEqual((measured["image_acks"], measured["image_nexts"]), (1, 1))
        uid = until_sent(b)                                              # the audio clip
        b.run(0.35)
        b.image_ack(4, uid, 0)                                           # 350 ms: past the limit
        self.assertEqual(b.panel.violation_rules(), ["image_ack_late"])
        self.assertTrue(340 <= b.panel.judge()["image_ack_latency_max_ms"] <= 380)
        b.run(1.6)
        b.image_next(4, uid, 0)                                          # and the second one 1.7 s after the panel's answer
        self.assertEqual(len(b.panel.violations), 2)
        # With no limit set the panel still measures, and says nothing.
        free = Bench(image_first_s=0.5, image_resend_after_s=5.0, ack_policy="off")
        free.image_request(4, 1)
        uid = until_sent(free)
        free.run(0.35)
        free.image_ack(4, uid, 1)
        self.assertEqual(free.panel.violations, [])
        self.assertTrue(340 <= free.panel.judge()["image_ack_latency_max_ms"] <= 380)

    def test_damaged_image_acknowledged_as_good_is_a_breach(self) -> None:
        b = self._capture(ack_policy="off", image_bad_crc=frozenset({(1, 1)}))
        uid = b.panel.capture.uid
        b.image_ack(4, uid, 1)                                           # status 0: the master did not check the file
        self.assertEqual(b.panel.violation_rules(), ["acked_damaged_image"])
        b.image_next(4, uid, 1)
        self.assertEqual(b.panel.capture.index, 1)                       # the panel moves on, as before
        # A master that checks asks for the file again, and that is no breach. The file comes
        # again as its second send, which is whole.
        good = self._capture(ack_policy="off", image_bad_crc=frozenset({(1, 1)}))
        uid = good.panel.capture.uid
        good.take()
        good.image_ack(4, uid, 1, status=1)
        good.run(1.6)
        again = [f.data for f in good.take() if f.data[1] == 0xF4]
        self.assertEqual(wire.crc16(b"".join(d[6:-3] for d in again if d[2] == 0x05)), (again[0][17], again[0][18]))
        good.image_ack(4, uid, 1)
        self.assertEqual(good.panel.violations, [])
        # A file that is damaged every time: after two requests for it the master may give it up.
        lost = self._capture(ack_policy="off", image_bad_crc=frozenset({(1, 1), (1, 2), (1, 3)}))
        uid = lost.panel.capture.uid
        for _ in range(2):
            lost.image_ack(4, uid, 1, status=1)
            lost.run(1.6)
        lost.image_ack(4, uid, 1)
        self.assertEqual(lost.panel.violations, [])
        # One request is not enough.
        hasty = self._capture(ack_policy="off", image_bad_crc=frozenset({(1, 1), (1, 2), (1, 3)}))
        uid = hasty.panel.capture.uid
        hasty.image_ack(4, uid, 1, status=1)
        hasty.run(1.6)
        hasty.image_ack(4, uid, 1)
        self.assertEqual(hasty.panel.violation_rules(), ["acked_damaged_image"])

    def test_image_acknowledged_before_it_has_all_left_is_a_breach(self) -> None:
        b = Bench(image_first_s=0.5, image_next_after_ack_s=0.5, image_resend_after_s=5.0, image_jpeg_bytes=4000, ack_policy="off")
        b.image_request(4, 1)
        b.take()
        b.run(0.55)                                                      # 50 ms into a picture that takes 4 s to send
        uid = b.panel.capture.uid
        b.image_ack(4, uid, 1, settle=0.02)
        self.assertEqual(b.panel.capture.stage, "sending")               # ignored, as before
        self.assertEqual(b.panel.violation_rules(), ["image_ack_early"])
        # The same frame once the picture is in is an ordinary acknowledgement.
        while b.panel.capture.stage != "want_ack":
            b.run(0.01)
        b.image_ack(4, uid, 1)
        self.assertEqual(len(b.panel.violations), 1)


class FirmwareProfile(unittest.TestCase):
    """The profile the firmware is judged against: stricter than the oracle's where a live observation says so."""

    def test_the_profile_is_its_table(self) -> None:
        from mock_panel.model import FIRMWARE_PROFILE, FIRMWARE_PROFILE_WHY, PanelConfig

        base, firm = PanelConfig(), PanelConfig().firmware()
        self.assertEqual(set(FIRMWARE_PROFILE), set(FIRMWARE_PROFILE_WHY))
        changed = {name for name in vars(base) if getattr(base, name) != getattr(firm, name)}
        for name, value in FIRMWARE_PROFILE.items():
            self.assertEqual(getattr(firm, name), value, name)
        # Nothing moves that the table does not name, and the profile never loosens a rule.
        self.assertLessEqual(changed, set(FIRMWARE_PROFILE))
        self.assertGreaterEqual(firm.glue_ms, base.glue_ms)
        self.assertGreaterEqual(firm.min_gap_ms, base.min_gap_ms)
        for rule in ("judge_login", "judge_session", "judge_frame_shape"):
            self.assertTrue(getattr(firm, rule))

    def test_a_master_that_only_acknowledges_loses_powerlink(self) -> None:
        def twenty_minutes(b: Bench) -> Bench:
            b.enrolled()
            for _ in range(40):
                b.run(30.0)
                b.take()
                b.ack()
            return b

        firm = twenty_minutes(Bench(alive_counts_acks=False))
        self.assertFalse(firm.panel.enrolled)
        self.assertIn("alive", firm.panel.violation_rules())
        oracle = twenty_minutes(Bench())
        self.assertTrue(oracle.panel.enrolled)                           # the default: any valid frame counts

    def test_a_panel_keep_alive_answered_in_the_session_form_is_a_breach(self) -> None:
        """Harness review M7, wrong master 5. L08, CONFIRMED LIVE: the four-byte acknowledgement is
        the session form. pyvisonic answers a frame of type 40 and up with the five-byte form
        while it is enrolled (proto send_ack), and the 331 four-byte answers in the oracle's
        traces never answer an AB 03 in PowerLink. The panel's keep-alive to an enrolled master
        wants the five-byte form; in the firmware profile the four-byte one is `ack_form`."""
        from mock_panel.model import PanelConfig

        firm = Bench(judge_ack_form=PanelConfig().firmware().judge_ack_form)
        firm.enrolled()
        firm.run(2.5)                                                    # the panel's first keep-alive
        self.assertEqual(firm.kinds(), ["ab"])
        firm.send_raw(wire.frame(b"\x02"), settle=0.0)                  # 0d 02 fd 0a: the session form
        self.assertEqual(firm.panel.violation_rules(), ["ack_form"])
        good = Bench(judge_ack_form=True)
        good.enrolled()
        good.run(2.5)
        good.take()
        good.ack()                                                       # 0d 02 43 ba 0a
        self.assertEqual(good.panel.violations, [])
        oracle = Bench()                                                 # the oracle's profile does not judge the form
        oracle.enrolled()
        oracle.run(2.5)
        oracle.take()
        oracle.send_raw(wire.frame(b"\x02"), settle=0.0)
        self.assertEqual(oracle.panel.violations, [])

    def test_a_command_200_ms_after_the_3c_is_the_only_gap_known_to_work(self) -> None:
        from mock_panel.model import PanelConfig

        b = Bench(glue_ms=PanelConfig().firmware().glue_ms, ack_policy="off")
        b.send("24 00 00 56 78 00 00 00 00 00 00", settle=0.19)          # the 3C has left 44 ms after the login
        b.take()
        b.read(A_BELL_TIME, 1)                                           # 146 ms behind the 3C
        self.assertEqual(b.take(), [])
        self.assertEqual(b.panel.violation_rules(), ["glue"])
        b.run(0.3)
        b.read(A_BELL_TIME, 1)
        self.assertEqual(b.kinds(), ["02", "3f"])

    def test_the_resend_regime_is_on(self) -> None:
        from mock_panel.model import PanelConfig

        self.assertTrue(PanelConfig().firmware().image_resend_always)
        b = Bench(image_first_s=0.5, image_next_after_ack_s=0.5, image_resend_after_s=5.0, image_resend_always=True, ack_policy="off")
        b.image_request(4, 1)
        b.run(1.5)
        uid = b.panel.capture.uid
        b.image_ack(4, uid, 1)
        b.image_next(4, uid, 1)
        b.run(5.5)                                                       # acknowledged, and it comes again
        self.assertEqual(b.panel.counts["image resent"], 1)
        self.assertEqual(b.panel.capture.index, 0)


class ImageSwitches(unittest.TestCase):
    """The switches docs/design/film-streaming.md section 13 asks for, one test each."""

    def _capture(self, **switches) -> Bench:
        b = Bench(image_first_s=0.5, image_next_after_ack_s=0.5, image_resend_after_s=5.0, ack_policy="off", **switches)
        b.image_request(4, 1)
        b.run(1.5)
        b.take()
        return b

    def test_missing_second_acknowledgement(self) -> None:
        for mode, expect in (("resend", "resent"), ("wait", "waiting"), ("abort", "aborted")):
            b = self._capture(image_07_without_10=mode)
            uid = b.panel.capture.uid
            b.image_ack(4, uid, 1)                                       # and then no F4 10
            b.take()
            b.run(6.0)
            headers = [f.data[9] for f in b.take() if f.data[1:3] == bytes([0xF4, 0x03])]
            if expect == "resent":
                self.assertEqual(headers, [1])                           # image 1 again
            elif expect == "waiting":
                self.assertEqual(headers, [])
                self.assertEqual(b.panel.capture.stage, "want_next")
            else:
                self.assertEqual(headers, [])
                self.assertIsNone(b.panel.capture)
                self.assertFalse(b.panel.captures_done[0]["acknowledged"])

    def test_late_first_acknowledgement(self) -> None:
        for mode in ("accept", "ignore"):
            b = self._capture(image_late_ack=mode)
            uid = b.panel.capture.uid
            b.run(4.55)                                                  # the resend has begun
            self.assertEqual(b.panel.capture.stage, "sending")
            b.image_ack(4, uid, 1)
            answered = "0d0243ba0a" in hexes(b.take())
            self.assertEqual(answered, mode == "accept")
            self.assertEqual(b.panel.capture.stage, "want_next" if mode == "accept" else "sending")

    def test_status_1_modes(self) -> None:
        for mode, wait, expect in (("resend_now", 1.5, [1]), ("resend_after_interval", 1.5, []), ("ignore", 1.5, [])):
            b = self._capture(image_on_status_1=mode)
            b.image_ack(4, b.panel.capture.uid, 1, status=1)
            b.run(wait)
            self.assertEqual([f.data[9] for f in b.take() if f.data[1:3] == bytes([0xF4, 0x03])], expect, mode)

    def test_resend_regime(self) -> None:
        b = self._capture(image_resend_always=True)
        uid = b.panel.capture.uid
        b.image_ack(4, uid, 1)
        b.image_next(4, uid, 1)
        self.assertIn("0df401000000e4c00a", hexes(b.take()))
        b.run(12.0)                                                      # acknowledged, and sent twice more all the same
        self.assertEqual([f.data[9] for f in b.take() if f.data[1:3] == bytes([0xF4, 0x03])], [1, 1])
        b.run(6.0)
        self.assertEqual(b.panel.capture.index, 1)
        self.assertNotIn("image_unacked", b.panel.violation_rules())

    def test_resend_regime_goes_on_after_a_late_acknowledgement(self) -> None:
        # camera (19 Dec 2026): a first acknowledgement that came during the resend was accepted
        # and cut the resend short, and with the resend regime on the capture then stood still
        # for ever: no third send, no next image, the capture "on its way" until the run ended.
        b = self._capture(image_resend_always=True)
        uid = b.panel.capture.uid
        b.run(4.55)                                                      # the resend has begun
        self.assertEqual(b.panel.capture.stage, "sending")
        b.image_ack(4, uid, 1)
        b.run(0.2)
        b.image_next(4, uid, 1)
        b.take()
        b.run(12.0)
        self.assertIn(1, [f.data[9] for f in b.take() if f.data[1:3] == bytes([0xF4, 0x03])])  # its third send
        b.run(8.0)
        self.assertIsNotNone(b.panel.capture)
        self.assertEqual(b.panel.capture.index, 1)                       # the audio clip comes next

    def test_status_request_can_break_an_image(self) -> None:
        for mode, broken in (("b0", False), ("b0_and_a2", True)):
            b = Bench(image_first_s=0.5, image_resend_after_s=5.0, image_breaks_on=mode, ack_policy="off")
            b.image_request(4, 1)
            b.take()
            b.run(0.6)
            b.status_request()
            b.run(1.0)
            self.assertEqual("a2_during_image" in b.panel.violation_rules(), broken)

    def test_first_header_count(self) -> None:
        b = self._capture_first(image_first_total_ff=False)
        self.assertEqual(b, 2)
        self.assertEqual(self._capture_first(), 0xFF)

    def _capture_first(self, **switches) -> int:
        b = Bench(image_first_s=0.5, ack_policy="off", **switches)
        b.image_request(4, 1)
        b.run(1.5)
        return [f.data[16] for f in b.take() if f.data[1:3] == bytes([0xF4, 0x03])][0]

    def test_damaged_send_and_large_image(self) -> None:
        b = Bench(image_first_s=0.5, image_resend_after_s=5.0, ack_policy="off", image_bad_crc=frozenset({(1, 1)}))
        b.image_request(4, 1)
        b.run(1.5)
        sends = []
        for _ in range(2):
            frames = [f.data for f in b.take() if f.data[1] == 0xF4]
            data = b"".join(d[6:-3] for d in frames if d[2] == 0x05)
            sends.append(wire.crc16(data) == (frames[0][17], frames[0][18]))
            b.run(5.6)
        self.assertEqual(sends, [False, True])                           # the first send is damaged, the second is good
        big = Bench(image_first_s=0.5, ack_policy="off", image_oversize=1, baud=38400)
        big.baud = 38400
        big.image_request(4, 1)
        big.run(9.0)
        header = [f.data for f in big.take() if f.data[1:3] == bytes([0xF4, 0x03])][0]
        self.assertEqual(header[14] | (header[15] << 8), 24000)

    def test_alarm_capture_zone_list(self) -> None:
        b = Bench(exit_delay_s=1, ack_policy="off", alarm_capture_zones=(9,))
        b.arm(0x05)
        b.run(1.5)
        b.panel.zone_motion(4)
        b.run(0.5)
        self.assertEqual(b.panel.alarm, "intruder")
        self.assertIsNone(b.panel.capture)                               # zone 4 is not on the list


class Model(unittest.TestCase):
    """What the panel does when the master behaves."""

    def test_acknowledgement_forms(self) -> None:
        b = Bench()
        b.status_request()
        self.assertEqual(b.take()[0].data.hex(), ACK_LONG)               # standard in, standard out
        b.run(0.3)
        b.keepalive()
        self.assertEqual(b.take()[0].data.hex(), ACK_LONG_PLUS)          # plus-one in, plus-one out
        b.run(0.3)
        b.login()
        self.assertEqual(b.take()[0].data.hex(), ACK_SHORT)              # session traffic: 4 bytes
        fixed = Bench(ack_checksum="standard")
        fixed.keepalive()
        self.assertEqual(fixed.take()[0].data.hex(), ACK_LONG)

    def test_transmit_checksum_by_class(self) -> None:
        b = Bench()
        b.b0_request(0x24)
        frames = b.take()
        b0 = frames[1].data
        self.assertEqual(b0[-2], wire.checksum_plus_one(b0[1:-2]))
        b.run(0.3)
        b.status_request()
        a5 = b.take()[1].data
        self.assertEqual(a5[-2], wire.checksum(a5[1:-2]))
        std = Bench(tx_checksum="standard")
        std.b0_request(0x24)
        b0 = std.take()[1].data
        self.assertEqual(b0[-2], wire.checksum(b0[1:-2]))

    def test_replies_are_paced_frame_by_frame(self) -> None:
        b = Bench()
        b.b0_request(0x1D, 0x24, 0x18)
        frames = b.take()
        self.assertEqual([f.data[3] for f in frames[1:]], [0x18, 0x1D, 0x24])     # ascending, whatever was asked
        for prev, nxt in zip(frames, frames[1:]):
            self.assertEqual(nxt.start_ns - prev.end_ns, 5_000_000)               # the gap
            self.assertEqual(nxt.end_ns - nxt.start_ns, len(nxt.data) * wire.byte_ns(9600))
        self.assertGreaterEqual(frames[0].start_ns - 0, 20_000_000)               # turnaround

    def test_download_session_reads_the_memory_image(self) -> None:
        b = Bench()
        b.login()
        frames = b.take()
        self.assertEqual([f.data[1] for f in frames], [0x02, 0x3C, 0xA7])
        self.assertEqual(frames[1].data[6:8], bytes([0x3F, 0x08]))
        b.run(0.3)
        b.read(A_BELL_TIME, 1)
        reply = b.take()
        self.assertEqual(reply[0].data.hex(), ACK_SHORT)
        self.assertEqual(reply[1].data[1:6], bytes([0x3F, A_BELL_TIME & 0xFF, A_BELL_TIME >> 8, 1, 4]))
        b.run(0.3)
        b.read(A_ZONE_TYPE, 8)
        self.assertEqual(b.take()[1].data[5:13], bytes([4, 7, 12, 12, 7, 11, 0, 0]))
        b.exit()
        self.assertEqual(hexes(b.take()), [ACK_SHORT])
        self.assertIsNone(b.panel.session)
        self.assertEqual(b.panel.status_byte(), 0x08)                    # installer programming lingers

    def test_bare_login_takes_one_command(self) -> None:
        b = Bench()
        b.bare_login()
        self.assertEqual(b.kinds(), ["02", "3c", "a7"])
        b.run(0.3)
        b.write(A_ZONE_CHIME + 2, b"\x01")
        self.assertEqual(hexes(b.take()), [ACK_SHORT, "0d0ff00a"])       # done, and the panel closes the session
        self.assertEqual(b.panel.memory[A_ZONE_CHIME + 2], 1)
        self.assertIsNone(b.panel.session)
        many = Bench(one_command_per_bare_login=False)
        many.bare_login()
        many.run(0.3)
        many.read(A_BELL_TIME, 1)
        self.assertIsNotNone(many.panel.session)

    def test_settings_by_index_without_a_session(self) -> None:
        b = Bench()
        b.send("b0 01 35 07 02 ff 08 ff 02 58 00 43")                    # exit delay
        frames = b.take()
        self.assertEqual(frames[0].data.hex(), ACK_LONG)
        self.assertEqual(frames[1].data[9:13], bytes([0x58, 0x00, 0x04, 30]))
        b.run(0.3)
        b.send("b0 01 42 0b 02 ff 08 0c 06 31 00 00 00 05 00 43")        # zone types 1 to 6
        reply = b.take()[1].data
        self.assertEqual(reply[-10:-4], bytes([4, 7, 12, 12, 7, 11]))
        b.run(0.3)
        b.send("b0 00 42 0c 56 78 01 ff 08 0c 05 33 00 02 00 01 43")     # chime of zone 3
        self.assertEqual(hexes(b.take()), [ACK_LONG])
        self.assertEqual(b.panel.memory[A_ZONE_CHIME + 2], 1)
        self.assertEqual(b.panel.sessions_opened, 0)

    def test_settings_are_busy_in_the_installer_period(self) -> None:
        b = Bench()
        b.login()
        b.run(0.5)
        b.exit()
        b.take()
        b.run(1.0)
        b.send("b0 01 35 07 02 ff 08 ff 02 58 00 43")
        self.assertEqual(hexes(b.take()), ["0db00306020d3543bf0a"])
        b.run(0.3)
        b.b0_request(0x24)                                               # a status request is still answered
        state = b.take()[1].data
        self.assertEqual(state[26], 0x08)                                # installer programming

    def test_enrol_and_delete_a_device(self) -> None:
        b = Bench(session_gap_s=0)
        enrol = bytes.fromhex("b0 00 25 10 56 78 01 ff 08 ff 09") + b"104" + b"6001" + bytes([8, 0, 0x43])
        b.send(enrol)                                                    # outside a session: acknowledged, ignored
        self.assertEqual(hexes(b.take()), [ACK_LONG])
        self.assertNotIn(9, b.panel.zones)
        b.run(0.3)
        b.bare_login()
        b.run(0.3)
        b.take()
        b.send(enrol)
        self.assertIn(9, b.panel.zones)
        record = b.panel.memory[A_ZONE_RECORDS + 80:A_ZONE_RECORDS + 90]
        self.assertEqual(int.from_bytes(record[:2], "little"), 6001)
        self.assertEqual(record[5], 0x2D)
        self.assertEqual(b.panel.memory[A_ZONE_TYPE + 8], 7)             # an enrol resets the zone type
        b.run(0.5)
        b.bare_login()
        b.run(0.3)
        b.send(bytes.fromhex("b0 04 25 09 56 78 01 ff 08 03 02 08 00 43"))
        self.assertNotIn(9, b.panel.zones)
        self.assertEqual(b.panel.memory[A_ZONE_RECORDS + 80:A_ZONE_RECORDS + 90], bytes(10))

    def test_arm_cycle(self) -> None:
        b = Bench(exit_delay_s=5, entry_delay_s=5, bell_time_s=20.0, ack_policy="off").enrolled()
        b.arm(0x05)
        frames = b.take()
        self.assertEqual(frames[0].data.hex(), ACK_LONG)
        self.assertEqual((frames[1].data[1], frames[1].data[4]), (0xA5, 0x02))     # exit delay
        self.assertEqual(frames[2].data[1:4], bytes([0xB0, 0x03, 0x39]))           # ask-me
        b.run(5.1)
        frames = [f for f in b.take() if f.data[1] != 0xAB]
        self.assertEqual(frames[0].data[4], 0x05)                        # armed away: status first
        self.assertEqual(frames[1].data[1:6], bytes([0xA7, 0x01, 0x00, 97, 0x52]))
        b.panel.zone_event(1, True)                                      # the delay zone
        b.run(0.5)
        self.assertEqual(b.panel.arm, "entry")
        b.take()
        b.run(5.0)
        frames = [f for f in b.take() if f.data[1] != 0xAB]
        self.assertEqual(b.panel.alarm, "intruder")
        self.assertEqual(frames[0].data[4], 0x05)
        self.assertTrue(frames[0].data[5] & 0x80)                        # alarm bit
        self.assertEqual(frames[1].data[4:6], bytes([1, 0x03]))          # delay alarm, zone 1
        b.arm(0x00)
        frames = [f for f in b.take() if f.data[1] != 0xAB]
        self.assertEqual(b.panel.arm, "disarmed")
        self.assertEqual(frames[2].data[2], 2)                           # two events: disarm and alarm cancel
        self.assertEqual(frames[2].data[4:8], bytes([97, 0x55, 0, 0x1C]))

    def _in_alarm(self, **switches) -> Bench:
        """Armed away with the perimeter zone open: the siren is sounding."""
        b = Bench(exit_delay_s=1, bell_time_s=30.0, ack_policy="off", **switches)
        b.arm(0x05)
        b.run(1.5)
        b.panel.zone_event(2, True)
        b.run(0.5)
        self.assertEqual((b.panel.arm, b.panel.alarm), ("armed_away", "intruder"))
        b.take()
        return b

    def test_mute_stops_the_siren_and_keeps_the_alarm_in_memory(self) -> None:
        b = self._in_alarm()
        b.mute()
        frames = b.take()
        self.assertEqual(frames[0].data.hex(), ACK_LONG)
        self.assertEqual((frames[1].data[1], frames[1].data[3]), (0xA5, 0x04))
        self.assertEqual(frames[1].data[4], 0x05)                        # still armed away
        self.assertFalse(frames[1].data[5] & 0x80)                       # the alarm bit is gone
        self.assertTrue(frames[1].data[5] & 0x02)                        # the alert is in memory
        self.assertEqual(frames[2].data[1:4], bytes([0xB0, 0x03, 0x39])) # an ask-me, and no event frame
        self.assertEqual(len(frames), 3)
        self.assertEqual((b.panel.arm, b.panel.alarm, b.panel.alarm_memory), ("armed_away", None, True))
        b.run(40.0)
        self.assertEqual(b.take(), [])                                   # the bell timer was stopped with the siren
        b.mute()                                                         # nothing is sounding: acknowledged, nothing more
        self.assertEqual(hexes(b.take()), [ACK_LONG])
        self.assertIn("mute: no siren is sounding", b.panel.dropped)
        b.run(0.3)
        b.mute(pin="9999")
        self.assertEqual(hexes(b.take()), [DENIED])
        self.assertEqual(b.panel.unsatisfied, [])
        self.assertEqual(b.panel.violations, [])
        # In the installer period the frame is dropped, as an arm is (it is the same frame class).
        c = self._in_alarm()
        c.panel.session_ended_ns = c.panel.now()
        c.mute()
        self.assertEqual(c.take(), [])
        self.assertEqual(c.panel.alarm, "intruder")

    def test_siren_trigger_sounds_the_siren(self) -> None:
        b = Bench(bell_time_s=20.0, ack_policy="off")
        b.siren()
        frames = b.take()
        self.assertEqual(frames[0].data.hex(), ACK_LONG)
        self.assertEqual((frames[1].data[1], frames[1].data[3], frames[1].data[4]), (0xA5, 0x04, 0x00))   # disarmed
        self.assertTrue(frames[1].data[5] & 0x80)                        # the alarm bit
        self.assertEqual(frames[2].data[1:6], bytes([0xA7, 0x01, 0x00, 0x00, 0x05]))   # one event: no zone, audible alarm
        self.assertEqual(frames[3].data[1:4], bytes([0xB0, 0x03, 0x39]))
        self.assertEqual((b.panel.arm, b.panel.alarm), ("disarmed", "siren"))
        self.assertEqual(b.panel.captures_done, [])                      # no zone, so no camera capture
        b.run(21.0)
        self.assertEqual((b.panel.alarm, b.panel.alarm_memory), (None, True))   # the bell time ended it
        b.take()
        b.siren(pin="9999")
        self.assertEqual(hexes(b.take()), [DENIED])
        self.assertIsNone(b.panel.alarm)
        b.run(0.3)
        b.siren()
        b.run(0.3)
        b.take()
        b.mute()                                                         # and a mute stops it early
        self.assertIsNone(b.panel.alarm)
        self.assertEqual(b.panel.unsatisfied, [])

    def test_siren_mode_command_raises_panic_fire_and_emergency(self) -> None:
        for event, kind in ((0x0C, "panic"), (0x20, "fire"), (0x23, "emergency")):
            b = Bench(bell_time_s=20.0, ack_policy="off")
            b.siren_mode(event)
            frames = b.take()
            self.assertEqual(frames[0].data.hex(), ACK_LONG)
            self.assertTrue(frames[1].data[5] & 0x80)
            self.assertEqual(frames[2].data[1:6], bytes([0xA7, 0x01, 0x00, 0x00, event]))
            self.assertEqual(b.panel.alarm, kind)
            b.run(0.3)
            b.arm(0x00)                                                  # a disarm cancels it, with the cancel event
            self.assertIsNone(b.panel.alarm)
        b = Bench()
        b.siren_mode(0x0C, pin="9999")
        self.assertEqual(hexes(b.take()), [DENIED])
        self.assertIsNone(b.panel.alarm)

    def test_zone_added_and_removed_at_the_panel(self) -> None:
        b = Bench()
        b.panel.add_zone(9)
        b.run(1.0)
        self.assertEqual(b.take(), [])                                   # the panel says nothing by itself
        record = b.panel.memory[A_ZONE_RECORDS + 80:A_ZONE_RECORDS + 90]
        self.assertEqual((record[5], record[9]), (0x2A, 0x01))           # a contact, enrolled
        self.assertEqual(b.panel.memory[A_ZONE_TYPE + 8], 7)             # a perimeter zone
        b.b0_request(0x1D, 0x1F, 0x2D)
        frames = b.take()
        self.assertEqual(int.from_bytes(frames[1].data[9:17], "little"), 0b100111111)     # zones 1 to 6 and 9
        self.assertEqual(frames[2].data[9 + 8], 0x2A)                    # its device type
        self.assertEqual(frames[3].data[9 + 8], 7)                       # its zone type
        b.panel.zone_event(9, True)                                      # and it behaves like any zone
        self.assertTrue(b.panel.zones[9].is_open)
        b.run(0.3)
        b.take()
        b.panel.remove_zone(9)
        b.run(1.0)
        self.assertEqual(b.take(), [])
        self.assertEqual(b.panel.memory[A_ZONE_RECORDS + 80:A_ZONE_RECORDS + 90], bytes(10))
        b.b0_request(0x1D)
        self.assertEqual(int.from_bytes(b.take()[1].data[9:17], "little"), 0b111111)
        self.assertTrue(b.panel.ready())                                 # the open zone went with it

    def test_panel_asks_to_enrol(self) -> None:
        want = wire.frame(bytes.fromhex("ab 0a 00 01 00 00 00 00 00 00 00 43"), plus_one=True).hex()
        b = Bench()
        b.panel.ask_to_enrol()
        b.run(0.1)
        self.assertEqual(hexes(b.take()), [want])
        self.assertEqual(b.panel.counts["enrol request sent"], 1)
        lost = Bench(alive_timeout_s=5.0, enrol_request_after_loss=True, ack_policy="off").enrolled()
        lost.run(6.0)
        self.assertEqual(hexes(lost.take())[-1], want)                   # the alive rule sends the same frame
        self.assertFalse(lost.panel.enrolled)

    def test_event_first_order(self) -> None:
        b = Bench(exit_delay_s=1, announce_order="event_first", ack_policy="off")
        b.arm(0x05)
        b.take()
        b.run(1.2)
        self.assertEqual([f.data[1] for f in b.take()], [0xA7, 0xA5, 0xB0])

    def test_zone_types_decide_the_alarm(self) -> None:
        b = Bench(exit_delay_s=1, ack_policy="off", capture_on_alarm=False)
        b.arm(0x04)                                                      # home
        b.run(1.5)
        b.panel.zone_motion(3)                                           # interior: ignored when armed home
        b.run(0.5)
        self.assertIsNone(b.panel.alarm)
        b.panel.zone_event(2, True)                                      # perimeter: at once
        b.run(0.5)
        self.assertEqual(b.panel.alarm, "intruder")
        f = Bench(ack_policy="off")
        f.panel.zone_motion(6)                                           # fire zone, disarmed
        f.run(0.5)
        self.assertEqual(f.panel.alarm, "fire")
        self.assertEqual([x.data[4:6] for x in f.take() if x.data[1] == 0xA7], [bytes([6, 0x20])])
        f.run(241.0)
        self.assertIsNone(f.panel.alarm)                                 # bell time over
        self.assertTrue(f.panel.alarm_memory)

    def test_alarm_report_forms(self) -> None:
        b = Bench(alarm_report="b0_3b", ack_policy="off")
        b.panel.trigger_alarm("panic")
        b.run(0.5)
        chunk = [f.data for f in b.take() if f.data[1:4] == bytes([0xB0, 0x03, 0x3B])][0]
        self.assertEqual(chunk[5:9], bytes([0xFF, 0x28, 0xFF, 0x06]))
        self.assertEqual((chunk[9], chunk[13]), (0x0C, 0x06))
        t = Bench(alarm_report="b0_13", exit_delay_s=1, ack_policy="off")
        t.arm(0x05)
        t.run(1.5)
        t.take()
        t.panel.zone_event(2, True)
        t.run(0.5)
        self.assertTrue(any(f.data[1:4] == bytes([0xB0, 0x03, 0x13]) and f.data[9] == 0x02 for f in t.take()))

    def test_exit_end_delay_alarm_event(self) -> None:
        b = Bench(exit_delay_s=1, exit_end_alarm_delay_event=True, ack_policy="off")
        b.arm(0x05)
        b.take()
        b.run(1.5)
        events = [f.data[4:6] for f in b.take() if f.data[1] == 0xA7]
        self.assertEqual(events, [bytes([97, 0x52]), bytes([1, 0x03])])
        self.assertIsNone(b.panel.alarm)

    def test_panel_state_reply(self) -> None:
        b = Bench()
        b.panel.set_trouble(battery=True)
        b.run(0.5)
        b.take()
        b.b0_request(0x24)
        d = b.take()[1].data                                             # 0d b0 03 24 len ff 08 ff 15 <21 bytes> ctr 43 cs 0a
        chunk = d[9:30]
        self.assertEqual(chunk[4], 0x02)                                 # battery trouble
        self.assertEqual(chunk[16], 0x01)                                # one partition
        self.assertEqual(chunk[17], 0x00)                                # disarmed
        self.assertEqual(chunk[18], 0x80 | 0x01 | 0x04)                  # valid, ready, trouble
        t = b.panel.panel_time()
        self.assertEqual(list(chunk[9:14]), [t.minute, t.hour, t.day, t.month, t.year - 2000])
        self.assertIn(t.second - chunk[8], (0, 1))                       # the reply left a moment ago

    def test_baud_switch_follows_the_acknowledgement(self) -> None:
        b = Bench()
        b.b0_request(0x1D, 0x21, settle=0.0)                             # replies still queued
        b.run(0.11)
        b.set_baud(38400)
        b.run(0.5)
        frames = b.take()
        ack = max(i for i, f in enumerate(frames) if f.note.startswith("ack 02 43 (set baud"))
        self.assertTrue(all(f.baud == 9600 for f in frames[:ack + 1]))  # everything up to the answer at the old rate
        self.assertEqual(b.panel.baud, 38400)
        b.baud = 38400
        b.status_request()
        self.assertEqual({f.baud for f in b.take()}, {38400})
        b.run(0.3)
        b.send_raw(wire.frame(bytes.fromhex("a2 00 00 08 00 00 00 00 00 00 00 43")), baud=9600)
        self.assertEqual(b.take(), [])                                   # the old rate is now noise

    def test_image_stream_format(self) -> None:
        b = Bench(image_first_s=0.5, image_next_after_ack_s=0.5, ack_policy="off")
        b.image_request(4, 2)
        b.take()
        b.run(1.5)
        files = []
        for _ in range(3):
            frames = [f for f in b.take() if f.data[1] == 0xF4 and f.data[2] in (0x03, 0x05)]
            header = frames[0].data
            self.assertEqual(header[1:4], bytes([0xF4, 0x03, 0x00]))
            self.assertEqual(header[5], 0x15)
            size = header[14] | (header[15] << 8)
            data = b"".join(f.data[6:-3] for f in frames[1:] if f.data[2] == 0x05)
            self.assertEqual(len(data), size)
            self.assertEqual(wire.crc16(data), (header[17], header[18]))
            seqs = [f.data[4] for f in frames if f.data[2] in (0x03, 0x05)]
            self.assertEqual(seqs, [(header[4] + 0x10 * i) & 0xFF for i in range(len(seqs))])
            self.assertTrue(all(len(f.data) <= 9 + 0xC0 for f in frames))
            files.append((header[9], header[13], header[16], data))
            uid = header[8]
            b.image_ack(4, uid, header[9])
            b.image_next(4, uid, header[9])
            b.run(1.0)
        self.assertEqual([(i, last, total) for i, last, total, _ in files], [(1, 0, 0xFF), (2, 0, 3), (0, 1, 3)])
        self.assertEqual(files[0][3][:2], b"\xff\xd8")
        self.assertEqual(files[2][3][:4], b"RIFF")
        self.assertEqual(b.panel.captures_done, [{"zone": 4, "uid": uid, "requested": True, "acknowledged": True}])

    def test_second_request_waits(self) -> None:
        b = Bench(image_first_s=0.5, image_next_after_ack_s=0.5, image_resend_after_s=2.0, ack_policy="off")
        b.image_request(4, 1)
        b.run(0.3)
        b.image_request(4, 1)
        b.run(0.3)
        self.assertEqual(len(b.panel._capture_queue), 1)
        first = b.panel.capture.uid
        b.run(45.0)                                                      # nobody acknowledges: both run to the end
        self.assertEqual([c["uid"] for c in b.panel.captures_done], [first, first + 1])

    def test_alarm_from_a_camera_zone_starts_a_capture(self) -> None:
        b = Bench(exit_delay_s=1, image_first_s=0.5, ack_policy="off")
        b.arm(0x05)
        b.run(1.5)
        b.take()
        b.panel.zone_motion(4)
        b.run(1.5)
        self.assertEqual(b.panel.alarm, "intruder")
        self.assertTrue(any(f.data[1:3] == bytes([0xF4, 0x03]) for f in b.take()))
        self.assertFalse(b.panel.capture.requested)

    def test_event_log(self) -> None:
        b = Bench(exit_delay_s=1, ack_policy="off")
        b.arm(0x05)
        b.run(1.5)
        b.arm(0x00)
        b.run(0.5)
        b.take()
        b.send("a0 00 00 00 12 34 00 00 00 00 00 43", settle=0.5)
        frames = [f.data for f in b.take() if f.data[1] == 0xA0]
        self.assertEqual(frames[0][2:4], bytes([3, 1]))                  # count frame: 2 entries
        self.assertEqual([f[11] for f in frames[1:]], [0x55, 0x52])      # newest first


# The reference tree's maps: the mock imports settings_map.py from beside them, which the
# vendored copy in third_party/ does not have. Skipped when the tree is not here.
MAP_DIR = os.path.join(
    os.environ.get("VISONIC_ORACLE_TREE")
    or os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "..", "visonic-pr-uplink"),
    "custom_components", "visonic", "panel_config", "maps",
)


@unittest.skipUnless(os.path.exists(os.path.join(MAP_DIR, "pmax_8_63.json")), "the settings map tree is not on this machine")
class SettingsMapOverlay(unittest.TestCase):
    """The opt-in overlay: the image filled from the settings map, read only."""

    def test_defaults_and_indexes_come_from_the_map(self) -> None:
        cache = os.path.join(MAP_DIR, os.pardir, "__pycache__")
        before = sorted(os.listdir(cache)) if os.path.isdir(cache) else []
        plain = Bench()
        b = Bench(settings_map_dir=MAP_DIR)
        self.assertGreater(b.panel.map_settings, 2000)
        self.assertGreater(len(b.panel.index_scalars), len(plain.panel.index_scalars))
        differing = sum(1 for x, y in zip(plain.panel.memory, b.panel.memory) if x != y)
        self.assertGreater(differing, 100)
        # The model still wins where it writes: codes, zones, delays, identity.
        for addr, n in ((522, 8), (2712, 96), (A_ZONE_TYPE, 8), (A_EXIT_DELAY, 1), (A_BELL_TIME, 1), (2852, 3), (A_ZONE_RECORDS, 60)):
            self.assertEqual(plain.panel.memory[addr:addr + n], b.panel.memory[addr:addr + n], addr)
        # An index that only the map knows can be read without a session (299 is a volume setting).
        b.send("b0 01 35 07 02 ff 08 ff 02 2b 01 43")
        frames = b.take()
        self.assertEqual(frames[1].data[9:11], bytes([0x2B, 0x01]))
        self.assertEqual(b.panel.unsatisfied, [])
        # The master's download sees the same image as without the map in the blocks it decodes.
        b.run(0.3)
        b.login()
        b.run(0.3)
        b.take()
        b.read(A_ZONE_TYPE, 8)
        self.assertEqual(b.take()[1].data[5:13], bytes([4, 7, 12, 12, 7, 11, 0, 0]))
        after = sorted(os.listdir(cache)) if os.path.isdir(cache) else []
        self.assertEqual(before, after, "the overlay must not write bytecode into the integration tree")


class Faults(unittest.TestCase):
    def test_silent(self) -> None:
        b = Bench(silent=True)
        b.status_request()
        b.login()
        self.assertEqual(b.take(), [])

    def test_bad_checksum_truncated_and_dropped_byte(self) -> None:
        b = Bench(bad_checksum_next=1)
        b.status_request()
        ack, a5 = b.take()
        self.assertNotIn(a5.data[-2], (wire.checksum(a5.data[1:-2]), wire.checksum_plus_one(a5.data[1:-2]), wire.checksum(a5.data[1:-2]) - 1))
        b.run(0.3)
        b.cfg.truncate_next = 1
        b.status_request()
        self.assertEqual(len(b.take()[1].data), 7)
        b.run(0.3)
        b.cfg.drop_byte_next = 1
        b.status_request()
        self.assertEqual(len(b.take()[1].data), 14)
        b.run(0.3)
        b.status_request()
        self.assertEqual(len(b.take()[1].data), 15)

    def test_busy_and_late_replies(self) -> None:
        b = Bench(busy_next=1)
        b.b0_request(0x24)
        self.assertEqual(hexes(b.take()), [ACK_LONG, "0db00306020d2443d00a"])
        late = Bench(late_reply_s=6.0)
        late.status_request(0x08)
        self.assertEqual(late.kinds(), ["02"])                           # the acknowledgement is on time
        late.run(5.0)
        self.assertEqual(late.take(), [])
        late.run(1.5)
        self.assertEqual(late.kinds(), ["a5"])                           # the data comes after the requester gave up
        once = Bench(late_reply_s=3.0, late_reply_count=1)
        once.status_request()
        once.run(4.0)
        once.take()
        once.status_request()                                            # only the first reply was late
        self.assertEqual(once.kinds(), ["02", "a5"])

    def test_flood_and_muted_classes(self) -> None:
        b = Bench(ack_policy="off")
        b.panel.flood(5.0, 10.0)
        b.run(12.0)
        frames = b.take()
        self.assertEqual(len(frames), 50)
        self.assertEqual(len({f.data for f in frames}), 1)
        m = Bench(mute_classes=frozenset({0xB0}))
        m.b0_request(0x24)
        self.assertEqual(m.kinds(), ["02"])

    def test_dead_eeprom_no_keepalive_and_ignored_enrol(self) -> None:
        b = Bench(dead_eeprom=True)
        b.login()
        b.run(0.3)
        b.take()
        b.read(A_BELL_TIME, 1)
        self.assertEqual(b.take(), [])
        k = Bench(no_keepalive=True, ack_policy="off").enrolled()
        k.run(70.0)
        self.assertEqual(k.take(), [])
        e = Bench(ignore_enrol=True)
        e.enrol()
        self.assertEqual(e.take(), [])
        self.assertFalse(e.panel.enrolled)

    def test_login_retry_and_ignored_login(self) -> None:
        b = Bench(download_retry_next=1, ignore_login_next=1)
        b.login()
        self.assertEqual(b.take(), [])                                   # ignored
        b.run(0.3)
        b.login()
        (retry,) = b.take()
        self.assertEqual((retry.data[1], retry.data[4], len(retry.data)), (0x25, 5, 14))
        self.assertIsNone(b.panel.session)
        b.run(0.3)
        b.login()
        self.assertIsNotNone(b.panel.session)

    def test_panel_left_in_download_mode(self) -> None:
        b = Bench(ack_policy="off")
        b.panel.open_session("24")
        self.assertEqual(b.panel.status_byte(), 0x07)
        b.exit()
        self.assertEqual(hexes(b.take()), [ACK_SHORT])
        self.assertIsNone(b.panel.session)

    def test_permissive_switches_everything_off(self) -> None:
        b = Bench()
        b.cfg.permissive()
        b.login()
        b.run(0.3)
        b.exit()
        b.login()                                                        # no session gap
        self.assertIsNotNone(b.panel.session)
        b.send("ab 03 00 00 00 00 00 00 00 00 00 43", settle=0.0)       # no session kill, no minimum gap
        b.arm(0x05)                                                      # not dropped
        b.run(20.0)
        self.assertEqual(b.panel.violations, [])
        self.assertIsNotNone(b.panel.session)


if __name__ == "__main__":
    unittest.main()
