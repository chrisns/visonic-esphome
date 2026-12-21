# Options and state: where every setting and stored value lives

Work package WP4b, Phase 1. Design only. The YAML names are defined in `yaml-schema.md`.

`SRC/` is the reference Python tree (`custom_components/visonic/` of chrisns/visonic, branch pr/visonic-all at commit 0990cb0: davesmeghead/visonic plus my cloud uplink and panel configuration code, proposed upstream in its pull requests 302 and 303, the "oracle tree") at the oracle tag.

## 1. The homes

| Home | Meaning |
|---|---|
| YAML build option | a value in the `visonic:` block. Changing it means a new build and an OTA |
| YAML secret | the same, kept in the user's secrets file. Compiled into the image, like the API key |
| Timing | a named constant of the timing contract, with an optional `timing:` override in YAML |
| Store record | a versioned, checksummed record of at most 255 bytes under a fixed key (`core-contracts.md` section 9) |
| RAM only | lost at every restart, on purpose |
| Home Assistant side | the stock package or the registry (`ha-migration-map.md` section 3) |
| DROPPED | not carried, with the reason |

Two rules decide most rows:

1. **No option is in the store.** Every option is YAML. So a blank or corrupt store loses no
   option, no allow flag and no secret. `core-contracts.md` section 9.5 says a flag read from a
   bad record is off. With this design there is no such record: the flags are compiled in.
2. **No runtime entity holds an option** in the first version. The only entities a user can
   write to are the bypass switches and the config entities, and their values live in the panel.

## 2. Options on the config flow and the options flow

Count: **58**. That is every item of `build_config_items()` (`SRC/create_schema.py:205-458`),
and every item is on at least one form (`SRC/create_schema.py:113-140`). 51 of them are reachable
for an Ethernet entry in PowerLink mode, which is what runs live: forms `device`,
`form_ethernet`, `form_powerlink`, then `parameters10`, `12`, `13`, `15`, `16` and `17`
(`SRC/config_flow.py:291-328`, `914-963`). The other 7 appear only for a serial or a cloud entry.

"Cutover" means the value matters once: read the live value and copy it.

### 2.1 Connection (entry data)

| # | Name today | What it does | Home | New default | Blank or corrupt store | Cutover |
|---|---|---|---|---|---|---|
| 1 | `type` | Ethernet, serial or cloud | DROPPED. The firmware sits on the panel's UART | n/a | n/a | no |
| 2 | `panel_number` | which of several panels | DROPPED. One panel per node | n/a | n/a | no |
| 3 | `device` (serial only) | serial port path | YAML build option `uart_id` | the only UART | n/a | no |
| 4 | `host` | address of the TCP bridge | DROPPED. There is no bridge. The firmware does not listen on 10077 | n/a | n/a | no |
| 5 | `port` | port of the TCP bridge | DROPPED, as 4 | n/a | n/a | no |
| 6 | `esphome_entity_select` | the bridge's baud select entity | DROPPED. The firmware changes its own baud. `select.alarm_baud_rate` goes away | n/a | n/a | no |
| 7 | `external_url` (cloud only) | PowerManage server for the REST client mode | DROPPED. That mode (`SRC/coordinator_cloud.py`) is not ported | n/a | n/a | no |
| 8 | `email` (cloud only) | REST login | DROPPED, as 7 | n/a | n/a | no |
| 9 | `password` (cloud only) | REST login | DROPPED, as 7 | n/a | n/a | no |
| 10 | `code` (cloud only) | user code for the REST mode | DROPPED, as 7 | n/a | n/a | no |
| 11 | `panel_serial` (cloud only) | which panel of the account | DROPPED, as 7 | n/a | n/a | no |
| 12 | `scan_interval` (cloud only) | REST poll period | DROPPED, as 7 | n/a | n/a | no |
| 13 | `exclude_sensor` | zones to leave out | DROPPED. Slots that are not enrolled are hidden. An unwanted entity is disabled in Home Assistant | n/a | n/a | yes: if the live list is not empty, disable those entities after cutover |
| 14 | `exclude_switch` | X10 and PGM devices to leave out | DROPPED. X10 and PGM are not ported | n/a | n/a | no |
| 15 | `emulation_mode` | minimal, standard or PowerLink | DROPPED. The firmware always starts by EPROM download. Standard is a failure state. `mode: observer` is the read-only build | PowerLink | n/a | no |
| 16 | `download_code` | the EPROM download code | YAML secret `panel.download_code` | required, no default, never guessed | n/a | yes |
| 17 | `user_code_slot` | which user's code is used for commands | YAML secret `panel.user_code`: the code itself, not a slot. The firmware no longer takes the code it uses from the panel, so there is no slot to choose (the design answer to R-03, 17 Dec 2026) | required, no default | n/a | yes: the user supplies the code. The live slot number is not needed |
| 18 | `show_eeprom_attributes` | puts EPROM data in attributes | DROPPED. No attributes. The `status` action carries what is safe to show | n/a | n/a | no |
| 19 | `enable_keypad_alarm_entity` | a second alarm entity with a keypad | DROPPED. One alarm entity. Today's `_keypad` entity is a stale registry entry (census section 3) | n/a | n/a | no |

