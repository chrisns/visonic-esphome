# What each Home Assistant entity means (haent, 20 Dec 2026)

Every entity the firmware exposes, held against the reference integration
(`custom_components/visonic` in visonic-pr-uplink, pyvisonic 4.1.6 under `third_party`). The
question for each row: does the entity tell the truth, and is it the truth the reference tells?
`ha-surface.md` section 2 and 3 define the words. This file is the audit, and the rulings for
the three entities that read wrong on a real panel on 19 Dec 2026.

Names added by this file: `kCloudHealthyMs`, `cloud_health()`, `CloudHealthIn`, `CloudHealth`,
`TroubleKind`, `kTroubleFromEvent`, `kTroubleFromStatusFlag`, `kTroubleFromPanelBattery`,
`kTroubleFromPanelComm`, `PanelView::trouble_kind`, `PanelView::trouble_sources`, the
`cloud_state` words of section 3, the `trouble` and `cloud` objects of the `status` action,
and the native tests `haent_*`.

## 1. The audit

"Same" means the firmware computes what the reference computes from the same panel bytes. The
basis of each verdict is in the row: the lines compared in this pass, a test, or "not re-checked
in this pass" (then the verdict is the one `ha-surface.md` and the parity work gave).

| Entity | Firmware source | Reference | Verdict |
|---|---|---|---|
| `Alarm` (alarm panel) | `alarm_value()` from the decoded partition status, siren and link (`vh_rules.cpp`); `unknown` without the link | `alarm_control_panel.py`, the partition state | Same mapping (`ha-surface.md` section 4, test `alarm_state_mapping_follows_every_row`). Unknown instead of the reference's last value when the link is down: stricter, on purpose |
| `Panel state` | `panel_word_text(view.word)`; `unknown` without the link | the `state` attribute | Same words (not re-checked in this pass) |
| `Ready` | partition flags bit 0x01 (A5 and B0 24), `update_partition()` | `panel_ready = sys_flags & 0x01` (`py_partition_state.py:443`) | Same source bit (compared in this pass). It did not change through the live arm home: unverified whether the panel clears the flag when armed. Open |
| `Alarm type` | `alarm_of()` in `vc_decoded_model.cpp` | `alarm` attribute (`get_partition_data`) | Same |
| `Last event` | coalesced panel events, `vh_event_text.cpp` | `lasteventname`, `lasteventaction` | Same texts, one sensor (not re-checked in this pass) |
| `Panel link` | line up and a valid frame within 60 s | the integration's connection state | Stricter (R-48). True |
| `Panel mode` | `mode_of()` | `emulationmode` | Same words, fewer of them (not re-checked in this pass) |
| `Limited mode reason` | the master's boot decision | none | New. True |
| `Code mismatch` | the master's code checks | none | New. True |
| `Panel trouble` | `PanelState::trouble() != none` | `PANEL_PROBLEM`: `evaluate_trouble(determine_trouble())` (`binary_sensor.py:216`) | Same: compared line by line in this pass, and pinned by `haent_panel_trouble_names_its_kind_and_source_as_pyvisonic_does`. The oracle parity run does not compare this field. See section 4 |
| `Trouble detail` (optional) | `trouble_kind_text(view.trouble_kind)` | the panel's `trouble` attribute | Same words since haent. It read `panel` for every kind before |
| Panel tamper | `PartitionState::tamper` (B0 24 control 0x40, tamper events). No entity | `PANEL_TAMPER` binary sensor | Absent. Not folded into `Panel trouble` (the old text of `ha-surface.md` said it was; the code never did, and neither does the reference) |
| Panel battery | B0 24 control 0x02 and the panel low battery event. No entity of its own | `battery_level` attribute (0 or 100) | Folded into `Panel trouble`, kind `battery` |
| AC power | the AC fail and fuse events | trouble kind `power` | Folded into `Panel trouble`, kind `power` |
| Jamming | the RF jamming event | trouble kind `jamming` | Folded into `Panel trouble`, kind `jamming` |
| `Last command` | the hub's command function | none | New. True |
| `Store reset`, `Restart needed`, `Safe to update` | the store and the boot | none | New. True |
| `Capture active`, `Captures queued`, `Capture zone`, `Last capture` | the image stream mode and the shelf | the image entities | True (`camera-e2e.md`) |
| `Alarm cause`, `Alarm source`, `Alarm zone` | the narrator (`vh_narrator.cpp`) | none | New. True (the alarm streams work) |
| `Cloud link` | was never fed: always off. Now `cloud_health()` | the cloud coordinator's connection | Fixed. Section 3 |
| `Cloud state` | was never fed: always `off`. Now `cloud_health()` | none | Fixed. Section 3 |
| `Zone NN` | the zone's open bit | the zone's `state` | Same (the parity run, `parity.md`) |
| `Zone NN trigger` | the trigger report past the baseline | the trigger attribute | Same (`ha-surface.md` 3.1; not re-checked in this pass) |
| `Zone NN bypass` | the zone's bypass bit | the bypass switch | Same (not re-checked in this pass) |
| `Zone NN battery low` | A5 02 bytes 6 to 9 (`vc_decode.cpp` `handle_a5` case 2) and the zone low battery events | `DO_BATTERY` on A5 02 bytes 6 to 9 (`py_visonic_message_handling.py:437`) | Same source bytes (compared in this pass). Several read on live: not checked against the keypad |
| `Zone NN trouble` | tamper, missing, inactive, one-way or trouble (`zone_trouble()`) | `ZONE_PROBLEM`: the zone's `problem` from its last event | Wider than the reference, on purpose (B1 Z4: "folds tamper, missing, inactive, one-way and trouble") |
| `Zone NN tamper` | the zone's tamper bit | `ZONE_TAMPER` | Same (not re-checked in this pass) |
| Config selects and switches | the config engine's read-back value; no state until a value has been read (`publish_config_`) | the panel config entities | True by design ("never optimistic"). All six selects read `unknown` on a real panel since boot: open, whether the automatic refresh has run |

