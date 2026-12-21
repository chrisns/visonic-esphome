# Boot and recovery

Status: design, written before any protocol code. Owner: WP4a.

The firmware is the sole master. Nobody else will tidy up after it. So every boot assumes the
worst about the panel: it may be in a download session or in installer programming, at either
baud, armed, in an exit or entry delay, in alarm, or in the middle of sending a picture. And
every way the firmware can stop must leave the panel in a state the next boot can deal with.

Two parts of this have no oracle. Upstream logs in before it knows anything about the panel
(D1 5.1), and its two fallback modes are not reachable for this panel (D1 4.2, 4.6). So the state
read before login, the rule for an armed panel, the fall to Standard and the enrol limit are new
designs, reviewed by hand (G0 section 2).

File keys are those of `timing-contract.md` section 0. D1 and D2 are the reachability reports in
`docs/phase0/`. Constants named `k...`, gates named `G-...` and the words "slot", "mode", "gap",
"hold" and "settle" are defined in `timing-contract.md`, `safety-gates.md` and
`line-scheduler.md`.

## 1. What a boot may find

| Panel condition | What the panel does (source) | What the boot must therefore do |
|---|---|---|
| A download session is open, left by a reset in the middle of one | It stays in download mode. A session survives a dropped link (plan, Phase 1 mock). It ends when anything else talks, and it answers EXIT (D1 5.2, eng:14-17). | Send EXIT before anything that matters. Never log in on top of it. |
| Installer programming, for some seconds after any session | It reads "installer", answers B0 requests with busy, and answers a login with a 3C whose status byte is 07 and ignores the command (seen live, eng:434-435, eng:484-489). It drops an arm (mgr:731-738). | Wait out the gap before the first login. |
| The other baud | Noise or nothing (D1 5.2). | Probe both bauds without sending a code. |
| Armed, or in an exit or entry delay | Reply to a login is not known. The notes list "armed" as a cause of access denied (D1 5.2). | No login. S3. |
| In alarm | As armed. Alarm frames sent during a download are acknowledged and not decoded (D1 5.1). | No login. Show the alarm. And because the state is not seen inside a download, every login is its own S3 decision (section 2a). |
| Sending a capture | F4 frames arrive unasked. | Do not disturb it with B0 requests: while F4 frames arrive, the probe and the state reads of steps B4 and B6 use the A2 status request only. Acknowledge once in a running mode. |
| Silent | Nothing. | Keep probing. Tell Home Assistant the link is down. |
| It believes a master is enrolled | It sends its keep-alive (AB 03) about every 30 s. | Harmless. Enrol again after the download. |

## 2. The boot sequence

Every step says what is written to the UART. Nothing with a code in it is written before step B8.