### 2.2 Alarm panel settings (form `parameters10`)

| # | Name today | What it does | Home | New default | Blank or corrupt store | Cutover |
|---|---|---|---|---|---|---|
| 20 | `siren_sounding` | which alarm kinds turn the siren entity on | DROPPED. No siren entity. `Alarm` is `triggered` for intruder alarms only (G0 ruling) and `Alarm type` says the kind | intruder only, fixed | n/a | no |
| 21 | `panel_state_notifications` | which conditions raise a persistent notification | Home Assistant side: an automation on `esphome.visonic_command_failed`, `Panel link` and the alarm state | none until the package is installed | n/a | yes: note the live list |
| 22 | `retry_connection_delay` | seconds before a failed start is tried again | Timing T-N18, the master restart delay (`timing:` key `master_restart_delay`). It is D1-3.6.4 | 90 s | n/a | yes |

### 2.3 Arm and disarm settings (form `parameters12`)

| # | Name today | What it does | Home | New default | Blank or corrupt store | Cutover |
|---|---|---|---|---|---|---|
| 23 | `arm_without_usercode` | the entity asks for no code to arm | DROPPED as an option. Fixed: Home Assistant never needs a code | no code | n/a | no |
| 24 | `arm_without_usercode_alarm_keypad` | the same for the keypad entity | DROPPED with 19 | n/a | n/a | no |
| 25 | `arm_home_enabled` | offers arm home | DROPPED as an option. Offered whenever `home_assistant.allow_arm` is on | on with the gate | n/a | no |
| 26 | `arm_night_enabled` | offers arm night, sent as home instant | DROPPED. The live entity does not offer it (census A5) and nothing uses it | not offered | n/a | no |
| 27 | `arm_away_instant` | arm away sends away instant | YAML build option `home_assistant.arm_away_instant` | false | n/a | yes |
| 28 | `arm_home_instant` | arm home sends home instant | YAML build option `home_assistant.arm_home_instant` | false | n/a | yes |
| 29 | `allow_remote_arm` | Home Assistant may arm | YAML build option `home_assistant.allow_arm` | false. The user's YAML sets true | n/a | no |
| 30 | `allow_remote_disarm` | Home Assistant may disarm | YAML build option `home_assistant.allow_disarm` | false. The user's YAML sets true | n/a | no |
| 31 | `allow_sensor_bypass` | Home Assistant may bypass zones | YAML build option `home_assistant.allow_bypass` | false | n/a | yes: question Q5 |

### 2.4 Log file settings (form `parameters13`)

