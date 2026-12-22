"""Scenario scripts for the master oracle. Data only: the harness runs them.

A scenario is a dict:
  description       one paragraph: what it shows
  leans_on          ids of the mock behaviours it depends on (mock_panel/registry.py)
  panel             PanelConfig switches that differ from the strict defaults
  master_baud       the baud the master believes it saved last time (default 9600)
  download_code     what the master is given (default: the panel's real one)
  expect_violations rules of the mock that this scenario is meant to break
  no_oracle         stretches where the oracle is no reference for a correct master, and what
                    replaces the comparison there (not_copied.py, mark_regions)
  amend             state lines that hold the firmware's deliberate difference instead of
                    pyvisonic's values, each under its parity.md rule (not_copied.py, amend_states)
  script            steps, run in order:
      ("start",)                      create the master and connect
      ("stop",)                       stop the master, as a host shutdown does
      ("kill",)                       the master disappears: nothing it writes on its way out reaches the panel
      ("wait", seconds)
      ("until", condition, timeout)   fail the run if the condition is not met in time
      ("maybe", condition, timeout)   wait, but carry on either way
      ("panel", method, args...)      something happens at the panel
      ("cfg", switch, value)          change a panel switch part way through
      ("host", command, args...)      the host asks the master to do something. A command of the
                                      arm family takes "code=NNNN": the user code the caller supplies
      ("saved_baud", baud)            what the next master start believes was saved
      ("mark", text)

Conditions are `key=value`, `key!=value` or `key>=n`, joined by commas. The keys are the
state snapshot keys of docs/design/trace-format.md, the panel's own snapshot with a `panel_`
prefix, and a few counters (see OracleRun.view in harness.py): `n_<event>` counts host events,
`cond_<NAME>` counts panel-change conditions, `count_<name>` is a counter of the mock.

Scenarios use short delays (exit 12 s, entry 12 s, bell 60 s) to keep the traces small.
"""

from __future__ import annotations

from typing import Any

POWERLINK = "mode=POWERLINK,started=True"
SHORT = {"exit_delay_s": 12, "entry_delay_s": 12, "bell_minutes": 1}
# What runs live: the panel already at 38400 and the master's saved baud the same.
AT_38400 = {"baud": 38400}

# The start that nearly every scenario shares.
BOOT: list[tuple[Any, ...]] = [("start",), ("until", POWERLINK, 60), ("wait", 6.3)]
BOOT_LEANS = ["D01", "D09", "D11", "D14", "D15", "L04", "L05", "L06", "L08", "P01", "P02", "S01", "S13", "S14", "S17"]

SCENARIOS: dict[str, dict[str, Any]] = {}


# fixm (review 2, trace gaps): the second login of a start, after a refusal, a retry answer or
# no answer (MO-17, MO-31, MO-32). Upstream logs in again 3 s after its EXIT; a correct master
# waits the 10 s gap after that EXIT first (boot-recovery.md 2a), so the comparison ends at the
# second login, not the third. The start's cap still holds: one login outside, at most three in.
REPEAT_LOGIN_FROM_SECOND = {
    "begin": "login:2", "most": "24=3",
    "why": "Upstream logs in again 3 s after the EXIT that ended a refused, retried or unanswered login. A correct master "
           "waits the 10 s gap after that EXIT (ruling R-29, boot-recovery.md section 2a) and makes at most four logins in "
           "a start, then falls back to Standard mode (rows R13 to R15, T-N11, T-N21). Its timing is not upstream's from "
           "the second login on, so nothing is compared; a fifth login is forbidden (start_login_max)",
}

def scenario(name: str, **fields: Any) -> None:
    SCENARIOS[name] = fields


# Every start of the master breaks two of the mock's rules, once each, before it has sent a
# frame of its own (see docs/design/parity.md, "Where unmodified pyvisonic breaks the strict rules"):
#   - the probe that finds the baud rate ends as soon as it sees a status frame, so that frame
#     is never acknowledged;
#   - the first frame after the probe (a bridge probe, which the firmware never sends) leaves
#     about 46 ms after the probe's status request.
def starts(n: int, **more: int) -> dict[str, int]:
    return {"min_gap: e1": n, "ack_missing: b0 B0 03 42": n, **more}


scenario(
    "cold_start_9600_to_38400",
    description=(
        "A panel at 9600 baud that has never met this master. The connection manager probes the line, the master logs in, "
        "reads the 29 memory blocks, enrols and reaches PowerLink. It then sends the set-baud command and both ends move "
        "to 38400. The trace ends after two polls at the new rate. The baud change has never run on the real panel over "
        "a serial path, so everything after the set-baud frame rests on guesses."
    ),
    leans_on=BOOT_LEANS + ["L01", "L02", "R05"],
    panel={},
    expect_violations=starts(1),
    script=[("start",), ("until", POWERLINK, 60), ("until", "baud=38400,panel_baud=38400", 20), ("wait", 100.0)],
    max_s=200,
)

scenario(
    "steady_state_10min",
    description=(
        "Ten virtual minutes of PowerLink at 38400 with nothing happening at the panel. It shows the master's keep-alive "
        "every 15 idle seconds, its answer to each panel keep-alive, and the four polling sets that come round every "
        "45 s. The poll replies for sub types the master cannot decode are placeholders."
    ),
    leans_on=BOOT_LEANS,
    panel=AT_38400, master_baud=38400,
    expect_violations=starts(1),
    script=BOOT + [("wait", 600.0)],
    max_s=700,
)

scenario(
    "zone_open_close",
    description=(
        "A perimeter contact opens and closes while disarmed, then a motion detector fires. The panel reports each with a "
        "status frame that carries the zone event, and pushes the open and close bitmap. How a real panel reports a zone "
        "event to a PowerLink master is a guess: only the frame formats come from the parser."
    ),
    leans_on=BOOT_LEANS + ["S10"],
    panel=AT_38400, master_baud=38400,
    expect_violations=starts(1),
    script=BOOT + [
        ("panel", "zone_event", 2, True), ("until", "z02_open=True", 10), ("wait", 7.3),
        ("panel", "zone_event", 2, False), ("until", "z02_open=False", 10), ("wait", 5.9),
        ("panel", "zone_motion", 3), ("until", "z03_trig>=1", 10), ("wait", 20.0),
    ],
    max_s=200,
)

scenario(
    "arm_away_exit_delay_disarm",
    description=(
        "The host arms away. The panel acknowledges, runs a 12 s exit delay, reports armed with a status frame and an "
        "event, and is disarmed by the host 20 s later. No arm or disarm has ever been captured on a real panel, so the "
        "panel side of this whole exchange is a guess built from what the parser accepts."
    ),
    leans_on=BOOT_LEANS + ["S02", "S07", "S16", "R06"],
    panel={**AT_38400, **SHORT}, master_baud=38400,
    expect_violations=starts(1),
    script=BOOT + [
        ("host", "arm_away"), ("until", "p0_state=ARMING_AWAY", 10), ("until", "p0_state=ARMED_AWAY", 30), ("wait", 20.2),
        ("host", "disarm"), ("until", "p0_state=DISARMED", 10), ("wait", 15.0),
    ],
    never="ha_state=triggered",
    max_s=200,
)

scenario(
    "arm_home",
    description=(
        "The host arms home. After the exit delay an interior motion detector fires, which a panel armed home ignores, "
        "and the host disarms. The master must show armed_home throughout and never triggered."
    ),
    leans_on=BOOT_LEANS + ["S02", "S04", "S07", "S10", "S16", "R06"],
    panel={**AT_38400, **SHORT}, master_baud=38400,
    expect_violations=starts(1),
    script=BOOT + [
        ("host", "arm_home"), ("until", "p0_state=ARMING_HOME", 10), ("until", "p0_state=ARMED_HOME", 30), ("wait", 8.4),
        ("panel", "zone_motion", 3), ("wait", 9.1),
        ("host", "disarm"), ("until", "p0_state=DISARMED", 10), ("wait", 12.0),
    ],
    never="ha_state=triggered",
    max_s=200,
)