## 2. How the three wrong readings were found

Read-only observation of the live states (GET `/api/states`), the morning of 20 Dec 2026:
`Cloud link` off and `Cloud state` `off` since boot, `Panel trouble` on from the first decoded
state, while the panel was in normal armed-home state, PowerManage showed it connected, and
the firmware's cloud session worked.

## 3. Cloud link and Cloud state

**Cause.** `PanelView::cloud_link` and `PanelView::cloud` had no writer. The decoded model
copies the last view into each refresh, so the defaults (off, `off`) stayed for ever.

**Ruling.** `CloudSide::feed` computes `cloud_health()` every pass and hands it to the model
(`DecodedPanelModel::set_cloud`). Inputs: the cloud pause and its reason, the link's state and
last close, whether the last dial failed, the time of the last frame of the cloud that parsed
and opened (`CloudLink::last_good`), the time of the last good keep-alive
(`UplinkJobs::Stats::last_poll_ok_ms`) and the keep-alive failures in a row. Times are compared
by subtraction on the monotonic now.

`Cloud link` is on while the session is up, or while a keep-alive or a session worked within
`kCloudHealthyMs`, 240 s. That is the cloud's own offline timer (`mock-cloud.md`,
`online.timer`): the entity goes off when the Visonic app would show the panel offline. The
session on port 5001 is short by design (the cloud asks, the panel talks, the cloud hangs up),
so "session up" alone was wrong most of the time. R-15 needs nothing extra: with the panel
unreachable the keep-alive stops and the link goes off 240 s later.

`Cloud state` is one word, the first that holds:

| Word | When |
|---|---|
| `off` | no cloud role in this build, or it did not start |
| `waiting_for_panel` | the cloud is paused because the panel is unreachable (R-15) |
| `paused` | the cloud is paused for the master (its start, its download, flood silence) |
| `dry_run` | `cloud.dry_run` is on (`yaml-schema.md`): the role forwards nothing to the panel |
| `error_keepalive_failed` | 3 keep-alives in a row failed (`kKeepAliveWarnAfter`) |
| `keepalive_ok` | the last keep-alive succeeded within 240 s |
| `in_session` | the session is up (or closing after a hang-up) |
| `connecting` | a dial is in progress |
| `idle` | no keep-alive success in 240 s, but a session worked within 240 s |
| `error_connect_failed` | the last dial failed |
| `error_no_ack`, `error_nak`, `error_rx_watchdog`, `error_closed_by_cloud` | how the last session ended |
| `connecting` | nothing has worked yet, or only a hang-up long ago: the next dial is on its way |

