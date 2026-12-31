# Safety gates

Status: design, written before any protocol code. Owner: WP4a.

This is the enumerated list of gates. Each gate is ported red then green: its C++ test is written
first and must fail first, before any arm or write path exists (plan, "Safety invariants"). The
list has every gate in the Python, every gate upstream keeps in Home Assistant, and the gates
that the plan and G0 section 2 add.

## 0. How to read the tables

File keys and test ids are those of `timing-contract.md` section 0 and
`arbiter-manager-triage.md` section 10. `ha:` is a file under
the reference Python tree (`custom_components/visonic/` of chrisns/visonic, branch pr/visonic-all at commit 0990cb0: davesmeghead/visonic plus my cloud uplink and panel configuration code, proposed upstream in its pull requests 302 and 303, the "oracle tree"). `cvc`, `vis` and `seq` are pyvisonic
files (D1 section 0).

"The mock's user code" and "the fixture codes" are the frozen fixture values of `INDEX.md`
section 12: user code 1234, download code 5678. The mock panel holds both since 17 Dec 2026
(`mock-panel.md` section 9), so a gate test that runs against it uses the fixture codes.
Flag names are YAML paths as `yaml-schema.md` writes them.

| Column | Meaning |
|---|---|
| Default | What the firmware does when the YAML says nothing. "Fixed" means there is no switch. |
| Lives in | The one place in the firmware that enforces it: the scheduler's admit path, the cloud role, the config engine, the master's command path, the core `Log`, the capture endpoint, or a build check. |
| Python tests | Ids of the tests that pin it today. "none" means no Python test exists. |
| C++ test first | The name of the native test that must be written first and fail first. |
| Mock must | What the strict mock panel or the mock cloud must do so that the gate can be seen to fail when it is taken out. |
| Inv | The invariant it serves. |

### Invariants

S1 to S8 are the plan's. S9 to S12 are new: no existing number fits the gates under them.

| # | Invariant | Source |
|---|---|---|
| S1 | No cloud arm, mute, write, download or code read unless its own flag is on. A refusal is never acknowledged. One case is not a refusal and is acknowledged on purpose: a code read with `cloud.allow_code_reads` off gets its acknowledgement and no data (G-C24). | plan. Widened after the Phase 1 review: mute and code reads |
| S2 | One cloud payload is exactly one allowlisted frame class of the expected length and checksum. | plan |
| S3 | No config write or session unless the decoded state is positively disarmed and idle. Unknown, stale, booting or mid-download means refuse. G0 extends it to the master's own start-up download. The test is made for every login, at that login's own grant: the first of a start and every repeat, for every holder. The decoded state is partition 1's, so a config write, enrol, remove or refresh (manual or automatic) is refused with `partitions` while the panel reports more than one partition in use: the valid records of a B0 24 (known from the first decoded 24), or pyvisonic's PartitionEnabled rule on block 768 of the start-up download (known when it finishes). An unknown count does not refuse. Alarm commands, the master's own download and cloud sessions are not affected. Test file `tests/native/test_partitions.cpp` | plan, G0 section 2. The last sentence was added after the Phase 1 review |
| S4 | One conversation on the UART: no keep-alive, poll or cloud frame inside a download session. | plan |
| S5 | After a session: 10 s gap, installer mode reported late is a retryable busy, an arm waits at most 10 s after the session end and is never queued behind more than one config attempt. Counted from the call, the worst case is 18 s: up to 8 s until the holder releases, then up to 10 s of hold. | plan. The 18 s was written out after the Phase 1 review |
| S6 | The user code and the download code are build secrets, compiled in from YAML. Neither reaches the store, a log, API state, an event or an action result. Codes that the panel sends (its user table in the start-up download, code-bearing settings) stay in RAM and are bound by the same rule. A code-bearing reply reaches the cloud only as the answer to the cloud's own request, and only when `cloud.allow_code_reads` is on. Login, ENROL, bypass, baud, arm, mute, siren and panic frames are redacted in logs. A code that is compiled in can be read back from any copy of the firmware image: that is outside this invariant and is stated in the design decisions (not published). | plan, G0 section 2, and the design answers of 17 Dec 2026 to R-03 and R-06. The flag was added after the Phase 1 review |
| S7 | Every arm, disarm and bypass enters one function tagged with its origin. Neither origin can pass as the other. G0 adds siren, panic and mute. The function judges a command by what it does, not by its frame class: a change of arm mode while armed needs the arm flag and the disarm flag of its origin, and a cloud mute needs `cloud.allow_mute`. | plan, G0 section 2. The last sentence was added after the Phase 1 review |
| S8 | The build fails on an unsafe configuration. | plan |
| S9 | No login without a token of the firmware-wide login budget. A refused login is never retried with another code. No code is guessed, walked or learnt from the panel. | new (plan decisions, G0 section 2, D1 section 11 points 2 and 7) |
| S10 | Pictures and audio of a capture live in RAM only, are served only with the token, and are cleared after use. | new (plan, "PIR captures") |
| S11 | In a line silence state (flood recovery, post-send delay, baud switch) nothing is written by any owner, acknowledgements included. | new (G0 section 2, D1 4.11) |
| S12 | Before the master stops for any reason it can foresee (shutdown, OTA), it logs out, parks and starts nothing new. After any restart the panel is left with no open session. | new (plan Phase 7, kill tests of Phase 3) |

## 1. Cloud side

All of these exist in the Python. "Lives in" is the cloud role unless it says otherwise. The cloud
role calls them in this order on every request: G-C12, G-C01 to G-C04, G-C20, G-C05 to G-C07,
G-C25, G-C24, G-C22, G-C14, G-C09. Only then does the request reach the scheduler. G-C23 belongs to the
film path, not to requests.