scenario(
    "entry_delay_disarm",
    description=(
        "Armed away. The front door (a delay zone) opens, the panel starts its entry delay and the master shows pending. "
        "The host disarms inside the delay. The master must go pending then disarmed and never triggered."
    ),
    leans_on=BOOT_LEANS + ["S02", "S03", "S07", "S10", "S16", "R06"],
    panel={**AT_38400, **SHORT}, master_baud=38400,
    expect_violations=starts(1),
    script=BOOT + [
        ("host", "arm_away"), ("until", "p0_state=ARMED_AWAY", 40), ("wait", 6.6),
        ("panel", "zone_event", 1, True), ("until", "p0_state=ENTRY_DELAY,ha_state=pending", 10), ("wait", 4.7),
        ("panel", "zone_event", 1, False), ("wait", 1.1),
        ("host", "disarm"), ("until", "p0_state=DISARMED", 10), ("wait", 12.0),
    ],
    never="ha_state=triggered",
    max_s=200,
)

scenario(
    "entry_delay_expiry_alarm",
    description=(
        "Armed away. The front door opens and nobody disarms. When the entry delay runs out the panel reports armed "
        "again and sends a delay-alarm event. Because the status frame arrives before the event, the master shows "
        "triggered at once. The host disarms 10 s later and the panel adds an alarm-cancel event."
    ),
    leans_on=BOOT_LEANS + ["S02", "S03", "S06", "S07", "S09", "S10", "S16", "R06"],
    panel={**AT_38400, **SHORT}, master_baud=38400,
    expect_violations=starts(1),
    script=BOOT + [
        ("host", "arm_away"), ("until", "p0_state=ARMED_AWAY", 40), ("wait", 6.6),
        ("panel", "zone_event", 1, True), ("until", "p0_state=ENTRY_DELAY", 10),
        ("until", "ha_state=triggered", 30), ("wait", 10.3),
        ("host", "disarm"), ("until", "p0_state=DISARMED,ha_state=disarmed", 10), ("wait", 12.0),
    ],
    max_s=220,
)

scenario(
    "entry_delay_expiry_event_first",
    description=(
        "The same as entry_delay_expiry_alarm with one switch changed: at the end of the entry delay the event frame "
        "leaves before the status frame. The master then evaluates the alarm while it still believes the panel is in "
        "entry delay, and does not show triggered until some later event arrives. This is the knife-edge of "
        "report D2 section 3.5, recorded so the port can be checked against both orders. The firmware differs here "
        "on purpose (parity.md D21): it tests the alarm again when the status leaves the entry delay for armed, so it "
        "shows triggered from that status to the disarm, and those state lines of the trace say so."
    ),
    leans_on=BOOT_LEANS + ["S02", "S03", "S06", "S07", "S09", "S10", "S16", "R06"],
    panel={**AT_38400, **SHORT, "announce_order": "event_first"}, master_baud=38400,
    amend=[{
        "rule": "D21", "lines": 2,
        "match": {"p0_state": "ARMED_AWAY", "ha_state": "armed_away", "p0_intruder": True, "p0_siren": False},
        "set": {"ha_state": "triggered", "p0_siren": True, "p0_siren_zone": 1},
    }],
    expect_violations=starts(1),
    script=BOOT + [
        ("host", "arm_away"), ("until", "p0_state=ARMED_AWAY", 40), ("wait", 6.6),
        ("panel", "zone_event", 1, True), ("until", "p0_state=ENTRY_DELAY", 10),
        ("until", "panel_alarm=intruder", 30), ("wait", 10.3),
        ("mark", "the panel is in alarm; the master is not showing triggered"),
        ("panel", "zone_event", 1, False), ("wait", 5.0),
        ("host", "disarm"), ("until", "p0_state=DISARMED,ha_state=disarmed", 10), ("wait", 12.0),
    ],
    max_s=220,
)

scenario(
    "instant_zone_alarm",
    description=(
        "Armed away. A perimeter window opens. The panel goes straight into alarm and names the zone in a perimeter-alarm "
        "event. The master shows triggered with that zone. The host disarms 8 s later."
    ),
    leans_on=BOOT_LEANS + ["S02", "S04", "S06", "S07", "S09", "S10", "S16", "R06"],
    panel={**AT_38400, **SHORT}, master_baud=38400,
    expect_violations=starts(1),
    script=BOOT + [
        ("host", "arm_away"), ("until", "p0_state=ARMED_AWAY", 40), ("wait", 5.2),
        ("panel", "zone_event", 2, True), ("until", "ha_state=triggered,p0_siren_zone=2", 10), ("wait", 8.1),
        ("host", "disarm"), ("maybe", "p0_state=DISARMED,ha_state=disarmed", 10), ("wait", 12.0),
    ],
    max_s=200,
)

scenario(
    "exit_delay_end_alarm_delay_event",
    description=(
        "Armed away with nothing breached. At the end of the exit delay the panel sends a delay-alarm event as well as "
        "the armed event, which pyvisonic's own comment says real panels do. The master must stay armed_away. It does "
        "set its intruder flag, and keeps it until the disarm, but it must never show triggered."
    ),
    leans_on=BOOT_LEANS + ["S02", "S07", "S08", "S16", "R06"],
    panel={**AT_38400, **SHORT, "exit_end_alarm_delay_event": True}, master_baud=38400,
    expect_violations=starts(1),
    script=BOOT + [
        ("host", "arm_away"), ("until", "p0_state=ARMED_AWAY", 40),
        ("until", "p0_state=ARMED_AWAY,p0_intruder=True,p0_siren=False", 10), ("wait", 25.0),
        ("host", "disarm"), ("until", "p0_state=DISARMED,p0_intruder=False", 10), ("wait", 12.0),
    ],
    never="ha_state=triggered",
    max_s=200,
)

scenario(
    "fire_alarm",
    description=(
        "Disarmed. The smoke detector (a fire zone) fires and the panel sends a fire event. This records what upstream "
        "does: the master sets its alarm type to FIRE and never shows triggered. Its own timer of the bell time (60 s "
        "here) sets the type back to NONE, at the moment the panel reports that the siren has stopped."
    ),
    leans_on=BOOT_LEANS + ["S05", "S06", "S07", "S09", "S16"],
    panel={**AT_38400, **SHORT}, master_baud=38400,
    expect_violations=starts(1),
    script=BOOT + [
        ("panel", "zone_motion", 6), ("until", "p0_alarm=FIRE", 10), ("wait", 20.0),
        ("until", "p0_alarm=NONE", 70), ("wait", 10.0),
    ],
    never="ha_state=triggered",
    max_s=220,
)

scenario(
    "master_restart_while_armed",
    description=(
        "Armed away, then the master is stopped for 20 s and started again, as a host restart does. The strict panel "
        "refuses a download login while armed, so the master gets access denied and asks again with the same code "
        "every few seconds without end: it never learns the panel state. After 60 s somebody disarms at the keypad and "
        "the master then starts normally. That a real panel refuses the login while armed is a guess."
    ),
    leans_on=BOOT_LEANS + ["S02", "D04", "L03", "R02", "R06"],
    panel={**AT_38400, **SHORT}, master_baud=38400,
    expect_violations=starts(2, **{"ack_missing: ab": 4, "login_while_armed": 6}),
    must_violate=["login_while_armed"],
    no_oracle=[{
        "begin": "nc:login_while_armed", "until": "script:panel: keypad_disarm", "then": "stop",
        "forbid": "24 09", "require": "ha_state=armed_away",
        "why": "Upstream logs in on an armed panel every few seconds and never learns its state. A correct master reads the "
               "state before any login (safety invariant S3), sends no login while the panel is armed, and shows armed_away. "
               "What it does once the panel is disarmed is a new design with no oracle (parity.md D10)",
    }],
    script=BOOT + [
        ("host", "arm_away"), ("until", "p0_state=ARMED_AWAY", 40), ("wait", 10.2),
        ("stop",), ("wait", 20.0), ("start",), ("wait", 60.0),
        ("mark", "the master has not got past the login"),
        ("panel", "keypad_disarm"), ("until", POWERLINK + ",p0_state=DISARMED", 60), ("wait", 20.0),
    ],
    max_s=320,
)