| # | Name today | What it does | Home | New default | Blank or corrupt store | Cutover |
|---|---|---|---|---|---|---|
| 32 | `panellog_logentry_event` | an event per log entry | DROPPED. The event log command is not ported (D1 rules it DROP, and the service has no consumer) | n/a | n/a | no |
| 33 | `panellog_complete_event` | an event when the log is complete | DROPPED, as 32 | n/a | n/a | no |
| 34 | `panellog_reverse_order` | newest first | DROPPED, as 32 | n/a | n/a | no |
| 35 | `panellog_csv_add_title_row` | CSV title row | DROPPED, as 32 | n/a | n/a | no |
| 36 | `panellog_xml_filename` | XML file to write | DROPPED, as 32 | n/a | n/a | no |
| 37 | `panellog_csv_filename` | CSV file to write | DROPPED, as 32 | n/a | n/a | no |
| 38 | `panellog_max_entries` | how many entries to keep | DROPPED, as 32 | n/a | n/a | no |

### 2.5 Camera settings (form `parameters15`)

| # | Name today | What it does | Home | New default | Blank or corrupt store | Cutover |
|---|---|---|---|---|---|---|
| 39 | `image_media_path` | where frames, audio and clips are written | Home Assistant side: the package's download folder | n/a | n/a | yes: keep the folder so old clips stay listed |
| 40 | `image_single_frame` | keep stills, build no clip | Home Assistant side: the package builds a clip or not | clip | n/a | yes |

### 2.6 Cloud uplink (form `parameters16`)

| # | Name today | What it does | Home | New default | Blank or corrupt store | Cutover |
|---|---|---|---|---|---|---|
| 41 | `cloud_uplink` | turns the uplink on | YAML build option `cloud.enabled` | false | n/a | no |
| 42 | `cloud_uplink_panel_id` | the 6 hex digit panel id | YAML secret `panel.panel_id` | required when the uplink is on | n/a | yes |
| 43 | `cloud_uplink_host` | cloud server | YAML build option `cloud.host` | **required. Today it has a default** | n/a | yes |
| 44 | `cloud_uplink_port` | cloud server port | YAML build option `cloud.port` | **required. Today 5001 is the default** | n/a | yes |
| 45 | `cloud_uplink_update_url` | an extra URL to poll before connecting | DROPPED. Empty by default. The keep-alive polls the same script for the whole run (`SRC/cloud_uplink.py:73`) | n/a | n/a | yes: if the live value is not empty, raise it before Phase 4 |
| 46 | `cloud_uplink_allow_download` | the cloud may read panel settings | YAML build option `cloud.allow_download` | **false. Today true** | n/a | yes: question Q7 |
| 47 | `cloud_uplink_allow_write` | the cloud may change panel settings | YAML build option `cloud.allow_write` | false | n/a | yes |
| 48 | `cloud_uplink_allow_arm` | the cloud may arm and disarm | YAML build option `cloud.allow_arm` | false. The user's YAML sets true | n/a | no |
| 49 | `cloud_uplink_images` | camera files the cloud asked for are acknowledged and posted | YAML build option `cloud.allow_images` | **false. Today true** | n/a | yes: question Q7 |
| 50 | `cloud_uplink_keepalive` | idle seconds before a keep-alive frame on the session, 0 is off | YAML build option `cloud.session_keepalive` (timing contract T-S09) | 0 s | n/a | yes |
| 51 | `cloud_uplink_start_id` | first message id until one has been saved | YAML build option `cloud.start_id` (timing contract T-U04) | 6000 | it is used whenever the id record is blank or corrupt (section 5) | yes: seed it from Home Assistant's stored id |
| 52 | `cloud_uplink_backoff` | reconnect delay | Timing T-S10 | 5 s | n/a | yes |
| 53 | `cloud_uplink_backoff_max` | largest reconnect delay | Timing T-S11 | 300 s | n/a | yes |
| 54 | `cloud_uplink_window` | wait for the panel's first reply | Timing T-A11 | **2 s. Today's default is 10 s.** The timing contract starts from the code default, because one master does not queue behind another. Settled by default on 17 Dec 2026: ruling R-18 | n/a | yes |
| 55 | `cloud_uplink_max_window` | longest time for one cloud request | Timing T-A12 | **10 s. Today's default is 30 s.** Same reason. Settled by default on 17 Dec 2026: ruling R-18 | n/a | yes |
| 56 | `cloud_uplink_encryption` | turns DC-09 AES on | YAML secret: merged into 57. A key that is present turns it on | off | n/a | yes |
| 57 | `cloud_uplink_aes_key` | the AES key | YAML secret `cloud.encryption_key` | none | n/a | yes |