| Step | What happens | Written to the panel | Ends when | Source |
|---|---|---|---|---|
| B1 | Read the store: baud, login budget, zone table, message id mark. Read nothing else. Flags and both codes, the download code and the user code, are compiled in. | nothing | at once | `options-and-state.md` section 6 |
| B2 | Open the UART at the stored baud. A blank or corrupt record means 9600 (G-N17). Master mode `starting`. Panel type from the build, so that the PowerMaster paths work before any 3C (D1 section 2d, the trap). | nothing | at once | D1 6.6 |
| B3 | Baud probe. Send one status request. Wait up to 5 s for a valid A5 or B0 frame. On failure change to the other baud and repeat. Order: stored, other, stored, other. The reply is acknowledged like any other frame: upstream never acknowledges it (`parity.md` F1, ruling R-35). After four failures the panel counts as silent (section 5, row R9). | STATUS (class A2), up to four times, and the acknowledgement of the reply | a valid frame, or four failures | cct:111-193, D1-3.6.5, D1-3.6.6 |
| B4 | State read, with no login. The decode gates are those of Standard mode, so A5 and B0 status frames are decoded (as upstream's probe protocol does, cct:42-58). Ask for the panel state: a B0 panel-state request and, if that is not answered, the status request again. While F4 frames are arriving, the status request only. Up to `kBootStatePolls` tries. The first decoded state is published, so Home Assistant sees the real state inside `boot.hold`. **From this moment the line is up and a command from Home Assistant is accepted** (section 2b). | B0 request for tag 0x24. STATUS. | a decoded state, or the tries run out (state unknown) | D1 5.2 last paragraph, D1 section 11 point 3 |
| B5 | Clear any session. Send EXIT, then STOP, each followed by its 1.5 s of silence. Both are sent whatever step B4 found: neither is a login, neither carries a code, and upstream sends both at every start. | EXIT (0F), STOP (0B) | 3 s | seq:323-325, D1-3.1.11 |
| B6 | Gap and settle. The "last session end" is set to the time of the EXIT of B5, because a session may have been open. No login for `kSessionGapMs` (10 s), on every boot. The gap delays the login only: commands are accepted all through it. Meanwhile the settle poll asks for the state at `kSettlePollFirstMs` and every `kSettlePollMs`. Upstream logs in 3 s after its EXIT on every start (MO-02: EXIT at 2.034 s, STOP at 3.534 s, login at 5.034 s), and 5 s after it has ended somebody else's session (`parity.md` F3, MO-14). The firmware does not copy that: ruling R-29, settled. So on every trace the firmware's first login comes 10 s after the EXIT where the oracle's comes 3 s after it. `parity.md` window T6 must carry that as a deliberate difference, with the shift to apply to the trace: a change asked of the harness package. | B0 request for tag 0x24, about four times | 10 s after the EXIT, and the state is not installer or downloading. At most `kInstallerSettleMaxMs`. | eng:484-493, T-N05 |
| B7 | The S3 decision (section 3). | nothing | at once | G-N04 |
| B8 | Start-up download, in master download mode. One login per stay in the mode: login, 3C, 29 block reads, EXIT. A login that fails ends the stay, and the next try is a new S3 decision (section 2a). One login token per login. When the image is decoded, the code check runs: is the build's user code one of the panel's user codes. Its result, with the result of the login itself, goes to `Code mismatch` (section 3). | PANEL_DETAILS and DOWNLOAD_DL (class 0x24, with the download code), DL (3E) times 29, EXIT | download complete and decoded, or the failure ladder | D1 1.2 to 1.5 |
| B9 | Leave download. EXIT and a state request every 3 ticks until the state is not "downloading". At most `kExitDownloadMaxRepeats`, then Reset. The mode is released. Gap, hold and settle start for everyone else. | EXIT, B0 request for tag 0x24 | state decoded as not downloading | seq:764-792, T-N13 |
| B10 | Enrol. ENROL, the panel's `02 43`, RESTORE, then the panel's own keep-alive makes the mode Powerlink. At most `kEnrolMaxAttempts` cycles, then Standard Plus. | ENROL (AB 0A, with the download code), RESTORE, ALIVE | mode Powerlink, or the limit | D1 1.6, D1 4.6, T-N12 |
| B11 | Running. STARTUP_SUCCESS once. If the link is at 9600 and the mode is Powerlink, the baud change (section 5, row R12). | the baud command (with a user code) | | D1 1.7, D1 section 6 |
| B12 | The cloud link may dial: `kCloudResumeDelayMs` (2 s) after the master is in a running mode. Cloud requests still wait for the hold that follows B9. | nothing new | | T-S13, `line-scheduler.md` section 7.4 |
| B13 | Config traffic may begin: mode Powerlink or Standard Plus, state disarmed and idle, gap and settle over. A person's request passes at once. The automatic refresh waits `kConfigFirstRefreshMs` (90 s). | | | G-K01, T-M08 |

A clean boot at the stored baud, on the figures of spike C section 6: state known at about 1 s,
login at about 13 s, download done at about 23 s, Powerlink at about 28 s. That is about 10 s
slower than upstream (19.6 s). The 10 s are the gap of B6. `boot.hold` (20 s) is met by B4.
`boot.hold_zone_list` (90 s) is met by B8.

**One login or two.** Upstream logs in twice per start: once to learn the panel type and once to
download (D1 5.3). With the type from the build the first login can be left out (G0 section 2).
The second login is still answered with a 3C, and the EPROM type byte is still checked against
the type (D2 section 4.3, step 3), so a wrong panel is still caught. Default: one login. It
halves the installer-programming events a start leaves in the panel log. The oracle run uses two,
so this is on the expected-difference list. `open-rulings.md` R-26.

### 2a. The logins of one start

A start is one run of steps B7 to B10. Upstream repeats its login inside download mode when
something goes wrong, with its decoder off. The firmware never does. Added after the Phase 1
review (design review, blocker 1 and finding 4).

| Point | Rule |
|---|---|
| One login per stay | Step B8 asks the scheduler for master download mode, logs in once, and reads. When anything fails it leaves the mode. It never logs in a second time inside the mode. |
| Before every login | The S3 decision of step B7 is made again: a state read without a login, positively disarmed and idle, not older than `kStateFreshMs`. The session gap since the last session end. A token. A panel that was armed since the last try sends the start to limited mode with the reason `not_disarmed`, and no further login is written. |
| Leaving the mode after a failure | EXIT, then the state request of step B9 until the state is not downloading, at most `kExitDownloadMaxRepeats`. From the EXIT on, status frames are decoded again. |
| Between two tries | At least `kSessionGapMs` (10 s) from that EXIT. Longer when the panel's "retry" frame (0x25) carries a longer delay, and for as long as the state reads installer or downloading, up to `kInstallerSettleMaxMs`. |
| What is kept | The blocks already read, for the next try of the same start. A start that ends in limited mode or in a fault throws them away. |
| Limits | `kStartLoginMax` (4) failed logins with no completed download between them, whatever went wrong and whether or not a wait for tokens came in between. Within that, `kStartLoginFailLimit` (3) denied logins (row R13). One stay in the mode lasts at most `kMasterDownloadMaxHoldMs` (90 s). |
| Tokens | A start begins only when 2 tokens are in the bucket (`kLoginReserveUser`, the figure no other spender can take: `line-scheduler.md` section 8). Each login takes one at its own grant, and the count is written to the store before the login, on a quiet line (ruling R-44, now settled). A start that runs out of tokens stops with the reason `no_token` and goes on when 2 are back. Its count of failed logins stands |
| At the limit | Standard mode with the fault `download_failed`, or `denied` after three denials. Section 6 says how each is left. |
| Against upstream | Upstream logs in again inside the mode 4 s after a stall, up to ten times (MO-24, MO-40, MO-41, MO-44, MO-45), 9 s after a denial (MO-17), and 11 to 15 s after a "retry" or an unanswered login (MO-31, MO-32). The firmware is slower between tries and stops sooner. Every trace with a repeat login therefore differs on purpose, and so does every trace that logs in to an armed panel. `parity.md` must list them: MO-12 and MO-13 (a restart while armed: the firmware makes no login at all), MO-14, MO-17, MO-24, MO-27, MO-31, MO-32, MO-40, MO-41, MO-44, MO-45 and MO-49 (a third login 4 s after the second, in a start that follows a reset inside a download). MO-28 and MO-29 log in again too, and are oracle only already. A restart is a new start, so the second pair of logins of MO-19, MO-20, MO-25 and MO-30 is not a repeat. A change asked of the harness package. |

### 2b. When a command from Home Assistant is first accepted

Two things must both be true. The line must be up (`line-scheduler.md` section 7.4): that is
the end of step B4, the first decoded state. And the API must be open: ESPHome keeps it closed
until the boot hold ends (`ha-surface.md` sections 4.3 and 6). All times are from the moment
the UART opens.

| Case | Line up | API open | From then on |
|---|---|---|---|
| Stored zone table valid, stored baud right | about 1 s | the same moment: the hold ends at the first decoded state | commands are accepted |
| Stored zone table valid, stored baud wrong | about 6 s: one failed probe of 5 s | the same moment | commands are accepted |
| Zone table blank or corrupt, panel not safe (armed, in a delay, in alarm), or no token | about 1 s | at the S3 decision of step B7, about 14 s: 3 s for step B5 and the 10 s gap. The boot then knows that the zone list cannot be read now, and the hold ends at once with every slot shown | commands are accepted |
| Zone table blank or corrupt, panel disarmed | about 1 s | when the zone list has been read, about 23 s. At most `boot.hold_zone_list` (90 s) | commands are accepted. The download is already over |
| The panel answers late | at most 35 s: the fourth probe (15 s of failed probes) and the third state poll (15 s more) | at `boot.hold` (20 s), with the alarm entity `unknown` | `not_ready` until the state is decoded |
| The panel is silent | never | at the end of the hold, with the alarm entity `unknown` | `not_ready` |

After that first moment a command is interrupted in three places, each bounded:

- Step B5 writes EXIT and STOP with 1.5 s of silence after each. A command that arrives then
  is deferred, at most 3 s, and written. With a valid zone table B5 comes after the API is
  open, so this can be met.
- Step B8, only when the panel is disarmed and idle: a command is refused with `busy` for one
  stay in the download mode, about 8 to 10 s and at most 90 s (ruling R-22). The panel is
  disarmed when the stay begins, so the command that is refused is nearly always an arm. If
  somebody arms at the keypad or with a keyfob during the stay, a disarm is refused too until
  the stay ends (`line-scheduler.md` section 6.3).
- After the EXIT of step B9: the hold. A command is deferred until the panel reads normal, at
  most 10 s, and written (S5).

So after a reset while the panel is armed or in an entry delay, with a valid store, a disarm is
accepted about 1 s after the UART opens, and at most 3 s later if it lands in step B5. Until
17 Dec 2026 no document gave this moment, and the scheduler's matrix refused every command
until the master was in a running mode: at least 14 s.

Two times are not in these figures, because they are not the firmware's to design: how long
the ESP32 takes to boot as far as the hub's setup, and how long Home Assistant takes to
reconnect once the API is open. Both are measured on hardware and in the 6b contract test.

**After a loss of the panel link, with no reset.** The line stays up and commands go on
working. In the restart wait a command is written at once (ruling R-47, provisional). The reset
sequence that follows (EXIT, STOP, INIT, 6 s of delays in all) defers a command by at most
3 s: the command goes ahead of the next frame of the sequence and waits only for the delay
that is running (`line-scheduler.md` section 7.4). If the panel is
disarmed and idle the restart includes a download, and a command is refused with `busy` for
that stay, about 10 s. A new probe at the baud the line is already at does not take
the line down. Only when that probe fails, after 5 s with no valid frame, or when the baud is
changed for the next probe, is the line down, and a command is then refused with `not_ready`
until a probe succeeds.

## 3. Boot when the panel is not safe: limited mode

Rule S3 applies to the master's own download (G0 section 2). At step B7:

| Decoded state at B7 | Decision |
|---|---|
| Disarmed and idle, decoded less than `kStateFreshMs` ago, and a login token is left | Go to B8. |
| Armed, arming (exit delay), entry delay, alarm, user test | No login. Limited mode. |
| Installer or downloading, still, after the settle time | No login. Limited mode. Somebody may be at the keypad in the installer menu, and a login would open a second session on top of theirs. The kick of row R21 still runs, as it does today: the two rules do not conflict, and the kick wins over the person at the keypad. |
| Unknown (the panel answers but no state could be decoded) | No login. Limited mode. This reason has no way out by itself: if a real panel gives a master that is not enrolled no status it can decode, the firmware never logs in. Nothing recorded shows such a panel, and nothing rules it out (section 9). |
| Fewer than 2 login tokens (`kLoginReserveUser`) | No login. Limited mode, reason `no_token`. The start begins when 2 tokens are back, at most 4 minutes later. |
| No download code in the build | No login, ever. Standard mode by configuration. |

**What limited mode is.** The master runs upstream's Standard mode (D1 section 2d) without ever
having sent a login: a status request after 15 idle ticks, one poll set every 22 ticks, plain
ACKs. It holds both codes, because both are in the build (the design answer to R-03, 17 Dec
2026). So limited mode is no longer "no code". It is "no start-up download yet": the firmware
lacks what only the panel's memory image gives it.

| Missing until a download is allowed (D2 section 4.1) | What happens meanwhile |
|---|---|
| The panel's user table | The code check cannot run. `Code mismatch` keeps the value it had, off after a boot. A wrong user code shows only when the panel refuses a command. |
| The panel's bypass setting | Bypass from Home Assistant is refused with `not_ready`. It needs a disarmed panel in any case (G-H03), and a disarmed panel is what lets the download run. |
| The bell time | Upstream's default of 20 minutes is used for the siren and alarm timers. |
| The panel type byte of the image | The check of the panel against the build waits. |
| Partition settings, the panel's own zone name texts, siren and keypad records, serial and ident | Not available. `zone_info` and `status` leave them out. |
| Zone types, zone names, enrolment and device models as the image gives them | They come from the B0 polls of Standard mode instead (sub types 1D, 1F, 21, 2D), if the panel answers those to a master that is not enrolled. That is not verified. Until they arrive, the stored zone table decides which slots are shown and in which shape. |
| PowerLink enrolment | `Panel mode` is `standard`. The panel's own keep-alives are not processed, acknowledgements are the plain kind, and the baud stays where the probe found it. |

| Who | What they get in limited mode |
|---|---|
| Home Assistant, state | The real state. The alarm entity shows armed, pending, triggered. `Panel link` is on. `Panel mode` is `standard`. Zones report through the status polls. Zone slots come from the stored table. With a blank table every slot is shown (`ha-surface.md` section 6). |
| Home Assistant, commands | **Arm, disarm, mute, panic and siren work**, each behind its own flag. The frame carries the build's user code and needs no session (G-H04, D1 section 7.2). A code that comes with the call is ignored. Bypass waits for the download, as the table above says. A command is still refused for its other reasons: a flag that is off, the link down, the line in a silence state. |
| Captures | Acknowledged and offered to Home Assistant, as always. |
| The cloud | The link runs. Status reads pass. A cloud arm or disarm passes if `cloud.allow_arm` is on, because the frame carries the cloud's own code. A cloud download login is dropped (matrix C, "not safe" and STD). |
| Config | Refused (G-K01e). |
| The reason | A diagnostic says why the start-up download has not run: `not_disarmed`, `installer`, `state_unknown`, `no_token`, `denied`, `download_failed`, and `none` when it has run. It is the entity `Limited mode reason` (`ha-surface.md` section 2) and a field of the `status` action. |

**When it retries.** This paragraph is for the reasons that wait for the panel or for the
budget: `not_disarmed`, `installer`, `state_unknown` and `no_token`. The firmware watches the
decoded state. As soon as it reads disarmed and idle, is fresh, and 2 tokens are in the
bucket, it runs B5 to B10: EXIT, STOP, gap, download, enrol. While the state is not
safe it re-checks every `kStartupRetryMs` (60 s), which costs no frame beyond the normal
polls. The two faults, `denied` and `download_failed`, do not retry on this rule: section 6. So after a reboot while armed, the first disarm, from Home Assistant, at the
keypad, with a keyfob or from the cloud, is followed about 25 s later by full Powerlink mode.

**What the user notices.** After a restart of the firmware while the panel is armed, Home
Assistant can still arm and disarm, and an automation that disarms on arrival works. Until the
panel is next disarmed there is no config action, no bypass and no code check, and zone detail
may be thin. A power dip, a watchdog reset or an OTA while armed costs that and no more. Until
17 Dec 2026 this section said the opposite: it was the fail-closed default of
`open-rulings.md` R-03, and the design answer replaced it.

**The code check and `Code mismatch`.** When a start-up download has run, the firmware knows two
things. The login was accepted, so the download code of the build works. And it has the panel's
user table, so it can see whether the user code of the build is one of the panel's user codes.
`Code mismatch` (`ha-surface.md` section 2) is on when either check fails: the login was denied
three times (section 6), or the user code is not in the table. It is also turned on when the
panel answers a command from Home Assistant with access denied, and off again when the panel
accepts one. The `status` action says which code is in doubt, `user_code` or `download_code`.
Nothing ever shows a code, a digit of one or the slot it was found in.

Commands are still sent while `Code mismatch` is on. The panel is the judge. The check is only as
fresh as the last download, and a code that was changed at the keypad since then would make a
refusal by the firmware wrong in either direction. This is the project's choice: the user's
answer did not cover it.

## 4. A restart of the master without a restart of the firmware

Upstream answers every serious fault with a full restart: a new protocol object, the reset
sequence, two logins, 29 blocks, enrol (D1 4.1). G0's default for "PowerLink lost" is to copy
that, after 90 s, inside the login budget.

S3 changes what "copy that" can mean. If the panel is armed when the link is lost, the download
part of the restart is forbidden. If the firmware then threw away what it had decoded, as
upstream does, a fault while armed would end in limited mode: Home Assistant could still arm
and disarm, because the user code is in the build, but the decoded data of section 3 would be
gone until the panel is next disarmed, and a login would be spent to fetch again what has not
changed.

So a master restart inside one firmware run is a **warm restart**:

| Point | Rule |
|---|---|
| What is kept | The decoded EPROM data and the zone model stay in RAM. They were read from this panel in this run. The two codes are in the build and are not at stake. |
| When the download runs again | When S3 allows it and 2 tokens are in the bucket: the restart is then upstream's, download included, and the oracle applies, with the differences of section 2a. |
| When it does not | The restart is EXIT, STOP, INIT, gap, then ENROL with the data that was kept. Mode Standard Plus while it waits for the panel's keep-alive. Commands work throughout, in the sense of section 2b: the line stays up, a command in the restart wait is written at once, and the reset sequence defers one by at most 3 s. |
| A later download | When the state next reads disarmed and idle, and only if a "panel changed" event has happened since the last download, or the last download is older than 24 h. Otherwise the data is still good and no login is spent. |
| First start after a firmware boot | Never warm. There is nothing to keep. Section 3 applies. |

The second and fourth rows are new design with no oracle. They are forced by S3 and they save
logins. `open-rulings.md` R-28 made it a question, because it changes a G0 default
("PowerLink lost: copy upstream's restart"). The user gave no answer, so the recommendation
stands: the warm restart was settled by default on 17 Dec 2026. When the panel is disarmed and
idle the restart is upstream's, so the oracle trace MO-19 still applies there (`parity.md` D9).

## 5. Recovery table

"Logins" is the cost in login tokens on the success path. "Test" is the host scenario of section
7 that proves the row.

| # | Event | How it is detected | What is sent | Logins | What the user sees | Test |
|---|---|---|---|---|---|---|
| R1 | Reset or power cut during a config session | Not detected. Every boot assumes it. | The boot sequence: status, EXIT, STOP. The EXIT ends the session. No login for 10 s. | 1 for the start-up download, when S3 allows | The action that was running gets no answer. `Panel link` off for a few seconds. Then the real state. What a write, an enrol or a remove leaves behind is rows R24 and R25. | BR-11 |
| R2 | Reset during a cloud download cycle | As R1. | As R1. The cache is empty after the restart, so the cloud's next cycle is a real one. | 1, plus 1 for the cloud's cycle | The cloud link drops and returns. | BR-11 |
| R3 | Reset during the master's own download | As R1. | As R1, then the download from the start. | 1 more | Start-up takes one more round. | BR-14, BR-15 |
| R4 | Reset during an image | As R1. The capture table and the origin tag are lost. | Nothing special. The panel resends an unacknowledged file after about 37 s, up to three times. Once the master is in a running mode the firmware acknowledges what arrives. | 0 | The files before the reset were posted. The rest of the capture is offered to Home Assistant under a new capture id and is not posted to the cloud, so the cloud's film is left short. | BR-12 |
| R5 | Reset between ENROL and the panel's keep-alive | As R1. | The boot sequence. The panel may already send its keep-alive: harmless. ENROL again after the download. | 1 | Nothing beyond a normal boot. | BR-13 |
| R6 | Reset after a command was written and before its result | As R1. | No command is ever replayed. The state read of B4 shows what the panel did. | 0 | The alarm entity shows the truth. The caller got no result. | BR-16 |
| R7 | Reset in a boot loop | The login budget is in the store. | Each boot runs B1 to B7. A boot that reaches B8 spends a token. With fewer than 2 tokens: limited mode. | at most 29, then 0 | After that: limited mode on every boot, `no_token`, until tokens are earned back. | BR-18 |
| R8 | PowerLink lost: more than 100 ticks with no keep-alive from the panel and no B0 frame | seq:1206-1213 | Upstream's outcome: stop, wait `kMasterRestartDelayMs` (90 s), restart. The restart is warm (section 4). It begins with the baud probe, so a panel that fell back to 9600 is found. The panel hears nothing for 97 s in all, 3 s under the alive rule the mock models (`parity.md` F6). Copy the 90 s or shorten it: ruling R-37, provisional: copy. | 1 if safe, else 0 | `Panel mode` goes to `problem`, then `starting`, then back. The alarm state stays available throughout. The UART is kept open, and in the restart wait the A5 and B0 frames are still decoded, as in the running mode the wait began from (so PowerLink's reading of the alarm bit holds), together with the boot's own read for S3. Nothing is written for them: no acknowledgement, no request, no keep-alive answer, as upstream's closed port hears nothing. A status change at the keypad therefore reaches Home Assistant inside the wait. `Panel link` keeps its value through the wait (the detector is frozen, `line-scheduler.md` section 7.4), and because the time of the last frame keeps moving, it is still on when the wait ends. The restart then forgets the state until its probe is answered, a round trip of about 0.2 s on the host rig, and the link and the alarm read off and unknown for that time. Until 21 Dec 2026 the master dropped every frame for the 90 s. The wait is still not safe for config: the view's `line_up` stays false and the command freshness window (`disarmed_idle_fresh`) stays closed, so bypass is refused as before; the config engine refuses with `not_ready` (G-K01c, the master is not up); the scheduler refuses session-less config frames twice over (G-K01e, the master is not in a running mode, and matrix B's WAIT column); and no session, enrol or download is granted in the wait. A wait that began outside a running mode (row R9, or a problem during the start) reads only the time of each frame. Commands stay available as section 2b says: written at once in the restart wait (R-47), deferred at most 3 s by the reset sequence, and refused with `busy` only for a download, which runs only when the panel is disarmed. Until 17 Dec 2026 the scheduler's matrix refused every command here for about 110 s. | BR-17, LS-42 |
| R9 | Panel silent | At boot: the probe of step B3 gets no valid frame in four tries. The sequencer is not running then, so upstream's rule "no valid frame for 30 passes" (D1-3.6.1) is not what finds a silent panel or a wrong baud on a serial link (erratum E-03 in `reachability-crosscheck.md`). That rule only covers a panel that answers the probe and then sends nothing valid. In steady state the detector depends on the mode (erratum E-14). In PowerLink a silent panel sends no keep-alive, so R8 finds it 101 ticks after the last keep-alive or B0 frame, and the probe of R8's restart then fails four times: about 211 s in all (101 s, the 90 s of R-37, four tries of 5 s). In Standard mode, limited mode and Standard Plus no PowerLink count runs, and the rule is upstream's: no byte for 240 s (D1-3.6.3, MO-41). That rule is still tested in PowerLink and can never fire there. | Wait 90 s, then the baud probe again: a status request at each baud. For ever. | 0 | `Panel link` goes off sooner than the master's own verdict: 60 s after the last valid frame (`kPanelQuietMs`, the quiet-panel detector of `line-scheduler.md` section 7.4, ruling R-48, provisional). The alarm entity and the zones then read unknown. The master's verdict comes at about 211 s in PowerLink and 240 s elsewhere, and only then is the cloud link paused and the keep-alive to the cloud stopped (R-15). Without the detector `Panel link` would stay on, with the last alarm state showing, for those 211 or 240 s. | BR-08, BR-33 |
| R10 | Wrong baud at boot | B3 fails at the stored baud. | The probe at the other baud. | 0 | A boot up to 5 s longer. The store is corrected. | BR-03 |
| R11 | Wrong baud in steady state: the panel lost power and came back at 9600 | Bytes arrive but no valid frame. The silence rule does not fire, because bytes do arrive. R8 does, after 100 ticks. R8 runs in PowerLink only. What finds a wrong baud in Standard and limited mode is not established: the watchdog (R18) asks for the status and restarts nothing, and the checksum-fault rule (R20) would restart the master only if the noise forms frames. Open, section 9. | R8. Its probe finds 9600. | 1 if safe | As R8. About 3 min without state. A faster detector is in R-25. | BR-19 |
| R12 | Baud change refused, or the link is dead after it | The panel answers "invalid command 4" within 0.6 s (vis:358-366). Or R8 fires at the new baud. | Refused: stay at 9600. Dead: R8, and the probe finds the working baud. In both cases the change is not tried again in this firmware run. Upstream's 6 minute guard lives in RAM and can loop (D1 6.5). | 0, or 1 through R8 | The panel stays at 9600. A diagnostic says so. | BR-19 |
| R13 | Access denied to the start-up login | 08 after the 0x24 (seq:414-416) | Nothing more with that code, and never another code (G-N07). The master leaves the mode. After the gap and a new S3 decision, one more try, up to `kStartLoginFailLimit` (3) in all (section 2a). Then Standard mode with the fault `denied`. | 3 | Section 6. | BR-09 |
| R14 | Login answered "retry" (0x25) or "not ready" (3C status 07), or not answered | seq:1004-1014, eng:460-462 | Leave the mode. Wait the delay the 0x25 carries, or the gap, whichever is longer. Decide S3 again and try again. Each try is a login. At most `kStartLoginMax` (4) per start: upstream's 10 (D1-3.4.6) is not kept. Then Standard mode with the fault `download_failed`. | up to 4 | A slow start, or section 6. | BR-14, BR-28, BR-29 |
| R15 | Download stalls or a block is bad | 3 s with no byte (seq:715-723), bad block length (mh:339-347) | Drop the last pages, as upstream. Then, unlike upstream, leave the mode: EXIT, gap, a new S3 decision, a new login that goes on from the blocks that were kept (section 2a). At `kStartLoginMax` (4) logins, or when one stay reaches 90 s: Standard mode with the fault `download_failed`. | up to 4 | A slow start, or section 6. | BR-14, BR-28, BR-29 |
| R16 | Enrol never answered | The attempt count, which upstream never reaches (D1 4.6) | ENROL every `kEnrolRetryTicks` (60 ticks, T-N20). Upstream waits 3 ticks until a flag is set and 60 after. An unrelated acknowledgement sets that flag, so every oracle trace shows 60 from the first enrol (erratum E-02). The firmware uses the one number, provisional under R-40. After `kEnrolMaxAttempts`: Standard Plus, STARTUP_SUCCESS, and ENROL goes on at the same rate. The first keep-alive from the panel promotes the mode. | 0 | `Panel mode` `standard_plus`. Commands work. Config works. No baud change. | BR-10 |
| R17 | Exit from download never confirmed | The state still reads downloading after `kExitDownloadMaxRepeats` | Reset: the sequence from B5. | 1 | A slow start. | BR-24 |
| R18 | Watchdog: 120 ticks with no ACK, keep-alive or B0 from the panel. Only outside PowerLink: in Standard mode, limited mode and Standard Plus. In PowerLink it cannot expire, because everything that resets the PowerLink count resets the watchdog too and R8 comes 20 ticks sooner (erratum E-13, MO-19) | seq:1431-1486 | The queue is dropped and the state is asked for again: a status request, or RESTORE in Standard Plus (MO-40). Nothing is restarted. Upstream's count of ten expiries in 24 h is dropped: the eleventh restarts the master only in PowerLink, where no expiry can happen. In Standard Plus it does what the first does, and in Standard it is switched off (seq:1453-1474). | 0 | Nothing. | BR-27 |
| R19 | Status flood | rec:52-66 | Nothing at all for 120 to 180 s. It starts in PowerLink only. Then a master restart (warm): at once when the line settled inside 120 s, after the restart wait of `kMasterRestartDelayMs` when it ran to 180 s (`line-scheduler.md` section 7.2). The silence is longer than the alive rule the mock models: ruling R-36, provisional: copy. | 1 if safe | Commands are refused with `busy` for the silence, 120 to 180 s, and work again from its end. Config is refused until the master is back in a running mode. Captures are not acknowledged meanwhile. The cloud link is paused. The alarm state stays true: frames are still decoded. This is user-visible, and R-36 says so now. | BR-22 |
| R20 | Checksum faults (5 inside 600 s), or 10,000 identical status frames | proto:548-557, proto:619-633 | A master restart after `kMasterRestartDelayMs`. A UART receive overflow is seen only as checksum faults (`core-contracts.md` Deviations item 15), and a store sync holds the loop for tens of milliseconds, so a burst of syncs while the panel talks could add faults here. That is one more reason every store write waits for a quiet line. | 1 if safe | As R8: the wait's A5 and B0 frames are decoded and published, nothing is written for them, and config stays refused until the master is running again. | BR-17 |
| R21 | The panel reads downloading or installer and no mode is held | seq:1293-1313, after 5 ticks, and only after the settle time (`line-scheduler.md` matrix B, row M-RST) | EXIT, STOP, INIT, RESTORE. In limited mode, where no 3C has been decoded, EXIT and STOP only: upstream sends INIT only after a 3C (erratum E-07). A session nobody owns is ended. If it happens again, 10 more ticks. The EXIT stamps the session end, so no login follows for 10 s (`line-scheduler.md` section 7.1). | 0 | The state returns to normal. If somebody is in the installer menu at the keypad, the firmware keeps knocking them out of it, as upstream does. | LS-26, LS-41 |
| R22 | Store record blank or corrupt | The record's own checksum, where the store lets a damaged record be seen. The ESP32 store reports a damaged entry as never written, so for the login budget nothing stored is never taken as new: only the first-flash marker `first_boot` makes a device new | Baud: probe 9600 first. Budget: an empty bucket when it is damaged, lost or the store holds nothing, a full one only on a device marked at its first flash that never wrote one (`line-scheduler.md` section 8). Zone table: every slot shown. | 0 | `Store reset` is on. After a lost budget record the start-up download comes 4 minutes after boot. | BR-21 |
| R23 | Home Assistant away, network down, cloud down | n/a | Nothing changes on the UART. Panel duties need neither (plan, target architecture). `api: reboot_timeout: 0s` is a build check. | 0 | Nothing on the panel side. | BR-25 |
| R24 | Reset or power cut during a config write (`set_setting`) | The store record `job_marker` (`options-and-state.md` section 6). A job that writes to the panel stores it before its first login, at the grant, and clears it when the job ends. Step B1 finds it | The boot sequence, as R1. Nothing is repeated: the write may or may not have reached the panel, and it was not read back (G-K06) | as R1 | `Last command` reads `ha_action:set_setting:interrupted` from boot, and `status` names the job. The package's alert fires on it (`ha-migration-map.md` piece P9). Read the setting again to see what the panel holds. The marker is cleared when a later job on the same target ends | BR-31 |
| R25 | Reset or power cut during an enrol or a remove | As R24 | As R24. An enrol or a delete whose outcome is unknown is never sent again blind (G-K07) | as R1 | As R24, with `enrol_start` or `remove_start`. This one matters: seen live, a device that has just been enrolled sits in its zone with the panel's defaults, a perimeter zone type and a default location, until the later steps set what was asked for (note: LIVE-TEST-2026-12-17.md item 7). A reset between the two leaves a zone that raises an alarm when the panel is next armed, where a non-alarm zone was meant. The alert says so. Look at the zone with `zone_info`, then finish with `set_setting` or remove the device | BR-32 |