scenario(
    "master_restart_while_armed_login_allowed",
    description=(
        "The same restart with one switch changed: the panel accepts a download login while armed. This gives an oracle "
        "for decode after a restart. The master reads the memory, enrols and then shows armed_away again, not triggered. "
        "The download-class login on an armed panel is exactly what the firmware must not do (safety rule S3)."
    ),
    leans_on=BOOT_LEANS + ["S02", "L03", "R02", "R06"],
    panel={**AT_38400, **SHORT, "refuse_login_when_armed": False}, master_baud=38400,
    expect_violations=starts(2, **{"ack_missing: ab": 4, "login_while_armed": 2}),
    must_violate=["login_while_armed"],
    no_oracle=[{
        "begin": "nc:login_while_armed", "until": "cmd:disarm", "then": "stop",
        "forbid": "24 09 3e", "require": "ha_state=armed_away",
        "why": "Upstream reads the whole memory of an armed panel. A correct master sends no login and no block read while "
               "the panel is armed (safety invariant S3) and shows armed_away from the status it read. The trace stays an "
               "oracle for decode after a restart, in observer mode, where nothing is sent",
    }],
    script=BOOT + [
        ("host", "arm_away"), ("until", "p0_state=ARMED_AWAY", 40), ("wait", 10.2),
        ("stop",), ("wait", 20.0), ("start",), ("until", POWERLINK + ",p0_state=ARMED_AWAY", 60), ("wait", 20.0),
        ("host", "disarm"), ("until", "p0_state=DISARMED", 10), ("wait", 10.0),
    ],
    never="ha_state=triggered",
    max_s=320,
)

scenario(
    "panel_in_download_at_start",
    description=(
        "The panel was left in a download session by somebody else. The status request of the baud probe ends that "
        "session, because it is a different frame class, and the panel reads as installer programming. The master then "
        "logs in 5 s after the session ended, which is inside the 10 s session gap seen live: the panel answers with a "
        "3C marked not ready and ignores the block reads. The master logs in again after 3 s of silence and gets in "
        "once the gap has passed."
    ),
    leans_on=BOOT_LEANS + ["F11", "D05", "D07", "D08"],
    panel=AT_38400, master_baud=38400,
    # Here the frame left unacknowledged by the probe hand-over is the busy answer, not the settings reply.
    expect_violations={"min_gap: e1": 1, "ack_missing: b0 B0 03 06 busy, installer": 1, "session_gap": 4},
    must_violate=["session_gap"],
    script=[("panel", "open_session", "24"), ("wait", 3.0), ("start",), ("until", POWERLINK, 120), ("wait", 20.0)],
    max_s=260,
)

scenario(
    "panel_silent_at_start",
    description=(
        "The panel never answers. The connection manager probes 9600, 38400, 9600 and 38400 for 5 s each, gives up, "
        "waits the retry delay (90 s) and probes again. Nothing but status requests is ever sent. The trace covers one "
        "full round and the start of the second."
    ),
    leans_on=["F01", "L01"],
    panel={"silent": True},
    expect_violations={},
    script=[("start",), ("wait", 135.0)],
    max_s=200,
)

scenario(
    "wrong_baud_at_start",
    description=(
        "The panel is at 38400 and the master believes 9600 was saved. The probe at 9600 reaches the panel as noise and "
        "is not answered. After 5 s the probe moves to 38400, is answered, and the master starts there and saves the "
        "new rate. No set-baud command is sent."
    ),
    leans_on=BOOT_LEANS + ["L01", "L03"],
    panel=AT_38400, master_baud=9600,
    expect_violations=starts(1),
    script=[("start",), ("until", POWERLINK + ",baud=38400", 80), ("wait", 30.0)],
    max_s=200,
)

scenario(
    "access_denied",
    description=(
        "The master is given a wrong download code. The panel answers every login with access denied. Because the code "
        "was given by the user, pyvisonic does not walk through other codes: it sends the same login about every 8 s "
        "without end and never reaches any working mode. The firmware must not copy the endless retry."
    ),
    leans_on=["D03", "L04", "L08"],
    panel=AT_38400, master_baud=38400, download_code="1111",
    expect_violations=starts(1, **{"login_repeat_denied": 5}),
    must_violate=["login_repeat_denied"],
    no_oracle=[{
        # fixm (review 2, trace gaps): from the second login, which waits the 10 s gap (R-29).
        "begin": "login:2", "until": "end", "then": "stop",
        "forbid": "09", "most": "24=3",
        "why": "Upstream repeats a refused login without end, the second 3 s after the EXIT. A correct master waits the 10 s "
               "gap after each EXIT (ruling R-29), stops after three refusals (safety invariant S9, timing row T-N11) and "
               "falls back to Standard mode, which is a new design with no oracle (parity.md D4, D16). Its own logins here "
               "get no refusal fed, so the cap of the start is what holds: three more at most (T-N21, four in all), and "
               "never the download frame. The cap of three refusals is proven against the scripted panel "
               "(phase3b_br09)",
    }],
    script=[("start",), ("wait", 75.0)],
    max_s=200,
)

scenario(
    "enrol_never_answered",
    description=(
        "The panel lets the master read its memory but never answers the enrol, not even with an acknowledgement. The "
        "master waits 60 ticks and enrols again, with the download code in the frame each time, and never reports that "
        "it has started. The shorter 3 tick wait in the source does not apply: the panel's PowerLink-form "
        "acknowledgement of the state request that precedes the enrol has already set the flag it tests. While it "
        "waits the master sends an exit and a keep-alive every 15 idle ticks."
    ),
    leans_on=BOOT_LEANS + ["F12"],
    panel={**AT_38400, "ignore_enrol": True}, master_baud=38400,
    expect_violations=starts(1),
    script=[("start",), ("until", "i_seq=WaitingForEnrolSuccess", 60), ("wait", 70.0)],
    max_s=200,
)

scenario(
    "powerlink_lost_and_recovered",
    description=(
        "In PowerLink, the panel stops sending keep-alives and B0 frames but still acknowledges. After 100 ticks without "
        "either the master reports that PowerLink is lost. The connection manager closes the port, waits the retry "
        "delay (90 s) and starts from nothing. The panel is made to answer again during that wait, so the second start "
        "reaches PowerLink. While the master is away the panel's own alive rule is close to firing: it sees no frame "
        "for 97 s against a limit of 100 s."
    ),
    leans_on=BOOT_LEANS + ["F08", "R03"],
    panel=AT_38400, master_baud=38400,
    expect_violations=starts(2, **{"ack_missing: ab": 3}),
    script=BOOT + [
        ("wait", 20.0), ("cfg", "mute_classes", frozenset({0xAB, 0xB0})),
        ("until", "problem=NO_POWERLINK_FOR_PERIOD", 140), ("wait", 30.0),
        ("cfg", "mute_classes", frozenset()),
        ("until", POWERLINK + ",startups>=2", 140), ("wait", 30.0),
    ],
    max_s=420,
)