### 2.7 Panel configuration (form `parameters17`)

| # | Name today | What it does | Home | New default | Blank or corrupt store | Cutover |
|---|---|---|---|---|---|---|
| 58 | `panel_config` | turns on reading and changing settings, enrol and remove, and about 2,900 config entities | YAML build options `config.enabled`, `config.allow_write`, `config.allow_enrol`, `config.entities` | all false. One option becomes three gates, because an ESPHome action cannot be limited to administrators | n/a | yes: question Q8, answered on 17 Dec 2026: all three on in the example YAML |

### 2.8 Where the 58 went

| Home | Count | Rows |
|---|---:|---|
| DROPPED | 29 | 1, 2, 4 to 15, 18 to 20, 23 to 26, 32 to 38, 45 |
| YAML build option | 16 | 3, 27 to 31, 41, 43, 44, 46 to 51, 58 |
| YAML secret | 5 | 16, 17, 42, 56, 57 |
| Timing | 5 | 22, 52 to 55 |
| Home Assistant side | 3 | 21, 39, 40 |
| Runtime entity | 0 | |
| Store record | 0 | |

### 2.9 Defaults that change

| Today | New |
|---|---|
| the cloud may read panel settings: on | off unless YAML says so |
| camera files go to the cloud: on | off unless YAML says so |
| cloud host and port have defaults | required |
| notifications for connection problems and the siren: on | nothing until the Home Assistant package is installed |
| arm night offered | not offered |
| one switch for all of panel configuration | three gates, all off |
| un-enrolled zones do not exist | they exist as hidden slots |
| the cloud reply window is 10 s and the request ceiling 30 s | 2 s and 10 s (timing contract T-A11, T-A12) |
| the user code is read from the panel at every start and held in RAM | it is a secret in the YAML, compiled in (R-03, answered 17 Dec 2026) |

## 3. Values that are stored today but are on no form

| Name today | What it does | Home | New default | Blank or corrupt store | Cutover |
|---|---|---|---|---|---|
| `baud` in entry data (`SRC/__init__.py:425`, `SRC/direct/ha_adapter.py:364-370`) | the baud that last worked. The panel keeps its baud across the firmware's restarts | Store record `baud` | n/a | the firmware probes 9600, then 38400. The cost is a slower start, at most one probe timeout | yes: the bridge's `select.alarm_baud_rate` says what the panel is at |
| `image_queue_max` in options (`SRC/const.py:54-55`) | capture requests held behind an active one | YAML build option `captures.request_queue` | 5 | n/a | yes |
| `motion_off_delay`, removed by the version 8 migration (`SRC/__init__.py:469-477`). It was 120 s | how long a PIR sensor stayed on | YAML build option `zones.trigger_hold`, used only with `zones.trigger_pulse` | 120 s | n/a | no |
| `magnet_closed_delay`, `emergency_off_delay`, removed with it | hold times for contacts and smoke | DROPPED. Contacts report open and closed. Smoke uses the trigger shape | n/a | n/a | no |
| `title`, `name` in entry data | config entry title | DROPPED. The ESPHome node name and friendly name | n/a | n/a | yes: question Q14 |
| `cloud_app_id`, `cloud_user_token`, `cloud_session_token` | REST cloud mode identity | DROPPED with rows 7 to 12 | n/a | n/a | no |
| `exclude_x10`, `force_numeric_keypad`, `usage` | old or display-only keys | DROPPED | n/a | n/a | no |
| config entry version 8 | migration marker | DROPPED. Store records carry their own version byte | n/a | n/a | no |

## 4. Values the Python stores or caches

### 4.1 Persisted today

