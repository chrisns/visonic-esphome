# Line scheduler

Status: design, written before any protocol code. Owner: WP4a.

The line scheduler is the single owner of the panel UART. Today three masters share that line
through a TCP bridge, and about 1,100 lines of `arbiter.py` and `manager.py` carry what they learnt
about the panel while doing so (`arbiter-manager-triage.md` section 3). In the firmware one
component owns the line and four internal requesters ask it to send.

**This component has no Python oracle.** The reference is three programs over TCP, not one
program. Nothing can be replayed against it. It is specified by this file, tested by new
scenarios on virtual time (section 12), and reviewed by hand. The Python tests are the
specification of each scenario, not a recording of it.

It is a state machine, not a coroutine (spike E rules). It never blocks, and it never completes a
request inside the call that makes the request (G0 section 2).

Where a rule below names a ruling, the rule is that ruling's default. The summary of
`open-rulings.md` says where each ruling stands after the design answers of 17 Dec 2026. After
the Phase 1 review these rules are provisional: R-36 (flood silence), R-22 (a command during the master's download), R-47 (a command
in the restart wait) and R-48 (the quiet-panel detector). All four are open for a decision in
the design decisions (not published). R-44 (when the login budget is written) is settled: section 8. Names
used here are frozen: `INDEX.md`. Section 15 walks the review's sequences through this file.

## 1. Terms

| Term | Meaning |
|---|---|
| Owner | Who asked for a frame to be sent. One of: `master` (the PowerLink master: its polls, keep-alives, start-up, and every Home Assistant command), `cloud` (a request from PowerManage), `config` (the config engine), `image` (the image acknowledger). The scheduler itself sends two things: the acknowledgement of a panel frame, and the 0F that closes a session when its holder cannot. |
| Origin | Who a command comes from: `ha`, `cloud` or `internal`. Set by the entry point, never read from the frame (S7). An owner tag says where replies go. An origin tag says which allow flag applies. |
| Request | One frame to write, with its owner, a priority class, a matcher and a timeout. |
| Slot | The record of the one request that is in flight: written, and waiting for its reply. |
| Matcher | A function supplied by the owner that says whether a received frame answers the request. |
| Grace entry | What a slot leaves behind when it is released without its reply (section 5.4). |
| Mode | An exclusive use of the line that lasts longer than one request (section 6). |
| Silence state | A time in which nothing at all is written (section 7). |
| Settle | The time after any session in which the panel may still be in installer programming (section 7.1). |

Constants named `k...` are defined in `timing-contract.md`. Gates named `G-...` are defined in
`safety-gates.md`.

## 2. The frame reader

There is one frame reader. It is pyvisonic's reader, the reader of the master that runs live
(D1 section 3.2, D2 section 7.1): fixed and variable lengths from the receive table, the
standard, plus-one and minus-one checksum forms on every class, the 2 s partial-frame rule
(`kPartialFrameMs`), a frame limit of 0xF0 bytes. Two additions: the master's image
acknowledgements F4 07 and F4 10 are read as fixed 13-byte frames wherever the reader reads the
master's bytes (observer mode), and an F4 sub-type the table does not know is dropped up to its
0A rather than stopping the reader. The cloud gate G-C04 uses the same reader and, in addition,
the uplink's single-frame check (option D), so "one frame" means the same thing on both sides
and each oracle holds where it is used.

That is ruling R-33, settled on 18 Dec 2026 from the three-way differential of the reference's
readers (`tests/scenarios/parity/reader_diff.jsonl`), the genuine-module tap and the mock
panel's CONFIRMED LIVE rows. `open-rulings.md` R-33 lists the classes of input on which the
readers differ and what the firmware does with each.

Inside one tick, received frames are handled before timers (G0 section 2). A reply and its
timeout in the same millisecond: the reply wins.

For every validated frame the scheduler does these steps, in this order.

| Step | What | Rule |
|---|---|---|
| 1 | Flood counter | The frame is counted for flood detection (rec:37-50), whoever caused it. |
| 2 | Acknowledgement | If the receive table says the type is acknowledged, an ACK is owed. It is queued before any handler runs (D2 F16). A known type that arrives at its length and fails its checksum is still acknowledged, as upstream does and as runs live (D1-3.2.3, proto:770-789). It is not decoded, and it counts as a checksum fault. A frame cut short gets nothing. A valid frame of a type the table does not know is acknowledged unread (proto:736-738). This is ruling R-33 and `parity.md` D19, unverified until the bench capture (`bench/QUESTIONS.md` B3). The config engine's link today does the opposite (tests/panel_config/test_transport.py:303-311); it is a guest on the line, and its choice is not evidence of what the panel needs. Section 3 says when an acknowledgement is written. |
| 3 | Liveness | The master's link counters (last byte, watchdog, powerlink count) are fed, whoever caused the frame. See R-16. |
| 4a | Mode holder | If session mode is held and the frame is session-class (3C, 3F, 33, 25, 08, 06, 0F, or a panel ACK), it goes to the holder and to nobody else. |
| 4b | Slot owner | Else, if the slot's matcher accepts the frame, it goes to the slot's owner as the reply. |
| 4c | Grace | Else, if a grace entry's matcher accepts it, the entry claims it. It is delivered to that owner only while the entry is still deliverable (section 5.4). It is never given to another owner. |
| 4d | Unsolicited | Else the frame is unsolicited. |
| 5 | Master decode | The master's decoder gets the frame, with two exceptions. First: a frame taken under 4a. Second: a control reply (02, 06, 08, 0F, 25, and B0 "invalid command") that 4b or 4c attributed to another owner. Every data frame (A5, A7, AB, B0, AD, F4) reaches the master's decoder, because it is the one keeper of panel state. |
| 6 | Cloud | The cloud role gets a frame only through 4b as slot owner, or through 4d when the frame's class is in the unsolicited table. The table is empty (G-C18). |

Why step 5 has the second exception: upstream decides what an access-denied frame means from the
last frame it sent (D1 4.9). With one queue for all owners, a denial of a cloud or config request
must not set the master's flags, or the master would start its failure ladder for something it
never sent.

The master does not decode settings replies (B0 sub-commands 35 and 42: D2 section 1.3). So two
workarounds of `manager.py` have nothing to work around (MG-44, MG-57).

### What still cannot be told apart

Most panel frames carry nothing that ties them to a request. Owner matching removes the cases that
came from three masters. These remain. Each has one rule.

| Case | Rule | Consequence |
|---|---|---|
| A5 after a cloud A2 or A1 | Any A5 inside the slot's time is the reply (arb:251-252). | An unrelated status change that lands in the window also goes to the cloud. It is a status frame. Same as today. |
| AD after a cloud AD 0B | Same (arb:257-258). | None. |
| An ACK from the panel, in either form (`02` or `02 43`) | It belongs to the last non-ACK frame the scheduler wrote. | The scheduler must not write a second non-ACK frame while the first still waits for its ACK. That is "one request in flight". |
| The ACK that releases F4-10 | Same rule. Between F4-07 and F4-10 nothing is written except acknowledgements of panel frames. | A keep-alive or a command that falls due in that time waits, at most `kImageAckStep2FallbackMs`. |
| Access denied (08) | It belongs to the last non-ACK frame written (upstream rule, mh:238-239). | Same as the panel ACK. One guard for the case that 5.3 leaves open: an 08 that arrives within `kLateReplyGraceMs` of a pre-emption may belong to the request that was pre-empted. It still ends the command with `denied`, and it does not turn `Code mismatch` on. Not evidenced: in MO-45 the 08 comes 24 ms after its frame. |
| A reply both a grace entry and the slot would accept | The slot wins. | A late reply to a timed-out request can be taken as the reply to an identical newer request. Harmless: same content. |
| A second 3C after a cloud 09 | Only the first 3C answers it (arb:851-858). | The second is unsolicited and goes to the master. |
| 0F from the panel with no mode held | Unsolicited. It goes to the master. | The master's "exit received" flag is set, as upstream. |

## 3. Acknowledgement policy

One component acknowledges panel frames, once per frame. Today up to three do (conflict X-7).

The **form** is settled: pyvisonic's (D1-3.2.1). `02 43` for a frame type of 0x40 or above when
the master is in Standard Plus or Powerlink and not in its own download. Plain `02` otherwise.
Which types are acknowledged at all is the receive table's flag (D1-3.2.2).

The **timing** is an open ruling (R-01). Two policies are known. The design carries both as
configuration of one component.