scenario(
    "status_flood",
    description=(
        "In PowerLink, the panel sends five identical status frames a second for 45 s. After three 10 s windows of 30 or "
        "more the master stops writing anything, acknowledgements included, for at least 120 s. That silence is longer "
        "than the mock's 100 s alive rule, so the strict panel ends PowerLink while the master is recovering. When the "
        "flood has settled the master restarts from nothing and reaches PowerLink again."
    ),
    leans_on=BOOT_LEANS + ["F05", "R02", "R03"],
    panel=AT_38400, master_baud=38400,
    expect_violations=starts(2, **{"ack_missing: a5": 120, "ack_missing: ab": 5, "alive": 1}),
    must_violate=["alive"],
    script=BOOT + [
        ("wait", 40.0), ("panel", "flood", 5.0, 45.0),
        ("until", "count_violation_alive>=1", 240),
        ("until", POWERLINK + ",startups>=2", 120), ("wait", 30.0),
    ],
    max_s=460,
)

scenario(
    "bypass",
    description=(
        "Disarmed. The host bypasses zone 2 and later clears the bypass. On a PowerMaster the command carries the "
        "download code, not a user code, and is followed at once by a request for the bypass bitmap."
    ),
    leans_on=BOOT_LEANS + ["S12"],
    panel=AT_38400, master_baud=38400,
    expect_violations=starts(1),
    script=BOOT + [
        ("host", "bypass", 2, True), ("until", "z02_bypass=True", 20), ("maybe", "p0_bypass=True", 50), ("wait", 5.0),
        ("host", "bypass", 2, False), ("until", "z02_bypass=False", 20), ("wait", 20.0),
    ],
    max_s=200,
)

scenario(
    "image_requested",
    description=(
        "The host asks the camera detector on zone 4 for a 1 s capture, which pyvisonic turns into three pictures. The "
        "panel accepts, and 6 s later streams the three pictures and the audio clip, each as a header and data frames. pyvisonic sends both acknowledgements for "
        "each file 150 ms apart, which is late enough for the strict panel to have answered the first. The files are "
        "tiny synthetic ones, so each takes 3 frames, where a real picture takes about 30."
    ),
    leans_on=BOOT_LEANS + ["I01", "I02", "I03", "I05", "I08", "L09"],
    panel=AT_38400, master_baud=38400,
    expect_violations=starts(1),
    script=BOOT + [
        ("host", "image", 4, 1), ("until", "captures_done>=1,image=success", 60), ("wait", 30.0),
    ],
    max_s=200,
)

scenario(
    "image_panel_started",
    description=(
        "Armed away. The camera detector on zone 4 fires, the panel alarms and starts a capture nobody asked for. "
        "Upstream neither reassembles nor acknowledges it, so the panel sends each of the two files three times, 37 s "
        "apart, and then gives up. The firmware's ruling is the opposite: reassemble and acknowledge every capture."
    ),
    leans_on=BOOT_LEANS + ["S02", "S04", "S09", "I02", "I03", "I04", "I10", "R06"],
    panel={**AT_38400, **SHORT, "bell_minutes": 4}, master_baud=38400,
    expect_violations=starts(1, image_unacked=2),
    must_violate=["image_unacked"],
    no_oracle=[{
        "begin": "rx:0df403", "until": "end", "then": "stop",
        "expect": "f4",
        "why": "Upstream ignores a capture the panel starts, so the panel sends each file three times and gives up. A "
               "correct master reassembles and acknowledges every capture (G0 section 2, ruling 1, parity.md D6): it sends "
               "F4 07 and F4 10 for each file, as scenario image_requested shows, and from the first acknowledgement on the "
               "panel does something else than this trace holds",
    }],
    script=BOOT + [
        ("host", "arm_away"), ("until", "p0_state=ARMED_AWAY", 40), ("wait", 5.5),
        ("panel", "zone_motion", 4), ("until", "ha_state=triggered", 10),
        ("until", "captures_done>=1", 260), ("wait", 5.0),
        ("host", "disarm"), ("until", "p0_state=DISARMED", 10), ("wait", 10.0),
    ],
    max_s=420,
)

# The repeat logins of one start (design review, blocker 1). Upstream logs
# in again 3 s after a stall, inside the same stay, up to ten times. A correct master leaves the
# mode, waits the gap after its EXIT, decides S3 again and makes at most kStartLoginMax (4)
# logins in a start (boot-recovery.md rows R14 and R15). From the third login of a start (the
# first after the pair every start makes) the oracle is no reference, and at most two more logins
# may be sent there (`most`). The mock panel marks the fifth login let in and what follows it
# `start_login_max`, so a master that copies upstream fails both in a replay and live.
# fixm (review 2, trace gaps): why a Standard-mode stretch after a failing start is not
# compared (MO-40, MO-41, MO-44, MO-45).
STANDARD_ELSEWHERE = (" The firmware reaches Standard mode (download_failed) at another time than upstream after its eleven logins, and the walk cannot answer its own status requests, so its Standard mode runs on another phase to the end of the trace (boot-recovery.md rows R14, R15 and section 6). Proven instead against the scripted panel: review2_disarmed_panel_shown_after_download_failed, review2_ha_view_never_unknown_through_a_failing_start")

REPEAT_LOGIN = {
    "begin": "login:3", "most": "24=2",
    "why": "Upstream logs in again a few seconds after a stall or an unanswered login, in the same stay, up to ten "
           "times in a start. A correct master leaves the mode, waits the 10 s gap after its EXIT, decides S3 again "
           "and makes at most four logins in a start, then falls back to Standard mode with download_failed "
           "(boot-recovery.md rows R14 and R15, T-N21). Its timing is not upstream's here, so nothing is compared; "
           "a fifth login is forbidden (start_login_max)",
}


# ---------------------------------------------------------------- faults on request
scenario(
    "download_blocks_never_answered",
    description=(
        "The panel accepts the download login but never answers a block read. The master logs in again after every 3 s "
        "of silence. After ten logins it gives up on the download and falls back to Standard mode, where it has no "
        "zones and no user code. It then polls with status requests and one large B0 request. This is the only "
        "scenario that reaches the two Standard states of the sequencer."
    ),
    leans_on=["D01", "F09", "L04", "L08", "S01", "S17"],
    panel={**AT_38400, "dead_eeprom": True}, master_baud=38400,
    expect_violations=starts(1, start_login_max=7),
    must_violate=["start_login_max"],
    no_oracle=[{**REPEAT_LOGIN, "until": "end", "then": "stop"}],
    script=[("start",), ("until", "mode=STANDARD", 120), ("wait", 70.0)],
    max_s=260,
)

scenario(
    "line_faults",
    description=(
        "In PowerLink, the panel damages some of its own frames: two with a bad checksum, then two with a byte missing, "
        "then two cut short. It shows what the master's frame reader does with each. A damaged frame of a known type is "
        "still acknowledged. A short frame blocks the reader until the next one arrives or 2 s pass. The fifth checksum "
        "fault inside 600 s makes the master report a CRC problem: the connection manager closes the port, waits 90 s "
        "and starts from nothing."
    ),
    leans_on=BOOT_LEANS + ["F02", "F03", "F04", "R02"],
    panel=AT_38400, master_baud=38400,
    expect_violations=starts(2, **{"ack_missing: ab": 8, "ack_missing: b0 B0 03": 16}),
    no_oracle=[{
        # fixm (review 2, trace gaps): to the end. The frames that complete the fifth fault answer upstream's
        # requests and are not fed here, so the walk cannot see the restart; review2_five_checksum_faults_restart_
        # the_master proves R20 against the scripted panel. No download traffic in the meantime.
        "begin": "script:panel switch: drop_byte_next", "until": "end", "then": "stop", "forbid": "24 09 3e",
        "why": "A frame that lost a byte or was cut short sits in the reader until the bytes that follow complete it or "
               "2 s pass, and what upstream sends meanwhile depends on which of two timers runs first (parity.md K5). "
               "From the first such fault to the restart only the count of faults is an oracle: the fifth one inside "
               "600 s ends the session. The walk cannot feed that fifth fault (it answers upstream's own requests), so it "
               "ends here; the restart is proven against the scripted panel (review2_five_checksum_faults_restart_the_master, "
               "boot-recovery.md row R20). The two frames with a bad checksum before "
               "it are compared in full: each is acknowledged, as upstream does (ruling R-33, parity.md D19)",
    }],
    script=BOOT + [
        ("wait", 10.0), ("cfg", "bad_checksum_next", 2), ("wait", 50.0),
        ("cfg", "drop_byte_next", 2), ("wait", 50.0),
        ("cfg", "truncate_next", 2), ("until", "problem=CRC_ERROR", 120),
        ("until", POWERLINK + ",startups>=2", 150), ("wait", 20.0),
    ],
    max_s=420,
)