| Name today | What it does | Home | Blank or corrupt store | Cutover |
|---|---|---|---|---|
| `last_msg_id` in `.storage/visonic.cloud_uplink.<entry>` (`SRC/cloud_uplink.py:189-191`, `328-360`) | the last message id used towards the cloud | Store record `msgid`, by the rule of section 5 | start at `cloud.start_id`. The cloud's next request pulls the counter forward. A clash costs one dropped frame | yes: seed |
| Device registry: one device per zone with the user's name and area (`SRC/platform_manager.py:400-451`) | zone names and areas | Home Assistant side: entity names and areas, written by the migration tool | n/a | yes |
| Entity registry: ids, labels, Assist exposure, "Show as" (census C13) | the user's customisation | Home Assistant side, copied by the migration tool | n/a | yes |
| Files: frames, audio, clips under the media folder (`SRC/image_manager.py:272-341`) | capture history | Home Assistant side. The firmware keeps no file | n/a | keep the folder |
| Files: event log as CSV and XML (`SRC/panel_event_logger.py:202-307`) | event log export | DROPPED with rows 32 to 38 | n/a | no |
| Last state of every entity, restored by Home Assistant | state across an integration reload | RAM only. Nothing is restored. After a restart every entity is unknown until the panel reports | n/a | no |

### 4.2 Held in memory today

| Name today | What it does | Home | Blank or corrupt store | Cutover |
|---|---|---|---|---|
| Enrolment set and sensor types (pyvisonic, from the EPROM download) | which zones exist and what they are | RAM, rebuilt at every start. A copy is the store record `zone_table`: per slot, enrolled or not and the shape | the firmware holds setup until the panel's list is read. If that fails too, every slot is shown (`ha-surface.md` section 6) | no |
| Panel state, zone states, trigger counters, bypass state | the live model | RAM only. Never stored (B2 rule 5) | n/a | no |
| Trigger baseline (`SRC/event.py:120-131`) | stops a false trigger after an outage | RAM only. Taken again at every start and every link recovery | n/a | no |
| User code read from the panel | lets Home Assistant disarm without a code | The code that is used is no longer read from the panel: it is the YAML secret `panel.user_code`, compiled in (S6, R-03). The panel's user table still arrives with the start-up download. It stays in RAM and is used only for the `Code mismatch` check | n/a | yes: the user puts the code in the secrets file |
| Download code handed to the engine (`SRC/panel_config/manager.py:375`) | session login | compiled in (YAML secret). Never in the store (S6) | n/a | no |
| EPROM image and settings arrays (pyvisonic) | the panel's memory, codes included | RAM only, in a static buffer, read again at every start. Never stored | n/a | no |
| Config value cache `_values` (`SRC/panel_config/manager.py:368`) | values read back from the panel | RAM only. Config entities have no state until the first refresh after a restart | n/a | no |
| `_unreadable`, `_session_failures`, `_deferred` (`manager.py:371-383`) | which settings to stop retrying | RAM only | n/a | no |
| `_seeded` (`manager.py:372`) | values borrowed from pyvisonic | DROPPED. The master and the engine share one model | n/a | no |
| Session budget `_session_read_at`, `SESSION_BUDGET` 3600 s (`manager.py:100`, `382`) | at most one automatic session pass an hour | RAM only, as the config engine's own rule (gate G-K11: at most 6 automatic sessions an hour). What survives a restart is the login budget in the next row | n/a | no |
| Firmware-wide login budget (new in G0 section 2) | caps logins across restarts and recovery | Store record `login_budget`: the token count (`line-scheduler.md` section 8; timing contract T-N01: 30 tokens, one back every 120 s of uptime). RAM alone would let a restart loop log in without limit | a record that is damaged or lost is an empty bucket (gate G-N17). Only a device that never wrote one gets a full bucket, and the record `store_mark` is how the firmware knows. After a lost record the first start waits 4 minutes for 2 tokens. Until the Phase 1 review: "blank: a full bucket", which on the ESP32 store also covered a damaged record | no |
| Core freshness, failure counters, retry timers (`manager.py:379-388`) | pacing of background refreshes | RAM only | n/a | no |
| Operation history, 20 entries (`manager.py:92`) | diagnostics | RAM only, as counters in the `status` action | n/a | no |
| Result of the code check (new) | whether the YAML user code is in the panel's user table, and whether the YAML download code was accepted | RAM only. Shown as `Code mismatch` and in the `status` action, never with a code | n/a | no |
| Download cache, 1 hour (`SRC/cloud_uplink.py:71`) | answers the cloud's repeated download cycle without a new session | RAM only. Emptied by any write, enrol or remove, as today. The cache is redesigned in Phase 4 and not ported as it is (ruling R-34). The lifetime and the home stay | after a restart the next cycle goes to the panel | no |
| Cloud backoff state (`SRC/direct/pl31/session.py:133-135`) | current reconnect delay | RAM only. A restart begins at the first delay | n/a | no |
| Replay window, 60 s (`session.py:49`) | drops a replayed encrypted frame | RAM only. Used only with the AES link. A restart forgets it. The timestamp window still applies | n/a | no |
| Clock offset learnt from a NAK (`session.py:50`) | corrects timestamps | RAM only | n/a | no |
| Session counters: connections, refused requests, last request, last keep-alive (`SRC/cloud_uplink.py:232-246`) | attributes of the uplink sensor | RAM only. In the `status` action | n/a | no |
| Hold and stealth flags (`SRC/cloud_uplink.py:274-294`) | sharing the line between two masters | DROPPED. One master | n/a | no |
| Keep-alive interval from the last reply, random token (`SRC/direct/pl31/keepalive.py:30-47`) | pacing of the HTTPS keep-alive | RAM only | n/a | no |
| Capture frames per camera, up to 15, and the last still (`SRC/image_manager.py:52-66`) | clip building and the image entity | RAM: the capture arena, about two files. Home Assistant keeps the rest | n/a | no |
| Capture request queue and "download active" timers (`SRC/image_manager.py:375-436`) | one capture at a time | RAM only | n/a | no |
| Panel event coalescing state (`SRC/direct/panel_event_coordinator.py:64-83`) | one event per arm, not three | RAM only | n/a | no |
| Connection statistics (`SRC/const.py:58-72`) | attributes of the connection sensor | RAM only. In the `status` action | n/a | no |
| Client log, 1,000 lines (`SRC/const.py:220`) | diagnostics download | DROPPED. The ESPHome logger, within S8 | n/a | no |
| Persistent notification id | one notification at a time | Home Assistant side | n/a | no |
| Job results (new) | answers of start-and-poll actions | RAM only. A job does not survive a restart | n/a | no |
| Capture id counter (new) | names a capture | RAM only. It starts from a random number at each boot | n/a | no |