## 6. Access denied, and what Standard mode means

The firmware never guesses a code (plan, decisions). Upstream walks through built-in codes and
then random ones, without limit (D1 4.2). None of that is ported (G-N07).

A start-up login can be denied only when S3 has already passed, so "armed" is not the reason.
What is left: the download code in the build is wrong, or somebody has the installer menu open.

After the third denial the master is in **Standard mode** with the fault `denied`. Standard is the
same running mode as limited mode in section 3. The difference is why it was entered and when it
is left:

| | Limited mode (section 3) | Standard after a denial |
|---|---|---|
| Entered because | The panel was not safe, or no token | The panel refused the code three times |
| Left | By itself, as soon as the state is safe | By a person: a restart of the node (the stock `Restart` button of the example YAML), or a new build with the right code. The surface has no `reconnect` action (`ha-surface.md` section 7.1). A restart tries again inside the login budget. Or by itself: one automatic start every `kStartFaultRetryMs` (24 h), so a closed installer menu heals without anybody. |
| Home Assistant | State and zones yes. Arm and disarm yes. Bypass and config no. | The same, and `Code mismatch` is on: the download code of the build is in doubt. |
| Cloud | Runs. Download logins are dropped. | The same. With a cold cache the cloud resends its login every 10 s and hangs up after about 60 s (seen live), so the cloud link comes and goes. R-14. |
| Config | Refused. | Refused. |