scenario(
    "busy_and_late_replies",
    description=(
        "In PowerLink, the panel answers two B0 requests with busy (retry later, naming the first sub type asked for), "
        "then for a minute sends every reply 6 s late. pyvisonic asks again for a busy sub type at its next 10 s "
        "flush. It has no reply timeout for B0 requests, so the late replies are simply decoded when they come."
    ),
    leans_on=BOOT_LEANS + ["F06", "F07"],
    panel=AT_38400, master_baud=38400,
    expect_violations=starts(1),
    script=BOOT + [
        ("wait", 10.0), ("cfg", "busy_next", 2), ("wait", 60.0),
        ("cfg", "late_reply_s", 6.0), ("wait", 60.0),
        ("cfg", "late_reply_s", 0.0), ("wait", 40.0),
    ],
    max_s=320,
)

scenario(
    "download_block_late",
    description=(
        "During the start-up download one block reply is 4 s late. After 3 s without a byte the master drops its last "
        "saved pages and logs in again, so the late block arrives after the requester gave up, in the middle of the new "
        "attempt. The trace shows what the master does with it and that the download still completes."
    ),
    leans_on=BOOT_LEANS + ["F07"],
    panel=AT_38400, master_baud=38400,
    expect_violations=starts(1),
    no_oracle=[{**REPEAT_LOGIN, "until": "end", "then": "stop"}],
    script=[
        ("start",), ("until", "i_seq=EPROMDoingDownload", 30), ("wait", 1.0),
        ("cfg", "late_reply_count", 1), ("cfg", "late_reply_s", 4.0),
        ("until", POWERLINK, 90), ("wait", 20.0),
    ],
    max_s=260,
)

# ---------------------------------------------------------------- frames the firmware never sends
scenario(
    "oracle_only_code_walk",
    description=(
        "A control, not a behaviour to port. The master is given no download code and the panel does not reveal it. "
        "pyvisonic then tries its three built-in codes and after that random ones, one about every 9 s, without end. "
        "Every login in this trace carries a guessed code and is tagged oracle only. The random codes come from the "
        "harness's fixed seed."
    ),
    leans_on=["D03", "D15"],
    panel={**AT_38400, "answer_code_index": False}, master_baud=38400, download_code="",
    expect_violations={"min_gap: e1": 1, "ack_missing": 1, "login_repeat_denied": 6},
    allow_unsatisfied=True,
    script=[("start",), ("wait", 62.0)],
    max_s=100,
)

scenario(
    "oracle_only_clock_write",
    description=(
        "A control, not a behaviour to port. The panel clock is 40 s behind. After three panel-state replies in a row "
        "show the error, pyvisonic logs in with the download code, sets the time and exits: a download session opened "
        "from the decode path while in PowerLink, followed by the installer period. The three frames are tagged oracle "
        "only. The firmware keeps the polling and never sends them."
    ),
    leans_on=BOOT_LEANS + ["S13", "D09"],
    panel={**AT_38400, "clock_offset_s": -40}, master_baud=38400,
    # The set-time and the exit jump the queue and each holds the line, so the acknowledgements of
    # the login's replies leave about 3.5 s late and one misses the mock's 4 s deadline.
    # That late acknowledgement then finds nothing waiting, which is one too many by the count rule.
    expect_violations=starts(1, **{"ack_missing: a7 A7 installer": 1, "ack_unsolicited": 1}),
    # fixm (review 2, trace gaps): after upstream's clock write the two polling rotas differ.
    no_oracle=[{
        "begin": "script:reached: mode=POWERLINK", "until": "end", "then": "stop", "forbid": "24 46",
        "why": "A control. From PowerLink on upstream finds the panel clock 40 s out: it asks for the clock again every 10 "
               "passes (a set-0 poll a correct master with no trusted wall clock does not send, D1 3.5), then writes it "
               "(oracle only), which opens a session and moves the acknowledgements and polls after it. A correct master "
               "with time_sync off writes no clock (parity.md D5) and keeps polling on its own rota: no login and no "
               "set-time here",
    }],
    script=BOOT + [("until", "count_clock_set>=1", 120), ("wait", 60.0)],
    max_s=260,
)

# ---------------------------------------------------------------- added after the first recording
scenario(
    "restart_with_stale_saved_baud",
    description=(
        "PowerLink at 38400, then the master is stopped and started again believing 9600 was saved. The enrolled panel "
        "keeps sending its keep-alive at 38400. One falls inside the 5 s probe at 9600, so the master's UART reads it "
        "as noise: the trace carries those noise bytes as the master would see them. The probe then moves to 38400, is "
        "answered, and the master starts normally. The noise comes from a model of a UART, not from a capture."
    ),
    leans_on=BOOT_LEANS + ["L01", "L03", "R02"],
    panel=AT_38400, master_baud=38400,
    # The keep-alive that arrives as noise is never acknowledged, so the mock's first-in first-out
    # matching is one frame out from then on and names a status frame as well.
    expect_violations=starts(2, **{"ack_missing: ab": 2, "ack_missing: a5": 1}),
    script=BOOT + [
        ("until", "count_keepalive_sent>=2", 60), ("wait", 21.0), ("stop",), ("wait", 4.0),
        ("saved_baud", 9600), ("start",), ("until", POWERLINK + ",baud=38400,startups>=2", 60), ("wait", 20.0),
    ],
    max_s=200,
)

scenario(
    "download_retry_answer",
    description=(
        "The panel answers the first two logins with a download retry (25) that asks for a 5 s wait. pyvisonic reads "
        "the delay byte and does not use it: it holds for 10 passes of its own, starts the reset sequence again and "
        "logs in again 15 s after the login before. The third login is accepted and the start completes."
    ),
    leans_on=BOOT_LEANS + ["F15"],
    panel={**AT_38400, "download_retry_next": 2}, master_baud=38400,
    expect_violations=starts(1),
    no_oracle=[{**REPEAT_LOGIN_FROM_SECOND, "until": "end", "then": "stop"}],  # fixm
    script=[("start",), ("until", POWERLINK, 120), ("wait", 20.0)],
    max_s=200,
)

scenario(
    "login_not_answered",
    description=(
        "The panel answers the baud probe and then says nothing to the first two logins. After 5 s without a reply the "
        "master's reply timer fires and it sends a status request. After 7 s it starts the reset sequence again. The "
        "third login is answered and the start completes."
    ),
    leans_on=BOOT_LEANS + ["F16"],
    panel={**AT_38400, "ignore_login_next": 2}, master_baud=38400,
    expect_violations=starts(1, **{"ack_missing: a5": 4}),
    no_oracle=[{**REPEAT_LOGIN_FROM_SECOND, "until": "end", "then": "stop"}],  # fixm
    script=[("start",), ("until", POWERLINK, 120), ("wait", 20.0)],
    max_s=200,
)

scenario(
    "enrol_no_keepalive",
    description=(
        "The panel acknowledges the enrol in the PowerLink form and then never sends its keep-alive. The master waits "
        "60 ticks, sends an exit and its own keep-alive every 15 idle ticks while it waits, and enrols again. It stays "
        "in Standard Plus and never reports that it has started. The trace covers two enrols."
    ),
    leans_on=BOOT_LEANS + ["F10"],
    panel={**AT_38400, "no_keepalive": True}, master_baud=38400,
    expect_violations=starts(1),
    script=[("start",), ("until", "i_seq=WaitingForEnrolSuccess", 60), ("wait", 130.0)],
    max_s=260,
)