### 4.3 Compiled in, not options and not state

| Today | New |
|---|---|
| Frame classes never forwarded to the cloud (`SRC/direct/pl31/arbiter.py:40`) | constants in the core |
| Sensitive setting filter: index list and address ranges (`SRC/panel_config/settings_map.py`, MAP section 1: 62 settings, 10 address ranges) | generated with the table. Address based, so it holds even for a map with no labels (G0 section 2) |
| Redaction rules | constants in the core (`core-contracts.md` section 8) |
| Settings map | generated const table, no RAM (MAP) |
| User code and download code (today: read from the panel, and an option) | compiled in from YAML secrets, in generated source and never as compiler flags (`yaml-schema.md` section 1). The image, the OTA and factory binaries and the build directory therefore hold both codes, and anyone with a copy of one of them, or with the board in hand, can read both codes out: there is no flash encryption (the design decisions (not published), "After the Phase 1 review") |

## 5. The message id across restarts

Facts from the Python:

- Ids run 1 to 9999 and wrap (`SRC/direct/pl31/codec.py:48`, `98-100`).
- One counter serves both directions. An id from the cloud that is ahead of the firmware's moves the firmware's
  forward (`session.py:610-612`). "Ahead" means up to 4,999 in front (`codec.py:103-106`).
- The firmware uses one id for each frame it originates: the hello at every connection
  (`session.py:478`), every panel frame it forwards (`session.py:697-709`), every keep-alive.