| | Spaced (pyvisonic) | Prompt |
|---|---|---|
| When | ACKs wait in the queue at ACK class. A Home Assistant command or a baud command may overtake them. | An ACK is written at the next transmit opportunity, ahead of every class. |
| Gap before an ACK | None. An ACK skips the minimum gap (D1-3.1.3). | None. |
| Gap between two ACKs | 150 ms (D1-3.1.4). | None. |
| During a post-send delay | Held. An ACK can be up to 3 s late (D1-3.1.17). | Written. |
| During flood silence | Never written (S11). | Never written (S11). |
| Source | desp:284-289, desp:302-328, proto:560-578 | tr:202-213 (the config engine's link today), and the belief that a genuine module acknowledges at once |
| Observed lateness | Median 86 to 310 ms, worst 0.7 to 2.1 s against a mock that never waits (spike C section 6) | Not measured. Bounded by one frame time. |
| Oracle | Yes: pyvisonic transcripts. | No. ACK frames then differ from the oracle in time. Content and order per channel can still match (G0 section 2). |
| Evidence that would settle it | That the panel tolerates late ACKs: it does so every day live, through Wi-Fi. That says nothing about a faster master. | (1) The July tap of the genuine module: time from the last byte of a panel frame to the module's ACK, for each frame class (G0 section 2 names the tap as the evidence for this choice). (2) The bench capture. (3) On hardware: whether a command written straight after a prompt ACK is dropped, as the config engine saw after a 3C (T-E04). |

Configuration (YAML `advanced: ack_policy: spaced | prompt`, with the three underlying values also
settable): `ack_spacing_ms` (150 or 0), `ack_before_commands` (false or true),
`ack_through_post_delay` (false or true).

Default for the local build: **spaced**. It is what pyvisonic does against this panel today, and
it is the only policy the master's oracle can check. The choice for hardware is R-01.

Either way a command is never written less than one minimum gap after an ACK (C section 6: the
gap is measured from the last send of any kind).

Two properties hold under either policy, and the judge of a replay must check them. An
acknowledgement is never written before the last byte of the frame it answers has been
received, and the number written never exceeds the number owed. Both follow from step 2 of
section 2: an acknowledgement is owed only by a validated frame. How a replay ties each
acknowledgement to its frame, and how late one may be, is the acknowledgement causality rule,
open, settled in `parity.md` (harness review, finding M3).

Two places where the firmware does not copy upstream, under either policy. Both are strict
rules of the mock panel that unmodified pyvisonic breaks (`parity.md` section 6):

- The reply to the boot probe is acknowledged like any other frame. Upstream stops its probe
  before the acknowledgement is written (F1). Ruling R-35, settled by default on 17 Dec 2026:
  acknowledge.
- The time of the last write is kept across the hand-over from the probe to the sequencer, so
  the first frame after the probe keeps the minimum gap (F2). No ruling is needed: nothing
  argues for copying it.

## 4. Transmit queue

One queue, fixed capacity, ordered by priority class and then by a sequence number that every
owner shares (D1-3.1.19 as changed by D1).

### 4.1 Priority classes

| Class | Who | Frames | Source |
|---|---|---|---|
| 0 VITAL | master | The baud command. | enum:126-133, vis:352 |
| 1 IMMEDIATE | master, origin `ha`; master, origin `internal` for ENROL | Arm, disarm, bypass, siren, panic, mute, image request, and the state request that follows a command. ENROL, which upstream also sends at this class (seq:524). | vis:257-258 |
| 2 ACK | scheduler; master in mode STARTING | Acknowledgements. EXIT, STOP, INIT and PANEL_DETAILS while the master is starting: upstream lifts exactly these four (D1-3.1.18, proto:360-369). With one login per start (R-26) PANEL_DETAILS is not sent, and the login that is sent, DOWNLOAD_DL, is not lifted: it goes at NORMAL, as upstream sends it (seq:650). The 0F that closes a session. | proto:360-369 |
| 3 IMAGE | image | F4-07 and F4-10. | arb:821-847 (written directly today) |
| 4 URGENT | master | Reads the panel asked for, the exit-download state request, the settle poll, the boot probe and the state reads of a start. | b0c:844-861 |
| 5 NORMAL | master, cloud, config | Master polls, keep-alive, RESTORE and STATUS, DOWNLOAD_DL. Every cloud request. Every session-less config request. | |

Inside NORMAL the order is first come, first served across owners. No owner can starve another:
the cloud holds at most 2 places, the config engine 1.

A cloud arm is NORMAL. A Home Assistant arm is IMMEDIATE. That is the whole of "Home Assistant's
command goes first" (AR-15, AR-38).

### 4.2 Pacing

| Rule | Value | Applies to |
|---|---|---|
| Minimum gap between a send of any kind and the next non-ACK frame | 150 ms, or 190 ms until the panel type is confirmed (D1-3.1.1, D1-3.1.2) | every owner |
| Never start a frame while a panel frame is partly received | `kPartialFrameMs` bounds the wait | every owner |
| Quiet receive side | `kQuietRxMs` (300 ms) since the last received byte | cloud and config requests only (conflict X-1) |
| Post-send delays | D1-3.1.11 to D1-3.1.15 | the master's own EXIT, STOP, INIT, ENROL, PANEL_DETAILS and baud command. They silence the line (section 7.3). |

### 4.3 Capacity and overflow

Every buffer is static (plan, contract 4). Each has one overflow rule.

| Part | Capacity | On overflow |
|---|---|---|
| ACK ring | `kAckRingCap` (32) | The oldest ACK is dropped and counted in a diagnostic. Sized from the traces: the first poll of Standard mode is answered by 20 B0 frames inside 0.3 s, and with the spaced policy 18 acknowledgements are owed at once (MO-24, MO-40, MO-41, MO-44, MO-45 at 61.3 s). No other trace owes more than 8, and in PowerLink the peak is 7. (Counted on 18 Dec 2026: a panel frame that wants an acknowledgement is owed until the master sends one, and a frame the trace never acknowledges within 5 s is not counted.) A check in `make test` must walk every committed trace and fail when one owes more than the ring holds. It leaves out flood silence (section 7.2), where nothing is acknowledged on purpose: MO-20 has 27 such frames inside 5 s, and none of them is ever acknowledged. The check counts only acknowledgements that the trace goes on to send. |
| Commands (classes 0 and 1) | 2 | A third command is refused at once with `kBusy`. Nothing is queued. |
| Session exit | 1, reserved | Cannot overflow: one session, one exit. This is what makes the release unable to fail (section 6.1). |
| Image ACK | 1 pair | A new pair first flushes the pending F4-10 of the last one (arb:834). |
| Master URGENT and NORMAL | 16 | A new NORMAL frame is dropped. The periodic poll recovers. Outside PowerLink the watchdog does too: in PowerLink it never expires (erratum E-13). A new URGENT frame replaces the oldest NORMAL one. |
| Cloud | `kCloudQueueCap` (2) | The request is dropped unacknowledged (G-C09). |
| Config | 1 | Cannot overflow: the engine makes one attempt at a time (EN-01). |

## 5. One request in flight

### 5.1 The slot

At most one non-ACK frame is waiting for its reply. When a request is written it takes the slot.
The slot holds: owner, origin, the frame's class, the matcher, a deadline, a hard deadline, and a
tail time for replies that come as several frames.

While the slot is taken, only classes 1 and 2 may still be written (upstream reply gating,
D1-3.1.7, lets class 0 through as well). Class 1 does not share the slot: it pre-empts it (5.3).
Class 0, the baud command, waits for an empty slot.

A request whose matcher is "nothing" (no reply expected) leaves the slot as soon as the minimum
gap has passed.

### 5.2 Matching and timeouts by owner

The reply is matched by the owner's matcher on the owner's slot. No frame is matched by class
inside a time window that another requester could also be using.

| Owner | Matcher | Deadline | When it runs out |
|---|---|---|---|
| master | The expected reply types of the command (send:43-105). | 5 s (D1-3.1.8) | Upstream action: forget a missing ACK. Otherwise clear and send RESTORE, or STATUS outside powerlink (D1-3.1.9). |
| cloud | `is_reply` and `_b0_reply_matches` (AR-22 to AR-24, AR-47), with the sensitive filter (G-C13). | `kCloudReplyTimeoutMs` (2 s). After each reply frame the deadline becomes now plus `kReplyTailMs`, or `kB0ReplyTailMs` for B0. Never past `kCloudSlotHardMs`. | The request is closed. If it was written and no ACK went to the cloud yet, a synthetic one does (AR-34). Nothing is retried. |
| cloud, ACK to the cloud | The panel's ACK is relayed in canonical form (arb:629-638). If none came within `kCloudSynthAckMs`, a synthetic ACK is sent. | | |
| config, session-less | The engine's own predicates: same command and the same index, or the same table and range (eng:713-743), or busy, or denied. | `kConfigB0ReplyTimeoutMs` (3 s) | The attempt failed. The engine retries after `kConfigB0BackoffMs`, up to `kEngineMaxAttempts`. |
| config, in session mode | Login: 3C, 08 or 25. Command: the wanted frame, or a frame that ends the session (EN-02). | `kSessionLoginTimeoutMs`, `kSessionReplyTimeoutMs` (2 s each) | The attempt failed. The mode is released. |
| image | A panel ACK, in either form. | `kImageAckStep2FallbackMs` (1.5 s) | F4-10 is written anyway. |

### 5.3 Pre-emption

A Home Assistant command (class 1) that arrives while another request holds the slot does not
wait for that request's reply. It waits only for that request's ACK from the panel, and at most
`kPreemptAckWaitMs` (500 ms) from the moment the request was written. Then the command is written
at the next minimum gap. The request that held the slot moves to a grace entry that keeps its
original deadline. Its owner is not told it failed: if the reply still comes before that
deadline, the owner gets it.

The wait for the ACK is what keeps section 2 true: a panel ACK belongs to the last non-ACK frame
written, so the command must not be written while the frame before it is still owed its ACK. The
panel acknowledges within tens of milliseconds when it acknowledges at all. 500 ms is the time
after which the uplink today stops waiting for a panel ACK and makes one up (T-A13). One case is
left: the panel sends the first frame's ACK later than 500 ms, after the command is on the wire.
That ACK is then taken as the command's. The command's real result still shows in the panel state
that the master asks for straight after every command (vis:257-258). A late access denied (08)
is the same case with a worse meaning, and section 2 has its guard.

So an arm never waits for a cloud poll's reply, and "one request in flight" stays true.

Two exceptions. The command waits, at most `kImageAckStep2FallbackMs`, if the slot is held by the
image acknowledger between F4-07 and F4-10. And it waits behind another Home Assistant command:
commands run one at a time, as upstream's lock made them (ha:coordinator_base.py:150).

The baud command (class 0) never pre-empts. It waits for an empty slot, because it silences the
line for 2.5 s.

### 5.4 Late-reply grace

The panel sometimes answers after the requester gave up. Seen live: a 3F arrived 1.2 s after the
config engine's attempt had ended, and was taken for another master's download (T-A01).

When a slot is released without its reply (timeout, pre-emption, cancel, cloud link lost), it
leaves a grace entry: owner, matcher, `deliver_until`, `claim_until`.

- `claim_until` is the release time plus `kLateReplyGraceMs` (3 s). Until then a frame that the
  matcher accepts is claimed. A claimed frame is never offered to another owner, never forwarded
  to the cloud for another request, and never treated as unsolicited.
- `deliver_until` is the slot's original deadline if the slot was pre-empted, and zero otherwise.
  Until then a claimed frame is also delivered to the owner.
- A frame is offered to the slot first and to grace entries second (section 2, "what still cannot
  be told apart").
- The table holds `kLateGraceCap` (2) entries. The oldest is dropped first.
- The master's decoder still gets a claimed data frame (section 2, step 5).

Session frames need no grace entry of their own: the session gap (10 s) is longer than the grace
(3 s), so no other session can open while a late session frame can still arrive.

## 6. Exclusive modes

Three modes. Two of them have a holder, session and master download, and at most one of those
two is held at a time. The image stream has no holder: the panel drives it, and it can begin
while a session is open (matrix C). **One login per stay in a mode, for every holder**: a mode
that needs a second login is left first and asked for again, so every login passes the grant
conditions at its own moment.

| Mode | Holder | What it is on the wire |
|---|---|---|
| Session | `config`, or `cloud` | A download session: login 09, one or a few commands, exit 0F. To the panel a config session and a cloud download cycle are the same thing, so they are one mode with two possible holders. |
| Image stream | none (the panel drives it) | The panel is sending the F4 frames of a capture. |
| Master download | `master` | The start-up EPROM download: from the first login to the EXIT. |

A cloud download cycle that is answered from the cache (AR-42) is not a mode. It touches no panel
and spends no login.

### 6.1 Session mode

**Grant conditions.** All must hold at the same instant. They replace the session guard, the
uplink's `busy` and `hold`, and the pyvisonic-idle wait (MG-33, AR-39, AR-40, MG-21).

| # | Condition | Source |
|---|---|---|
| 1 | S3: the decoded state is positively disarmed and idle, and not older than `kStateFreshMs`. If it is older, the scheduler first asks the master for a state read and waits. | mgr:227-264, G-K01, G-N05 |
| 2 | The master is in Powerlink or Standard Plus mode, and not parked. | mgr:86, mgr:246-250 |
| 3 | No mode is held. No silence state is active. | arb:672-688, vis:235-242 |
| 4 | The slot is empty. No acknowledgement is owed. No command is queued. | mgr:267-297, arb:676-681 |
| 5 | Quiet line: no received byte for `kSessionQuietMs` (1.0 s), and no partial frame. | eng:440, eng:446, spike E contract 3 |
| 6 | Session gap: `kSessionGapMs` (10 s) have passed since the last session end. That stamp is set by the release of any holder, the master download included, by every EXIT the firmware writes (the boot EXIT, the kick of a session nobody owns), and by every decoded change of the panel state from downloading or installer to normal (section 7.1). | eng:484-493, `parity.md` F3 |
| 7 | Settle: the decoded state does not read installer or downloading. | mgr:772-785 |
| 8 | A login token is available for this holder (section 8). | new |

A grant request waits its turn in the NORMAL order: requests that were queued before it are
written first. So a cloud request that is already waiting goes before the login, as the uplink's
`busy` made it do (arb:676-681).

How a failed condition is reported matters, because one is retried and the other is not:

- Conditions 1 and 2 failing for a real reason (armed, alarm, exit or entry delay, wrong mode):
  `kRefused`. The operation ends. It is never turned into a retry (MG-36).
- Everything else, and condition 7 within `kInstallerSettleMaxMs` of a session: the grant waits.
  If it has not come within `kSessionGrantWaitMs` (15 s), the attempt fails with `kBusy` and the
  engine retries after its backoff (EN-06).
- A cloud holder never waits longer than `kCloudMaxDeferMs`. Its 09 is then dropped
  unacknowledged, and the cloud's resend tries again (G-C10).

**What it blocks.** Everything but the holder's own frames and acknowledgements (S4). The matrix
in section 11 has each cell. The master's keep-alive does not fall due, because every send of any
owner resets its count (D1-3.1.23). The master's "panel reads downloading" kick (D1-3.5.6) is
suppressed, or it would throw the holder out after 5 s as it does today (D1 4.10).

**How it ends.** On every path the same primitive runs: `release_session()`. It is synchronous
and cannot fail, because it is called from a destructor when a coroutine is cancelled (spike E
rule 8, G0 section 2). It does four things and awaits nothing:

1. marks the mode as closing;
2. stamps the line-global "last session end" with the current time;
3. sets the reserved session-exit entry, so the 0F is written at the next transmit opportunity;
4. moves the holder's slot, if any, to a grace entry.

It allocates nothing and queues into nothing that can be full.

| Path | What triggers the release |
|---|---|
| The holder finishes | The engine's `SessionScope` destructor, after the reply or the error. |
| The holder's coroutine is cancelled or destroyed | The same destructor. No other code is needed. |
| Timeout of the login or the command | The engine returns, the destructor runs. |
| The panel ends the session (its own 0F, an 08, a 25) | The frame goes to the holder, the holder returns, the destructor runs. The firmware's 0F is still written: the Python always sends it (eng:477-480). |
| The holder never releases | Mode watchdog: `kSessionMaxHoldMs` (8 s) for config. The scheduler releases, and the holder's pending expect fails with `kTimeout`. |
| Cloud holder: its 0F | The cloud's own 0F is the exit. It is written as a cycle request, and the mode ends when it has been written. |
| Cloud holder goes quiet | No cycle request for `kCloudSessionIdleMs` (3 s): the scheduler releases and writes the 0F itself. Hard limit `kCloudSessionMaxHoldMs`. This is more than the Python does. There the 3 s only let another master back onto the line (arb:684-687), and nobody closed the session. Here a cloud 3E that comes later than 3 s finds no session, is dropped, and the cloud's next cycle costs another login. R-32. |
| Cloud holder: a second 09 or 24 | Dropped unacknowledged. The session stays as it is. One login per session (G-N10). |
| Cloud link lost or paused | Release at once. |
| A Home Assistant command arrives while the cloud holds the mode | Release at once. A cloud cycle can last up to `kCloudSessionMaxHoldMs`, and a command must not wait that long (S5). The cloud's later cycle requests are dropped, and its next cycle starts with a new login. Today a Home Assistant command never waits for a cloud cycle either: the uplink cannot hold pyvisonic. |
| Park (shutdown, OTA) | Release at once, then wait `kParkWaitMs` for the 0F to leave. |
| Reset or power cut | Nothing can be written. The next boot sends EXIT before anything else and starts the session gap from there (`boot-recovery.md` steps B5 and B6). |

After the 0F is written the mode is free and the settle time starts (section 7.1).

### 6.2 Image stream mode

**Entry.** The first F4-03 header that the reassembler accepts, whoever asked for the capture and
also when nobody did (G0 ruling). An image request (`AD 0B`) written for the cloud or for Home
Assistant arms a "capture expected" tag for `kCaptureExpectMs`, which gives the next capture its
origin.

**What it blocks.** Until 15 s after the last F4 frame: the master's periodic B0 poll and its
deferred state read, which is all that upstream holds (seq:1510-1526: "Sending B0 requests part
way through makes the panel break off the F4 stream"). The cloud's B0 reads and writes (R-21).
Session-less config requests and session mode for both holders (G-K01i).

It does not block the reads the panel asks for (upstream queues them at URGENT whatever the
image is doing, b0c:844-861), a Home Assistant or cloud command of any frame class, B0
included (siren, panic and PowerMaster bypass are B0 frames), the state request that follows a
command, the master's keep-alive, a cloud status read (A2), or acknowledgements. Arming is
never held up by a picture. Whether one B0 request really breaks a stream on this panel is not
known: unknown U11, ruling R-21. Until 17 Dec 2026 this section held every owner's B0
requests, which was wider than upstream and left the panel's own "ask me" pushes unanswered
for a whole capture.

**How it ends.**

| Path | Rule |
|---|---|
| Last file | The header with the last flag, once its image acknowledgement has been written. |
| Idle | No F4 frame for `kCaptureIdleMs` (45 s). |
| Hard limit | `kCaptureCapMs` (1500 s) from entry. |
| A new capture | A header with another zone or capture id closes the previous capture. The mode continues. |
| Master leaves the running modes | The image is aborted once (D2 T27). No acknowledgement. |
| Flood silence | Frames are still received. Nothing is acknowledged. The panel resends. |
| Reset | Nothing to undo. The panel resends an unacknowledged image about every 37 s, three times (seen live). After the restart the firmware acknowledges what it then receives. |

The file handling is in `film-streaming.md`.

### 6.3 Master download mode

**Entry.** Requested by the master's sequencer before each login. Conditions: S3 by a state
read that needs no login and is not older than `kStateFreshMs` (G-N04, `boot-recovery.md` step
B4), no other mode, a login token, and the session gap. A stay in the mode holds exactly one
login. Upstream repeats its login inside the mode, every 4 s and up to ten times (MO-24), with
its decoder off, so it cannot see a panel that was armed in between. The firmware does not
copy that: after a login that is denied, answered "retry" or "not ready", not answered, or
followed by a stalled download, the master leaves the mode (EXIT, then the state request of
`boot-recovery.md` step B9 until the state is not downloading) and asks for it again. The
blocks already read are kept for the next try of the same start. `boot-recovery.md` section 2a
has the ladder and its limits.

**What it blocks.** Everything but the master's own frames and acknowledgements. The cloud link
is paused for the whole mode: that is the one behaviour proven live during a start-up download
(note: SPEC.md 13q). A cloud request sent into the download makes the panel end it early (seen
live 16 Dec 2026, arb:612-616). Config requests are refused (G-K01d). Home Assistant commands are
refused with `busy`, as upstream refuses them (G-H05, ruling R-22). That refusal lasts for one
stay in the mode: about 8 to 10 s for a clean download (MO-02: login at 5.0 s, EXIT at 13.0 s.
MO-01 at 9600 baud: 15.1 s), and never longer than `kMasterDownloadMaxHoldMs` (90 s, upstream's
own limit D1-3.4.8, now also the mode's watchdog). The mode is entered only when the panel is
disarmed and idle, so the command that is refused is nearly always an arm. Not always: the
decoder is off inside the mode, and a keyfob or the keypad can arm the panel during the stay
(scenario BR-28). A disarm is then refused too, until the stay ends. A stalled download ends it
within 3 s of the stall (D1-3.4.10); a download that keeps moving holds it to the 90 s
watchdog at the worst. The state request of step B9 then shows the armed panel, and the
disarm is accepted.
Images are not acknowledged.

**How it ends.** Download complete and EXIT written, or the first failure of this try, or the
watchdog `kMasterDownloadMaxHoldMs`. The limits inside one try are upstream's (D1-3.4.7 to
D1-3.4.10). The mode is released with the same primitive as a session, so the gap and the
settle time follow, and the next try, if there is one, waits for them like any other login.

A reset in the middle is handled by the next boot.

## 7. Line-global states

### 7.1 After any session: gap, hold, settle

These three were private to the config engine and its manager. They describe the panel, so they
apply after a session of any holder and after the master's download.

| State | Length | Who is held | Ends when | Source |
|---|---|---|---|---|
| Gap | `kSessionGapMs` (10 s) from the session end | Any login, by any owner. Also the config engine's session-less requests: the panel answers them with busy while it is in installer programming. | Time. | eng:484-493, tests/panel_config/test_engine_production.py:291-309 |
| Hold | At most `kPostSessionHoldMs` (10 s) from the session end | Home Assistant commands and cloud requests. An arm sent while the panel is in installer programming is dropped by the panel. | A panel state decoded after the session end reads neither installer nor downloading. Or the 10 s cap, whatever the state reads. Skipped when parking. | mgr:731-755, tests/panel_config/test_manager.py:800-835 |
| Settle | At most `kInstallerSettleMaxMs` (30 s) from the session end | Config requests: a reading of installer or downloading is a retryable busy, not a refusal. | The state reads disarmed and idle, or the 30 s end and the normal refusal applies. | mgr:757-810 |

**What stamps the session end.** Three things, not one. The release of a mode by its holder.
Every EXIT the firmware writes for any other reason: the boot EXIT of `boot-recovery.md` step
B5 and the kick that ends a session nobody owns (row R21). And every decoded change of the
panel state from downloading or installer to normal, whoever caused it: an installer who
leaves the menu at the keypad starts the gap too. Without the last two, a login 5 s after a
kick was granted inside the panel's refusal window and cost a token (`parity.md` F3, MO-14).

To end the hold the scheduler needs a fresh state, so it asks for one: an URGENT panel-state
request `kSettlePollFirstMs` after the 0F and then every `kSettlePollMs` until the hold ends
(T-N05). Today that state arrives only because pyvisonic happens to poll. The panel is known
to answer B0 requests with busy in this time (eng:484-489), so the poll alternates: a B0
request for tag 0x24 first, and whenever the last one was answered busy or not at all, the A2
status request, whose A5 reply carries the same state word. If neither is answered the hold
runs to its cap.

After the cap of the hold a waiting arm is written even if the panel still reads installer. That
is today's behaviour: an arm waits at most 10 s after the session end (S5), which is at most
18 s after the call when the session was still open. The user sees the result in the panel
state, and section 15, sequence S-4, says why this is accepted.

### 7.2 Flood recovery

Upstream detects a sustained status flood and then writes nothing for 120 to 180 s, ACKs included
(D1 4.11, proto:394-430, rec:19-24). It is reachable for this panel and it ends in a full restart
of the master.

| Point | Rule |
|---|---|
| Start | Upstream's test, plus one condition: no mode is held. A flood seen during a mode starts the silence when the mode ends. Upstream starts it in PowerLink mode only (proto:394-399), so there is no flood silence in Standard mode, limited mode or Standard Plus. Upstream also does not start while an arm or bypass reply is awaited or a command is queued (proto:408-418). |
| At start | The queue is cleared for every owner. The slot goes to a grace entry. The cloud link is paused. |
| During | No owner writes anything, acknowledgements and image acknowledgements included (S11, G-N11). Home Assistant commands are refused with `busy` and config requests are refused. Frames are still received and decoded, so the alarm entity stays true. |
| End, settled | After 120 s, if at most 15 frames arrived in the last 15 s (rec:76-91). Upstream restarts the master at once, with no restart delay (cmc:659-664). The firmware does the same: the restart of `boot-recovery.md` section 4 begins in the same tick. |
| End, not settled | At 180 s. Upstream stops, waits its retry delay and restarts (cmc:667-685, cmc:521-525). The firmware does the same: `kMasterRestartDelayMs` (90 s) in the restart wait of section 7.4, then the restart. A second flood silence cannot start in that wait: the master is not in PowerLink. |
| What a person sees | A command from Home Assistant or the cloud is refused for the silence itself: 120 s at least, 180 s at most. Not longer: when the silence ends the line is still up, and in the restart wait and through the restart a command is written (section 7.4). Captures are not acknowledged for the same time, so the panel resends them. The keypad and keyfobs are not affected. A flood is most likely while several detectors trip, which is in an alarm. Whether a command should instead end the silence is part of ruling R-36, which is user-visible and is open for a decision. Provisional: refuse, as upstream does today (vis:235-236). |
| Against the panel's alive rule | The mock panel ends PowerLink after 100 s without a frame from the master, so it does so during this silence (`parity.md` F4, MO-20). The restart that follows enrols again. Whether a real panel has such a rule, and at what figure, is not known. Copy the silence, shorten it, or let keep-alives through: ruling R-36. Provisional: copy. |

### 7.3 Post-send delay and baud switch

After the master's EXIT and STOP (1.5 s each), INIT (3.0 s), ENROL (2.5 s), PANEL_DETAILS (0.5 s)
and the baud command (2.5 s) upstream writes nothing, ACKs included (D1-3.1.11 to D1-3.1.17).
The siren trigger has such a delay too (1.0 s, D1 section 3.1). D1 dropped it with the command,
and it is kept again now that the command is ported behind its gate (erratum E-10).
The firmware keeps that for the master's own frames, parity first. Every other owner's frames wait
too. With the prompt ACK policy acknowledgements are the one thing still written.

The baud switch sits inside the 2.5 s. It is timed from the write of the command, because the
core cannot see a frame leave the wire: the port is reconfigured 650 ms after the write call,
which is what the oracle shows (upstream waits 0.6 s and polls every 0.1 s, D1-3.6.8, erratum
E-08 in `reachability-crosscheck.md`). The window is `parity.md` T17. At that moment the
scheduler asks the port's `tx_idle()` and calls `set_baud` only when it says yes.
If it is not, the switch waits a tick and asks again (`core-contracts.md` section 7: `set_baud`
refuses while bytes are still on their way out, on host and on the ESP32 alike). A 12 byte
frame takes 12.5 ms at 9600 baud, so in practice the first ask succeeds. Nothing is written
between the command and the end of the delay.

### 7.4 Line up, line down, and when a command is accepted

Until 17 Dec 2026 this section was "Master not running" and treated a master that is starting,
stopped or restarting as one state in which every command is refused. `boot-recovery.md` said
the opposite for the warm restart, and no document said when commands begin to work. This is
the one rule now.

| Term | Meaning |
|---|---|
| Line up | The UART is open, a valid frame has been received at the current baud since it was opened or its baud was last changed, and a panel state has been decoded since then. A new probe at the same baud does not take the line down: it stays up until that probe fails. |
| Line down (column NOLINK) | Anything else: from boot to the first decoded state (`boot-recovery.md` step B4), from the moment a probe at the current baud has failed (5 s with no valid frame) or the baud is changed for a probe, and while the panel counts as silent (row R9). It comes up again at the next valid frame and decoded state. |
| Restart wait (column WAIT) | The `kMasterRestartDelayMs` (90 s) between a stop of the master and its restart: PowerLink lost, checksum faults, the not-settled end of flood recovery. The UART stays open at the same baud and the frame reader and the state decoder keep running, with the decode gates of Standard mode. The line stays up. |

**The command readiness rule (gate G-H05).** A command from Home Assistant or the cloud needs
the line to be up and the firmware not to be parked. Nothing else about the master matters: not
its mode, not whether it is starting, restarting or waiting to restart. On top of that rule a
command is:

- refused with `busy` while the master holds its own download mode (section 6.3: about 10 s,
  at most 90 s, and entered only when the panel is disarmed), ruling R-22;
- refused with `busy` in flood silence (section 7.2: 120 to 180 s), ruling R-36;
- deferred, never refused, by a post-send delay (at most 3 s, section 7.3). A sequence of
  such frames (EXIT, STOP, INIT: 6 s in all) does not add up: the command is class 1 and goes
  ahead of the next frame of the sequence (section 4.1), so it waits only for the delay that is
  running. INIT's 3 s is the longest;
- deferred, never refused, by a session of another holder and the hold after it (S5: at
  most 18 s from the call);
- refused with `not_ready` while the line is down.

**What is written in the restart wait.** Upstream closes its port for the 90 s (MO-19: closed
at 121.0 s, opened at 211.0 s), so it writes nothing and hears nothing. The firmware keeps
that silence for everything it would write of its own accord: no poll, no keep-alive, no
acknowledgement. Three things are written, and only when a person or the cloud asks: the
command itself, the state request that follows every command, and the acknowledgements of
the panel's replies to those two. So with no command the panel hears exactly what it hears from
upstream, and `parity.md` D9 holds. The firmware does hear: the panel's A5 and B0 frames are
decoded in the wait, as in the running mode it began from, so Home Assistant keeps a true
alarm state (`boot-recovery.md` row R8). Hearing writes nothing: no acknowledgement and no
follow-up request comes of a frame in the wait. With a command, the 97 s that ruling R-37 counts are cut
short, which can only help the panel's alive rule. This departs from "copy upstream's restart"
(G0 section 2) in one more way than the warm restart already did, so it is ruling R-47 and is
open for a decision. Provisional: commands are written.

**What the cloud and the config engine get.** While the master is starting, in the restart wait
or the line is down, the cloud link is paused and config requests are refused. In Standard
mode (limited mode, or after a denied login: no start-up download has run) the cloud role runs
and the config engine does not (G-K01e).

**A panel that goes quiet.** The scheduler keeps the time of the last valid frame. When none
has arrived for `kPanelQuietMs` (60 s, T-H08) it tells the surface "panel quiet", and
`Panel link` goes off (`ha-surface.md` section 2.1). That is all it does: no restart, no pause
of the cloud, no refusal of a command. The master's own rules still decide when the panel
counts as silent, about 211 s in PowerLink and 240 s elsewhere (`boot-recovery.md` row R9), and
until then a command is still written and simply gets no answer. In flood silence, in the
restart wait and while parked the detector is frozen: it turns the sensor neither off nor on,
and the sensor keeps the value it had. In the restart wait the panel's frames still move the
time of the last frame, so a panel that kept talking is not found quiet when the wait ends. There the firmware itself is silent, and a healthy
panel may then say nothing. Frozen is not "on". A panel whose cable is cut in PowerLink goes
quiet at once: the sensor is off at 60 s, the restart wait begins at about 101 s, and the
sensor stays off through it, so an alert that waits for 60 s of "not on" fires at 120 s and is
not reset by the wait. Outside those three states the sensor goes on again at the first valid
frame. Why 60 s is safe: in every running mode the master asks
for something at least every 15 to 20 s, so 60 s is three unanswered requests. The largest gap
between two panel frames in a healthy trace is 15 s in PowerLink (MO-02) and 20 s in Standard
mode (MO-40 before its fault). In MO-40's fault the panel stops answering B0 requests, the
master's status request does not fall due, and no frame comes for 120 s (106.1 to 226.1 s).
The detector turns `Panel link` off there at 60 s. That is a true report: the panel has
stopped answering the master. Those are the mock's figures, and today's uplink uses 120 s for the same test
(esp:44). This detector is new, has no oracle, and is ruling R-48, open for a decision. Provisional:
on.

The cloud pause is the successor of "stealth" (AR-49). Its trigger is a mode the firmware itself
entered, not a download frame that was overheard. Its end is the master reaching a running mode,
plus `kCloudResumeDelayMs`. The keep-alive to update.php is not part of the pause (KA-09, R-15).

## 8. Login budget

Every login leaves an installer-programming event in the panel's log and puts the panel into
installer programming for some seconds (note: SPEC.md 13b, 13n). Upstream has a limit of 10
logins that it never resets (D1 4.3), no limit on restarts, and the automatic config reads have a
budget of their own (MG-11). G0 asks for one firmware-wide budget.

| Point | Rule |
|---|---|
| What a login is | Any frame that opens a download session: the master's PANEL_DETAILS and DOWNLOAD_DL (0x24), a config 09, a cloud 09 or 24 that is written to the panel. ENROL is not a login. A cloud cycle from the cache is not a login. |
| Bucket | `kLoginBudgetCap` (30) tokens. One token comes back every `kLoginRefillMs` (120 s) of uptime. A login takes one token just before the frame is written. |
| Who may spend | The master: a start begins only when at least `kLoginReserveUser` (2) tokens are in the bucket. That is the figure no other spender can take from it: a person's config request (an action) may spend only when more than `kLoginReserveUser` (2) are left, and automatic config reads and the cloud only when more than `kLoginReserveAuto` (4) are left. Each login of a start then takes its own token at its own grant. A start makes at most `kStartLoginMax` (4) logins and never more than it finds tokens for: when it runs out it stops, the reason reads `no_token`, and it goes on when 2 are back. Failed logins are counted across such waits. `kStartLoginMax` failed logins with no completed download between them is the fault `download_failed`, with its long retry delays (`boot-recovery.md` section 6), so a failing start cannot spend each refilled token as it comes. Until 17 Dec 2026 the master spent "whenever a token is left": a start that needed two logins then never had them once the bucket was empty, and spent each refilled token the moment it came (design review, finding 4) |
| Automatic config share | On top of the bucket, the Python's own rule stays: at most `kConfigAutoSessionReads` (6) sessions per `kConfigAutoSessionPeriodMs` (one hour), and a failed pass uses it up (G-K11). |
| No token | Master: it stays in limited mode with the reason `no_token` and starts when 2 tokens are back, at most 4 minutes later (`boot-recovery.md` section 3). Config: `kBusy` with a reason the action reports. Cloud: the 09 is dropped unacknowledged. |
| Persistence | The token count is the store record `login_budget` (`options-and-state.md` section 6). It is written before each spend and at each refill step that changes it. After a restart the count is what was stored. Downtime earns nothing, because there is no trusted clock at boot. A write is a flash sync on the loop thread and can take tens of milliseconds (`core-contracts.md` section 9, item 6). Every mode holds exactly one login (section 6), so the write before the spend always happens at a grant, on a line that is quiet and has no session open. That settles ruling R-44: its open case, several logins inside the master's download mode, no longer exists. A write that fails means no login: the grant fails with `kBusy` and is asked for again. A refill write is put off while a mode is held or an image stream is active. |
| Blank or corrupt | A record that is damaged, lost or of another version is an empty bucket (G-N17). A full bucket is given only to a device that has never written a budget. The record's own state cannot show that: the ESP32 store erases a damaged entry and reports it as never written (core review, finding 8). So the store holds a second record, `store_mark`, written once after the first budget (`core-contracts.md` section 9, item 10). Budget missing and mark there, or damaged: the budget was lost, an empty bucket. Budget missing and mark missing: a full bucket only when the first-flash marker `first_boot` is sound and fresh; otherwise (a store erased whole, one that cannot be opened, a device nobody marked) an empty bucket. A free bucket for a lost record would let a boot loop with a failing store log in on every boot, which is the case the budget is for; since the re-review nothing the store has lost can give one. After a lost budget the first login comes when 2 tokens have been earned, 4 minutes after boot |
| Boot loop | Each boot that reaches a login spends a token. A boot logs in only with 2 tokens in the bucket, so after at most 29 such boots inside the refill time the firmware boots without logging in. |

The values are proposals (R-04).

## 9. Privacy property

Two statements, both tested (G-N12, G-C13).

**Nothing the config engine or the master causes is forwarded to the cloud.** The cloud role receives a panel
frame only as the owner of the slot, or as an unsolicited class. A frame that answers a config
request is taken in step 4a, 4b or 4c for the config owner and stops there. While the config
engine holds the slot, the mode or a grace entry, and during the hold that follows its session,
the unsolicited path to the cloud is closed too, because a frame that looks unsolicited may be a
side effect of what the engine did.

**A code-bearing reply reaches the cloud only as the answer to the cloud's own request.** The
user answered R-06 with B on 17 Dec 2026: the cloud is sent what it asks for, as today's
integration does and as a genuine module would. So the cloud matcher is the Python's
(arb:208-245): a B0 settings record whose index is sensitive is forwarded when the cloud's own
request listed that index, and not otherwise (G-C13). A 3F answers only the cloud's own 3E for
the same address and length, inside the cloud's own session. The two extra filters of the
earlier design (G-N08, G-N09) are retired.

Since the Phase 1 review that answer is carried by a flag, `cloud.allow_code_reads` (gate
G-C24), off in the schema and on in the example YAML. The paragraph above describes the
firmware with the flag on. With it off, a cloud read whose answer would hold a code is
acknowledged and gets no data: a request that asks only for code-bearing data is not written,
and a reply frame that carries a sensitive record is withheld. The flag exists because port
5001 has no authentication. "The cloud" is whoever can answer for the configured host on the
network path, and with the flag on that peer can read every code the panel holds
(the design decisions (not published), "After the Phase 1 review", item 1).

The first statement is what keeps the master's own start-up download from the cloud: its 3F
blocks hold every user code and the download code (D1 section 1.4), they are taken in step 4a
for the master, and the cloud link is paused for the whole mode. No reply to a frame that the
config engine or the master sent is ever matched to a cloud request.

## 10. What happens to a cloud request that cannot be written

| Event | Rule | Source |
|---|---|---|
| Refused by a gate | Dropped. No ACK. Counted. | arb:429-432 |
| Queue full | Dropped. No ACK. The cloud resends. | arb:439-441 |
| Same id and payload while in flight | The first ACK is sent again. Nothing is written. | arb:409-416 |
| Same id and payload while queued | Ignored. The ACK follows the write. | arb:417-419 |
| Same id and payload, remembered | Arm, write, download: acknowledged again, not written again. Read: written again only if it was never answered or is older than `kCloudDedupeMs`. | arb:420-425 |
| Waited `kCloudMaxDeferMs` (10 s) | Dropped. No ACK. | arb:476-479 |
| Could not be admitted before the 10 s | Dropped. No ACK. | arb:488-491 |
| Cloud link lost | Queue cleared. The slot is closed and goes to grace. The memory of recent requests is cleared. The "capture expected" tag and the capture table are kept: a capture the cloud asked for just before a hang-up is still a cloud capture, as in the Python, where the image window and the collector outlive the link (arb:572-577, arb:870-887). The first F4 frame comes about 12 s after the request, and the cloud can hang up 5 s after a status read (note: SPEC.md 13p). | arb:572-577 |
| Cloud paused (master download, flood, panel unreachable) | Queue cleared. Slot closed. | arb:880-884 |
| Written, no reply | Closed at the deadline with a synthetic ACK. | arb:549-570 |

## 11. Contention matrix

Every pair of requester and state, with one rule per cell.

| Word | Meaning |
|---|---|
| SEND | Written at the next transmit opportunity of its class. |
| DEFER (limit) | Stays queued until the state ends. What happens at the limit is given. "Cloud limit" means: after `kCloudMaxDeferMs` it is dropped unacknowledged and the cloud resends. "Config limit" means: after `kConfigAdmitWaitMs` the attempt fails with `kBusy` and the engine retries. |
| DROP | Removed. For a cloud request that also means no ACK. |
| PRE-EMPT | Written once the request in the slot has its panel ACK, at most `kPreemptAckWaitMs` after that request was written. The request in the slot moves to a grace entry (5.3). |
| REFUSE | The requester gets an error at once. Nothing is queued. |
| NEVER | Cannot happen. The reason is given. |

Request kinds (rows):

| Code | Request | Class |
|---|---|---|
| ACK | Acknowledgement of a panel frame | 2 |
| IMG | Image acknowledgement, F4-07 then F4-10 | 3 |
| M-BAUD | Master: baud command | 0 |
| M-CMD | Master: a Home Assistant command (arm, disarm, bypass, siren, panic, mute, image request), with the state request that follows it | 1 |
| M-RST | Master: EXIT, STOP, INIT outside a download (reset sequence, kick) | 2 while starting, else 4 |
| M-ENR | Master: ENROL, on its retry timer (`boot-recovery.md` row R16) and as the answer to the panel's enrol request (MO-42) | 1 |
| M-PROBE | Master: the boot probe and the state reads of a start (A2 status request, B0 request for tag 0x24) | 4 |
| M-URG | Master: an urgent read (asked for by the panel, the exit-download state request, or the settle poll) | 4 |
| M-POLL | Master: periodic B0 poll, and the deferred state read | 5 |
| M-KA | Master: keep-alive | 5 |
| M-REST | Master: RESTORE, or STATUS outside Powerlink and Standard Plus, after a panel error, a reply timeout of a master-owned slot, a watchdog expiry or a promotion to Powerlink (desp:158-171, desp:345-354, seq:1489, mh:744) | 5 |
| C-A2 | Cloud: status read A2 | 5 |
| C-B0 | Cloud: B0 read | 5 |
| C-IMG | Cloud: image request AD 0B | 5 |
| C-ARM | Cloud: arm, disarm or mute A1 | 5 |
| C-WR | Cloud: B0 write or delete | 5 |
| C-DL | Cloud: a download request other than the login (3E, 0F, 0A, 0B) | 5 |
| G-RD | Config: session-less read | 5 |
| G-WR | Config: session-less write | 5 |

Logins and the start of a capture are mode requests. They are in matrix C.

Three rows were added after the Phase 1 review: M-ENR, M-PROBE and M-REST. Until then ENROL
had no row, the boot probe was sent in a state whose cells said NEVER, and RESTORE and STATUS
sat in the keep-alive row marked NEVER although upstream sends them on a panel error at any time.

### Matrix A: a request arrives while another request holds the slot

Columns: who holds the slot.

| Request | Master poll or sequence frame | Home Assistant command | Cloud request | Config request | Image ACK, between F4-07 and F4-10 |
|---|---|---|---|---|---|
| ACK | SEND | SEND | SEND | SEND | SEND |
| IMG | DEFER (slot timeout, 5 s) | DEFER (slot timeout, 5 s) | DEFER (slot timeout, 2 s) | DEFER (slot timeout, 3 s) | NEVER: one image completes at a time, and a new pair flushes the old F4-10 first |
| M-BAUD | DEFER (slot timeout) | DEFER (slot timeout) | DEFER (slot hard limit, 10 s) | DEFER (slot timeout) | DEFER (1.5 s) |
| M-CMD | PRE-EMPT | DEFER behind the first command, one at a time. A third is REFUSE (4.3). | PRE-EMPT | PRE-EMPT | DEFER (1.5 s) |
| M-RST | SEND (while starting these are class 2) | PRE-EMPT | PRE-EMPT | PRE-EMPT | DEFER (1.5 s) |
| M-ENR | PRE-EMPT (class 1, as upstream sends it) | DEFER behind the command | PRE-EMPT | PRE-EMPT | DEFER (1.5 s) |
| M-PROBE | DEFER (slot timeout) | DEFER (slot timeout) | NEVER: the cloud is paused while the master starts | NEVER: config is refused while the master starts | NEVER: no image is acknowledged outside a running mode |
| M-URG | DEFER (slot timeout) | DEFER (slot timeout) | DEFER (slot timeout) | DEFER (slot timeout) | DEFER (1.5 s) |
| M-POLL | DEFER (slot timeout) | DEFER | DEFER | DEFER | DEFER (1.5 s) |
| M-KA | NEVER: the keep-alive is due only after 15 ticks with no send, and the slot's timeout is 5 s | NEVER, same reason | NEVER, same reason | NEVER, same reason | NEVER, same reason |
| M-REST | SEND when the slot it speaks for has just been cleared by its timeout. Otherwise DEFER (slot timeout) | DEFER (slot timeout) | DEFER (slot timeout) | DEFER (slot timeout) | DEFER (1.5 s) |
| C-A2, C-B0, C-IMG, C-ARM, C-WR, C-DL | DEFER (cloud limit) | DEFER (cloud limit) | DEFER (cloud limit). A resend of the request in the slot is acknowledged again and not queued. | DEFER (cloud limit) | DEFER (cloud limit) |
| G-RD, G-WR | DEFER (config limit) | DEFER (config limit) | DEFER (config limit) | NEVER: the engine makes one attempt at a time | DEFER (config limit) |

### Matrix B: a request arrives while a mode or a line state is active

Columns: S-CFG session mode held by config. S-CLD session mode held by the cloud. IMAGE image
stream, until 15 s after its last F4 frame. M-DL master download. AFTER the three states after
a session (7.1): each cell says which it means, the gap (10 s, logins and session-less config
requests), the hold (at most 10 s, commands and cloud requests) or the settle time (at most
30 s, an installer reading is a retryable busy). FLOOD flood silence. DELAY post-send delay or
baud switch. WAIT the restart wait (7.4). NOLINK the line is down (7.4). STD Standard mode,
which is limited mode and the mode after a denied or failed start-up download.

Until 17 Dec 2026 WAIT and NOLINK were one column, DOWN, "master starting, stopped or panel
unreachable", in which every command was refused.

| Request | S-CFG | S-CLD | IMAGE | M-DL | AFTER | FLOOD | DELAY | WAIT | NOLINK | STD |
|---|---|---|---|---|---|---|---|---|---|---|
| ACK | SEND | SEND | SEND | SEND, plain form | SEND | DROP (S11) | DEFER to the end of the delay with the spaced policy. SEND with the prompt policy. | DROP, as upstream with its port closed. SEND for the replies to a command that was written in this wait | SEND once the master has sent its first frame (D1-3.2.10). The reply to the probe is acknowledged (R-35) | SEND, plain form |
| IMG | DEFER to the release (8 s) | DEFER to the release (30 s) | SEND | DROP: the image is aborted outside a running mode | SEND | DROP | DEFER to the end | DROP | DROP | SEND |
| M-BAUD | DEFER to the release | DEFER to the release | DEFER to the end of the stream | NEVER: the command needs Powerlink mode | DEFER to the end of the hold | REFUSE (vis:332-369) | DEFER | NEVER | NEVER | NEVER |
| M-CMD | DEFER to the release (8 s at most), then the hold: at most 10 s after the session end, 18 s after the call, then SEND (S5) | The scheduler ends the cloud's session at once: it writes the 0F itself. Then the hold, at most 10 s, then SEND | SEND, whatever the frame class | REFUSE `busy` (vis:238-239) for one stay in the mode: about 10 s, at most 90 s. R-22, provisional | DEFER to the end of the hold, at most 10 s after the session end, then SEND | REFUSE `busy` (vis:235-236): 120 to 180 s. R-36, provisional | DEFER to the end (3 s at most) | SEND, with the state request that follows it. R-47, provisional | REFUSE `not_ready` | SEND: the frame carries the build's user code and needs no session (G-H04). Bypass is REFUSE until the start-up download has run (G-H03) |
| M-RST | DEFER to the release. The "reads downloading" kick is suppressed while a mode is held | DEFER to the release | SEND. The image is aborted | SEND: its own mode | The kick: DEFER to the end of the settle time, then only if the state still reads downloading. A restart: SEND | DROP: the queue is cleared, the restart follows the silence | DEFER | NEVER: the restart's own frames begin when the wait ends | SEND | SEND |
| M-ENR | DEFER to the release and then to the end of the hold. An ENROL written into a session would end it, and it carries 2.5 s of silence | The same | SEND. Image acknowledgements wait out its 2.5 s | NEVER: ENROL follows the download | DEFER to the end of the hold | DROP | DEFER | NEVER | NEVER | NEVER: ENROL follows a download or a warm restart, and both leave the master in Standard Plus |
| M-PROBE | NEVER: a start releases every mode before it probes | NEVER, same reason | SEND, as the A2 status request only. No B0 request while F4 frames arrive | NEVER | SEND: these are the state reads of step B6 | NEVER: the restart follows the silence | DEFER | NEVER: the probe begins when the wait ends | SEND: this is the state it runs in | NEVER: not starting |
| M-URG | DEFER to the release | DEFER to the release | SEND. Upstream holds only its periodic poll here (6.2) | DROP at entry: upstream clears the queue (seq:630-661) | SEND: the settle poll must go, it ends the hold | DROP | DEFER | SEND for the state request that follows a command. Otherwise NEVER: nothing is asked for in the wait | NEVER: not queued | SEND |
| M-POLL | DEFER to the release (S4) | DEFER to the release (S4) | DEFER to 15 s after the last F4 frame (D1-3.5.15) | DROP at entry | SEND. A busy answer re-queues the tag (mh:914-918) | DROP | DEFER | NEVER | NEVER | SEND |
| M-KA | DEFER. Not due in practice (D1-3.1.23) | DEFER to the release | SEND | NEVER: no keep-alive in download (seq:1215-1219) | SEND | DROP | DEFER | NEVER | NEVER | SEND |
| M-REST | DEFER to the release. Inside a session its triggers are the watchdog and a promotion to Powerlink, and both can wait | The same | SEND: neither RESTORE nor STATUS is a B0 frame | NEVER: upstream sends neither in download | DEFER to the end of the hold | DROP | DEFER | NEVER | NEVER | SEND, as STATUS |
| C-A2 | DEFER (cloud limit) | DEFER to the end of the cycle and its hold (cloud limit) | SEND | DROP: the cloud is paused | DEFER to the end of the hold (cloud limit) | DROP: paused | DEFER (cloud limit) | DROP: paused | DROP: paused | SEND |
| C-B0 | DEFER (cloud limit) | DEFER to the end of the cycle and its hold (cloud limit) | DEFER to 15 s after the last F4 frame (cloud limit). See R-21 | DROP | DEFER to the end of the hold (cloud limit) | DROP | DEFER (cloud limit) | DROP | DROP | SEND |
| C-IMG | DEFER (cloud limit) | DEFER to the end of the cycle and its hold (cloud limit) | SEND: the panel queues a second capture (seen live, note: IMAGES-EVENTS-PLAN.md section 0) | DROP | DEFER to the end of the hold (cloud limit) | DROP | DEFER (cloud limit) | DROP | DROP | SEND |
| C-ARM | DEFER (cloud limit) | DEFER to the end of the cycle and its hold (cloud limit). The panel drops an arm in installer programming, and a download session is the stronger case | SEND | DROP | DEFER to the end of the hold (cloud limit) | DROP | DEFER (cloud limit) | DROP | DROP | SEND: the frame carries the cloud's own code |
| C-WR | DEFER (cloud limit) | DEFER to the end of the cycle and its hold (cloud limit) | DEFER to 15 s after the last F4 frame (cloud limit) | DROP | DEFER to the end of the hold (cloud limit) | DROP | DEFER (cloud limit) | DROP | DROP | SEND |
| C-DL | DROP: the panel is not in the cloud's session (G-C20) | SEND: these are the cycle. Only they pass. A second 09 or 24 is DROP (G-N10) | DROP, same reason | DROP | DROP, same reason | DROP | DEFER (cloud limit) | DROP | DROP | DROP |
| G-RD | NEVER: the engine is in its own session | DEFER (config limit) | REFUSE: image on its way (G-K01i) | REFUSE (G-K01d) | DEFER to the end of the gap. Then, while the state reads installer inside the settle time, `kBusy` | REFUSE | DEFER (config limit) | REFUSE (G-K01c) | REFUSE (G-K01c) | REFUSE (G-K01e) |
| G-WR | NEVER, same reason | DEFER (config limit) | REFUSE (G-K01i) | REFUSE (G-K01d) | As G-RD | REFUSE | DEFER (config limit) | REFUSE (G-K01c) | REFUSE (G-K01c) | REFUSE (G-K01e) |

Every DEFER in the M-CMD row ends in SEND or in a timeout the caller is told about. No command is
dropped without a result.

**Two states have no column, because one sentence covers every row.**

- **Standard Plus** (after a download, while the master waits for the panel's keep-alive, and
  after the enrol limit of `boot-recovery.md` row R16). Every row is as on an idle line in
  Powerlink, with three differences: M-BAUD is NEVER, M-ENR falls due every `kEnrolRetryTicks`
  until the panel's first keep-alive, and the watchdog can expire and then sends M-REST (row
  R18). The cloud role and the config engine run.
- **Parked** (shutdown, OTA: `boot-recovery.md` section 7). A request from Home Assistant or
  the config engine is REFUSE. A cloud request and every frame of the master's own are DROP.
  Two things are still written: the 0F of a session that was open, and acknowledgements of
  panel frames, for at most `kParkWaitMs`. No image acknowledgement is written.

**When more than one column applies.** An image stream can begin during a session, in the
hold, in a delay and in Standard mode, and the states after a session overlap each other. Take
every cell that applies and use the most restrictive: NEVER and REFUSE first, then DROP, then
the DEFER that ends last, then PRE-EMPT, then SEND. So a Home Assistant arm that arrives while
a config session is open and a capture is streaming is deferred to the release and the hold
(S-CFG), not sent at once (IMAGE). One cell is an exception on purpose: for C-DL the S-CLD
cell wins over the IMAGE cell, because the panel is in the cloud's session and the cycle must
be allowed to end. The image acknowledgement then waits for the release.

The S-CLD column is a deliberate difference from `arbiter.py`, which writes every allowed cloud
request at once, whether or not the cloud is inside its own download cycle (arb:468-516). Here
only cycle requests pass while the cloud holds the mode. A cloud arm written into a download
session would be dropped by the panel for the same reason an arm is held after a session. Whether
the cloud ever sends anything else between its 09 and its 0F is not known. R-32.

### Matrix C: a mode is asked for while a mode or a line state is active

Rows: the mode request. "Not safe" means the decoded state is not positively disarmed and idle:
armed, alarm, exit or entry delay, unknown or stale. Every login is its own mode request: the
master asks once per login of a start.

| Mode request | Idle line | S-CFG | S-CLD | IMAGE | M-DL | AFTER | FLOOD | WAIT or NOLINK | STD | Not safe |
|---|---|---|---|---|---|---|---|---|---|---|
| Config session | GRANT when all conditions of 6.1 hold | NEVER: one engine operation at a time | DEFER (grant wait 15 s, then `kBusy`) | REFUSE (G-K01i) | REFUSE (G-K01d) | DEFER to the end of the gap. Installer reading inside the settle time: `kBusy` | REFUSE | REFUSE (G-K01c) | REFUSE (G-K01e) | REFUSE, final (G-K01f to G-K01h). Never retried |
| Cloud session (a 09 or 24 with no usable cache) | GRANT, same conditions | DEFER (cloud limit) | DROP unacknowledged: one login per session (G-N10). A resend of the 09 that opened the session, under the same message id, is not a second login: it is acknowledged again and not written (G-C11) | DROP unacknowledged | DROP: paused | DEFER (cloud limit). The cloud's resend after the gap gets through | DROP: paused | DROP: paused | DROP (R-14) | DROP unacknowledged (G-N10). See R-05 |
| Image stream (the panel starts sending) | ENTER | ENTER, acknowledgement deferred to the release | ENTER, acknowledgement deferred to the release | A header with another capture id closes the capture before it. The stream continues | NEVER entered: F4 outside a running mode is dropped and the image aborted once (D2 T27) | ENTER | Frames are reassembled, nothing is acknowledged | DROP: F4 outside a running mode | ENTER. After a restart while armed the master is in Standard mode, and an alarm then is the case captures exist for | ENTER: an alarm capture is the main case |
| Master download (each login of a start or restart) | GRANT under S3, the gap and the budget | DEFER to the release (8 s) | DEFER to the release (3 s idle, 30 s hard) | PRE-EMPT: the image is abandoned | NEVER: one master, and one login per stay | DEFER to the end of the gap | DEFER to the end of the silence | DEFER: a start asks for the mode only after its probe and its state read, with the line up | GRANT under the same conditions: this is how limited mode ends | REFUSE: limited mode, retry rule in `boot-recovery.md` section 3 |

Until 17 Dec 2026 the cell "Cloud session against S-CLD" was SEND ("a second login inside the
cloud's own cycle is a cycle request"), and "Image stream against DOWN or STD" was DROP, which
three other places contradicted.

### The cells that were hardest to settle

1. **M-CMD against S-CFG and AFTER.** An arm must not go into installer programming, where the
   panel drops it, and must not wait long. The rule is S5 as the Python has it: wait for the
   release and the hold, at most 10 s after the session end, then send whatever the state reads.
2. **M-CMD against a cloud request in the slot.** Pre-empt, but only once the cloud request has
   its panel ACK, or after 500 ms. Writing the arm at once, as upstream would, makes the panel ACK
   ambiguous: the cloud's ACK could be read as the arm's. One late-ACK case is left (5.3).
3. **M-RST against S-CFG and S-CLD.** Upstream's kick is what ends foreign sessions today. It must
   be suppressed for sessions the firmware owns and kept for sessions nobody owns.
4. **IMG against S-CFG and S-CLD.** A capture can start while a session is open. The image is
   reassembled at once and acknowledged late. The bound is the mode's watchdog: 8 s for a config
   session, well under the panel's 37 s resend. For a cloud holder it is 30 s, which leaves
   7 s, less the 100 ms delay and the two-step acknowledgement. If hardware shows that is too
   tight, lower `kCloudSessionMaxHoldMs`.
5. **ACK against DELAY and FLOOD.** Parity says no ACK for up to 3 s. Flood recovery says no ACK
   for up to 180 s. Both are upstream behaviour with no panel evidence.
6. **Cloud session against "not safe" and against IMAGE.** Refusing the cloud's login makes it
   resend every 10 s and hang up after about 60 s. Passing it on sends a login to an armed panel.
   R-05.
7. **C-B0 against IMAGE.** Holding B0 reads protects the stream. Holding every cloud request
   would starve the cloud for a whole capture. R-21.
8. **M-CMD against M-DL.** Upstream refuses. The alternative is to end the download and send:
   EXIT, the hold, the command, and a new login later. R-22, now open for a decision.
9. **M-CMD against WAIT.** Upstream cannot send: its port is closed. The firmware can, and a
   disarm in an entry delay must not wait 110 s for a restart. R-47.
10. **M-URG against IMAGE.** Upstream answers the panel's "ask me" pushes during a stream and
    holds only its own periodic poll. Copying that keeps parity and keeps the decoded state
    fresh in an alarm. If one B0 request does break a stream on this panel, this cell is where
    it shows. R-21, unknown U11.

## 12. Scenarios

Each scenario is a script on virtual time against the strict mock panel and, where the cloud is
involved, the mock cloud. It lives in `tests/scenarios/ls_NN_<name>.jsonl` (`cl_NN_<name>.jsonl`
for the cloud role scenarios) in the trace format of `docs/design/README.md`. None of these
files exists yet, and neither does the runner that would drive them: both are entry conditions
of Phase 3 (`plan-amendments-phase1.md`). The "specification" column gives the Python tests whose assertions the
scenario must restate, by the ids of `arbiter-manager-triage.md` section 10. "Replaces" marks a
test of a mechanism that is dropped (`busy`, `hold`, stealth): what it asserted about the line
still holds and the scenario shows it. Where there is no
Python test the source of the rule is given.

| Id | Scenario | Specification |
|---|---|---|
| LS-01 | One request in flight. A cloud A2 is written, the panel's ACK is relayed in canonical form, the A5 goes to the cloud and to the master's decoder. With no panel ACK a synthetic one goes first. An access denied goes to the request's owner only. | upl-01, arb-02, arb-07, arb-08, arb-22, arb-29; tests/panel_config/test_transport.py (`expect` and `send` tests) |
| LS-02 | Matching by owner. B0 replies reach the cloud only for the indexes, tables and sub-commands its request listed. An invalid-command reply and chunked pages count. | arb-12, arb-13, arb-14, arb-21, arb-23, arb-48, arb-51, arb-52 |
| LS-03 | Queue bound. Thirty cloud reads in a burst: one written, two queued, the rest dropped unacknowledged. Each ACK follows its write. | arb-16 |
| LS-04 | Stale request. A cloud request that cannot be admitted for 10 s is dropped unacknowledged, and nothing of it is written later. | arb-19, arb-61, arb-67 |
| LS-05 | Home Assistant first. A Home Assistant arm and a cloud arm are queued together: the first is written first. A cloud read does not wait for anything but the slot. | arb-65, arb-66 |
| LS-06 | Pre-emption. A Home Assistant arm arrives while a cloud A2 is in the slot. The arm is written after the panel's ACK of the A2, or 500 ms after the A2 if no ACK comes. The late A5 still reaches the cloud. The ACK of the A2 is relayed to the cloud and is not taken as the arm's. | section 5.3 (no Python test) |
| LS-07 | Late reply. A config read times out. Its reply arrives 1.2 s later. It is claimed, not given to the cloud request now in the slot, and not treated as a download nobody owns. A frame after the grace is unsolicited. | arb-69, upl-07 |
| LS-08 | Session grant. No login before 1.0 s of quiet. No login within 10 s of the last session end. A session-less request right after a session waits out the gap. No grant while a cloud request is in the slot or waits for admission. | prod-05, prod-14, eng-69, eng-70; replaces arb-54; tests/panel_config/test_transport.py (`wait_idle` tests) |
| LS-09 | Session exclusivity. During a config session the master's poll and keep-alive, a cloud request and a second config operation are all kept off the wire. Acknowledgements are written. The mock panel ends a session when anything else talks, so a leak fails the read. | eng-06, eng-60; replaces mgr-25, mgr-44 |
| LS-10 | Session release on every path: success, no 3C, denied, retry, no reply, cancel at every step, destruction. Exactly one 0F per 09, never a 09 while a session is open. | eng-14, eng-15, eng-63, eng-19; the cancel sweep of spike E |
| LS-11 | Hold after a session. A Home Assistant arm asked for during a config session is written only after the panel reads normal again. It is written at the 10 s cap even if the panel still reads installer. A session-less request causes no hold. | mgr-37, mgr-38, mgr-48 |
| LS-12 | Settle. Installer mode reported late after the firmware's own session is a retryable busy. A second operation straight after the first waits it out. After 30 s the refusal is final. Armed is final at once and nothing is sent. | mgr-11, mgr-12, mgr-13, mgr-14, eng-62, eng-68 |
| LS-13 | The settle wait holds nothing. No slot and no mode is held while waiting. It ends at once on park. | mgr-31, mgr-32, eng-70 |
| LS-14 | Cloud during a config session. Cloud requests stay queued and unacknowledged, are written after the release, and are dropped if they are 10 s old by then. | arb-60, arb-61; replaces arb-53, mgr-43 |
| LS-15 | Session held by the cloud. A real 09, 3E, 0F cycle: the 3C and the 3F go to the cloud, a 25 does not, the master's poll and the cloud's own A2 wait. The mode ends at the 0F. Without a 0F it ends 3 s after the last cycle request and the scheduler writes the 0F. A Home Assistant arm ends it at once. | arb-33, arb-43; replaces arb-56, arb-58 |
| LS-16 | A cycle from the cache takes no mode and no token. A config session can run in the middle of it. | arb-30, arb-57 |
| LS-17 | Image acknowledgement. F4-07 goes 100 ms after the last data frame, F4-10 when the panel acknowledges or after 1.5 s. Nothing is acknowledged before the image is complete. Raw F4 never reaches the cloud. Nothing but ACKs is written between the two. | arb-24, arb-25, arb-26 |
| LS-18 | Image stream holds the periodic B0 poll. The master's poll, a cloud B0 read and a config read wait or are refused until 15 s after the last F4 frame. A Home Assistant arm, a siren command (a B0 frame), the state request after a command and a cloud A2 pass. | D1-3.5.15, mgr:263-264; replaces arb-55 |
| LS-19 | A capture nobody asked for is reassembled and acknowledged. | G0 section 2; replaces arb-27 |
| LS-20 | Master download. The cloud link is paused from the first login to the running mode plus 2 s. Cloud requests are dropped unacknowledged. Config requests are refused, and a Home Assistant command is refused with `busy` for the stay in the mode and accepted before it and after it. One login per stay. No image acknowledgement. | upl-12, arb-44, arb-45; replaces arb-32, upl-11 |
| LS-21 | Flood silence. After the flood test passes, not one byte is written for at least 120 s, whatever the panel sends. The queue is empty afterwards. Settled end: the master restarts in the same tick (MO-20: login 5 s after the silence). Not settled: it restarts after the restart wait, and a command in that wait is written. A command inside the silence is refused with `busy`. No flood silence starts in Standard mode. | D1 4.11, MO-20 (no Python test covers it) |
| LS-22 | Post-send delay. After the master's EXIT nothing is written for 1.5 s. With the spaced policy a panel frame in that time is acknowledged late. With the prompt policy it is acknowledged at once. | spike C section 6 |
| LS-23 | Spaced ACK policy. A burst of seven B0 replies is acknowledged over 0.9 s. An arm overtakes the waiting ACKs. | spike C section 6 (oracle transcript) |
| LS-24 | Prompt ACK policy. Every frame that needs an ACK gets exactly one, at once, and the caller's next frame leaves after it. The no-ACK classes get none. Bytes that form no frame get none. A known type that arrives at its length with a bad checksum is acknowledged (section 2, step 2, ruling R-33), which changes the expectation of `test_garbage_is_not_acked` on purpose. | tests/panel_config/test_transport.py (`test_every_non_ack_frame_is_acked_exactly_once`, `test_frames_ha_does_not_ack_are_never_acked`, `test_ack_goes_out_before_the_callers_next_frame`, and `test_garbage_is_not_acked` as changed) |
| LS-25 | Login budget. Tokens run out: the next automatic session is refused with the budget reason, a person's request still passes until its reserve, the master still passes. The count survives a restart. A corrupt record reads as empty. | section 8 (no Python test); mgr-08 for the config share |
| LS-26 | A session nobody owns. The panel reads downloading with no mode held and the settle time over: the master's kick runs after 5 ticks. With a mode held it does not. | D1 4.10 |
| LS-27 | Mode watchdog. A holder that does not release within 8 s is released by the scheduler, the 0F is written, and its expect fails with a timeout. | section 6.1 |
| LS-28 | Privacy. A reply to a config read is not forwarded, on time or late. A settings reply with a sensitive index is forwarded when the cloud's own request listed that index, and not otherwise. The master's start-up download never reaches the cloud. The unsolicited table is closed while the config engine holds anything. | arb-49, arb-50, arb-62 |
| LS-29 | The ACK between F4-07 and F4-10. A keep-alive falls due in between: it waits. The panel's ACK releases F4-10, not the keep-alive's reply handling. | section 2 |
| LS-30 | The stall test, gate of Phase 1. The mock cloud stalls TLS for 5 s and for 15 s while the mock panel streams an image at 38,400 baud: zero dropped bytes, image acknowledgement on time. | plan, Phase 1 |
| LS-31 | Overflow. The master's queue is filled: the documented frame is dropped, no ACK and no command is lost, a third command is refused. | section 4.3 |
| LS-32 | An arm is never behind more than one config attempt. An operation that needs four attempts: an arm queued during attempt 1 is on the wire before attempt 2 logs in. The waits between attempts hold nothing. | eng-61, mgr-37 |
| LS-33 | State freshness. A stale state makes the scheduler poll the master first. An unknown state refuses. | mgr-16; replaces mgr-23 |
| LS-34 | Baud switch. Nothing is written from the baud command to the end of its 2.5 s. The port changes 650 ms after the write of the command, inside the window of `parity.md` T17, and only when the port reports its transmitter idle. A `set_baud` asked for while bytes are still leaving is refused and tried again. | D1 6.3, `core-contracts.md` section 7 |
| LS-35 | Reply timeout by owner. A cloud timeout and a config timeout do not make the master send RESTORE. A master timeout does. | D1-3.1.9 |
| LS-36 | Admit rule. A cloud request that arrives while a panel frame is partly received is not written until the frame is complete and 300 ms have passed. | arb-18 |
| LS-37 | ACK burst. In Standard mode the first poll is answered by 20 B0 frames inside 0.3 s. With the spaced policy every one is acknowledged, none is dropped from the ring, and the diagnostic count stays 0. | section 4.3; MO-44 at 61.0 s |
| LS-38 | Two columns at once. A config session is open, the panel starts a capture, a Home Assistant arm arrives. The arm waits for the release and the hold and is then written. The image acknowledgement is written after the release. | section 11, the precedence rule |
| LS-39 | ENROL against a session. In Standard Plus the enrol timer falls due one second into a config session. The ENROL is written after the release and the hold, the session reads its reply, and no silence falls inside the session. | matrix B, row M-ENR; `boot-recovery.md` row R16 |
| LS-40 | "Ask me" during a capture. The panel pushes an ask-me frame while it streams an image. The read it asks for is written within 600 ms, and the periodic poll is still held. | matrix B, row M-URG; MO-07 and MO-23 for the 600 ms |
| LS-41 | The kick starts the gap. The panel reads installer with no mode held. The kick writes EXIT. A config job that is waiting gets its login no sooner than 10 s after that EXIT. The same after a keypad user leaves the installer menu. | section 7.1; `parity.md` F3, MO-14 |
| LS-42 | A command in the restart wait. PowerLink is lost while the panel is in an entry delay. A disarm from Home Assistant 30 s into the wait is written at once and its reply is acknowledged. Without a command not one byte is written in the wait. | section 7.4; MO-19 for the silent case |
| LS-43 | A late access denied after a pre-emption. The mock denies a cloud arm 600 ms late, after a Home Assistant disarm has pre-empted it. `Code mismatch` stays off. | section 2 |
| LS-44 | A second cloud login inside the cloud's own session is dropped unacknowledged, and the session is not disturbed. A resend of the opening 09 under the same message id is acknowledged again and not written. | matrix C; G-N10 |

Cloud role scenarios that the triage refers to. They belong to Phase 4 and are listed here so the
ids resolve.

| Id | Scenario | Specification |
|---|---|---|
| CL-01 | Connect, HELLO first, message ids from the stored mark. | upl-01 |
| CL-02 | Resends: in flight, queued, remembered, and an unanswered read. | upl-04, upl-05, arb-17 |
| CL-03 | Cloud link lost: the queued request is never acknowledged. | upl-06 |
| CL-04 | Download cache: served after one real cycle, a miss falls back on the next cycle, any panel change expires it, the master's own download does not. The cache is redesigned in Phase 4 (R-34), so these are the properties the new design keeps. One case is added that the Python fails: after a probe (09, 0F) the next cycle's read (3E) reaches the panel or is answered, and is never dropped (`mock-cloud.md` section 14, item 1). | arb-30, arb-31, arb-46, arb-63, arb-64, mgr-45, mgr-46, mgr-47 |
| CL-05 | ACK matching, resend after 5 s, close after the third try. | ses-01, ses-02, upl-10 |
| CL-06 | The cloud's disconnect: acknowledged, closed, redial after 10 s. Backoff rules. | upl-09, ses-12, ses-13, ses-14 |
| CL-07 | Pause and resume with the master's state. Flapping does not bypass the backoff. | ses-07, ses-08, ses-09, ses-10, upl-18 |
| CL-08 | Receive watchdog and idle HELLO. | upl-16, upl-17 |
| CL-09 | Keep-alive: the request bytes, the interval, failure counting. Two pauses, two rules. While the 5001 link is paused because the master is starting or downloading, the keep-alive runs (ka-13). While the panel is unreachable it stops, so that the app shows the panel offline (R-15, settled by default). | ka-05, ka-07, ka-08, ka-09, ka-13 as changed by R-15 |
| CL-10 | Dry run. | arb-15, upl-03 |
| CL-11 | The unsolicited table. | arb-10, arb-11, upl-08 |

## 13. Interface, names only

No code is fixed here. These are the calls the other components need, so that their designs can
refer to them.

| Call | Used by | Notes |
|---|---|---|
| `submit(owner, origin, cls, frame, matcher, timeouts)` returns a ticket or a `Status` | every owner | Never completes inside the call. Completion is an event delivered between steps. |
| `cancel(ticket)` | every owner | Moves a written request to a grace entry. Removes a queued one. |
| `request_session(holder)` returns a ticket; grant or failure comes as an event | config engine, cloud role | The engine awaits the grant in a coroutine. |
| `release_session()` | `SessionScope` destructor, cloud role, scheduler | Synchronous, cannot fail (6.1). |
| `request_master_download()`, `release_master_download()` | master sequencer | Same primitive underneath. |
| `expect(matcher, timeout)` | config engine | Frame-level. The matched frame is copied once and stays valid until the next `expect` (spike E, contract 2). |
| `on_state(state, decoded_at)` | master, to the scheduler | Feeds S3, the hold and the settle. |
| `on_master_mode(mode)` | master, to the scheduler | Feeds section 7.4 and the cloud pause. |
| `on_panel_changed()` | scheduler, to the cloud role and the master | After any write or session: expires the download cache (AR-41), and makes the master re-read its zone data (MG-58). |
| `park()` | adapter (shutdown, OTA) | Section 6.1, last rows. |

Two of these do not exist in the core yet and are entry conditions of Phase 5
(`plan-amendments-phase1.md` section D): the frame-level `expect`, and a way to run one
engine operation after another. Today two operations in the `OpTable` run side by side
(`core-contracts.md`, Deviations item 5). Every matrix cell that says "NEVER: the engine makes
one attempt at a time" rests on the second.

## 14. Unverified until hardware

Additions to the register of G0 section 4 that come from this design:

- Whether the panel needs the 300 ms quiet receive time before a cloud or config request (X-1).
- Whether a command written one minimum gap after a prompt ACK is accepted (X-5, R-01).
- Whether the 10 s gap and the hold are still the right lengths when the same process sends the
  0F and the next frame.
- What the panel does with a session when the master it belongs to goes silent for 8 s.
- Whether an image acknowledgement that is late by a whole session (up to 8 s) is accepted.
- Whether the panel tolerates no ACK at all for 120 to 180 s without leaving powerlink.
- Whether a flash write of the login budget on the loop thread loses UART bytes. A receive
  overflow cannot be observed on the ESP32 (`core-contracts.md`, Deviations item 15). One
  burst of lost bytes can read as five checksum faults, and five in 600 s restart the master
  (`boot-recovery.md` row R20).
- Whether this panel takes a command from a master that is silent in its restart wait (R-47).
- Whether one B0 request during an image stream breaks the stream (R-21, U11). The firmware
  now sends the reads the panel asks for, as upstream does.
- Whether a healthy panel is ever silent for 60 s while its master keeps asking (R-48).
- What the panel does with a master that leaves download mode after each failed login and
  comes back 10 s later, where upstream logs in again after 4 s.

## Changed in consolidation

End of Phase 1, 17 Dec 2026. No matrix cell, scenario id or interface name was changed.

| Where | Before | Now | Why |
|---|---|---|---|
| Section 2 | "There is one frame reader" with pyvisonic's accept set, stated as settled | the same, marked provisional under R-33 | the vector package found that the reference's readers accept different input, and the cloud gate's vectors come from another reader than the one named here |
| Section 3 | nothing on the probe | the probe's reply is acknowledged (R-35), and the last-write time survives the hand-over | `parity.md` F1 and F2 |
| Section 7.2 | nothing on the alive rule | a row for the 100 s alive rule and R-36 | `parity.md` F4 |
| Section 7.3, LS-34 | the port is reconfigured "0.6 s after the command was written" | 0.6 s after the command has left the UART. 650 ms from the write call in the oracle | erratum E-08 |
| Section 8, persistence | when the record is written | also where in the line's life the flash write may happen, and the one case that is still open (R-44) | `core-contracts.md` says a sync is over the 20 ms budget and must not fall inside a session or an image stream |
| Section 12 | file names for `ls_` only | adds `cl_`, and says no such file and no runner exists yet | the oracle package's report |
| CL-04 | the cache as in the Python | the properties to keep, plus the read-after-probe case | R-34 |
| Section 14 | six items | one more: flash writes and UART loss | the core package's report |
| Section 7.3 | six post-send delays | a seventh: 1.0 s after the siren trigger | erratum E-10: the command is PORT, gated, so its delay comes back |

### After the design answers, 17 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| Matrix B, row M-CMD, column STD | "REFUSE: no user code is held (G-H04)" | SEND. Bypass is still refused until the download has run | R-03 answered: the user code is a build secret, so a code is always held |
| Section 7.4 | "In Standard mode (no user code held)" | "In Standard mode (limited mode, or after a denied login: no start-up download has run)" | R-03 |
| Section 9, second statement | "Code-bearing replies never reach the cloud. The cloud matcher refuses any B0 settings or table record whose index is sensitive, whether or not the cloud asked for it (S6, R-06). A cloud EEPROM read of a sensitive range is refused before it is written" | a code-bearing reply reaches the cloud only as the answer to the cloud's own request. The matcher is the Python's | R-06 answered B |
| Section 9, first statement | "Nothing the config engine causes is forwarded to the cloud" | the master is named too | with R-06 answered B, this statement is what keeps the master's download private |
| Section 5.2, cloud matcher. LS-28 | "(G-C13, G-N09)". "not forwarded even when the cloud asked for it ... arb-50 with the changed expectation" | "(G-C13)". Forwarded when the cloud asked. arb-50 as the Python has it | R-06 |
| Status paragraph | every named ruling provisional | three are: R-33, R-36, R-44 | the design questions were answered |

### After the closure packages, 17 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| Section 5, queue table, master URGENT and NORMAL | "The periodic poll and the watchdog recover" | the periodic poll recovers. The watchdog only outside PowerLink | erratum E-13 in `reachability-crosscheck.md`: in PowerLink the watchdog cannot expire |

Nothing else in this file leans on the watchdog or on the 240 s silence rule. Section 2, step 3
still feeds the three link counters, whoever caused the frame (R-16).

## 15. The review's sequences, walked through this file

The design review of 17 Dec 2026 (`docs/reviews/phase1/design.md`, section 3) gave fourteen
sequences that ended in something bad, each with the cell or rule that allowed it. It withdrew
one itself (S-13). This is where each of the thirteen stands now.

| Id | Sequence, in short | Now | The rule that stops it, or why it is accepted |
|---|---|---|---|
| S-1 | PowerLink lost while armed. The owner comes home 30 s later. The disarm from Home Assistant is refused for about 110 s and the alarm sounds | Stopped | Section 7.4 and matrix B, column WAIT: the line stays up in the restart wait and the disarm is written at once. Provisional under R-47. Scenario LS-42 |
| S-2 | The firmware resets during an entry delay. The disarm is refused until the boot reaches its S3 decision | Stopped, with a stated remainder | `boot-recovery.md` section 2b: a command is accepted from the first decoded state (step B4), about 1 s after the UART opens, and is deferred at most 3 s by the EXIT and STOP of step B5. What is left is not the firmware's: the boot of the ESP32 and the time Home Assistant takes to reconnect. With a blank store the API opens at the S3 decision, about 14 s. Scenario BR-30 |
| S-3 | Many detectors trip, flood silence starts, the disarm is refused for up to 5 minutes | Partly stopped, the rest accepted | The lock-out is now the silence only, 120 to 180 s (section 7.2): afterwards the line is up and a command is written, in the restart wait too. The silence itself is copied from upstream and is what runs today. Whether a command may end it is open for a decision (R-36). The keypad and keyfobs are not affected |
| S-4 | An arm 1 s after a config session, while the panel stays in installer programming for 12 s. It is written at 10 s, the panel drops it, the caller is told it was sent | Accepted | It is safety rule S5 as the plan has it, and what runs today (`tests/panel_config/test_manager.py:800-835`). Answering `busy` at the cap would trade a rare lost arm for an arm that is refused whenever the panel settles slowly. Two things make the loss visible: the state request that follows every command, and the arm script of the Home Assistant package (`ha-migration-map.md` piece P15), which checks the state and alerts |
| S-5 | The start-up download stalls and upstream logs in again every 4 s. Meanwhile the panel is armed with a keyfob. Logins 6 to 10 go to an armed panel | Stopped | Section 6.3 and gate G-N04: one login per stay in the mode, and every login passes S3 on a fresh state. Scenario BR-28 |
| S-6 | A second cloud login inside the cloud's own session is not checked against S3 | Stopped | Matrix C, cloud session against S-CLD: DROP. One login per session. Scenario LS-44 |
| S-7 | In Standard Plus the enrol timer fires one second into a config session and the ENROL ends the session | Stopped | Matrix B, row M-ENR, column S-CFG: deferred to the release and the hold. Scenario LS-39 |
| S-8 | The kick ends an installer session. 5 s later a config job logs in inside the panel's refusal window and loses a token | Stopped | Section 7.1: every EXIT the firmware writes, and every decoded change from installer or downloading to normal, stamps the session end. Scenario LS-41 |
| S-9 | The start-up download fails ten times. The firmware retries at once, empties the bucket, then spends each new token on a login that cannot finish | Stopped | Section 8: a start makes at most `kStartLoginMax` logins, begins only with 2 tokens, and counts its failed logins across a wait for tokens. `boot-recovery.md` section 6: after `kStartLoginMax` failed logins the next start comes after `kStartFailedRetryMs` (1 h), then every `kStartFaultRetryMs` (24 h). Scenario BR-29 |
| S-10 | The first poll of limited mode brings 20 replies and 10 acknowledgements fall out of a ring of 8 | Stopped | Section 4.3: `kAckRingCap` is 32, sized from the traces, with a trace check in `make test`. Scenario LS-37 |
| S-11 | A config session is open, a capture starts, an arm arrives: one cell says defer, another says send | Stopped | Section 11, "When more than one column applies": the most restrictive cell wins, so the arm is deferred. Scenario LS-38 |
| S-12 | The panel's refusal of a pre-empted cloud arm arrives after a Home Assistant disarm is on the wire. The disarm reports `denied` and `Code mismatch` goes on | Guarded, the rest accepted | Section 2: `Code mismatch` is not turned on by a refusal that follows a pre-emption within `kLateReplyGraceMs`. The command can still end `denied` wrongly. That is accepted: it is not evidenced (the mock refuses within 24 ms, MO-45), and the state request that follows shows what the panel did. Scenario LS-43 |
| S-14 | A 20 minute alarm capture. The panel's "ask me" pushes go unanswered until 15 s after the last picture | Stopped | Section 6.2 and matrix B, row M-URG, column IMAGE: SEND, as upstream. Only the periodic poll is held. Scenario LS-40 |

### Changed after the Phase 1 review, 18 Dec 2026

Five adversarial reviews (`docs/reviews/phase1/`). No scenario id or interface name was
changed. Scenarios LS-37 to LS-44 are new. The old value of every changed rule is below.

| Where | Before | Now | Why |
|---|---|---|---|
| Section 2, step 2 | a known type that fails its checksum is acknowledged, stated as settled | the same, provisional: the damaged-frame ruling | design review, finding 13. LS-24's specification said the opposite |
| Section 2, access denied | no guard | `Code mismatch` is not set after a pre-emption | design review, finding 12 |
| Section 3 | nothing on causality | an acknowledgement never precedes its frame and never exceeds what is owed. The judge's rule is open in `parity.md` | harness review, finding M3 |
| Section 4.1, class 2 | "EXIT, STOP, INIT and the logins while the master is starting" | EXIT, STOP, INIT and PANEL_DETAILS. DOWNLOAD_DL is not lifted | design review, finding 20: `py_visonic_protocol_base.py:360-369` |
| Section 4.1, class 1 | no ENROL | ENROL is class 1, as upstream sends it | `py_visonic_sequencer.py:524` |
| Section 4.3, ACK ring | 8 | `kAckRingCap`, 32 | design review, finding 5: 18 owed at once in five traces |
| Section 6 | "Three modes. At most one is held at a time" | two modes have a holder. The image stream is a line state. One login per stay in a mode | design review, blocker 1 and finding 9 |
| Section 6.1, condition 6 | the gap runs from the end of a holder's session and from the boot EXIT | also from any EXIT the firmware writes and from a decoded return to normal | design review, finding 15 |
| Section 6.2 | "B0 requests of every owner" are held | the periodic poll, the deferred state read, cloud B0 and config. The reads the panel asks for and every command are sent | design review, finding 7: `py_visonic_sequencer.py:1510-1526`, `py_visonic_message_b0_chunk.py:844-861` |
| Section 6.3 | "Inside the mode the upstream sequence runs unchanged, its two logins included". Commands "refused", no bound | one login per stay, S3 before each. Refused with `busy` for about 10 s, at most 90 s | design review, blockers 1 and 2 |
| Section 7.1 | the gap from a holder's session end. The settle poll is a B0 request | three things stamp the session end. The poll alternates with the A2 status request. 18 s from the call | design review, findings 15, 19 and 32 |
| Section 7.2 | "End: after 120 s ... at 180 s otherwise. Then the master restarts" | both ends, each with its restart. PowerLink only. What a person sees | design review, finding 6 |
| Section 7.3 | the port is reconfigured "0.6 s after the command has left the UART" | 650 ms after the write, and only when the transmitter is idle | design review, finding 21. Core review, finding 7 |
| Section 7.4 | "Master not running": cloud paused, config refused. Matrix B refused every command in DOWN | line up, line down, the restart wait, the command readiness rule, the quiet-panel detector | design review, blocker 2 and finding 11 |
| Section 8, who may spend | the master "whenever a token is left" | a start begins with 2 tokens, makes at most `kStartLoginMax` logins, and counts failed logins across waits | design review, finding 4 |
| Section 8, persistence | one case open under R-44 | settled: every login is written for at a grant | one login per stay removes the case |
| Section 8, blank or corrupt | "Never written at all (a new device): a full bucket. Corrupt: an empty bucket" | the same intent, made true on the real store by the record `store_mark`: a budget that is missing while the mark is there was lost, and is empty | core review, finding 8 |
| Section 9 | the cloud is sent what it asks for, with no flag | with `cloud.allow_code_reads` on. Off: acknowledged, no data | security review, finding B1 |
| Section 10, cloud link lost | nothing on captures | the capture tag and table survive | design review, finding 14 |
| Section 11, rows | 16 request rows. RESTORE and STATUS in the row M-KA | 19: M-ENR, M-PROBE and M-REST added | design review, finding 9 |
| Section 11, columns | DOWN ("master starting, stopped or panel unreachable") | WAIT and NOLINK. Standard Plus and parked are stated in words. AFTER cells name the gap, the hold or the settle time | the same |
| Section 11 | no rule for two columns at once | the most restrictive cell wins, with one exception | the same |
| Matrix B, M-CMD | DOWN: "REFUSE: no connection" | WAIT: SEND. NOLINK: REFUSE `not_ready` | design review, blocker 2 |
| Matrix B, M-URG and IMAGE | DEFER to 15 s after the last F4 frame | SEND | design review, finding 7 |
| Matrix C, cloud session and S-CLD | "SEND: a second login inside the cloud's own cycle is a cycle request" | DROP | design review, blocker 1 |
| Matrix C, image stream | "DOWN or STD: DROP" | STD: ENTER. WAIT or NOLINK: DROP | design review, finding 8 |
| Hardest cells, item 4 | "well under the panel's 37 s resend" | 8 s for config, 30 s for a cloud holder, which leaves 7 s | design review, finding 33 |
| LS-18, LS-20, LS-21, LS-24, LS-34, CL-09 | as before | reworded to the rules above | design review, findings 6, 7, 13, 21 and 30 |
| Section 13 | no word on what the core lacks | `expect` and one operation at a time are Phase 5 entry conditions | design review, finding 22 |

### Changed after the re-review, 18 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| Section 2, the reader | "Provisional: the master's reader", R-33 open | pyvisonic's reader, settled by R-33, with the image acknowledgements as fixed 13-byte frames in observer mode, an unknown F4 sub-type dropped, and option D at the cloud gate | the re-review: R-33 is the Phase 2 entry condition, and the three-way differential now exists |
| Section 2, step 2, and LS-24 | a damaged known frame acknowledged, provisionally, "settled in `parity.md`", while `parity.md` D19 said the opposite | acknowledged, as runs live, by R-33 and D19 alike; unverified until the bench capture | re-review, design finding 13 |
| Status paragraph | R-33 among the provisional rulings | not among them | R-33 settled |