scenario(
    "event_log",
    description=(
        "After an arm and a disarm the host asks for the event log. The master sends the A0 request with the user "
        "code, and the panel answers with a count frame and one A0 frame for each entry, newest first. The event log "
        "is not ported (ruling R-39), so everything it adds is tagged oracle only: the host command, the request, the "
        "panel's frames, the master's acknowledgements of them and the event log entries handed to the host. The arm "
        "and the disarm before it are an ordinary oracle."
    ),
    leans_on=BOOT_LEANS + ["S02", "S15", "R06"],
    panel={**AT_38400, **SHORT}, master_baud=38400,
    expect_violations=starts(1),
    # fixm (review 2, trace gaps): after the event log request the keep-alive count differs.
    no_oracle=[{
        "begin": "cmd:event_log", "until": "end", "then": "stop", "forbid": "a0",
        "why": "A control. The event log is not ported (ruling R-39): upstream's request and its acknowledgements of the "
               "entries are oracle only, and each of its writes resets its keep-alive count (py_visonic_despatcher.py:252), "
               "so its keep-alive comes later than a correct master's. No event log request here",
    }],
    script=BOOT + [
        ("host", "arm_away"), ("until", "p0_state=ARMED_AWAY", 40), ("wait", 4.0),
        ("host", "disarm"), ("until", "p0_state=DISARMED", 10), ("wait", 8.0),
        ("host", "event_log"), ("until", "n_event_log>=3", 20), ("wait", 15.0),
    ],
    max_s=200,
)

scenario(
    "alarm_reported_by_b0",
    description=(
        "The two other ways the master can learn of an alarm. First a panic raised at the panel, reported by a B0 3B "
        "chunk and no event frame: the alarm type becomes PANIC and the state stays disarmed. Then, armed away, a "
        "perimeter zone opens and the panel reports it only by the B0 13 triggered-zone bitmap: pyvisonic turns the "
        "zone type into a perimeter alarm event and shows triggered. Whether this panel uses either form is not known."
    ),
    leans_on=BOOT_LEANS + ["S02", "S04", "S05", "S09", "R06"],
    panel={**AT_38400, **SHORT, "alarm_report": "b0_3b"}, master_baud=38400,
    expect_violations=starts(1),
    script=BOOT + [
        ("panel", "trigger_alarm", "panic"), ("until", "p0_alarm=PANIC", 10), ("wait", 6.0),
        ("panel", "keypad_disarm"), ("until", "panel_alarm=none", 10), ("wait", 8.0),
        ("cfg", "alarm_report", "b0_13"),
        ("host", "arm_away"), ("until", "p0_state=ARMED_AWAY", 40), ("wait", 5.0),
        ("panel", "zone_event", 2, True), ("until", "ha_state=triggered", 10), ("wait", 8.0),
        ("host", "disarm"), ("until", "p0_state=DISARMED,ha_state=disarmed", 10), ("wait", 10.0),
    ],
    max_s=260,
)

scenario(
    "tamper_and_trouble",
    description=(
        "Disarmed. A zone's tamper opens and closes, reported by a status frame with the tamper event and by a tamper "
        "event frame. Then the panel raises and clears battery trouble, which shows in byte 4 of its panel-state reply "
        "and in the trouble bit of the status flags. The frames are built from what the parser accepts."
    ),
    leans_on=BOOT_LEANS + ["S10", "S11", "S16"],
    panel=AT_38400, master_baud=38400,
    expect_violations=starts(1),
    script=BOOT + [
        ("panel", "zone_tamper", 2, True), ("until", "z02_tamper=True,p0_tamper=True", 10), ("wait", 6.0),
        ("panel", "zone_tamper", 2, False), ("until", "z02_tamper=False", 10), ("wait", 6.0),
        ("panel", "set_trouble", True), ("until", "p0_battery=True", 10), ("wait", 6.0),
        ("panel", "set_trouble", False), ("until", "p0_battery=False", 10), ("wait", 10.0),
    ],
    max_s=200,
)

# ---------------------------------------------------------------- added to close Phase 1
# Mute, panic and the siren trigger. pyvisonic can send all three on a PowerMaster
# (py_visonic.py:260-278), so each has an oracle. What the panel does with them is a guess.
scenario(
    "mute_siren",
    description=(
        "Armed away. A perimeter window opens, the panel alarms and the master shows triggered. The host sends mute: "
        "the arm frame with mode 0b and the user code, followed at once by a panel-state request. The mock stops its "
        "siren, keeps the alarm in its alert memory and stays armed. It sends a status frame and no event, so the "
        "master goes on showing triggered. The host disarms 10 s later. What a real panel sends after a mute is not "
        "known."
    ),
    leans_on=BOOT_LEANS + ["S02", "S04", "S06", "S07", "S09", "S10", "S16", "S18", "R06"],
    panel={**AT_38400, **SHORT}, master_baud=38400,
    expect_violations=starts(1),
    script=BOOT + [
        ("host", "arm_away"), ("until", "p0_state=ARMED_AWAY", 40), ("wait", 5.2),
        ("panel", "zone_event", 2, True), ("until", "ha_state=triggered,panel_alarm=intruder", 10), ("wait", 6.4),
        ("host", "mute"), ("until", "panel_alarm=none,count_siren_muted>=1", 10), ("wait", 10.0),
        ("mark", "the panel's siren is off; the master still shows what it decoded last"),
        ("host", "disarm"), ("until", "p0_state=DISARMED,ha_state=disarmed", 10), ("wait", 12.0),
    ],
    max_s=200,
)

scenario(
    "panic_command",
    description=(
        "Disarmed. The host raises a panic alarm: the siren-mode frame (B0 00 47) with the user code and event code "
        "0c, followed by a panel-state request. The mock goes into a panic alarm and reports it with a status frame "
        "and a panic event. The master sets its alarm type to PANIC and, as for a fire, never shows triggered. The "
        "host mutes 8 s later, which stops the mock's siren, and the master's own bell-time timer clears the type."
    ),
    leans_on=BOOT_LEANS + ["S05", "S06", "S07", "S09", "S16", "S18", "R06"],
    panel={**AT_38400, **SHORT}, master_baud=38400,
    expect_violations=starts(1),
    script=BOOT + [
        ("host", "panic"), ("until", "p0_alarm=PANIC,panel_alarm=panic", 10), ("wait", 8.3),
        ("host", "mute"), ("until", "panel_alarm=none", 10), ("wait", 5.0),
        ("until", "p0_alarm=NONE", 70), ("wait", 10.0),
    ],
    never="ha_state=triggered",
    max_s=220,
)

scenario(
    "siren_trigger",
    description=(
        "The host triggers the siren twice: the B0 00 3E frame with the user code. pyvisonic holds the line for 1.0 s "
        "after that frame, so the panel-state request and the acknowledgements wait. Disarmed, the mock sounds its "
        "siren and reports an audible-alarm event with no zone. The master sets its intruder flag and does not show "
        "triggered, because the panel is not armed, and it clears the flag a second later when the panel-state reply "
        "reads disarmed. A mute stops the siren. Then, armed away, the same trigger makes the master show triggered, "
        "and a disarm ends that. The event code the mock uses is its own choice."
    ),
    leans_on=BOOT_LEANS + ["S02", "S06", "S07", "S16", "S18", "S19", "R06"],
    panel={**AT_38400, **SHORT}, master_baud=38400,
    expect_violations=starts(1),
    script=BOOT + [
        ("host", "trigger"), ("until", "panel_alarm=siren,p0_intruder=True", 10), ("until", "p0_intruder=False", 10), ("wait", 6.1),
        ("host", "mute"), ("until", "panel_alarm=none", 10), ("wait", 6.0),
        ("host", "arm_away"), ("until", "p0_state=ARMED_AWAY", 40), ("wait", 5.0),
        ("host", "trigger"), ("until", "panel_alarm=siren,ha_state=triggered", 10), ("wait", 8.0),
        ("host", "disarm"), ("until", "p0_state=DISARMED,ha_state=disarmed", 10), ("wait", 12.0),
    ],
    max_s=260,
)

