# What the bench captures must answer

Sources: capture inventory G sections 3, 7 and 8 (G), report D2
section 11 (D2), and the "unverified until hardware" register and section 2 of
the G0 go/no-go (G0).

Sessions are the four in `README.md` section 7: S1 cold start, S2 alarm cycle, S3 camera, S4 the
master goes away. "Tag" is the start of the line in the `decode.py` summary that shows the answer.
`<N>` stands for a number, `<class>` for a frame class such as `a5-04`.

Two limits apply to every answer below.

- The captures show what a **genuine module** and the **spare panel** do. They do not show that
  the port's own choices work. A figure such as an acknowledgement delay is evidence for a
  choice, not a test of it.
- The spare panel is not the live panel. Its model and firmware are in the capture (the `3c`
  panel info frame, tag `[frames.P>M.3c]`, bytes with `--payload`). Note them with every answer.

## A. Start-up, enrol and the serial rate

| # | Question | From | Session | Tag |
|---|---|---|---|---|
| A1 | At which rate does the panel talk after power-on? At which does the module start? | G 3, G 7.1, G0 register | S1 | `[q.first.P>M]`, `[q.first.M>P]`, `[baud.A]`, `[baud.B]` |
| A2 | Does the rate move to 38400? Who starts it, with which frame, and how long is the link quiet across the switch? | G 7.1, G0 register (never run on this panel) | S1 | `[baud.command]`, `[baud.switch.A]`, `[baud.switch.B]` |
| A3 | Does a master probe at both rates when the panel does not answer (the unreadable slow bursts of the July tap)? | G 1b (J2) | S1, S4 after `module plugged` | `[baud.A]` (the rate going back and forth), `[baud.switch.A]` |
| A4 | What is a successful enrol exchange, frame by frame? | G 3 (no successful enrol anywhere) | S1 | `[marker.<N>.frame]` after `panel power on`, `[frames.M>P.ab-0a]`, `[frames.P>M.ab-0a]`, `[reply.M>P.ab-0a]` |
| A5 | Does the genuine module open a download session and read the panel's settings memory at start? How much, and how fast? | G 7.1, G0 section 2 (EPROM download is the only start path) | S1 | `[frames.M>P.24]`, `[frames.M>P.3e]`, `[frames.P>M.3f]`, `[q.eprom]`, `[reply.M>P.3e]` |
| A6 | Does the module set the panel clock at start? | G0 section 2 (time sync split) | S1 | `[frames.M>P.46]`, `[frames.M>P.ab-01]` |
| A7 | How long from power-on to steady state? | G0 register (cold start) | S1 | time between `[marker.<N>]` `panel power on` and `link up` |
| A8 | How does a module start against a panel that is already running? | G0 section 2 (boot must assume any panel state) | S4a, after `module plugged` | `[marker.<N>.frame]` |

## B. Steady state, acknowledgements and pacing

| # | Question | From | Session | Tag |
|---|---|---|---|---|
| B1 | Which checksum form does a genuine master send, per class? | G 8.5, G0 section 2 | S1 | `[frames.M>P.<class>]` (the `checksum:` part) |
| B2 | Which forms does the panel send to a genuine master? | G 8.5 | S1 | `[frames.P>M.<class>]` |
| B3 | How promptly does a genuine master acknowledge, per class? Which classes does it not acknowledge? Does it acknowledge a panel frame that arrives whole with a bad checksum? (Ruling R-33 says yes, as pyvisonic does; it is unverified until this answer. Look for a `CS_BAD` panel frame followed by a master `02`.) | G0 section 2, G0 register (ACK timing), ruling R-33 | S1, S2 | `[ack.P>M.<class>]`, `[frames.P>M.<class>]` (the `checksum:` part) |
| B4 | How promptly does the panel acknowledge a master's frames? | G0 register (every panel-facing delay) | S1, S2 | `[ack.M>P.<class>]` |
| B5 | How soon after a panel frame does a genuine master speak, and the other way round? Do frames ever overlap? | G0 register, plan (contention matrix) | S1 to S3 | `[gap.M>P.turn]`, `[gap.P>M.turn]`, `[gap.overlap]` |
| B6 | Keep-alive and poll cadence of a genuine master | G 4 (J1 medians only), plan (timers) | S1 | `[cadence.M>P.ab-03]`, `[cadence.M>P.a2]`, `[cadence.M>P.b0-01-6a]` |
| B7 | Request to reply times: status, B0 reads, settings memory | G0 register | S1, S2 | `[reply.M>P.<class>]`, `[reply.b0.<cmd>]` |
| B8 | Does either side pause inside a frame? (The frame reader gives a part frame 2 s.) | D2 7.1 F2 | all | `[frames.inner-gap]` |
| B9 | Does a reader with fixed lengths frame every master-side frame, including `f4 07` and `f4 10`? | G 8.5 | S3 | `[frames.M>P.f4-07]`, `[frames.M>P.f4-10]`, `[unframed]` |
| B10 | Does the panel send B0 24 with chunk length 21, 28 or 29? | D2 11.1 | S1, S2 | `[q.b0-24]` |
| B11 | Which subtypes does the panel list in its ASK_ME messages (13, 3B, 4B, 22, 0F)? | D2 11.2 | S1, S2 | `[q.ask-me.39]`, `[q.ask-me.51]` |
| B12 | Does the type 2 page of a paged reply always come directly before its type 3 page? | D2 11.7 | S1, S2 | `[q.b0-pages]` |