Standard for a PowerMaster needs the panel type, which upstream learns only from the 3C. The
firmware takes it from the build (D1 section 2d).

**Standard after a failed download.** A start that used all `kStartLoginMax` logins without a
complete download (rows R14 and R15) ends in the same Standard mode with the fault
`download_failed`. Upstream stays there for ever (MO-24, MO-44). Until 17 Dec 2026 this
document gave it no way out, and read with section 3 it retried at once and without end. Now:

| Point | Rule |
|---|---|
| What works meanwhile | As limited mode: state, zones, arm and disarm. No bypass, no config, no code check. `Code mismatch` is not touched: the code was accepted |
| First automatic start | `kStartFailedRetryMs` (1 h) after the failed one, if the state is then disarmed and idle and the tokens are there |
| Later automatic starts | one every `kStartFaultRetryMs` (24 h) |
| By a person | a restart of the node starts again at once, inside the login budget |
| Cost at the worst | 4 logins, then 4 an hour later, then 4 a day. The bucket refills 30 an hour, so a failing start can no longer empty it. The count of failed logins is kept across a wait for tokens, so a low bucket does not turn this into one login per refilled token |

**Three names, so that nobody mixes them up.** The entity `Limited mode reason` carries all of
them, and its name stays as it is.

| Name | Reasons | Mode | Left |
|---|---|---|---|
| Limited | `not_disarmed`, `installer`, `state_unknown`, `no_token` | Standard, no download yet | by itself, when the panel is safe and the tokens are there (section 3) |
| Faulted | `denied`, `download_failed` | Standard, the download was tried and failed | by the retry rules of this section, or by a person |
| Warm | `none` | Standard Plus, with the data of an earlier download kept (section 4) | by the panel's first keep-alive |