# ---------------------------------------------------------------- the holes the cross-check named
scenario(
    "watchdog_in_standard",
    description=(
        "The watchdog. It cannot expire in PowerLink: every frame that keeps PowerLink alive also resets it, and "
        "PowerLink is declared lost after 100 ticks, before the watchdog's 120. So this is Standard mode, reached as in "
        "download_blocks_never_answered. There the panel stops acknowledging and stops answering B0 requests. For a "
        "while the master's status requests are still answered, and each status frame resets the watchdog. Then its "
        "unanswered B0 requests, sent again every 10 s, keep the line busy enough that no status request falls due. "
        "120 ticks after the last status frame the watchdog expires: the master reports it, drops its queue and sends "
        "a full status request. After that it asks for status every 20 s and the watchdog does not expire again."
    ),
    leans_on=["D01", "F08", "F09", "L04", "L08", "S01", "S17"],
    panel={**AT_38400, "dead_eeprom": True}, master_baud=38400,
    expect_violations=starts(1, start_login_max=7),
    must_violate=["start_login_max"],
    # fixm (review 2, trace gaps): to the end. Watchdog in Standard: not proven elsewhere yet.
    no_oracle=[{**REPEAT_LOGIN, "until": "end", "then": "stop",
                "why": REPEAT_LOGIN["why"] + "." + STANDARD_ELSEWHERE}],
    script=[
        ("start",), ("until", "mode=STANDARD,started=True", 120), ("wait", 20.0),
        ("cfg", "mute_classes", frozenset({0x02, 0xB0})),
        ("until", "cond_WATCHDOG_TIMEOUT_RETRYING>=1", 200), ("wait", 65.0),
    ],
    max_s=400,
)

scenario(
    "silent_for_240s",
    description=(
        "The 240 s silence rule. It cannot fire in PowerLink either: a panel that goes silent there is found after "
        "100 ticks by the PowerLink-lost rule. So this too is Standard mode. The panel goes silent. The master's "
        "status request goes unanswered, its 5 s reply timer fires and it asks again, every 5 s, which also keeps "
        "resetting the watchdog. 240 s after the last byte from the panel it reports that the panel has disconnected. "
        "The connection manager closes the port, waits the retry delay (90 s) and probes for the baud rate again. The "
        "panel is made to answer again, with its memory readable this time, and the second start reaches PowerLink."
    ),
    leans_on=BOOT_LEANS + ["F01", "F09", "L01"],
    panel={**AT_38400, "dead_eeprom": True}, master_baud=38400,
    expect_violations=starts(2, start_login_max=7),
    must_violate=["start_login_max"],
    # fixm (review 2, trace gaps): to the end, with the restart's second start in it.
    no_oracle=[{**REPEAT_LOGIN, "until": "end", "then": "stop",
                "why": REPEAT_LOGIN["why"] + ". The restart after the silence (R9) keeps the fault's wait (review 2 F5), so it "
                       "makes no login." + STANDARD_ELSEWHERE + ", review2_fault_survives_restart (R9 in Standard)"}],
    script=[
        ("start",), ("until", "mode=STANDARD,started=True", 120), ("wait", 12.0),
        ("cfg", "silent", True),
        ("until", "problem=NO_DATA_FROM_PANEL_DISCONNECTED", 300), ("wait", 8.0),
        ("cfg", "dead_eeprom", False), ("cfg", "silent", False),
        ("until", POWERLINK + ",startups>=2", 200), ("wait", 20.0),
    ],
    max_s=700,
)

scenario(
    "panel_asks_to_enrol",
    description=(
        "The panel's own enrol request (AB 0A with 01). The panel lets the master read its memory and ignores the "
        "enrol, so the master sits in Standard Plus waiting 60 ticks to try again. After 20 s the panel asks to be "
        "enrolled and now accepts: the master enrols on its next tick, without waiting out the 60, gets the panel's "
        "keep-alive and reaches PowerLink. Later the panel asks again while PowerLink is up: the master acknowledges "
        "the frame and does nothing else. When a real panel sends this request is not known."
    ),
    leans_on=BOOT_LEANS + ["F12", "P03"],
    panel={**AT_38400, "ignore_enrol": True}, master_baud=38400,
    expect_violations=starts(1),
    script=[
        ("start",), ("until", "i_seq=WaitingForEnrolSuccess", 60), ("wait", 20.3),
        ("cfg", "ignore_enrol", False), ("panel", "ask_to_enrol"),
        ("until", POWERLINK, 30), ("wait", 22.0),
        ("panel", "ask_to_enrol"), ("wait", 40.0),
    ],
    max_s=260,
)

scenario(
    "zone_appears_and_vanishes",
    description=(
        "A zone that appears and then vanishes. Somebody enrols a contact as zone 9 at the panel, which says nothing "
        "about it. The master learns of it when its poll rota next asks which zones are enrolled, up to 180 s later, "
        "and creates the sensor. The zone opens and closes. Then it is deleted at the panel, and at the next such "
        "poll the master removes the sensor. What a real panel sends when a device is enrolled at its keypad is not "
        "known, so the silence is a guess."
    ),
    leans_on=BOOT_LEANS + ["S10", "S20"],
    panel=AT_38400, master_baud=38400,
    expect_violations=starts(1),
    script=BOOT + [
        ("wait", 8.0), ("panel", "add_zone", 9), ("until", "zones>=7", 200), ("wait", 6.2),
        ("panel", "zone_event", 9, True), ("until", "z09_open=True", 10), ("wait", 5.3),
        ("panel", "zone_event", 9, False), ("until", "z09_open=False", 10), ("wait", 4.4),
        ("panel", "remove_zone", 9), ("until", "zones=6", 200), ("wait", 20.0),
    ],
    max_s=600,
)

# ---------------------------------------------------------------- commands in Standard mode
scenario(
    "standard_mode_arm_and_disarm",
    description=(
        "An arm and a disarm in Standard mode, with the user code supplied by the caller. The master is in Standard as "
        "in download_blocks_never_answered: it has read no memory, holds no user code and has not enrolled. The host "
        "arms away and gives the code, and pyvisonic puts it in the arm frame. The panel obeys a master that is not "
        "enrolled, runs its exit delay and arms. The host disarms the same way. This is the closest oracle for the "
        "firmware's commands in limited mode, where the code comes from the build. That a real panel obeys such a "
        "master is a guess: standard_mode_command_refused records the other outcome."
    ),
    leans_on=["D01", "F09", "L04", "L08", "S01", "S02", "S07", "S16", "S17", "R06", "R07"],
    panel={**AT_38400, **SHORT, "dead_eeprom": True}, master_baud=38400,
    expect_violations=starts(1, start_login_max=7),
    must_violate=["start_login_max"],
    # fixm (review 2, trace gaps): to the end. The commands are still played.
    no_oracle=[{**REPEAT_LOGIN, "until": "end", "then": "stop",
                "why": REPEAT_LOGIN["why"] + "." + STANDARD_ELSEWHERE + ", phase3b_br29 (arm and disarm in Standard)"}],
    script=[
        ("start",), ("until", "mode=STANDARD,started=True", 120), ("wait", 12.4),
        ("host", "arm_away", "code=1234"), ("until", "p0_state=ARMING_AWAY", 10), ("until", "p0_state=ARMED_AWAY", 30), ("wait", 9.3),
        ("host", "disarm", "code=1234"), ("until", "p0_state=DISARMED", 10), ("wait", 15.0),
    ],
    never="ha_state=triggered",
    max_s=260,
)