## C. Arm, disarm, alarm, tamper, bypass

| # | Question | From | Session | Tag |
|---|---|---|---|---|
| C1 | The status frames of arm away, exit delay and armed | G 3, G 7.2 | S2 steps 2, 4 | `[marker.<N>.classes]`, `[marker.<N>.first]` and `[marker.<N>.frame]` after `arm away by keypad` and `exit delay ended` |
| C2 | The status frames of entry delay and disarm | G 3, G 7.2 | S2 step 3 | `[marker.<N>.frame]` after `delay zone opened` and `disarm by keypad` |
| C3 | Is there an alarm, entry-delay-expired and siren sequence to test the alarm logic against? | D2 11.6 | S2 steps 6, 7 | `[marker.<N>.frame]` after `instant zone tripped` and `entry delay expired`, `[frames.P>M.a7]` |
| C4 | What does an A5 04 carry as the device number when a keyfob arms, and when the keypad arms? | D2 11.4 | S2 steps 2, 4 | `[q.a5-04]` with `--payload`, read against the two markers |
| C5 | Does the panel send B0 13 for a zone seen during exit delay, or while disarmed? | D2 11.3 | S2 steps 5, 8 | `[q.b0-13]` (times), against the two markers |
| C6 | Does the panel ever send A7 with count FF, or an event code of 00? | D2 11.5 | S2 | `[q.a7]`, `[q.a7.frame]` |
| C7 | The frames of a tamper and its restore | G 3 (two trouble events only) | S2 step 9 | `[marker.<N>.frame]` after `tamper opened`, `tamper closed` |
| C8 | The frames of a bypass set at the panel, and of arming with it | G 3 | S2 step 10 | `[marker.<N>.frame]` after `zone bypassed`, `[frames.P>M.a5-06]` |
| C9 | What does a genuine master send to arm and disarm? | G 3, G 7.2 | S2 step 11, only with the module online | `[q.cmd.a1]`, `[frames.M>P.a1]`, `[marker.<N>.frame]` after `arm from app` |

## D. Camera