## 7. Shutdown and OTA: park

The adapter calls `park()` from the ESPHome shutdown hook and when an OTA begins. A reset, a power
cut or a crash does not run it, which is why every boot assumes it did not run.

| Step | What park does | Source |
|---|---|---|
| P1 | Start nothing new. Every new request from Home Assistant, the cloud or the config engine is refused (G-K01a, G-H06). Timers that would start polls, sessions or downloads are stopped. | mgr:235-236 |
| P2 | Release the mode that is held, if any. A session or a master download gets its EXIT through the reserved entry. The config engine's operation is cancelled: its destructor is the same release. | `line-scheduler.md` section 6.1 |
| P3 | Cancel what is queued, for every owner. Pending image acknowledgements are dropped. | arb:812-819 |
| P4 | Wait until the EXIT has been written, at most `kParkWaitMs` (2 s). Acknowledgements of panel frames are still written during the wait. | T-N16 |
| P5 | Close the cloud link. No frame is sent to the panel for it. Stop the HTTPS worker after its current job, without waiting for it. | ses:248-262 |
| P6 | Clear the capture arena. | S10 |
| P7 | Sync the store: login budget and message id mark. | `core-contracts.md` section 9 |

Park does not log the master out of Powerlink: upstream has no such frame. What the panel does
when its master goes silent is on the unverified list (G0 section 4).