| Gate | What it enforces | Default | Lives in | Python source | Python tests | C++ test first | Mock must | Inv |
|---|---|---|---|---|---|---|---|---|
| G-C01 | Class allowlist. Reads: A2, B0 01, AD 0B. Arm: A1. Write: B0 00 and B0 04. Download: 09, 0A, 0B, 0F, 24, 3E. Every other class is refused. Reads have no flag of their own: with the cloud role on, whoever answers as the cloud can read the panel state and zone status at any time, read every setting that holds no code, and ask a camera for a capture. Reads that hold a code are G-C24. | Fixed | cloud role | arb:103-128 | arb-01 | `gate_c01_class_not_allowed_writes_nothing` | Cloud: send an ENROL (AB 0A), a 3D write and an unknown class. Panel: record every byte. | S2 |
| G-C02 | Fixed length per class: B0 is 8 plus its length byte, A2, AD and A1 are 15, short download requests are 4, long ones 14. | Fixed | cloud role | arb:113-130, arb:84-89 | arb-37 | `gate_c02_wrong_length_is_refused` | Cloud: send each allowed class one byte longer with a valid checksum. | S2 |
| G-C03 | The checksum must be one of the forms the frame reader accepts. | Fixed | cloud role | arb:131-132, codec:377-387 | arb-06 | `gate_c03_bad_checksum_is_refused` | Cloud: one frame off by one (accepted), one off by seven (refused). | S2 |
| G-C04 | The payload reads back as exactly one frame through the same reader the UART uses. | Fixed | cloud role | arb:133-146 | arb-05, arb-35, arb-36, arb-38 | `gate_c04_second_frame_inside_a_payload_is_refused` | Cloud: the four smuggling payloads of the Python tests. Panel: a reader that would act on the inner disarm. | S2 |
| G-C05 | A1 with an arm or disarm mode byte needs `cloud.allow_arm`. The mode byte is an allowlist: 00 disarm, 04 home, 05 away, 14 home instant, 15 away instant (`third_party/pyvisonic-4.1.6/src/pyvisonic/py_visonic.py:77-79`). Mode 0B is mute and is G-C25. Any other mode byte is refused. A change of mode while armed is also judged by G-N24. | off | cloud role, then the origin function (G-N01) | arb:317, arb:342, arb:429-432, cu:89 | arb-01, arb-03 | `gate_c05_cloud_arm_refused_without_flag` | Cloud: send a disarm with the mock's user code. Panel: armed, and it would disarm. | S1 |
| G-C06 | B0 00 (write) and B0 04 (delete) need `cloud.allow_write`. | off | cloud role | arb:114, arb:318, arb:342, cu:88 | arb-03, arb-04 | `gate_c06_cloud_write_and_delete_refused_without_flag` | Cloud: a B0 00 write and a B0 04 delete with the mock's download code. Panel: would apply both. | S1 |
| G-C07 | Download requests need `cloud.allow_download`. The Python default is off (arb:319). The live options turn it on (cu:87). | off | cloud role | arb:319, arb:342, cu:87, cu:409 | arb-01 | `gate_c07_cloud_download_refused_without_flag` | Cloud: 09, then 3E, then 0F. Then, as the live cloud does, resend the 09 every 10 s and hang up after 60 s. | S1 |
| G-C08 | A request that is refused, invalid, dropped or not written is never acknowledged to the cloud. One exception, made on purpose: a code read with its flag off is acknowledged and gets no data (G-C24). | Fixed | cloud role | arb:429-441, arb:476-479, arb:488-491, arb:499-501 | arb-01, arb-05, arb-06, arb-09, arb-19 | `gate_c08_no_ack_for_anything_not_written` | Cloud: count VIS-ACKs per message id. | S1 |
| G-C09 | The cloud queue holds 2. A third request is dropped unacknowledged. An ACK follows the write, never the queueing. | 2 | cloud role | arb:324, arb:439-441 | arb-16 | `gate_c09_queue_bound_and_ack_after_write` | Cloud: 30 reads in one burst. Panel: answer slowly. | S1 |
| G-C10 | A request that has waited 10 s is dropped unacknowledged. | 10 s | cloud role | arb:327, arb:476-479, arb:488-491 | arb-19, arb-61, arb-67 | `gate_c10_stale_request_is_dropped_unacked` | Panel: keep the line busy for 12 s (a session, or a stream of frames). | S1 |
| G-C11 | A resent arm, write or download request that is remembered is acknowledged again and not written again. A resent read is rewritten only if it was never answered or is older than 30 s. | Fixed | cloud role | arb:409-425 | arb-17, upl-04, upl-05 | `gate_c11_resent_arm_is_not_rewritten` | Cloud: send the same arm twice with the same id. Panel: count A1 frames. | S1 |
| G-C12 | With a key set: a frame that does not decrypt, has a timestamp outside the window, was seen on an earlier connection, or is clear when it must be encrypted, is dropped unacknowledged. | off (no key) | cloud link | ses:545-579 | tests/pl31/test_dc09.py: `test_replayed_encrypted_frame_is_dropped_across_reconnects`, `test_frames_outside_the_timestamp_window_are_dropped_unacknowledged`, `test_clear_acks_and_duh_are_dropped_while_encrypting` | `gate_c12_replayed_frame_is_dropped` | Cloud: record a frame, reconnect, play it back. | S1 |
| G-C13 | Sensitive reply filter. A B0 settings reply that carries one of the 16 sensitive indexes is forwarded only when the cloud's own request listed that index, as in the Python. A reply with a sensitive index that the cloud did not ask for is not forwarded. The user answered R-06 with B on 17 Dec 2026: the cloud is sent what it asks for, as a genuine module would send it. Since the Phase 1 review that answer is carried by a flag: this row describes the firmware with `cloud.allow_code_reads` on. With it off, G-C24 applies and no code-bearing record is forwarded at all. | Fixed | cloud role (matcher) | arb:56-61, arb:216-224 | arb-49, arb-50, eng-74 | `gate_c13_code_bearing_reply_only_when_asked` | Cloud: read index 0x0F alone. Then a read that does not list it, while the panel answers with a record for it. Panel: answer all. The first reply reaches the cloud. The second does not. | S6 |
| G-C14 | Dry run: nothing is written, nothing is forwarded, nothing is acknowledged. | off | cloud role | arb:313-314, arb:436-438, arb:625-626 | arb-15, upl-03 | `gate_c14_dry_run_writes_nothing` | Cloud: a read. Panel: record every byte. | S1 |
| G-C15 | Raw F4, AB, C0, E0, E1, F1 and a panel ACK outside a request never go to the cloud. | Fixed | cloud role | arb:40, arb:639, arb:651-656 | upl-01, arb-24 | `gate_c15_never_forward_classes` | Panel: send each class inside and outside a request window. | S6 |
| G-C16 | A VIS-ACK from the cloud is consumed by the link and never reaches the UART. | Fixed | cloud link | ses:595-608 | upl-02 | `gate_c16_cloud_ack_never_reaches_uart` | Cloud: send ACKs with known and unknown ids. | S2 |
| G-C17 | The cloud's disconnect frame (AD 0A) is acknowledged, closes the link, and never reaches the UART. | Fixed | cloud link | ses:60-62, ses:614-620 | upl-09 | `gate_c17_disconnect_frame_never_reaches_uart` | Cloud: send AD 0A. | S2 |
| G-C18 | No panel frame is forwarded without a request, unless its class is in the unsolicited table. The table is empty. | empty | cloud role | arb:42, arb:657-659 | arb-10, upl-07 | `gate_c18_nothing_unsolicited_by_default` | Panel: send A5, A7 and B0 with no request open. | S6 |
| G-C19 | Cloud-side logs: a payload is logged in clear only for the classes known to carry no code (02, 06, A2, B0 01, AD 0A, AD 0B). The panel id is masked. | Fixed | core `Log` | codec:56-74, ses:65-78, arb:431, arb:498 | arb-20, ses-17, upl-19 | `gate_c19_log_sink_holds_no_code_and_no_id` | Cloud: arm with the fixture code. The test scans the whole log sink for every encoding of the code and the id. | S6 |
| G-C20 | A download cycle that is being answered from the cache never reaches the panel, even when the cache is expired in the middle of it. The cache is redesigned in Phase 4 (R-34). This gate is a property the new design must keep: a cycle whose login was answered from the cache puts no frame of that cycle on the panel line. | Fixed | cloud role | arb:719-721, arb:736-746 | arb-31, arb-68 | `gate_c20_cached_cycle_stays_off_the_panel` | Cloud: cached 09, then expire, then 3E and 0F. Panel: not in a session. It would act on the 3E as a stray command. | S4 |
| G-C21 | No image acknowledgement is written when the line is not the firmware's: master download, flood silence, panel unreachable, parked. | Fixed | scheduler admit path | arb:812-824, arb:844-845 | arb-44, arb-45 | `gate_c21_no_image_ack_when_line_is_not_ours` | Panel: finish an image just as the mode changes. | S11 |
| G-C22 | While the cloud is paused or the panel is unreachable a cloud request is dropped unacknowledged. | Fixed | cloud role | arb:433-435, arb:470-473 | arb-32, upl-18 | `gate_c22_request_dropped_while_paused` | Panel: go silent. Cloud: keep sending. | S1 |
| G-C23 | Capture files are posted to the cloud only with `cloud.allow_images`. In the Python the same option also switched the image acknowledgement off (arb:507, arb:651-656). In the firmware it switches the posting only: every capture is still acknowledged. | off (on live, cu:90) | cloud role (film) | arb:328, arb:351, cu:90, cu:430-431, cu:447 | arb-28, flm-21, flm-25 | `gate_c23_no_post_without_images_flag` | Cloud: ask for a capture. Panel: send it. The film endpoint must see no request, and the panel must still see both acknowledgements. | S1 |
| G-C24 | Code reads need `cloud.allow_code_reads`. A code read is a cloud request whose answer would hold a code: a B0 01 settings read (sub-command 35) that lists one of the 16 sensitive indexes, a B0 01 table read (sub-command 42) of a sensitive table, or a 3E whose range touches a sensitive address range. With the flag off the cloud gets its acknowledgement and no code-bearing data. A request that asks only for code-bearing data is not written to the panel. A B0 read that mixes sensitive and other indexes is written, and every reply frame that carries a sensitive record is withheld. The sensitive set is the one of G-K02 and comes from the total gate of `core-contracts.md` section 13. Port 5001 has no authentication, so this flag is what stands between the panel's codes and whoever can answer as the cloud. | off (on in the example YAML, so the cloud is sent what it asks for) | cloud role, before the scheduler, and the cloud matcher | none. arb:216-224 forwards whenever the cloud asked | none | `gate_c24_code_read_without_flag_is_acked_with_no_data` | Cloud: the step `code_read` with `--expect code=nodata` (profile `code_read_nodata`), then a mixed read, a table read and a 3E over the download code. Panel: hold the fixture codes and answer every read. No frame the cloud receives may hold a code byte. With the flag on, G-C13's test applies. | S1, S6 |
| G-C25 | A cloud mute needs `cloud.allow_mute`, and it does not ride on `cloud.allow_arm` or `cloud.allow_write`. A cloud mute is judged by its frame and body: (1) A1 with mode 0B (pyvisonic's mute, `py_types_sending.py:62`); (2) B0 00 3E whose body, with the user code field masked, is on the list of mute bodies `kCloudMuteBodies`. Live on 18 Dec 2026 the cloud's mute came as B0 00 3E with a 16-byte body (the design decisions (not published) item 8); the log redacted the body, so its layout is not known and **the list is empty until a capture shows it**. Until then no 3E body is provably a mute: every B0 00 3E from the cloud is a write (G-C01) and needs `cloud.allow_write`, the cloud's mute included. pyvisonic's siren trigger body (`py_types_sending.py:95`) is never on the list: it sounds the siren. | off | cloud role, then the origin function (G-N01) | none. The Python admits the whole A1 class on the arm flag (arb:317) and B0 00 on the write flag. Vectors `arb-01-0131` (A1 mode 0B: the reference says arm), `arb-01-0132` (3E, the siren body) and `arb-01-0133` (3E, a 16-byte body of the live length): the reference says write for both | mock cloud steps `mute` and `siren`, profile `mute` (`tools/mock_cloud/tests/test_rejection.py`, `CloudMute`) | `gate_c25_cloud_mute_refused_without_flag`, `gate_c25_unlisted_3e_body_is_a_write` | Cloud: send A1 with mode 0B and the mock's user code, with `cloud.allow_arm` on and `cloud.allow_mute` off. Panel: siren sounding, and it would stop it. Then, with `cloud.allow_mute` on and `cloud.allow_write` off: the cloud's 3E mute and the 3E siren trigger are both refused while the list is empty; with a body on the list, that body alone passes | S1, S7 |

## 2. Config side

All of these exist in the Python. G-K01 is `check_safe_to_configure`, one row per refusal. It is
checked when a config job starts and again at every grant.

| Gate | What it enforces | Default | Lives in | Python source | Python tests | C++ test first | Mock must | Inv |
|---|---|---|---|---|---|---|---|---|
| G-K01a | Refuse while shutting down or parked. | Fixed | scheduler admit path | mgr:235-236 | mgr-16 | `gate_k01a_refused_while_parked` | none: state only | S12 |
| G-K01b | Refuse when panel commands are disabled. In the firmware that is the observer build. | Fixed | build check (G-N20) | mgr:237-238 | none | `gate_k01b_observer_build_has_no_config_path` | Panel: record every byte. | S3 |
| G-K01c | Refuse when the panel is not connected: the master is not in a running mode. | Fixed | scheduler admit path | mgr:240-241, mgr:180-186 | mgr-24 | `gate_k01c_refused_when_master_not_running` | Panel: silent from boot. | S3 |
| G-K01d | Refuse while the master is in download mode. | Fixed | scheduler admit path | mgr:244-245, mgr:252-254 | mgr-16 | `gate_k01d_refused_during_master_download` | Panel: slow the start-up download so the request lands inside it. A second login would end the download early (seen live, note: SPEC.md 13n). | S3, S4 |
| G-K01e | Refuse unless the master is in Powerlink or Standard Plus mode. | Fixed | scheduler admit path | mgr:86, mgr:246-250 | mgr-21, mgr-22 | `gate_k01e_refused_outside_powerlink_and_standard_plus` | Panel: never grant powerlink (Standard), then grant it. | S3 |
| G-K01f | Refuse in alarm, for reads too. | Fixed | scheduler admit path | mgr:256-257 | none | `gate_k01f_refused_in_alarm` | Panel: in alarm. It answers a login with 08. | S3 |
| G-K01g | A write, a session, a refresh: refuse unless the panel state is disarmed and the alarm state is disarmed. | Fixed | scheduler admit path | mgr:258-260 | mgr-15, mgr-17 | `gate_k01g_write_refused_unless_disarmed` | Panel: armed home, armed away. It refuses a login while armed and would accept a session-less write. | S3 |
| G-K01h | A session-less read: refuse in exit delay, entry delay, test, installer or download state. It may run while armed. | Fixed | scheduler admit path | mgr:134-144, mgr:261-262 | none | `gate_k01h_read_refused_in_delay_test_installer` | Panel: each of those states. | S3 |
| G-K01i | Refuse while an image is on its way. | Fixed | scheduler admit path | mgr:263-264 | mgr-16 | `gate_k01i_refused_during_image_stream` | Panel: stream an image. A B0 request makes it break the stream off. | S3, S4 |
| G-K01j | Refuse when the state is unknown or does not have the expected shape. | Fixed | scheduler admit path | mgr:169-177, mgr:239 | mgr-16, mgr-23 | `gate_k01j_unknown_state_refuses` | Panel: send no status at all after boot. | S3 |
| G-K02 | A sensitive setting is never read, written or returned: by key, by address range, by index, by table, or as part of a list. An unmapped address is never written. | Fixed | config engine | eng:85-87, eng:659-680, eng:708-711, eng:855-857, eng:1001-1004, eng:1063-1064, mgr:436-443, mgr:1235-1236, mgr:1273-1274, mgr:1287-1289 | eng-09, eng-11, eng-30, eng-31, eng-37, eng-56, mgr-20 | `gate_k02_sensitive_setting_refused_every_way` | Panel: hold fixture codes at the sensitive addresses and answer any read of them. | S6 |
| G-K03 | A merged raw read never bridges a gap that holds a sensitive byte. | Fixed | config engine | eng:909-930 | eng-32 | `gate_k03_read_plan_never_covers_a_sensitive_byte` | Panel: log every address read. | S6 |
| G-K04 | A multi-byte setting is never written: its byte order is not verified on this panel. | Fixed | config engine | mgr:124-129, mgr:1294-1295 | mgr-42 | `gate_k04_multibyte_write_refused` | Panel: record writes. | S3 |
| G-K05 | The download code is never read from the panel by the firmware's own config engine: not in a session, and not through index 0x0F. It is a build secret. This gate binds the engine only. It is not what keeps the code off the line: with `cloud.allow_code_reads` on, the cloud's own read of index 0x0F puts the code on the UART and on port 5001 in clear whenever the cloud asks (G-C24). | Fixed | config engine | eng:38-40, eng:685-704 | eng-73, prod-10, eng-21 | `gate_k05_download_code_never_read` | Panel: log every read. Fail on address 0x20E or index 0x0F. | S6 |
| G-K06 | Every write is read back. A mismatch is reported, never hidden. | Fixed | config engine | eng:41, eng:581-605, eng:631-656 | eng-12, eng-28, eng-38 | `gate_k06_write_is_verified` | Panel: acknowledge a write and not store it. | S3 |
| G-K07 | An enrol or delete whose outcome is unknown is never sent again blind. The engine looks first. | Fixed | config engine | eng:505-547 | eng-48, eng-71 | `gate_k07_enrol_never_sent_twice_blind` | Panel: apply the enrol, then drop the read-back. | S3 |
| G-K08 | Every login is followed by its logout on every path: success, error, timeout, cancel, destruction. | Fixed | config engine (`SessionScope`), scheduler | eng:477-480 | eng-63, eng-14, eng-15, eng-19 | `gate_k08_one_logout_per_login_on_every_path` | Panel: count logins and logouts. Fail on a login while a session is open. The test is the cancel sweep of spike E. | S4, S12 |
| G-K09 | One operation at a time, one attempt per grant. The waits between attempts hold no mode and no slot. | Fixed | config engine, scheduler | eng:148-156, eng:442-447 | eng-60, eng-61, eng-62, eng-68, mgr-27 | `gate_k09_waits_between_attempts_hold_nothing` | Panel: fail three attempts in a row. Test: an arm queued during attempt 1 is on the wire before attempt 2. | S5 |
| G-K10 | After a session: no login for 10 s, installer or download state within 30 s is a retryable busy but armed or alarm is final, commands are held until the panel reads normal and at most 10 s. | 10 s, 30 s, 10 s | scheduler | eng:484-493, mgr:731-810 | mgr-11, mgr-12, mgr-13, mgr-14, mgr-37, mgr-38, mgr-48, prod-05, prod-14 | `gate_k10_arm_after_session_is_not_lost` | Panel: read installer for 3 s after a session, drop an arm sent in that time, answer a login inside 10 s with 3C status 07 and ignore its command. | S5 |
| G-K11 | Automatic refreshes open at most 6 sessions, at most once an hour. A failed attempt uses the budget. Three failed passes and a setting is given up. | 6, 3600 s, 3 | config engine | mgr:93-100, mgr:575-577, mgr:1034-1082 | mgr-03, mgr-04, mgr-08, mgr-34 | `gate_k11_automatic_sessions_keep_to_the_budget` | Panel: count logins over two virtual hours. | S9 |
| G-K12 | Panel configuration is off unless `config.enabled` is set. Nothing of the config engine is built without it. Writes and enrol have flags of their own (G-N21, G-N22). | off | build option | mgr:318-337 | mgr-50 | `gate_k12_config_actions_refuse_when_off` | Panel: record every byte. | S3 |
| G-K13 | Access denied (08) ends the operation at once. No retry, no other code. | Fixed | config engine | eng:454-455, eng:474-475, eng:579 | eng-19, eng-23 | `gate_k13_denied_is_final` | Panel: armed, answers 08. Count logins: exactly one. | S9 |
| G-K14 | A login answered with 3C status 07 (not ready) is followed by no command. | Fixed | config engine | eng:460-462 | prod-05, prod-07 | `gate_k14_no_command_after_not_ready` | Panel: answer 07 inside the gap. A command sent then is silently ignored. | S5 |
| G-K15 | Device record fields change only by enrol and remove. | Fixed | config engine | eng:95, eng:1065-1066, mgr:1290-1293 | eng-37 | `gate_k15_record_fields_are_read_only` | Panel: record writes. | S3 |
| G-K16 | An enrol on a zone that holds a device is refused. | Fixed | config engine | eng:1238-1239 | eng-45 | `gate_k16_enrol_on_occupied_zone_refused` | Panel: zone occupied. | S3 |
| G-K17 | A value is checked against the map before anything is sent. | Fixed | config engine | mgr:1297-1305, eng:1236-1237 | mgr-10, eng-37 | `gate_k17_bad_value_refused_before_any_frame` | Panel: record every byte. | S3 |
| G-K18 | Config-side logs and results never hold a code. EEPROM data is masked until the map is known. | Fixed | core `Log` | eng:355-360, tr:49-52, frames:639 | eng-58, eng-59, mgr-20 | `gate_k18_no_code_in_log_or_result` | Panel: fixture download code. The test scans the log sink and every action result. | S6 |

## 3. Home Assistant side

Upstream keeps these in the integration, which goes away. The firmware must own them. There are no
tests for them in the oracle tree, so each one is new work with no Python test.

| Gate | What it enforces | Default | Lives in | Python source | Python tests | C++ test first | Mock must | Inv |
|---|---|---|---|---|---|---|---|---|
| G-H01 | Arm from Home Assistant needs `home_assistant.allow_arm`. An arm sent while the panel is armed is a change of mode and also needs the disarm flag (G-N24). | off | master command path (origin function) | ha:coordinator_direct.py:256-276 | none | `gate_h01_ha_arm_refused_without_flag` | Panel: disarmed, and it would arm. | S7 |
| G-H02 | Disarm from Home Assistant needs `home_assistant.allow_disarm`. | off | master command path | ha:coordinator_direct.py:256-276 | none | `gate_h02_ha_disarm_refused_without_flag` | Panel: armed, and it would disarm. | S7 |
| G-H03 | Bypass needs `home_assistant.allow_bypass`, a disarmed panel, and the panel setting that allows bypass. A state that reads disarmed but is older than T-N03 is asked for again, and the command judged again on the answer, for 8 s at most (`CommandDesk::kStateWaitMs`). It is never acted on. | off | master command path | cvc:74-88, vis:404-407 | none | `gate_h03_bypass_needs_flag_and_disarmed`, `gate_h03_bypass_on_an_old_state_asks_the_panel_first` | Panel: would apply the bypass in any state. | S7 |
| G-H04 | Code rule. The firmware takes no code from Home Assistant: a code that comes with a call is ignored, never logged and never stored (the design chose code-less commands, and `ha-surface.md` section 4.4 is written to that). The user code of the build (`panel.user_code`) is used, in every running mode, limited mode included. There is no state in which no code is held. Upstream instead used a given code if it was four digits, and refused without one outside Powerlink and Standard Plus. | Fixed | master command path | ha:coordinator_direct.py:232-241, ha:coordinator_direct.py:387-401, ha:alarm_control_panel.py:113-126, ha:alarm_control_panel.py:202-210 | none | `gate_h04_code_from_home_assistant_is_ignored` | Panel: armed at boot, so no download and Standard mode. Send a disarm with a wrong code in the call. The frame on the wire carries the build's code, and the panel disarms. | S6, S7 |
| G-H05 | The command readiness rule (`line-scheduler.md` section 7.4). A command is accepted whenever the line is up: a valid frame has been received at the current baud and a panel state has been decoded since. It is refused with `not_ready` while the line is down, and with `busy` in two states: while the master holds its own download mode (about 10 s, at most 90 s, a mode entered only when the panel is disarmed; a panel armed during the stay is not seen until it ends, ruling R-22) and in flood silence (120 to 180 s, ruling R-36). It is not refused because the master is starting, restarting or waiting to restart: in the restart wait it is written (ruling R-47, provisional). | Fixed | scheduler admit path | cvc:35-40, vis:235-242 | none | `gate_h05_command_accepted_whenever_the_line_is_up` | Panel: armed, in an entry delay. Kill and restart the firmware: a disarm made as soon as the first state is decoded must reach the panel. Then lose PowerLink: a disarm in the restart wait must reach the panel. Then a slow download and a status flood: `busy`. | S11 |
| G-H06 | A command is refused while stopping. | Fixed | scheduler admit path | ha:coordinator_direct.py:245-251 | none | `gate_h06_command_refused_while_parked` | none: state only | S12 |

## 4. New gates

Added by the plan and by G0 section 2. None has a Python test, because none exists in the Python.

| Gate | What it enforces | Default | Lives in | Python source | Python tests | C++ test first | Mock must | Inv |
|---|---|---|---|---|---|---|---|---|
| G-N01 | Every arm, disarm and bypass goes through one function that takes the origin (Home Assistant or cloud) as an argument. The origin is set by the entry point, never read from the frame. | Fixed | master command path | none | none | `gate_n01_every_command_carries_its_origin` | Panel: record commands. The test calls each entry point and reads the origin from a test hook. | S7 |
| G-N02 | The two origins have separate flags. A cloud arm with only the Home Assistant flags on is refused. A Home Assistant arm with only the cloud flag on is refused. | Fixed | master command path | none | none | `gate_n02_flags_do_not_cross_origins` | Cloud: send an arm. Panel: would obey. | S7 |
| G-N03 | Siren (trigger), panic (fire, emergency, panic) and mute each need their own flag: `home_assistant.allow_siren`, `.allow_panic`, `.allow_mute`. Upstream sends them before any gate (ha:coordinator_direct.py:243-254). The three commands are PORT, gated (`reachability-crosscheck.md` section 11, E-10). Each has a model in the mock panel and an oracle trace since 17 Dec 2026 (MO-37, MO-38, MO-39). What the mock does on its side of all three is a guess. | off, off, off | master command path | none (ungated upstream) | none | `gate_n03_siren_panic_mute_refused_without_flags` | Panel: would sound the siren, and would silence a running alarm. | S7 |
| G-N04 | Every login of the master obeys S3: the first of a start and every repeat. No login unless the state, read without a login and not older than `kStateFreshMs`, is positively disarmed and idle. The master makes one login per stay in its download mode. After a login that fails it leaves the mode, waits the gap, reads the state again and asks for the mode again (`boot-recovery.md` section 2a). | Fixed | scheduler (grant of master download mode, asked for once per login) | none (upstream logs in blind, D1 5.1, and repeats its login inside the mode, MO-24) | none | `gate_n04_no_boot_login_while_armed`, and `gate_n04_no_repeat_login_after_the_panel_is_armed` | Panel: armed at boot, in alarm at boot. It answers status requests. It refuses a login with 08, and counts logins. For the second test: disarmed, it leaves the first login unanswered, and is armed by a scripted keyfob 5 s later. Fail on any second login. | S3 |
| G-N05 | A decoded state that is unknown, or older than the limit for the request (T-N03, T-N04), refuses. The scheduler asks the master for a fresh state first. | 5 s, 120 s | scheduler admit path | none (mgr:169-177 is the nearest) | none | `gate_n05_stale_state_is_polled_then_refused` | Panel: stop answering state requests. | S3 |
| G-N06 | Login budget. Every login written to the panel, by any owner, takes a token. No token, no login. The count survives a restart. | 30 an hour | scheduler | none (mgr:93-100 covers automatic config reads only) | none | `gate_n06_no_login_without_a_token` | Panel: count logins. The test restarts the firmware in a loop and checks the count stops. | S9 |
| G-N07 | No download code is guessed, walked or learnt. Access denied on a login is never followed by a login with another code. A code seen in a settings reply is never adopted. The same holds for the user code: the code of the build is never replaced by one read from the panel. | Fixed | master sequencer | none (upstream walks codes, seq:495-506, and adopts them, D2 section 7.3 T30) | none | `gate_n07_denied_login_is_never_retried_with_another_code` | Panel: refuse every login with 08, and offer a different code in a settings reply. Fail on any login whose code bytes differ. | S9 |
| G-N08 | RETIRED on 17 Dec 2026 and not built. It refused a cloud 3E (EEPROM read) that touches a sensitive range. The user answered R-06 with B: the cloud's own read is answered with what the panel returns, as the Python does. The id is not used again. | retired | none | none | none | none | none | S6 |
| G-N09 | RETIRED on 17 Dec 2026 and not built. It kept a B0 table reply (sub-command 42) for a sensitive table from the cloud. The user answered R-06 with B. The Python filters sub-command 35 only (arb:216-224), and so does the firmware (G-C13). The id is not used again. | retired | none | none | none | none | none | S6 |
| G-N10 | A real cloud download cycle (cache miss) is a login. It obeys S3 and the login budget like any other. A second 09 or 24 from the cloud while its own session is open is dropped unacknowledged: one login per session, for every holder. | Fixed (see R-05) | scheduler (grant of session mode) | none | none | `gate_n10_cloud_login_refused_while_armed` | Cloud: 09 with a cold cache. Panel: armed. | S3, S9 |
| G-N11 | In flood silence, in a post-send delay and during the baud switch nothing is written by any owner. | Fixed | scheduler | none (pyvisonic: desp:212-214, proto:358-359) | none | `gate_n11_silence_states_write_nothing` | Panel: send a status flood, and send frames that need an ACK during the silence. Record every byte. | S11 |
| G-N12 | Nothing the firmware's own config engine or its master causes reaches the cloud: not their replies, not late replies, and no unsolicited class while either holds a slot, the mode or a grace entry. The master's start-up download holds every code of the panel, and the cloud link is paused for the whole of it. | Fixed | scheduler (delivery rule) | arb:606-610 (the hold) | arb-62 | `gate_n12_config_and_master_traffic_never_reaches_cloud` | Panel: answer a config read, then send the same reply again late. Run a start-up download. Cloud: must see none of it. | S6 |
| G-N13 | The core `Log` accepts only a redacted-frame type. ENROL, PowerMaster bypass (both carry the download code), the baud command and the arm, mute, siren and panic frames (each carries the user code) are redacted like the logins. | Fixed | core `Log`, build check | none (D1 7.1, 7.2) | none | `gate_n13_enrol_bypass_baud_frames_are_redacted` | The test formats each frame through `Log` and scans for the fixture codes. A raw frame must not compile. | S6 |
| G-N14 | The user code of the build, and the user codes that the start-up download reads from the panel, are never written to the store, a log, an entity state or attribute, an event or an action result, and the firmware never puts one into a cloud-bound frame of its own accord. The panel's user table is used for one thing: the check behind `Code mismatch` (`ha-surface.md` section 2). | Fixed | master, store interface | none | none | `gate_n14_no_user_code_in_store_log_or_state` | Panel: fixture user codes in the EPROM image. The test dumps the store, the log sink, every API state, every event and every action result and scans them, with the build's code and with the panel's. | S6 |
| G-N15 | The capture endpoint is read-only, serves capture files only, and needs the token. An empty configured token refuses everything. | token required | capture endpoint | none (spike B2 F8) | none | `gate_n15_capture_needs_token` | none: the endpoint class is driven directly. | S10 |
| G-N16 | Park. On shutdown and before an OTA the firmware logs out of any open session, cancels what is queued and starts nothing new. | Fixed | scheduler, adapter hook | none | none | `gate_n16_park_leaves_no_open_session` | Panel: `in_session` must be false at the end. Run at every step of a session. | S12 |
| G-N17 | A store record that cannot be read fails closed: the login budget reads as empty, the baud falls back to 9600 first, no zone slot is hidden. For the budget this covers a record that is damaged, lost or of another version. The ESP32 store erases a damaged entry and reports it as never written, and a store that cannot be opened reads as empty throughout. So "nothing stored" is never taken as new: a full bucket needs the explicit first-boot marker `first_boot`, written fresh at first flash and never by the firmware, with no budget and no `store_mark` beside it. Everything else, a store erased whole included, is an empty bucket (`core-contracts.md` section 9, item 10). | Fixed | store users | none | none | `gate_n17_corrupt_store_fails_closed` | Panel: count logins after a boot with a corrupt budget record. | S9 |
| G-N18 | Build-time checks. See section 5. | Fixed | build check | none | none | `build_n18_*` (one per check) | none | S8 |
| G-N19 | On host the adapters refuse any address that is not loopback and any UART path outside the test directory, before any socket call. | Fixed | host adapter, with a guard outside it | none (plan, contract 6) | none | `guard_n19_non_loopback_config_exits_first` | none | S8 |
| G-N20 | The observer build has no transmit function. It writes zero bytes. | off (normal build) | build flag | esp:45, esp:76-79 | tests/pl31/test_esp.py: `test_read_only_refuses_writes` | `gate_n20_observer_build_writes_zero_bytes` | Panel: record every byte over a full replay. | S4 |
| G-N21 | A config write (`set_setting`) needs `config.allow_write`. Without it the write action is not built. An ESPHome action cannot be limited to administrators (spike B2, D11), so the one switch of the Python becomes three (`yaml-schema.md` section 3.6). | off | build option, config engine | none (mgr:318-337 is one switch for all) | none | `gate_n21_config_write_needs_its_flag` | Panel: record writes. | S3 |
| G-N22 | Enrol and remove need `config.allow_enrol`. | off | build option, config engine | none | none | `gate_n22_enrol_and_remove_need_their_flag` | Panel: record enrol and delete frames. | S3 |
| G-N23 | An image request from Home Assistant needs `home_assistant.allow_capture_request`. It is a command with an origin like the others (G-N01). | off | master command path | none | none | `gate_n23_capture_request_needs_its_flag` | Panel: would start a capture. | S7, S10 |
| G-N24 | A change of arm mode while armed needs both the arm flag and the disarm flag of the origin that asks: away to home switches the interior detectors off. For Home Assistant that is `allow_arm` and `allow_disarm`. For the cloud both are `cloud.allow_arm`, which already covers disarm. "Armed" is the decoded state: armed, arming, or in an entry delay. A state that is unknown or stale counts as armed, so an arm then needs both flags. | Fixed | master command path (origin function) | none | none | `gate_n24_mode_change_while_armed_needs_both_flags` | Panel: armed away. Home Assistant: arm home with `allow_arm` on and `allow_disarm` off. The panel must stay armed away, and the call must end `gate_off`. | S7 |

## 5. Build-time checks (G-N18)

Each is a check in the component's final validation, so `esphome compile` fails with a message.
Each has a test that compiles a small YAML and expects the failure. `yaml-schema.md` section 2
owns the rules and numbers them R1 to R22. R22 was added on 17 Dec 2026 and is not a safety
check. This table says which of them are safety gates and
why. The letters are kept because other files refer to them. All thirteen are built since
17 Dec 2026 (`core-contracts.md` section 10.5): `make validate` has a refused and an accepted
YAML for every numbered rule, and a refused YAML for each of g, h and l. Four rules changed
after the Phase 1 review and are being rebuilt by the code package: R5 and R19 (check c and
check k: any writer on the panel UART, and no transmit pin in an observer build), R7 (the
OTA must be encrypted) and R8 (check j: two values, not three).

| Check | The build fails when | Rule in `yaml-schema.md` | Source |
|---|---|---|---|
| a | the logger level is more verbose than DEBUG. A per-tag level needs no check of its own: ESPHome refuses a per-tag level that is more verbose than the global level (`core-contracts.md`, Deviations item 11) | R3 | plan S8 |
| b | UART debug is on for the panel UART | R4 | plan S8 |
| c | `stream_server`, or any other component, uses the panel UART | R5, R14 | plan S8 |
| d | `api: reboot_timeout` is not `0s` | R1 | plan S8 |
| e | the Wi-Fi `reboot_timeout` is not written out | R2 | plan S8 |
| f | on a device build an allow flag of a block that is in use is not written in the YAML. The flags default to off, and each one must still be a visible choice. | R20 | plan, "Decisions" |
| g | the capture endpoint is on and the token is missing or shorter than 16 characters. 32 or more is the advice. | section 3.7 | spike B2 |
| h | the cloud role is on and no host or panel id is given, or the core is given a default for either | section 3.5 | plan, contract 6 |
| i | the node name is `alarm`, or a host YAML holds `!secret` or a host that is not loopback | R11, R18 | design README |
| j | the API key and the capture token are the same value. There is no third value to compare any more: with the encrypted OTA that rule R7 requires, the installed ESPHome uses the API key as the OTA key | R8 | plan, "Decisions". Changed after the Phase 1 review |
| k | the observer build has any allow flag on or the cloud role on | R19 | plan, contract 2 |
| l | a device build sets a key under `advanced:` without `bench: true` | section 5 | every panel-facing delay is unverified, so a changed one must be deliberate |
| m | core dumps to flash are enabled. A dump would copy the capture arena and the user codes out of RAM. | R21 | S6, S10 |

## 6. Where the sources disagree

1. **Code-bearing replies to the cloud.** The Python forwards a settings reply with a sensitive
   index when the cloud's own request listed that index. A test pins it (arb-50), and the request
   in that test is one the real cloud sends. Plan S6 says such replies never reach the cloud.
   Pick: the plan. Gate G-C13 is written to the plan. What the cloud then does with a read that
   gets no answer is unknown, so this is `open-rulings.md` R-06 and needs a decision.
   **Answered on 17 Dec 2026: the Python, not the plan.** The user chose to send the cloud what
   it asks for. G-C13 is written to the Python again, S6 was reworded, and G-N08 and G-N09 are
   retired.
2. **A read that opens a session while armed.** `async_get` runs with the looser check
   (mgr:1238-1243), and the engine may fall back to a download session (eng:932-984). So the
   Python can send a login to an armed panel and rely on the panel's refusal (eng-19). Plan S3
   says no session unless disarmed and idle. Pick: the plan. A session-less read may run while
   armed (G-K01h). A session never does (G-K01g).
3. **`allow_download`.** Off in `arbiter.py` (arb:319), on in the live options (cu:87). The plan
   says every allow flag defaults off. Pick: the plan, with check f so that the choice is
   written down. With it off the cloud resends its 09 every 10 s and closes the link after about
   60 s (seen live, note: SPEC.md 13b), so the live YAML will almost certainly turn it on. R-05.
   The same holds for `cloud.allow_images` (G-C23): on live, off in the schema.
4. **Captures nobody asked for through the cloud.** The Python leaves them alone (arb-27,
   flm-20), because pyvisonic was there to acknowledge its own. G0 says the firmware reassembles
   and acknowledges every capture. Pick: G0. Posting to the cloud stays limited to captures the
   cloud asked for (`film-streaming.md` section 10).
5. **Siren, panic, mute.** D1 section 2c rules them DROP pending G0. G0 section 2 says they are
   gated. Pick: G0. They are built, each behind a flag that is off (G-N03). The census found mute
   and panic in use today (`ha-surface.md` section 12). Fire and emergency are not offered by the
   surface (`ha-surface.md` section 7.2): the gate covers them if they ever are. R-20.
6. **Who acknowledges the F4-07.** The comment at arb:831 says pyvisonic sends F4-10 after the
   panel's ACK. The pinned source does not (mh:1162-1163). Pick: the source. This is conflict X-2
   of `timing-contract.md`.
7. **A code sent by Home Assistant.** Upstream uses a given code when it is four digits
   (ha:coordinator_direct.py:387-401). The design chose code-less commands, and the surface
   ignores a code that comes with a call. Pick: ignore it (G-H04). The firmware then has one
   source of user codes, the build (`panel.user_code`), and no code ever arrives over the API.

## 7. Counts

| Group | Gates | With no Python test |
|---|---|---|
| Cloud side (G-C) | 25 | 2 |
| Config side (G-K) | 27 | 3 |
| Home Assistant side (G-H) | 6 | 6 |
| New (G-N) | 25, of which 2 are retired (G-N08, G-N09) | 23, of which 21 are to be built: neither retired gate had a Python test |
| Total | 83, of which 81 are to be built | 34, of which 32 are to be built |

The counts are checked by `grep` over this file. The thirteen build checks of section 5 are one
gate (G-N18). The three config gates with no Python test are G-K01b, G-K01f and G-K01h: the code is
there, no test reaches it. The two cloud gates with no Python test are G-C24 and G-C25, added after
the Phase 1 review.

## 8. Gates whose value is a build flag

These gates are built with a default that a build can change. Every flag below is off in the
schema, so a build that says nothing gets the safe value. Turning a flag on widens what the
peer may ask; every other gate still applies.

| Gate | Default |
|---|---|
| G-N04, limited mode | no boot login unless disarmed and idle. Limited mode does not block a command: the user code is in the build |
| G-H04 | the build's user code is used in every running mode. No code is taken from Home Assistant |
| G-C13 | a code-bearing settings reply is forwarded only when the cloud asked for it. G-N08 and G-N09 are retired |
| G-K12, G-N21, G-N22 | flags off in the schema |
| G-N06, G-K11 | 30 tokens, reserves 4 and 2, a corrupt record is an empty bucket |
| G-C07, G-C23, G-N10 | flags off in the schema. A cloud login is dropped while the panel is not safe |
| G-C05 | one flag for cloud arm and cloud disarm |
| G-N03 | mute, panic and siren are built, each flag off in the schema |
| G-H03, G-N23 | flags off in the schema |
| G-N15 | the token is checked on a plain HTTP endpoint on the LAN |
| G-N16 | park before an OTA. The firmware does not refuse an OTA while armed. A `Safe to update` sensor tells Home Assistant |
| G-C24 | `cloud.allow_code_reads` off in the schema. With it off a code read is acknowledged with no data |
| G-C25 | `cloud.allow_mute` off in the schema. The mute list is empty until a capture shows the body |
| G-N24 | fixed |
| G-H05 | a command is refused with `busy` in the master's download and in flood silence, and is written in the restart wait |

## Changed in consolidation

End of Phase 1, 17 Dec 2026. No gate was added, removed or renumbered. The counts of section 7
stand.

| Where | Before | Now | Why |
|---|---|---|---|
| Check a | "the logger level, or any per-tag level, is more verbose than DEBUG" | the global level only | the core package found that ESPHome itself refuses a per-tag level above the global level, so such a check could never fire |
| Check m | "not there yet: a request to that package" | rule R21 of `yaml-schema.md` | the schema had the same rule as a candidate. They are one rule. It is not built yet |
| Section 5, intro | rules "R1 to R20" | "R1 to R21", and which checks are built | as above |
| Section 6 | points written in the order 5, 7, 6 | 5, 6, 7 | a rendered list counts in order, so "point 7" pointed at the wrong paragraph |
| G-C20 | the cache as in the Python | the same property, for the redesigned cache | R-34 |
| G-N03 | no note on test support | says the three commands are PORT, and that mute and the siren trigger have no mock and no oracle | `reachability-crosscheck.md` section 8 |
| Section 0 | fixture codes not named | points to the frozen fixture values | the packages used three different download codes |
| Section 8 | not there | the gates whose default waits for a ruling | so that a provisional default is marked as one |

Already done before this pass, and checked: G-H04 ignores a code sent by Home Assistant. The
four allow flags that the schema added have gates (G-C23, G-N21, G-N22, G-N23). The config
engine has its three gates (G-K12, G-N21, G-N22).

### After the design answers, 17 Dec 2026

Two gates were retired. No id was reused. Three C++ test names changed, which the freeze allows
only with a row here.

| Where | Before | Now | Why |
|---|---|---|---|
| S6 | "User codes live in RAM only. The download code is a build secret. Neither reaches the store, logs, API state or cloud-bound frames. Code-bearing setting replies never reach the cloud" | both codes are build secrets. Neither reaches the store, logs, API state, events or action results. A code-bearing reply reaches the cloud only as the answer to the cloud's own request | R-03: the user code comes from YAML. R-06: answered B |
| G-C13 | "is not forwarded ... S6 says never". Test `gate_c13_code_bearing_reply_never_forwarded`. The cloud log "must hold no record with a sensitive index" | forwarded when the cloud's request listed the index. Test `gate_c13_code_bearing_reply_only_when_asked` | R-06 answered B. It is the Python's rule, so arb-50 keeps its Python expectation |
| G-N08 | a cloud EEPROM read of a sensitive range is refused unacknowledged. Test `gate_n08_cloud_read_of_code_bytes_refused` | retired, not built | R-06 answered B |
| G-N09 | a table reply for a sensitive table is never forwarded. Test `gate_n09_sensitive_table_reply_never_forwarded` | retired, not built | R-06 answered B |
| G-H04 | "The held user code is used, and only when the master has reached Powerlink or Standard Plus. With no held code the command is refused." Test `gate_h04_no_held_code_means_refuse` | the build's user code is used in every running mode. Test `gate_h04_code_from_home_assistant_is_ignored` | R-03: there is always a code |
| G-N07 | download code only | also: the build's user code is never replaced by one read from the panel | R-03 |
| G-N12 | "Nothing the config engine causes reaches the cloud". Test `gate_n12_config_traffic_never_reaches_cloud` | the master's own traffic is named too. Test `gate_n12_config_and_master_traffic_never_reaches_cloud` | with R-06 answered B this gate is what keeps the master's download from the cloud, so it says so |
| G-N14 | "User codes read from the panel are never written to the store, a log, an entity state or attribute, an action result or a cloud frame". Test `gate_n14_user_code_only_in_ram` | covers the build's code and the panel's user table. Events are named. "A cloud frame" became "a cloud-bound frame of the firmware's own accord". Test `gate_n14_no_user_code_in_store_log_or_state` | R-03 and R-06 |
| Section 1, call order | "G-C05 to G-C07 and G-N08, G-C22" | "G-C05 to G-C07, G-C22" | G-N08 is retired |
| Section 7 | 79 gates, 30 with no Python test | 79 ids, 77 to be built, 28 of them with no Python test | two retired, and neither had one |
| G-N13 | redacts ENROL, bypass and baud frames like the logins | names the arm, mute, siren and panic frames too | each carries the user code, which is now a build secret, and mute, siren and panic are ported |
| Section 8 | "Defaults that wait for a decision", each provisional | how each was settled | the design questions were answered |

### After the closure packages, 17 Dec 2026

No gate changed.

| Where | Before | Now | Why |
|---|---|---|---|
| Section 0, fixture codes | "One caveat until the mock panel is changed: it still holds 8642 as its download code" | the mock panel holds the fixture codes | the mocks closure package |
| G-N03 | "They have no oracle scenario, and the mock panel has no model for mute or for the siren trigger yet" | each has a model and a trace | the same |
| Section 5, build checks | "`core-contracts.md` section 10.5 says which are built today: a, b, d, e and the `stream_server` half of c" | all thirteen are built, each with a refused and an accepted YAML | the firmware closure package. `make validate`, `make layout-proof` |

### Changed after the Phase 1 review, 18 Dec 2026

Five adversarial reviews (not published). Three gates were added: G-C24, G-C25 and
G-N24. No id was reused or renumbered. One C++ test name was replaced and one was added.

| Where | Before | Now | Why |
|---|---|---|---|
| S1 | "No cloud arm, write or download unless its own flag is on. A refusal is never acknowledged" | mute and code reads are named. A code read with its flag off is acknowledged with no data, and is not a refusal | security review, findings B1 and M5 |
| S3 | the test, with no word on repeat logins | made for every login at its own grant | design review, blocker 1 |
| S5 | "an arm waits at most 10 s" | 10 s after the session end, 18 s from the call in the worst case | design review, finding 19. `tests/panel_config/test_manager.py:800-835` pins the 10 s from the session end only |
| S6 | "only as the answer to the cloud's own request" | and only with `cloud.allow_code_reads` on. A compiled-in code is recoverable from the image | security review, finding B1 |
| S7 | origin only | also: a command is judged by what it does | security review, finding M5 |
| G-C01 | the class list | also says that reads have no flag, and what that gives the peer | security review, finding B1 |
| G-C05 | "A1 (arm and disarm) needs `cloud.allow_arm`" | an allowlist of mode bytes. Mute is G-C25 | security review, finding M5 |
| G-C08 | no exception | the acknowledged code read | the ruling for blocker 1 |
| G-C13 | forwarded when the cloud asked | the same, when the flag is on | the same |
| G-C24, G-C25, G-N24 | not there | new | the rulings made for the review |
| G-K05 | "the reply would cross the line in clear" as the reason | it binds the engine only. The cloud's read can put the code on the line | security review, finding B1, fix 5 |
| G-H05 | "A command is refused while the master downloads, in flood recovery, or outside the working modes". Test `gate_h05_command_refused_in_download_and_recovery` | the readiness rule. Test `gate_h05_command_accepted_whenever_the_line_is_up` | design review, blocker 2: the old text refused every command while the master was starting or waiting to restart |
| G-N04 | the first login of a start | every login. A second test: `gate_n04_no_repeat_login_after_the_panel_is_armed` | design review, blocker 1 |
| G-N10 | no word on a second login | dropped | the same |
| G-N17 | "A corrupt store record" | a record that cannot be read. A budget that is missing while `store_mark` is there is lost, and empty | core review, finding 8 |
| Check j | three different values | two: the API key and the capture token | security review, finding M1. The installed ESPHome refuses an OTA key that differs from the API key |
| Section 6, point 7 | "one source of user codes, the panel" | the build | security review, minor m7 |
| Section 7 | 79 ids, 77 to be built, 28 with no Python test | 82, 80 and 31 | three new gates |

### Changed after the re-review, 18 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| G-C25 | mute is A1 with mode 0B only | also B0 00 3E with a body on the mute list, which is empty until a capture shows the body. Every other 3E body, the cloud's live mute included for now, is a write | the live cloud mute test of 18 Dec 2026 (the design decisions (not published) item 8). Security review M5, re-review |

### The partition gate, 21 Dec 2026

No gate id was added: the rule is part of S3.

| Where | Before | Now | Why |
|---|---|---|---|
| S3 | partition 1's state only, whatever the panel's partitions | also: a config write, enrol, remove or refresh is refused with `partitions` while the panel reports more than one partition in use. An unknown count does not refuse | S3 reads partition 1 only, so on a partitioned panel another partition could be armed or in a delay. A deliberate decision |

### The LTE guard, 29 Dec 2026

One gate is new. It has no row in the tables above because it is not about a command.

| Gate | What it enforces | Default | Lives in | C++ test | Inv |
|---|---|---|---|---|---|
| G-N25 | Over LTE only the control centre's own connections pass, outbound only, and the lookup of its name. No new connection comes in, from anyone. The API, updates, the capture endpoint, ping and IPv6 are dropped both ways. The rules start empty and pass nothing but the query | Fixed wherever `modem:` is in the build (R24) | `vc_lte_guard.cpp`, on the PPP interface (`va_lte.cpp`) | `lte_out_only_to_the_control_centre`, `lte_in_only_answers_from_the_control_centre`, `lte_dns_only_for_our_own_query`, `lte_fragments_ipv6_and_short_packets_are_dropped`, `lte_empty_rules_pass_nothing` | S8 |

## Added by the Apple Home work, 30 Dec 2026

| Gate | What it enforces | Default | Lives in | C++ test | Inv |
|---|---|---|---|---|---|
| G-N26 | A command from Apple Home needs a flag of `apple_home:`, and one from the board's page a flag of `web:`. No flag of another origin opens it, nor the other way round. Neither can send a panic or a siren: no flag for that exists. G-N24 holds for each with its own two flags | off, and the blocks are absent | `vc_command_desk.cpp`, origins `kHome` and `kWeb` | `gate_n26_apple_home_and_the_page_have_flags_of_their_own` | S1, S7 |

**S10, amended.** With `apple_home.allow_pictures` or `web.allow_pictures`, the newest picture of
each camera stays in RAM until a newer one comes or the board restarts. It is served over a
paired, encrypted HomeKit connection, as SRTP to the phone that asked, or to a signed request of
the page. The capture arena and its endpoint are unchanged: a picture is copied out of the arena,
never kept there.