- A clash gets a DUH from the cloud and the frame is dropped (`session.py:627-631`).
- Today the last id is saved 10 s after use (`SRC/cloud_uplink.py:65`, `328-331`) and the next
  start continues from it. A crash inside those 10 s reuses ids.

Decision: **persist a reserved high-water mark.** This is timing contract row T-U01, with the
details it leaves open. `R` is `kMsgIdReserve`, 100 in that row.

1. The store record `msgid` holds one number, the mark.
2. The firmware only originates ids that are behind the mark.
3. At boot with a valid record: the first id is the mark. The new mark is the old one plus `R`.
   The record is written and synced before the cloud link opens.
4. While running: when the next id is within a quarter of `R` of the mark, the new mark is that
   id plus `R`, and a write is asked for. The store may delay the write, for example during an
   image stream. If the next id reaches the old mark first, the cloud role holds its own new
   frames, as it does when paused, until the write has landed. It still adopts ids from the
   cloud, and an adopted id moves the mark by the same rule.
5. Blank or corrupt record: the first id is `cloud.start_id` (T-U04), then rule 3.
6. All sums wrap inside 1 to 9999.

What this gives:

- After any restart the first id is ahead of every id the firmware originated before. No reuse.
- The jump at a restart is at most `R` ids. 100 is 2% of the 4,999 window, so the cloud still
  sees the new id as ahead.
- Flash writes: one per boot with the uplink on, and at most one per 75 ids. A full trip round
  the id space is at most 134 writes.
- Nothing is written when the uplink is off or in dry run.

How many ids a day the firmware uses has not been measured. Count it in the Phase 4 scenarios
and on hardware. Two reference points: one id every 10 s, which is the cloud hanging up and the
firmware redialling as fast as the Python allows, is 115 writes a day. One id a second without
pause, far above anything seen, is 1,152. If the real rate is high, `R` can rise to 512: the
jump is then still a tenth of the window, and one id a second is 225 writes a day. Whether a
rate is acceptable for the flash is for the store contract. The partition on the live device is
on the unverified list (G0 section 4).

Why not start from `cloud.start_id` at every boot: it would repeat ids the cloud saw hours
before, at every restart. The live system persists for that reason.

Cutover: Home Assistant holds the last id in `.storage/visonic.cloud_uplink.<entry id>`. Copy
that number plus one into `cloud.start_id` for the first flash, when the store is blank.

Unverified until the real cloud: that a forward jump of up to `R` is accepted. Today's restarts
only ever jump back.

## 6. What the store holds

| Record | Payload | Written when | Bound on writes | Blank or corrupt |
|---|---|---|---|---|
| `zone_table` | per slot: enrolled or not, and the shape. 64 bytes | the panel's list differs from the record: after the first read, after an enrol or a remove | a handful in the life of the device | setup is held for the zone list. If that fails every slot is shown. `Store reset` on |
| `msgid` | the mark, 2 bytes | section 5 | section 5 | `cloud.start_id` |
| `baud` | 1 byte | the working baud changes | once or twice in the life of the device | probe 9600, then 38400 |
| `login_budget` | the token count | before each login, at that login's grant, and at each refill step that changes the count (`line-scheduler.md` section 8) | two writes per login. None while the bucket is full | damaged or of another version: empty. Missing while `store_mark` is there: lost, empty. Missing with no `store_mark`: a new device, full (G-N17, `core-contracts.md` section 9, item 10) |
| `store_mark` | 1 byte, always the same value | once, after the first `login_budget` has been synced | one write in the life of the device | missing means the store never held a budget. With a budget missing, its presence says lost |
| `first_boot` | 1 byte: fresh or spent | fresh by the first-flash step (`tools/first_boot.py` on host; an NVS image on the ESP32, designed and not built). Spent by the firmware once, after the first budget and mark | one write by the firmware in the life of the device | only a sound, fresh marker with no budget and no mark makes a full bucket. `RecordId` 8 |
| `job_marker` | 4 bytes: the operation (`set_setting`, `enrol_start`, `remove_start`), the kind of device, its number, and a state byte | when a job that writes to the panel is granted its first login, and again when the job ends, to clear it | two writes per write job. None for reads | no job was interrupted |