The keep-alive comes before the session on purpose: on a healthy night the panel's short
sessions come and go every few minutes, and the entity rests on `keepalive_ok` instead of
writing a new state to Home Assistant at each one. `connected` and `backing_off` are retired:
nothing ever set them. `dry_run` is kept and is now set.

Tests: `haent_cloud_link_follows_the_keepalive_and_the_cloud_offline_timer`
(`tests/native/test_fixt.cpp`, the whole core with the mock panel, refused dials and a working
then failing keep-alive; it fails with the wiring line removed),
`haent_cloud_health_words_and_link` (`test_cloud_side.cpp`, every word),
`haent_cloud_entities_show_the_cloud_sides_verdict` (`tests/ha6/test_actions.cpp`, the surface
and the `status` action). And through the API to a real Home Assistant:
`test_a_slow_cloud_upload_does_not_starve_home_assistant` (`tests/camera/test_camera_e2e.py`,
make camera-e2e) now waits for `Cloud link` on and a healthy `Cloud state` against the mock
cloud. It timed out with the wiring line removed (checked 20 Dec 2026).

## 4. Panel trouble

**What it is.** pyvisonic's `determine_trouble()`: a trouble event's kind until its restore,
else communication (B0 24 control byte bit 0x20), else battery (B0 24 control bit 0x02, or the
panel low battery event), else general (the partition flags' bit 0x04, from A5 and B0 24). The
firmware's `PanelState::trouble()` and the decode paths (`decode_24`, `update_partition`, the
A5 status at `vc_decode.cpp` case 4, `update_partition_status` with `flags & 0x7F`) were
compared line by line with `py_visonic_message_b0_chunk.py:329-366`,
`py_visonic_message_base.py:183-218`, `py_visonic_message_handling.py:461-485` and
`py_partition_state.py:293-303, 412-453`. They agree. No bit is decoded differently.

**Why it reads on.** Not proven for the night of 19 Dec: this pass may not read the live logs.
It went on at the first decoded state (the same second as `Ready`), so it comes from a state
frame, not an event. The evidence:

- One real B0 03 24 frame of this panel is in the repo (vector `frm-18-0082` in
  `tests/vectors/frm_parse_b0.jsonl`, from 16 Dec 2026 while the reference integration was the
  master; `docs/reviews/phase1/security.md` finding on the scrubber). Its control byte is 0x20,
  communication trouble, and its partition flags are 0x84, the trouble bit set. So under the
  reference the same panel already read trouble, kind `communication`.
- The live node showed zone battery-low sensors on at the same time. A PowerMaster sets the
  partition trouble bit while any device has trouble.
- pyvisonic's own sample B0 24 frames (comments at `py_visonic_message_b0_chunk.py:577, 584,
  595`) carry partition flags 0x85 (trouble set) and control 0x02.

So the reference integration, on this panel, shows its `Trouble` problem sensor on too. The
entity tells the truth: the panel reports trouble. The most likely source is the panel's own
communication trouble bit (its own reporting path, which the firmware does not replace), with
the device battery trouble behind the 0x04 bit.

**What changed.** No decode, no mask. The view now carries the kind and the inputs that set it
(`trouble_kind`, `trouble_sources`). `Trouble detail` shows the kind, and the `status` action
shows `"trouble":{"known":..,"kind":..,"sources":..}`, with sources from `event`,
`status_flag`, `panel_battery`, `panel_communication` joined by `+`. One call of the `status`
action on a real panel names the bit.

**Open.** Confirm on a real panel with the `status` action. If the sources read
`status_flag` alone while no zone or panel trouble exists on the keypad, that is a finding
against the reference too, and needs a ruling (show the reference's truth, or
mask 0x04), not a silent change.

Tests: `haent_panel_trouble_names_its_kind_and_source_as_pyvisonic_does`
(`tests/native/test_fixt.cpp`, B0 24 frames through the decoder: each bit, the precedence, the
panel tamper not folded in, an AC fail event latched until its restore),
`haent_trouble_detail_and_status_name_the_kind_and_the_bit` (`tests/ha6/test_actions.cpp`).