| # | Question | From | Session | Tag |
|---|---|---|---|---|
| D1 | A complete picture stream on the wire, with good file CRCs | G 7.3 (July record is cut short) | S3 | `[image]`, `[image.<N>]` (`complete`, `CRC good`) |
| D2 | How long after the last data frame does a genuine master send `f4 07`? | G0 register (image ACK sequence) | S3 | `[image.ack07]` |
| D3 | Does it wait for the panel's acknowledgement before `f4 10`? (The port's two-step form has no oracle.) | G0 section 2 ruling 4 | S3 | `[image.panel-ack]`, `[image.ack10]`, and in `[image.<N>]` the words "after the panel's acknowledgement" |
| D4 | What does the panel send after `f4 10`, and how soon is the next file? | G0 register | S3 | `[image.after10]`, `[image.<N>]` |
| D5 | Does the panel send files again to a genuine master? (It does to today's setup.) | G0 register (why the panel resends images) | S3 | `[image.resends]` |
| D6 | How fast does the panel send a file, and does the master acknowledge data frames one by one? | plan finding 1 (ring overflow), G0 register | S3 | `[image.<N>]` (gap between frames, time taken, plain acknowledgements during the file), `[ack.P>M.f4-05]` |
| D7 | Does the panel start a capture by itself on an alarm, with no request from the master? | G0 section 2 ruling 1, D2 6.2 | S3a | `[image]` after the marker `camera zone tripped`, with `[frames.M>P.ad-0b]` absent |
| D8 | How long from a picture request to the first header? | G 4 (6.0 s in four cases) | S3b | `[reply.M>P.ad-0b]` |
| D9 | Pictures that are safe to publish | G 7.3 | S3 | files from `decode.py --images` (the test card) |

## E. The master goes silent or restarts

| # | Question | From | Session | Tag |
|---|---|---|---|---|
| E1 | What does the panel send when its master falls silent in steady state, and when? | G 7.6, G0 register | S4a | `[silence.<N>]`, `[silence.<N>.first]`, `[silence.<N>.frame]` (offsets from the last master frame) |
| E2 | When does the panel start asking for enrol again? (The plan carries a 100 s timer.) | plan (cutover inputs) | S4a | the `ab 0a` entry in `[silence.<N>.first]` |
| E3 | What does the panel do when the master dies in the middle of a picture? Does it send the file again later? | G 7.6, plan (kill tests) | S4b | `[marker.<N>.frame]` after `module unplugged mid picture`, `[image.<N>]` (`INCOMPLETE`, `NO f4 07 seen`), `[image.resends]` |
| E4 | What does the panel do when the master dies in the middle of enrol? | G 7.6, plan (kill tests) | S4c | `[marker.<N>.frame]` after `module unplugged mid enrol` |
| E5 | Does the panel keep its serial rate while the master is away? | G0 section 2 (boot at either rate) | S4 | `[baud.B]`, `[baud.switch.B]` |
| E6 | How does a genuine module recover the link when it comes back? | G0 section 2 ruling 3 (PowerLink lost) | S4, after `module plugged` | `[marker.<N>.frame]`, `[baud.A]` |

## F. Questions these captures cannot answer

Listed so that nobody reads a capture as covering them.

| Question | From | Why not |
|---|---|---|
| Free heap at idle and at the worst moment; fragmentation over days | G0 register | Needs the port's own firmware running on a board |
| The TLS key exchange the real cloud picks | G0 register | The tap sees the serial link only |
| Coroutine code compiled for xtensa has never executed | G0 register | Needs the port's own firmware |
| Whether the port's own delays work with a single master | G0 register | The captures show a genuine master's delays, not ours. That is evidence, not a test |
| Whether the cloud accepts a capped or streamed capture | G0 register | HTTPS, and the real cloud |
| How stock Home Assistant fetches from the capture endpoint | G0 register | Home Assistant side |
| UART receive during flash writes | G0 register | Needs the port's own firmware |
| The partition table on the live device | G0 register | Needs the live device |
| The module's HTTPS: keep-alive fields, cadence, film upload order | G 7.4, G 3 (film upload) | Needs a TLS logger on the module's network side. Not this rig |
| The bytes pyvisonic itself sends for arm, disarm, bypass and start-up | G 7.5 | Needs pyvisonic as the master. The same tap could record it in a later session with pyvisonic wired in place of the module |
| A cloud arm and a cloud settings write through our own uplink | G 7.7 | Needs our uplink. S2 step 11 shows a cloud arm through the genuine module only |
| Are partitions enabled on the live install (EPROM 768 and 785)? | D2 11.8 | `[q.eprom]` answers it for the spare panel only, and only if the module reads those addresses |
| Are the PGM output or any X10 switch used by the automations? | D2 11.9 | A Home Assistant config question |
| Config write sessions: the 10 s gap, installer mode lingering, busy and denied cases | plan S5 | The genuine module does not run our config sessions |

## G. After the captures

Each answer goes into the document that asked the question, with the capture's file name (never
its bytes): the timing table of the line scheduler, the D1 and D2 tables, and the unverified
register. Anything that becomes a test fixture goes through the scrubber first.