Nothing else is stored. In particular: no allow flag, no option, no code, no key, no panel id,
no alarm state, no zone state, no capture, no setting value.

`job_marker` was added after the Phase 1 review and is not built yet. It is what lets a boot
say that a reset cut an enrol, a remove or a write short (`boot-recovery.md` rows R24 and R25,
`ha-surface.md` section 7.5). It will be `RecordId` 7: 6 is `store_mark`, which the code package
added on the same day. Its first write falls at a grant, on a
quiet line, and its clearing write after the release.

These seven names are the frozen names of the store records (`INDEX.md` section 11). Each is one
`RecordId` of `core-contracts.md` section 9, and the stored size of each is fixed for life. A
write is a flash sync on the loop thread, so each record is written at a quiet moment
(`line-scheduler.md` section 8 for the budget, section 5 here for the message id).

`Store reset` (`ha-surface.md` section 2) is on for a boot in which any record read as blank or
corrupt. The `status` action lists the state of each record.

## Changed in consolidation

End of Phase 1, 17 Dec 2026. No home and no default was changed.

| Where | Before | Now | Why |
|---|---|---|---|
| Row 22 | "Timing: the restart delay, D1-3.6.4" | Timing T-N18 | the timing contract gave the value a row and a YAML key |
| Rows 54 and 55 | the new defaults, unmarked | marked provisional under R-18 | they differ from what runs live |
| Download cache | "as today" | redesigned in Phase 4 (R-34) | the mock cloud showed the deployed cache drops a read that follows a probe |
| Section 6 | the four records | also says the names are frozen and when a record may be written | `core-contracts.md`: a sync writes flash on the loop thread |

### After the design answers, 17 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| Row 17 | YAML build option `panel.user_code_slot`, default 1 | YAML secret `panel.user_code` | R-03 answered: the code is in the YAML |
| Section 2.8 | YAML build option 17, YAML secret 4 | 16 and 5 | row 17 moved |
| Section 4.2, user code | "RAM only (S6)", read from the panel | compiled in. The panel's user table is used for the code check only | R-03 |
| Section 4.2, code check | not there | a RAM-only result behind `Code mismatch` | R-03 |
| Section 4.3 | no row for the codes | both codes are compiled in, and where they end up | R-03 |
| Rows 54, 55 | "Provisional: ruling R-18" | settled by default | no answer was given |
| Row 58 | "question Q8" | answered: all three on in the example YAML | Q8 |

### After the closure packages, 17 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| Section 4.2, login budget | "caps logins across restarts, watchdog and recovery" | "across restarts and recovery" | erratum E-13 in `reachability-crosscheck.md`: no watchdog expiry costs a login |
| Section 6 | the four records had names and no numbers | they are built: `RecordId` 2 to 5 in `components/visonic_core/vc_records.h`. `INDEX.md` section 11 has the numbers and sizes | the firmware closure package. Nothing in the table changed |

### Changed after the Phase 1 review, 18 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| Section 6, `login_budget` | "blank: full. Corrupt: empty" | damaged or lost: empty. Full only on a device that never wrote one | core review, finding 8 |
| Section 6, `store_mark` | not there | a fifth record, built by the code package | the same |
| Section 6, `job_marker` | not there | a sixth record, designed, not built | design review, finding 17. Cloud-ha review, finding 17 |
| Section 4.3, the two codes | the image and the binaries hold them | and they can be read back out of any copy | security review, "What a strings run over an image shows" |

Two rows of section 2 name flags whose meaning the review tightened, with no change to the
rows: `home_assistant.allow_arm` (an arm while armed also needs `allow_disarm`, gate G-N24)
and `cloud.allow_arm` (it no longer covers mute, gate G-C25). Two cloud flags are new and
replace no option of today: `cloud.allow_code_reads` and `cloud.allow_mute`
(`yaml-schema.md` section 3.5). Today's integration has no switch for either: it forwards
every read the cloud asks for, and admits a mute on the arm flag.