scenario(
    "standard_mode_command_refused",
    description=(
        "The same arm in Standard mode against a panel that refuses a command from a master that is not enrolled. "
        "First the panel answers access denied: pyvisonic reports that the PIN was rejected and stays disarmed. Then "
        "the switch is changed and the panel acknowledges the arm and does nothing: the master sees no change and "
        "raises nothing. Neither form of refusal has been seen on a real panel."
    ),
    leans_on=["D01", "F09", "L04", "L08", "S01", "S17", "R06", "R07"],
    panel={**AT_38400, **SHORT, "dead_eeprom": True, "command_when_not_enrolled": "deny"}, master_baud=38400,
    expect_violations=starts(1, start_login_max=7),
    must_violate=["start_login_max"],
    # fixm (review 2, trace gaps): to the end. The commands are still played.
    no_oracle=[{**REPEAT_LOGIN, "until": "end", "then": "stop",
                "why": REPEAT_LOGIN["why"] + "." + STANDARD_ELSEWHERE + ", review2_refused_command_is_pin_rejected (PIN_REJECTED)"}],
    script=[
        ("start",), ("until", "mode=STANDARD,started=True", 120), ("wait", 12.4),
        ("host", "arm_away", "code=1234"), ("until", "cond_PIN_REJECTED>=1", 10), ("wait", 9.0),
        ("cfg", "command_when_not_enrolled", "ignore"),
        ("host", "arm_away", "code=1234"), ("wait", 20.0),
    ],
    never="p0_state=ARMING_AWAY",
    max_s=260,
)


# ---------------------------------------------------------------- added on 18 Dec 2026, after the review of the harness
# (the Phase 1 harness review M4, M6 and M9). Appended, so that no earlier scenario changes its number.
scenario(
    "image_damaged",
    description=(
        "The host asks the camera detector on zone 4 for a capture of three pictures. The first send of picture 1 arrives "
        "damaged: one byte is wrong, so the CRC over the file does not match the one in its header. pyvisonic checks it, "
        "answers with status 1, and the panel sends the picture again, whole this time. Picture 2 arrives damaged every "
        "time: after two requests for it pyvisonic gives it up, answers with status 0 so that the panel moves on, and "
        "reports the capture as degraded. Picture 3 and the audio clip are whole. This is the oracle for a damaged "
        "image: a master that never checks the file would call every first send good."
    ),
    leans_on=BOOT_LEANS + ["I01", "I02", "I03", "I05", "I06", "I08", "L09", "F13"],
    panel={**AT_38400, "image_bad_crc": frozenset({(1, 1), (2, 1), (2, 2), (2, 3)})}, master_baud=38400,
    expect_violations=starts(1),
    # fixm (review 2, trace gaps): the poll after the capture.
    no_oracle=[{
        "begin": "script:reached: captures_done>=1", "until": "end", "then": "stop",
        "most": "b0=2",
        "why": "The first poll after the capture is on the sequencer's tick, 44 passes after the one before, for both "
               "masters (parity.md T10). A correct master waits for the panel's answer to each F4 07 before its F4 10 "
               "(parity.md D7, ruling R-02), 1.5 s when none comes; the panel does not answer the three acknowledgements "
               "of a damaged file, so the panel's frames, and the walk's chain with them, run 4.2 s behind upstream's "
               "tick there. The trace ends with its answer, which is upstream's and is not fed here, so a "
               "correct master asks once more after the 10 s B0 gap: two polls at most. The acknowledgements of the answer "
               "follow it and are not compared either (counted in review2_acks_written_equal_frames_owed)",
    }],
    script=BOOT + [
        ("host", "image", 4, 1), ("until", "captures_done>=1", 120), ("wait", 20.0),
    ],
    max_s=200,
)

scenario(
    "image_real_size",
    description=(
        "The host asks zone 4 for one picture, and the picture is 6,000 bytes: 32 data frames, so the sequence byte of "
        "the image frames wraps round twice, which the 420 byte pictures of the other scenarios never show. The audio "
        "clip is 3,000 bytes. Both are acknowledged."
    ),
    leans_on=BOOT_LEANS + ["I01", "I02", "I03", "I05", "I08", "L09"],
    panel={**AT_38400, "image_jpeg_bytes": 6000, "image_audio_bytes": 3000}, master_baud=38400,
    expect_violations=starts(1),
    script=BOOT + [
        ("host", "image", 4, 0), ("until", "captures_done>=1,image=success", 80), ("wait", 20.0),
    ],
    max_s=200,
)

scenario(
    "image_resent_three_times",
    description=(
        "The regime seen live on 17 Dec 2026: the panel sends every file of a capture three times, 37 s apart, whatever "
        "the master acknowledges. The host asks zone 4 for one picture. pyvisonic acknowledges each send as it comes. "
        "The port must do the same and must hand the picture on once, not three times."
    ),
    leans_on=BOOT_LEANS + ["I01", "I02", "I03", "I04", "I05", "I08", "I13", "L09"],
    panel={**AT_38400, "image_resend_always": True}, master_baud=38400,
    expect_violations=starts(1),
    script=BOOT + [
        ("host", "image", 4, 0), ("until", "captures_done>=1", 260), ("wait", 20.0),
    ],
    max_s=420,
)

scenario(
    "reboot_inside_download",
    description=(
        "The master is killed in the middle of its start-up download, as a reset or a power cut does: it sends nothing on "
        "its way out, so the panel is left in the download session. Three seconds later the master starts again. The "
        "status request of its baud probe ends the session, which now belongs to nobody. Upstream then logs in inside "
        "the ten second gap after a session and is told not ready. The firmware waits the gap out (ruling R-29)."
    ),
    leans_on=BOOT_LEANS + ["D05", "D07", "D08", "L03"],
    panel=AT_38400, master_baud=38400,
    expect_violations={"min_gap: e1": 2, "ack_missing: b0 B0 03": 2, "ack_missing: 3f": 2, "session_gap": 4},
    must_violate=["session_gap"],
    script=[
        ("start",), ("until", "i_seq=EPROMDoingDownload,i_pages>=10", 30),
        ("kill",), ("wait", 3.0),
        ("start",), ("until", POWERLINK, 120), ("wait", 20.0),
    ],
    max_s=260,
)

scenario(
    "commands_the_master_refuses",
    description=(
        "Commands that pyvisonic itself refuses, with what it answers. An arm while the master is still starting is "
        "refused as an invalid state. An arm and an image request during the start-up download are refused because a "
        "download is in progress. In neither case does a frame leave. Then, in PowerLink, the same arm goes through, "
        "and a bypass of a zone on an armed panel is sent and the panel denies it. Every other trace holds only "
        "commands that were let through, so this is the one oracle for a refusal."
    ),
    leans_on=BOOT_LEANS + ["S02", "S07", "S12", "S16", "R06"],
    panel={**AT_38400, **SHORT}, master_baud=38400,
    expect_violations=starts(1),
    script=[
        ("start",), ("until", "mode=STARTING", 5), ("wait", 0.7),
        ("host", "arm_away"),
        ("until", "i_seq=EPROMDoingDownload,i_pages>=4", 30),
        ("host", "arm_away"), ("wait", 0.4), ("host", "image", 4, 0),
        ("until", POWERLINK, 60), ("wait", 6.3),
        ("host", "arm_away"), ("until", "p0_state=ARMED_AWAY", 40), ("wait", 4.4),
        ("host", "bypass", 2, True), ("wait", 6.0),
        ("host", "disarm"), ("until", "p0_state=DISARMED", 10), ("wait", 10.0),
    ],
    never="ha_state=triggered",
    max_s=260,
)