An OTA while the panel is armed ends in limited mode (section 3). The cutover plan already wants
"OTA only when disarmed and idle". Whether the firmware should refuse an OTA itself is R-27.

## 8. Host tests

All on the host build against the strict mock panel, on virtual time where the scenario runner
drives the core, and as real kills of the host binary where the row says "kill". After every kill
test the mock must report no open session, and the transcript must show no login inside 10 s of
the boot EXIT. Scenario files are `tests/scenarios/br_NN_<name>.jsonl`. None exists yet, and the
scenario runner does not exist yet: it is an entry condition of Phase 3
(`plan-amendments-phase1.md`).

| Id | Test | What it proves | Kind |
|---|---|---|---|
| BR-01 | Clean boot, disarmed, stored baud right | The order B1 to B13. Nothing with a code before B8. One login. | scenario |
| BR-02 | Stored baud 38400, panel at 38400 | The probe succeeds first time. No baud change is sent. | scenario |
| BR-03 | Stored baud wrong | The second probe finds the panel. The store is corrected. | scenario |
| BR-04 | The panel is in a download session at boot | The EXIT of B5 ends it. The login comes 10 s later and works. | scenario |
| BR-05 | The panel is in installer programming at boot (the mock's installer period) | No login inside the period. No "not ready" reply is provoked. | scenario |
| BR-06 | Armed at boot (home, away, exit delay) | Zero logins. Limited mode. State published. Bypass and config refused. A disarm from Home Assistant works while the panel is still armed, with the build's code and with no login. Download and Powerlink follow about 25 s later. | scenario, gates G-N04 and G-H04 |
| BR-07 | In alarm at boot | Zero logins. The alarm is shown. Captures are acknowledged. | scenario, gate G-N04 |
| BR-08 | Panel silent at boot, and silent after 10 minutes of running, in PowerLink and in Standard mode | In PowerLink the silence is found by R8 and its failed probe, in Standard by the 240 s rule (MO-41). Probing goes on at the restart delay. `Panel link` off 60 s after the last valid frame, the cloud paused at the master's own verdict. Zero logins. Recovery when the mock speaks again. | scenario |
| BR-09 | The mock denies every login | Exactly `kStartLoginFailLimit` logins, all with the same code bytes. Then Standard with the fault, and `Code mismatch` on. No further login for 24 h of virtual time. | scenario, gate G-N07 |
| BR-10 | The mock never sends its keep-alive after ENROL | `kEnrolMaxAttempts` cycles, then Standard Plus and STARTUP_SUCCESS. A late keep-alive promotes to Powerlink. | scenario |
| BR-11 | Kill during a session: after the 09, after the 3C, after the command, after the reply | After restart: EXIT first, no open session, gap respected. The same for a session held by the cloud. | kill |
| BR-12 | Kill during an image: after the header, in the data, between F4-07 and F4-10 | After restart the resent file is acknowledged. No picture byte survives the kill anywhere. | kill |
| BR-13 | Kill between ENROL and the panel's keep-alive | A normal boot follows. | kill |
| BR-14 | Kill during the start-up download: after the login, after block 10, at the EXIT. And, with no kill: the mock answers a login with "retry", leaves one unanswered, and stalls a block | The next boot downloads from the start. The budget shows both logins. Without a kill: after each failure the master leaves the mode, the next login comes no sooner than 10 s after the EXIT, and the download goes on from the blocks it kept. | kill, scenario |
| BR-15 | Kill at the login: the 0x24 is written, the 3C not yet read | As BR-14. | kill |
| BR-16 | Kill after an arm was written | No arm is sent after the restart. The state read shows the mock's real state. | kill |
| BR-17 | PowerLink lost while disarmed, and while armed | Disarmed: upstream's restart, one login. Armed: warm restart, zero logins, the decoded data is kept and a disarm still works. | scenario |
| BR-18 | Boot loop: the binary is killed 40 times just after its login | The logins stop when fewer than 2 tokens are left: 29 logins. Later boots go to limited mode with `no_token`. | kill |
| BR-19 | The mock refuses the baud change. The mock goes deaf after the change. The mock falls back to 9600 in steady state. | Each ends at a working baud, and the change is not retried in the same run. | scenario |
| BR-20 | Park at every step of a session, of a download, of a capture and of a cloud request | No open session afterwards. Nothing started after the call. The arena is zero. The store is synced. | scenario, gate G-N16 |
| BR-21 | Each store record blank, and each corrupt, on a store double that behaves as the ESP32 store does: a damaged entry reads as never written | The fail-closed value of each (G-N17). A budget that is missing while `store_mark` is there is empty, and the first login comes after 4 minutes of uptime. With both missing the bucket is empty too, unless the first-flash marker `first_boot` is there and fresh: a new device, full. | scenario |
| BR-22 | Status flood, on both branches: settled at 120 s, and not settled at 180 s | The silence, then a warm restart: at once when settled, after `kMasterRestartDelayMs` when not. A disarm from Home Assistant is refused with `busy` in the silence and written from its end, the restart wait included. Fails on the design before 18 Dec 2026, which refused it until the master was running again | scenario |
| BR-23 | RETIRED on 17 Dec 2026. It was "eleven watchdog expiries in 24 h". No mode reaches that escalation (erratum E-13). BR-27 takes its place. The id is not used again | retired | retired |
| BR-24 | The mock keeps reading "downloading" after the EXIT | The limit, then Reset, then a working start. | scenario |
| BR-25 | No network and no Home Assistant from boot | Boot, Powerlink, keep-alive to the panel, acknowledgements and an image acknowledgement all happen. | scenario |
| BR-26 | The code check. The build's user code is not one of the mock's user codes | After the download `Code mismatch` is on and `status` names `user_code`. An arm is still sent, the mock denies it and the action answers `denied`. No log line, state, event or result holds a digit of either code. With a build whose code the mock holds, the sensor is off and stays off. | scenario, gate G-N14 |
| BR-28 | The panel is armed between two login tries. The mock leaves the first login unanswered, and a scripted keyfob arms it 5 s later. The same with a stalled block, and with a "retry" answer | Exactly one login. The start ends in limited mode with `not_disarmed`. A second run with no arming makes its second login no sooner than 10 s after the EXIT. | scenario, gate G-N04 |
| BR-29 | The mock stalls every download. Then the same with the bucket at 2 when the start begins | Exactly `kStartLoginMax` logins, then Standard with `download_failed`. No login for the next hour of virtual time, then one start, then none for 24 h. The bucket never falls below 26. Arm and disarm work throughout. With the bucket at 2: two logins, a wait of 4 minutes with the reason `no_token`, two more, then `download_failed`. Never one login per refilled token. | scenario |
| BR-30 | The firmware is killed and restarted while the mock is in an entry delay, with a valid zone table. A disarm is made as soon as the API is open, and again so that it lands in step B5 | The first disarm is on the wire within one minimum gap of the first decoded state. The second is written within 3 s. No login. With a blank zone table the API opens at the S3 decision. | kill, gate G-H05 |
| BR-31 | Kill during a `set_setting` job: after its login, after the write, before the read-back | After restart the store holds the job marker, `Last command` reads `ha_action:set_setting:interrupted`, and nothing is written again. A later job on the same target clears the marker. | kill |
| BR-32 | Kill during an enrol, between the enrol step and the first settings write. Kill during a remove | As BR-31 with `enrol_start` and `remove_start`. `zone_info` shows the zone with the mock's default zone type. No enrol or delete frame is sent after the restart. | kill, gate G-K07 |
| BR-33 | The mock goes silent in PowerLink and in Standard mode, and stays silent. The mock goes silent only once the restart wait has begun. A mock that answers every 20 s | Silent from PowerLink: `Panel link` is off 60 s after the last valid frame, stays off through the restart wait and the failed probe, and an alert on 60 s of "not on" fires 120 s after the last frame and not later. Commands are still written until the master's own verdict. Silent only in the wait: the sensor keeps its value, on, until the wait ends. Every 20 s: never off. | scenario |
| BR-27 | One watchdog expiry outside PowerLink. In Standard mode the mock stops sending acknowledgements and B0 frames (`mock-panel.md` F08, as MO-40). The same mute in PowerLink | Standard: after 120 ticks the queue is dropped and a status request goes out. No restart, no login, and no second expiry while the status requests are answered. PowerLink: R8 at 100 ticks and no watchdog expiry at all. | scenario |

The four kill tests the plan names for Phase 3 are BR-15 (at login), BR-16 (mid command), BR-12
(mid image) and BR-13 (mid enrol).

## 9. Unverified until hardware

Additions to the register of G0 section 4:

- Whether the panel answers a status request and a B0 state request before any master is
  enrolled, and what it answers while a session is open.
- What the panel answers to a login while armed. S3 means the firmware never finds out by itself.
  The bench panel can be asked.
- Whether EXIT and STOP are harmless on an armed panel and on a panel in alarm. Upstream sends
  them at every start, so they are in daily use, but nobody has looked.
- Whether an ENROL with no download before it is accepted (the warm restart).
- Whether 10 s after EXIT is enough when the session was cut by a reset and not closed properly.
- What the panel does while its master is away for the length of a boot.
- Whether the panel has an alive rule at all, and at what figure. The mock's 100 s comes from
  the plan. It decides R-36 and R-37.
- Whether this panel accepts an arm or a disarm from a master that has not enrolled. Limited
  mode now relies on it. pyvisonic supports commands in Standard mode when its caller gives a
  code, and the frame needs no session. It was never run on this panel.
- Whether the panel answers the B0 polls of Standard mode to a master that has not enrolled.
- Whether the panel counts wrong user codes and locks anything after some.
- Whether a master that is not enrolled is given a status it can decode. If not, the reason
  `state_unknown` never clears and the firmware never logs in (section 3). The fallback would
  be a ruling of its own: nothing here guesses one.
- What the panel does with a command from a master that is silent in its restart wait (R-47).
- How long the ESP32 takes from reset to the hub's setup, and how long Home Assistant takes to
  reconnect: both sit in front of every figure of section 2b.
- What finds a wrong baud in Standard and limited mode. R8 runs in PowerLink only, the silence
  rule does not fire while bytes arrive, and the watchdog restarts nothing (row R11). Whether
  the checksum-fault rule (row R20) catches it is not established: no trace has the case. Not
  designed here: it belongs with ruling R-25.

## Changed in consolidation

End of Phase 1, 17 Dec 2026. No step, row id or test id was changed.

| Where | Before | Now | Why |
|---|---|---|---|
| Step B3 | nothing on the acknowledgement of the probe's reply | it is acknowledged (R-35) | `parity.md` F1: upstream breaks the mock's acknowledgement rule once per start |
| Step B6 | the gap, with no word on upstream | says upstream logs in inside the gap, and that this is R-29 | `parity.md` F3 |
| Section 3, "The reason" | "The surface has no place for it yet: a request to `ha-surface.md`" | the entity `Limited mode reason`, and `download_failed` and `none` added to the values | the request was met in this pass. Row R15 already used `download_failed` |
| Section 3, commands | arm, disarm and bypass refused | mute, panic and siren too | their frames carry the user code (D1 section 7.2) |
| Section 5, row R9 | "No valid frame since start for 30 passes (D1-3.6.1)" | the boot probe fails four times. The 30 pass rule covers a narrower case | erratum E-03 |
| Section 5, row R16 | "ENROL about every 3 s until the first `02 43`, then every 60 ticks ... goes on at the slow rate" | every `kEnrolRetryTicks` (60) | erratum E-02, ruling R-40 |
| Section 5, rows R8 and R19 | no note | each names the alive rule and its ruling | `parity.md` F6 and F4 |
| Section 6, "Left" | "the `reconnect` action" | a restart of the node | `ha-surface.md` does not carry a reconnect action, and a restart does the same thing |
| Sections 3 and 4 | R-03 and R-28 named | both marked provisional, with where they are open for a decision | consolidation rule |

### After the design answers, 17 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| Section 3, what limited mode is | "It holds no user code, because the code is only in the panel's memory and nothing has been read" | it holds both codes. It lacks what the download gives, and a table says exactly what | R-03 answered: the user code is a build secret in YAML |
| Section 3, commands | "Arm, disarm and bypass are refused with `no_code` (G-H04) ... Mute, panic and siren are refused the same way" | arm, disarm, mute, panic and siren work. Bypass waits for the download | R-03 |
| Section 3, "The consequence the user must know" | "Home Assistant cannot disarm until someone has disarmed another way ... provisional until R-03 is answered" | Home Assistant can arm and disarm. What is missing is listed | R-03 |
| Section 3, code check | not there | the check behind `Code mismatch`, and that commands are still sent while it is on | a deliberate decision. The last point is the project's choice |
| Steps B1 and B8 | the download code is compiled in | both codes are. B8 runs the code check | R-03 |
| Section 4 | the warm restart keeps "the decoded EPROM data, the zone model and the user code", provisional under R-28 | it keeps the decoded data. Settled by default | R-03 and R-28 |
| Section 5, row R16. Section 6, table | "Commands work with the held code". "Arm, disarm, bypass no" | commands work. Arm and disarm yes, bypass and config no, `Code mismatch` on | R-03 |
| BR-06, BR-09, BR-17 | "Arm and disarm refused", "the held code still disarms" | a disarm works while armed. `Code mismatch` after three denials | R-03 |
| BR-26 | not there | the code check | R-03 |
| Section 9 | eight items | three more: commands from a master that is not enrolled, the B0 polls of Standard mode, wrong-code counting | limited mode now relies on the first |

### After the closure packages, 17 Dec 2026

The mocks package recorded the watchdog and the silence rule and found that neither can fire
in PowerLink (errata E-13 and E-14 in `reachability-crosscheck.md`). Three rows and two tests
were built on them.

| Where | Before | Now | Why |
|---|---|---|---|
| Section 5, row R9 | "In steady state: no byte for 240 s (D1-3.6.3)" | by mode. PowerLink: R8 at 101 ticks, then its failed probe, about 211 s. The other modes: 240 s | erratum E-14. In PowerLink the PowerLink count always ends first |
| Section 5, row R11 | R8 finds a wrong baud | it does in PowerLink only. For the other modes the detector is not established: an open point in section 9 | R8 needs the PowerLink count. Nothing was designed for it |
| Section 5, row R18 | "RESTORE. The eleventh in 24 h restarts the master (warm, section 4)". Logins "0, or 1". Seen "Nothing, or as R8". Test BR-23 | the watchdog lives outside PowerLink only. One expiry drops the queue and asks for the state. The count of ten in 24 h is dropped. Logins 0. Test BR-27 | erratum E-13. Checked in the pinned source, `py_visonic_sequencer.py:1453-1474`: the escalation restarts only in PowerLink, repeats the normal expiry in Standard Plus and is off in Standard |
| BR-08 | "Panel silent at boot, and silent after 10 minutes of running" | the same, in PowerLink and in Standard mode, with the detector of each | erratum E-14 |
| BR-23 | "Eleven watchdog expiries in 24 h. The restart happens once, inside the budget" | retired | no mode reaches the eleventh expiry with an effect |
| BR-27 | not there | one watchdog expiry in Standard mode, and none in PowerLink under the same mute | what MO-40 and MO-19 show |
| Section 9 | eleven items | one more: what finds a wrong baud outside PowerLink | row R11 |

### Changed after the Phase 1 review, 18 Dec 2026

Five adversarial reviews (`docs/reviews/phase1/`). No step, row id or test id was changed.
Sections 2a and 2b, rows R24 and R25 and tests BR-28 to BR-33 are new.

| Where | Before | Now | Why |
|---|---|---|---|
| Step B8, rows R13 to R15 | "Upstream's sequence, unchanged". R13: "After the gap, one more try". R14: "try again ... Upstream's limit of 10 per start stays". R15: "log in again, continue. At 10 logins or 90 s: Standard" | one login per stay in the mode. Each try is a new S3 decision after the gap. At most `kStartLoginMax` (4) per start | design review, blocker 1: tries 2 to 10 went to a panel whose state the firmware could not see |
| Section 2a | not there | the ladder of one start, and the traces that now differ on purpose | the same, and finding 4 |
| Section 2b, step B4, step B6, row R8, section 4 | "Commands work throughout" in section 4 and row R8, with no moment given. The scheduler's matrix refused every command while the master was starting or restarting | the moment a command is first accepted, for five start conditions, and the three bounded interruptions after it | design review, blocker 2 |
| Step B6 | "Upstream logs in about 3 s after its EXIT" | the trace figures, and that window T6 of `parity.md` needs a deliberate difference | design review, finding 10 |
| Section 1, step B4 | "Do not disturb it with B0 requests", while B4 and B6 sent B0 requests | the A2 status request only while F4 frames arrive | design review, finding 7 |
| Section 3, decision table | "No login token". Nothing on `state_unknown` or on the kick | fewer than 2 tokens. `state_unknown` has no way out and says so. The kick wins over a person at the keypad | design review, findings 4 and 31, and its boot walk |
| Section 3, when it retries | one rule for every reason, "a token is left" | the rule is for the four reasons that wait. The two faults have section 6 | design review, finding 4 |
| Section 6 | `download_failed` had no exit rule. "One automatic try every 24 h" with no constant | an exit rule: 1 h, then 24 h. `kStartFailedRetryMs`, `kStartFaultRetryMs`. Three names: limited, faulted, warm | design review, finding 4 and the answer to its third question |
| Row R1 | "A half-done enrol is found by the next enrol attempt" | rows R24 and R25, with the job marker | design review, finding 17 |
| Row R9 | `Panel link` off at 211 s or 240 s | off 60 s after the last valid frame. The master's verdict is unchanged | design review, finding 11. Provisional: R-48 |
| Row R19 | "Commands and config are refused for up to 3 min" | both ends of the silence, and what a person sees | design review, finding 6 |
| Row R21 | EXIT, STOP, INIT, RESTORE in every mode | no INIT in limited mode. The EXIT stamps the session end | erratum E-07, and design review, finding 15 |
| Row R22, BR-21 | a blank budget record is a full bucket | only on a device that never wrote one. A budget that is missing while `store_mark` is there is empty | core review, finding 8 |
| BR-08, BR-14, BR-18 | as before | reworded to the rules above | the same findings |

### Frames in the restart wait, 21 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| Rows R8 and R20 | "status frames are still decoded", while the master dropped every frame for the 90 s, so the alarm state and zones froze and a keypad change did not reach Home Assistant | A5 and B0 are decoded in the wait as in the mode it began from, with S3's own read. Nothing is written for them. The time of the last frame keeps moving, so `Panel link` is still on when the wait ends. Config, sessions, enrol, download and bypass stay refused | owner request; R-47 already lets commands through the desk in the wait. Tests: `restart_wait_*` in `tests/native/test_restart_wait.cpp`, `panel_link_in_the_restart_wait_follows_frames_that_arrive` in `tests/ha6` |
