# YAML schema for the `visonic` component

Work package WP4b, Phase 1. Design only. Entity, action and event names are in `ha-surface.md`.
Where each of today's options went is in `options-and-state.md`.

Status words as in `ha-surface.md` section 0: PROVEN (B2), READ, DESIGN. `ESPHOME/` is the
installed ESPHome 2026.10.2 source.

## 1. Shape

1. **One hub block.** The user writes one `visonic:` block. The component generates every entity
   from it in codegen (PROVEN B2: the spike's hub block made the alarm panel, the pool, selects,
   switches, a button and an event with no platform entries).
2. **The component is not a platform.** There is no `platform: visonic` under any entity type.
   The hub `AUTO_LOAD`s what it needs: `visonic_core`, `alarm_control_panel`, `binary_sensor`,
   `sensor`, `text_sensor`, `select`, `switch`, `button`, `event` and `json`. It depends on
   `api` and `uart`.
3. **Short for the common case.** The user declares no entity. A panel with the defaults
   needs the download code, the user code and the allow flags written out. Section 6 is the full example.
   The shortest valid block for a device is:

   ```yaml
   visonic:
     uart_id: panel_uart
     panel:
       download_code: !secret visonic_download_code
       user_code: !secret visonic_user_code
     home_assistant:
       allow_arm: false
       allow_disarm: false
       allow_bypass: false
       allow_mute: false
       allow_panic: false
       allow_siren: false
       allow_capture_request: false
   ```

   That is a panel Home Assistant can watch and cannot command.

4. **Every option is a build option.** No option in this schema is a runtime entity in the
   first version. A change is a new build and an OTA. That keeps the store free of options, so
   a blank store loses no setting (`options-and-state.md` section 1). The "runtime entity"
   column below says what could become one later.
5. **Every allow flag defaults to off** and is never a runtime entity. That is the user's
   decision. On a device build every allow flag of a block that is in use must also be written
   in the YAML (rule R20), so that each one is a visible choice.
6. **No default for the cloud host, the ports or the panel id** (plan core contract 6).
7. Options compile to constants. Core options reach the core as compiler flags
   (`core-contracts.md` section 10.2). **Secrets never travel as compiler flags**: a flag ends
   up in build logs. The download code, the user code, the panel id, the capture token and the
   encryption key are written into generated source, which stays in the build directory.

## 2. What the rest of the YAML must look like

The build fails in final validation unless all of these hold. Rows marked CC are already in
`core-contracts.md` section 10.5. The others are added by this schema.

| # | Rule | Why | Source |
|---|---|---|---|
| R1 | `api:` has `reboot_timeout: 0s` | Home Assistant being away must never reboot the alarm master | S8, CC |
| R2 | `wifi:` has `reboot_timeout` written in the YAML | the default is 15 minutes. Today's bridge has 1800 s. The cutover plan picks the value | S8, CC. Checked on the YAML before defaults are filled in (READ `ESPHOME/config.py:1330`, `CORE.raw_config`) |
| R3 | the logger level is DEBUG or lower | a higher level could print raw frames. There is no rule for per-tag levels: ESPHome itself refuses a per-tag level that is more verbose than the global level, so such a rule could never fire (`core-contracts.md`, Deviations item 11) | S8, CC |
| R4 | no `debug:` on the panel UART | it dumps raw bytes, codes included | S8, CC |
| R5 | no `stream_server`, and nothing else, on the panel UART: no other component, no `uart.write` action, no lambda that names the UART, and no second `uart:` entry on the same pins. Another `uart:` entry is scanned too: an automation in its `debug: sequence:` may not name the panel UART (re-review, probes p1 and p4) | a second writer on the panel line, or a second reader that steals its bytes. Until the Phase 1 review the built rule saw only a component that names the UART with `uart_id`, and three ordinary YAML spellings got past it (core review, finding 4). The code package widens the check | S8, CC, `safety-gates.md` section 5 check c |
| R6 | `api:` has `encryption: key:`, and no `mqtt:` sits beside it | the firmware has its own API key. With `mqtt:` every generated entity takes the stock MQTT component, so a broker with no key could disarm, bypass or write settings | DESIGN |
| R7 | an `ota:` entry of platform `esphome` has an `encryption:` block. In normal use it has no `password`. One exception is ESPHome's own: the single install that replaces firmware which still asks for a password, which is the cutover onto today's bridge board, needs `password` and `allow_plaintext_upload: true` beside `encryption:` in that one build. The build after it carries neither. When that build is made and checked is an input of the cutover plan | every image holds both alarm codes, so an update must not cross the LAN in clear, and a plaintext upload must be refused. With a password and no `encryption:` block the installed ESPHome offers encryption and still accepts plaintext, and a client that negotiates encryption is let in on the API key alone | READ `ESPHOME/components/esphome/ota/__init__.py:227-258` and `:351-361` (`USE_OTA_ENCRYPTION_REQUIRED`). Changed after the Phase 1 review: it was "has a `password`". The code package confirms the exact spelling when it builds the rule |
| R8 | the API key and the capture token are two different values, and so is an OTA password in the one build that still writes one (R7) | one leaked secret must not open the other. There is no separate OTA secret to compare: the installed ESPHome has one encryption key per device, and an OTA key that differs from the API key is a build error (READ `ESPHOME/components/esphome/ota/__init__.py:196-214`). So whoever holds the API key can also install firmware. The build cannot check that the values differ from other devices' secrets | DESIGN. Changed after the Phase 1 review: it compared three values |
| R9 | `api:` has `custom_services: true` and `homeassistant_services: true` | component-owned actions and device-fired events (PROVEN B2 D4, the spike YAML) | DESIGN |
| R10 | no `captive_portal:`, no `web_server:`, no `prometheus:` or `web_server_base:` (an unauthenticated listener with a plaintext `/update`), no `ota:` platform `web_server`, no `ap:` under `wifi:` | G0 section 2. 99 KB of flash and an open access point on an alarm | DESIGN |
| R11 | `esphome: name:` is not `alarm` | that is the rollback bridge. A build under that name could overwrite it | plan, "Rollback freeze" |
| R12 | `esphome: friendly_name:` is set | it is the prefix of every entity id (B2 B7) | DESIGN |
| R13 | the panel UART is 9600 baud, 8 data bits, no parity, 1 stop bit, with `rx_buffer_size` of at least 2048 and, unless `mode: observer`, `tx_buffer_size` of at least 512 | the boot baud. The firmware changes baud itself. Without a transmit ring `transmit` cannot be non-blocking, and without the receive ring the stall figures do not hold. The two ring sizes are CC | READ `ESPHOME/components/uart/__init__.py:447-457` (`final_validate_device_schema`) |
| R14 | the logger does not use the panel UART | log bytes on the panel line | DESIGN |
| R15 | on esp32 the framework is `esp-idf` | esp-tls and `esp_http_server` | G0 section 2 |
| R16 | one `visonic:` block only | one panel line | DESIGN |
| R17 | a `time:` component exists when `cloud.encryption_key` is set | the encrypted frames carry a timestamp | DESIGN |
| R18 | on the host platform: no `!secret`, and `cloud.host` is a loopback address | repo rule, plan core contract 6 | `docs/design/README.md` |
| R19 | with `mode: observer`: every allow flag is off, `cloud.enabled` is false, and the panel UART has no `tx_pin` | observer firmware has no transmit function of its own. Without a transmit pin nothing in the image can drive the line, whatever the YAML holds, which is the only promise that holds at the hardware level (core review, finding 4). The code package adds the pin check | `core-contracts.md` section 7 |
| R20 | on a device build, every allow flag of a block that is in use is written in the YAML, on or off. The blocks: `home_assistant` always, `cloud` when `cloud.enabled`, `config` when `config.enabled` | each flag is a visible choice. Checked on the YAML before defaults are filled in, as R2 | `safety-gates.md` section 5 check f. Host builds are exempt |
| R21 | core dumps to flash are off | a core dump would copy the capture arena, which holds pictures, and the user codes out of RAM into flash | `film-streaming.md` section 11, `safety-gates.md` section 5 check m |

| R22 | on esp32 with `cloud.enabled`: the built sdkconfig has `CONFIG_MBEDTLS_ECP_DP_SECP256R1_ENABLED` on | the real service accepts a client that offers curve P-256 and refuses one that offers only P-384 | shown by a handshake-only probe of the real service on 17 Dec 2026 (record not published). Not a safety check. Checked on the built sdkconfig, as `make layout-proof` does for the other settings. Not built yet |
| R24 | a `modem:` comes with `cloud: lte:`, and the other way round. `cloud: lte:` also needs `wifi:` and the master, and the modem's `reboot_timeout` is `0s` | only `cloud: lte:` builds the guard that keeps LTE to the control centre, so a modem without it is an open second network. No mobile network must ever reboot the alarm master | S8. Added 29 Dec 2026 |
| R25 | with `update_needs_panel`: `safe_mode` is on, its `boot_is_good_after` is longer than the trial, its `boot_is_good_on_shutdown` is false, and the bootloader's rollback is on | each of them would keep a new image that never had the panel | S8. Added 29 Dec 2026 |
| R26 | `apple_home:` and `web:` need `api:` and the master, every flag written, a strong setup code or password through `!secret`, a port of their own, `psram:` for pictures and `mdns:` for Apple Home. `web.allow_write` and `web.allow_enrol` need the same flags of `config:` | two more ways in, each a visible choice | S6, S7, S8. Added 30 Dec 2026 |

One failing YAML per rule goes into the `make validate` target that `core-contracts.md` names.
All 22 rules are built since 17 Dec 2026, each with a refused and an accepted case
(`core-contracts.md` section 10.5, `components/README.md`). Two limits of what is built: R14
knows the default UART pins of the classic ESP32 only, and R6 does not apply on host.

`safety-gates.md` section 5 lists thirteen build checks, a to m. They map to these rules: a is
R3, b is R4, c is R5 and R14, d is R1, e is R2, f is R20, g is the token rule of section 3.7, h
is the "required" rule of section 3.5, i is R11 and R18, j is R8, k is R19, l is the
`advanced:` rule of section 5, m is R21.

Every allow flag has a gate in `safety-gates.md`:

| YAML path | Gate |
|---|---|
| `home_assistant.allow_arm` | G-H01 |
| `home_assistant.allow_disarm` | G-H02 |
| `home_assistant.allow_bypass` | G-H03 |
| `home_assistant.allow_mute`, `.allow_panic`, `.allow_siren` | G-N03 |
| `home_assistant.allow_capture_request` | G-N23 |
| `home_assistant.allow_arm` together with `.allow_disarm`, for a change of mode while armed | G-N24 |
| `cloud.allow_arm` | G-C05 |
| `cloud.allow_mute` | G-C25 |
| `cloud.allow_code_reads` | G-C24 |
| `cloud.allow_write` | G-C06 |
| `cloud.allow_download` | G-C07, and G-N10 for the login it leads to |
| `cloud.allow_images` | G-C23 |
| `config.enabled` | G-K12 |
| `config.allow_write` | G-N21 |
| `config.allow_enrol` | G-N22 |
| `captures.endpoint.token` (not a flag: the secret of the endpoint) | G-N15 |

## 3. Options

Columns: type, default, whether it could be a runtime entity, validation, build-time checks.
"Required" means there is no default and the build fails without it.

### 3.1 Hub

| Option | Type | Default | Runtime entity? | Validation | Build checks |
|---|---|---|---|---|---|
| `id` | id | generated | no | | R16 |
| `uart_id` | id of a `uart:` | the only UART if there is one | no | must exist | R4, R5, R13, R14 |
| `mode` | `master`, `observer` | `master` | no. It removes code | | R19. `observer` sets `-DVCORE_OBSERVER=1` |
| `update_needs_panel` | duration | not there: an update is kept as ESPHome keeps it | no | 3 min to 30 min | R25. An image installed over the network is on trial until `Panel mode` is `powerlink`. If that does not come in time, or it resets first, the previous image comes back (`docs/lte.md`) |

### 3.2 `panel:` and `boot:`

| Option | Type | Default | Runtime entity? | Validation | Build checks |
|---|---|---|---|---|---|
| `panel.type` | `powermaster_30` | `powermaster_30` | no | one known value in this version | sets the largest zone number (64). At run time a different panel type is reported in `status` and in the log. It changes nothing else |
| `panel.maps` | list of map names | `[pmax_8_63]` | no. The table is generated code | each name must be a map the generator has, with its base chain vendored (MAP section 7) | the generator runs at build time and refuses a table that does not unpack to the loader's result (MAP section 7). The size report prints the table size |
| `panel.map_variant` | `full`, `lean` | `full` | no | `min` is not offered (MAP section 5) | `lean` makes `get_settings` answer without labels and option names. Config entities still get their names at build time |
| `panel.download_code` | string, secret | required | no. Safety rule S6: a build secret | exactly 4 hex digits | never guessed, never logged, never stored. Not required when `mode: observer` |
| `panel.user_code` | string, secret | required | no. Safety rule S6: a build secret | exactly 4 digits, 0 to 9 | the code Home Assistant's commands are sent with: arm, disarm, mute, panic, siren, and the baud command. It must be one of the panel's own user codes. Never logged, never stored, never shown. Not required when `mode: observer`. The firmware checks it against the panel's user table after each start-up download and turns `Code mismatch` on if it is not there (`ha-surface.md` section 2). Changing the code on the panel means a new build. Answered by the user on 17 Dec 2026 (R-03) |
| `panel.panel_id` | string, secret | required when `cloud.enabled` | no. S6 | exactly 6 hex digits. Upper-cased | never logged in full |
| `panel.baud` | `auto`, `9600` | `auto` | no | | `auto`: try the last working baud from the store, then the other, and move a PowerMaster to 38400 as today. `9600`: the baud command is never sent (`MasterConfig::no_baud_change`, define `USE_VISONIC_NO_BAUD_CHANGE`); the probe still tries both rates, starting from the stored one. Read only by the master: `9600` without `run_master: true` is refused, as `time_sync` is. Not the UART's own `baud_rate`, which stays 9600 (R13). The baud in use is state, not an option |
| `panel.exit_delay` | time, 0 s to 255 s | unset | no | | the panel's exit delay as its installer set it. Only told to Home Assistant, as `seconds` of `esphome.visonic_alarm_event` (`ha-surface.md` 8.8). Unset: sent empty. Added 19 Dec 2026 |
| `panel.entry_delay` | time, 0 s to 255 s | unset | no | | the same for the entry delay. Added 19 Dec 2026 |
| `boot.hold` | duration | 20 s | no | 5 s to 60 s | how long setup waits for the first decoded status when the store's zone table is valid (`ha-surface.md` section 6). The boot state read of the timing contract (T-N09) is 3 requests 5 s apart, so 20 s covers it |
| `boot.hold_zone_list` | duration | 90 s | no | 30 s to 300 s, and not below `boot.hold` | the longest that setup waits for the zone list when the store's zone table is not valid. The wait ends sooner, at the boot's decision not to log in (about 14 s), when the list cannot be read now: the panel is armed, in a delay or in alarm, or the login tokens are short (`ha-surface.md` section 6). The OTA listener waits behind both holds (B2 A4), so both are bounded |

### 3.3 `zones:`

| Option | Type | Default | Runtime entity? | Validation | Build checks |
|---|---|---|---|---|---|
| `zones.slots` | int | 36 | no. Entity sets are compile time | 1 to 64 | the build prints the entity count and its estimated static RAM from the figures in `ha-surface.md` section 11 |
| `zones.entities` | list of `state`, `trigger`, `battery_low`, `trouble`, `tamper` | `[state, trigger, battery_low, trouble]` | no | `state` must be present | `bypass` is not in this list. It is built when `home_assistant.allow_bypass` is true and never otherwise |
| `zones.trigger_pulse` | bool | false | no | refused when written, any value | not built. It would show `Zone NN` as a pulse on trigger-only slots (`ha-surface.md` section 5.3), but every enrolled slot's shape is `unknown` on purpose (`ha-surface.md` section 5.3, as built), so no slot would ever pulse |
| `zones.trigger_hold` | duration | 120 s | could be a number entity later | refused when written, any value | not built: read only with `trigger_pulse`. 120 s was the default of the old `motion_off_delay` |
| `zones.device_class` | a binary sensor device class, or `auto` | `window` | no | a class ESPHome knows | `auto` is a build error until the Phase 6 test of `ha-surface.md` section 3.3 passes |
| `zones.names` | map of slot number to a name | empty | no | slot within `zones.slots`; 39 bytes, letters, digits, spaces and apostrophes; needs `apple_home:` or `web:` | the zone's name in Apple Home and on the page, before the panel's own |
| `zones.overrides` | map of slot number to `{device_class, disabled_by_default}` | empty | no | slot within `zones.slots` | per-slot device class of `Zone NN` |

### 3.4 `home_assistant:` (command gates)

Every flag: bool, default false, never a runtime entity, no validation beyond the type.

| Option | Lets Home Assistant | Build effect |
|---|---|---|
| `allow_arm` | arm, through the entity and the `arm` action. An arm while the panel is armed is a change of mode, away to home for example, and needs `allow_disarm` as well (G-N24) | sets the ARM_HOME and ARM_AWAY feature bits |
| `allow_disarm` | disarm, through the entity and the `disarm` action | |
| `allow_bypass` | bypass and un-bypass a zone | builds `Zone NN bypass` for every slot, and the `set_bypass` action |
| `allow_mute` | `panel_command` `mute` | |
| `allow_panic` | `panel_command` `panic` | in `safety-gates.md` gate G-N03 this flag also covers fire and emergency. This surface does not offer those two commands (`ha-surface.md` section 7.2) |
| `allow_siren` | `panel_command` `trigger`, and TRIGGER on the entity | sets the TRIGGER feature bit. ESPHome drops TRIGGER while the entity reads `disarmed` (`ha-surface.md` section 4.4): a siren button uses `panel_command` `trigger` |
| `allow_capture_request` | `request_capture` | new in this design. See question Q9 |

Two more options here are not gates:

| Option | Type | Default | Runtime entity? | Meaning |
|---|---|---|---|---|
| `arm_home_instant` | bool | false | no | the entity's arm home sends "home instant". The `arm` action always takes the mode it is given |
| `arm_away_instant` | bool | false | no | the same for away |

With a flag off, the command code for that origin is still in the firmware, because the cloud
may be allowed the same command. The gate is one test in the hub's command function (S7).

### 3.5 `cloud:` (uplink)

| Option | Type | Default | Runtime entity? | Validation | Build checks |
|---|---|---|---|---|---|
| `cloud.enabled` | bool | false | a pause switch is possible later. It could only turn off what YAML turned on | | when false, no uplink code is linked, and the options below are not required. When true, and with every allow flag off, the peer can already read the panel state and zone status, read every setting that holds no code, and ask a camera for a capture. See "Who the cloud is" below |
| `cloud.dry_run` | bool | false | no | needs `enabled` | the cloud role runs but never opens a socket. Everything it would send is counted and logged redacted. `Cloud state` reads `dry_run` |
| `cloud.host` | string | required when enabled | no | a host name or an IPv4 address, no spaces | R18 on host |
| `cloud.port` | port | required when enabled | no | 1 to 65535 | today 5001 (`SRC/const.py:192`) |
| `cloud.https_port` | port | required when enabled | no | 1 to 65535 | today 8443 (`SRC/cloud_uplink.py:73`) |
| `cloud.keepalive_path` | string | `/scripts/update.php` | no | starts with `/` | the keep-alive URL is `https://<host>:<https_port><keepalive_path>` |
| `cloud.film_path` | string | as `SRC/cloud_uplink.py:75` | no | starts with `/` | where capture files are posted |
| `cloud.tls_verify` | `none`, `ca` | required when enabled | no | | `none` is what runs today and what the genuine module does: the reference client's note says the server's certificate does not match its IP address (`SRC/direct/pl31/keepalive.py:135-137`). `ca` needs `ca_certificate` and adds no CA bundle. The probe of 17 Dec 2026 showed that the chain verifies against one public root when the service is dialled by its host name (record not published). Whether the service then answers a request, and whether the verifying handshake fits the heap, is not known. Which value the example YAML takes is ruling R-46, open |
| `cloud.ca_certificate` | PEM text | none | no | required with `tls_verify: ca` | one root certificate, about 1 KB. With it `cloud.host` must be the host name the certificate carries, and a `time:` component must give a valid clock for the date check |
| `cloud.module` | map: `hw_version`, `sw_version`, `variant`, `interface`, `account`, `protocol_version`, `upgrade_status` | the values the Python sends today (`SRC/direct/pl31/keepalive.py:43-53`) | no | strings and ints | the build embeds them in the keep-alive body. They are identity towards the cloud, so the defaults are the proven ones |
| `cloud.encryption_key` | string, secret | none | no. S6 | 32, 48 or 64 hex digits | presence turns the DC-09 AES link on. Untested against the real receiver, as today. R17 |
| `cloud.start_id` | int | 6000 | no | 1 to 9999 | the first message id, used only when the store has no valid id record (`options-and-state.md` section 5). This is timing contract row T-U04 |
| `cloud.session_keepalive` | duration | 0 s (off) | no | 0 s to 3600 s | idle time before a keep-alive frame on the TCP session. This is timing contract row T-S09 |
| `cloud.allow_arm` | bool | false | never | | the cloud may arm and disarm, and so also change the arm mode while armed. It does not cover mute |
| `cloud.allow_mute` | bool | false | never | | the cloud may mute a sounding siren (gate G-C25): A1 with mode 0B, or B0 00 3E with a body on the mute list. The cloud's real mute is a B0 00 3E whose body is not yet known, so until a capture adds it to the list that mute needs `allow_write` too. New after the Phase 1 review: until then a cloud mute rode on `allow_arm` |
| `cloud.allow_write` | bool | false | never | | the cloud may change panel settings |
| `cloud.allow_download` | bool | false | never | | the cloud may open a download session and read the panel's memory, all user codes included. Each session is a login: installer programming for some seconds and an entry in the panel's log. It does not decide whether settings are read by index: those reads need no session and no flag. Today's default is true |
| `cloud.allow_code_reads` | bool | false | never | | the cloud is given the settings and memory that hold codes when it asks for them: user codes, installer codes, the download code (gate G-C24). With it off such a read is acknowledged and gets no data. New after the Phase 1 review: until then nothing stood in front of these reads |
| `cloud.allow_images` | bool | false | never | needs `captures.slots` above 0 | the files of a capture that the cloud asked for are posted to it (`film-streaming.md` section 3). Today's default is true |
| `cloud.lte` | map: `link_grace`, `fail_after`, `return_after` | not there: LTE is not built. `{}` gives 15 s, 75 s and 5 min | no | needs `enabled`. 5 s to 10 min, 30 s to 10 min, 1 min to 60 min | R24. A second way out for the control centre's traffic and nothing else, over ESPHome's `modem:` (`docs/lte.md`) |
| `cloud.film_connection` | `per_file`, `per_capture` | `per_file` | no | needs `allow_images` | `film-streaming.md` section 8. `per_file` is one TLS connection for every file, which is what runs today. `per_capture` asks the server to keep the connection and falls back to `per_file` at the first error. Whether the real cloud answers a second request on one connection is not known (R-11) |

Backoff, reply windows and the keep-alive clamp are timing constants (section 5).

**Who the cloud is.** The session to `cloud.host` on `cloud.port` is plain TCP with no
authentication (seen in the probe of 17 Dec 2026, record not published; and
`cloud.encryption_key` is none by default).
So "the cloud" in every row above means whoever can answer for that host on the path between
the board and the internet: someone on the path, a forged DNS answer, or another device on
the same network that redirects the traffic. Each allow flag grants what it says to that peer,
not only to the vendor. `cloud.tls_verify: ca` protects the HTTPS channel, the keep-alive and
the picture posts. It does nothing for this session. the design decisions (not published), "After the
Phase 1 review", item 1, lists exactly what such a peer gets under the example YAML and under
the schema defaults.

### 3.6 `config:` (configuration engine)

| Option | Type | Default | Runtime entity? | Validation | Build checks |
|---|---|---|---|---|---|
| `config.enabled` | bool | false | never | needs a non-empty `panel.maps` | reading settings opens download sessions, which put the panel into installer programming. Builds the `get_settings`, `get_setting`, `refresh_start` and `job_status` actions |
| `config.allow_write` | bool | false | never | needs `enabled` | builds `set_setting`. Without it the config entities are read-only |
| `config.allow_enrol` | bool | false | never | needs `enabled` | builds `enrol_start` and `remove_start` |
| `config.entities` | list of settings map keys | the 8 of `ha-surface.md` section 2.3 | no. The values are runtime, the list is not | needs `enabled`. Each key: panel level, not sensitive, BYTE or BITS, an option list of at most 32 | every key must resolve in every map of `panel.maps`. Option names are copied from the table at build time |

Today one option turns all of this on, and Home Assistant limits the six services to
administrators. An ESPHome action cannot be limited (B2 D11), so the one option becomes three.

### 3.7 `captures:`

| Option | Type | Default | Runtime entity? | Validation | Build checks |
|---|---|---|---|---|---|
| `captures.slots` | int | 2 | no. It is a static buffer | 2 to 8 | `film-streaming.md` section 2. Static RAM is slots times slot size: 32,768 bytes by default. The size gate of spike A decides the real ceiling. 0 (every capture acknowledged and dropped) is not built yet and is refused |
| `captures.slot_size` | bytes | 16384 | no | 8 KB to 64 KB | `film-streaming.md` section 2. The largest file that can be held |
| `captures.backpressure` | `pace_then_drop`, `drop`, `pace` | `pace_then_drop` | no | | not built, refused when written (any value). The firmware always paces, then drops (`film-streaming.md` section 7) |
| `captures.request_queue` | int | 5 | no | refused when written, any value | not built. The firmware queues no request: it writes each one at once and the panel queues a second capture itself (`vc_decoded_model.h`) |
| `captures.fetch_hold` | duration | 30 s | no | 5 s to 10 min | not built, refused when written (any value). A finished file always stays readable 30 s (T-N08, `kCaptureFetchHoldMs`) |
| `captures.endpoint.enabled` | bool | false | never | needs `slots` above 0 | builds the HTTP listener and the `capture_index` action. On host it builds the loopback test listener instead |
| `captures.endpoint.port` | port | 8080 | no | 1 to 65535, and not the API or OTA port | takes 2 sockets from the budget of 16 |
| `captures.endpoint.token` | string, secret | required when the endpoint is enabled | no | 16 to 64 characters, printable ASCII, no spaces. 16 is the floor of `safety-gates.md` check g. Use 32 or more | R8. Never logged |

### 3.8 `actions:`

| Option | Type | Default | Runtime entity? | Validation | Build checks |
|---|---|---|---|---|---|
| `actions.response_size` | bytes | 4096 | no | 2048 to 16380 | a static buffer. A compile-time assert keeps it at or below a quarter of 65,521 |
| `actions.inline_wait` | duration | 20 s | no | 1 s to 25 s | must stay under the 30 s limit of the API (B2 D6) |

### 3.9 `diagnostics:`

| Option | Type | Default | Runtime entity? | Validation | Build checks |
|---|---|---|---|---|---|
| `diagnostics.frame_log` | `none`, `redacted` | `none` | no | | `redacted` logs frames at DEBUG through the redacted frame type only (`core-contracts.md` section 8) Not built yet: only `none` is accepted, any other value is refused (it would change nothing). |
| `diagnostics.extra_entities` | list of `trouble_detail`, `panel_event` | empty | no | | builds the optional entities of `ha-surface.md` section 2 |

### 3.10 Every option traced to the firmware

Audited 21 Dec 2026, key by key, from `components/visonic/__init__.py` and `ha_codegen.py` to the
C++ that reads it. An option the schema accepts must reach the firmware; one that would not is
refused when it is written (`not_built`), or accepts only the value the firmware has
(`built_only`). `make validate` holds a refused file for each.

| Option | Reaches the firmware through |
|---|---|
| `mode` | `VCORE_OBSERVER` |
| `uart_id`, `host_serial`, `https_stub_port`, `self_test`, `run_master`, `build_layout_probe` | `set_uart`, `set_host_serial`, `set_https_stub_port`, `USE_VISONIC_SELF_TEST`, `USE_VISONIC_MASTER`, the probe file |
| `time_sync` | `USE_VISONIC_TIME_SYNC`. Refused without the master |
| `panel.type`, `panel.maps`, `panel.map_variant` | `VISONIC_PANEL_TYPE`, the generated settings table |
| `panel.download_code`, `user_code`, `panel_id`, `cloud.encryption_key`, `captures.endpoint.token` | `visonic_secrets.cpp` |
| `panel.baud` | `USE_VISONIC_NO_BAUD_CHANGE` (wired 21 Dec 2026; before, it reached only the boot summary) |
| `panel.exit_delay`, `entry_delay`, `boot.*`, `zones.*`, `home_assistant.*`, `config.entities`, `config.zone_entities`, `actions.*`, `diagnostics.extra_entities`, `entities`, `timing.panel_quiet`, `fake_panel` | the Home Assistant surface (`SurfaceOptions`, `CommandFlags`, the entities). Refused without `api:`, as is a `home_assistant` flag that is on |
| `captures.slots`, `captures.slot_size` | `VCORE_CAPTURE_SLOTS`, `VCORE_CAPTURE_SLOT_BYTES` |
| `captures.endpoint.*` | `set_endpoint_port`, `USE_VISONIC_CAPTURE_ENDPOINT` |
| `cloud.*` | `set_cloud`, `set_cloud_tls` |
| `config.enabled`, `allow_write`, `allow_enrol` | `set_config` and `SurfaceOptions` |
| `zones.trigger_pulse`, `zones.trigger_hold`, `captures.backpressure`, `captures.request_queue`, `captures.fetch_hold` | nothing: refused when written |
| `diagnostics.frame_log`, `advanced.ack_policy`, `advanced.image_ack` | nothing: only the value the firmware has (`none`, `spaced`, `two_step`) is accepted. `advanced:` needs `bench: true` on every target |

Still inert in one shape, and accepted on purpose: `cloud.*` and `config.*` with `run_master:
false` (the size skeleton `vcore-esp32-ha.yaml` and the fake panel of `tests/ha6b` build that way),
the `cloud` connection options while `cloud.enabled` is false (the switch is the choice), and
`cloud.tls_verify` on host (required by the rules, and the host's HTTPS stub has no TLS).

## 4. Declaring and overriding entities

The user declares no entity. Three things can be changed:

1. **Which optional entities exist**: `zones.entities`, `diagnostics.extra_entities`,
   `config.entities`, and the allow flags that build entities.
2. **Presentation of a hub entity**: the `entities:` map. The key is the entity key from
   `ha-surface.md` section 2.

   ```yaml
   visonic:
     entities:
       last_command: {disabled_by_default: true}
       panel_trouble: {icon: "mdi:alert"}
   ```

   Allowed fields: `icon`, `disabled_by_default`, `internal`. Not allowed: `name`, `id`,
   `device_class`, `entity_category`. A `name` here is a build error with the text "names are
   identity, rename in Home Assistant".
3. **Per slot**: `zones.overrides` (section 3.3).

Entity ids in generated C++ are fixed, so other YAML can refer to them: `visonic_<key>` for hub
entities and `visonic_zone_NN_<key>` for slot entities.

Anything else the user wants is ordinary ESPHome: the stock `restart`, `uptime`, `debug`,
`wifi_signal` and `wifi_info` platforms in the example are not part of the component.

## 5. Timing overrides

`timing-contract.md` owns every timing value: its name, default, bounds and whether YAML may
change it. Its "YAML" column has three values, and this schema gives each a place:

| Timing contract says | Where it is set | Rule |
|---|---|---|
| `yes` | a key under `timing:`, or the key in one of this schema's blocks when the row belongs there | a documented option. Allowed on any build |
| `adv` | a key under `advanced:` | for bench work. On a device build the `advanced:` block is refused unless it also holds `bench: true`. The build prints every key it sets as a warning |
| `no` | nowhere | a compile-time constant |

The mechanism:

- A key is the contract's C++ constant name in snake case, without the leading `k` and without
  the unit suffix. `kLoginBudgetCap` is `login_budget_cap`. `kCloudBackoffInitialMs` is
  `cloud_backoff_initial`.
- Codegen reads the names, defaults and bounds from the same generated table that the core is
  built from. An unknown key, a key in the wrong block or a value outside its bounds is a build error.
- A value compiles to a constant. No timing value is a runtime entity.

The list of keys is the timing contract's and is not repeated here. Rows that this schema gives
a key of their own, instead of one under `timing:`:

| Timing contract row | Key in this schema |
|---|---|
| T-U04, first message id | `cloud.start_id` |
| T-S09, idle keep-alive on the session | `cloud.session_keepalive` |
| T-N08, capture fetch lifetime | `captures.fetch_hold` |
| T-H01, boot hold | `boot.hold` |
| T-H02, boot hold for the zone list | `boot.hold_zone_list` |
| T-H04, trigger hold | `zones.trigger_hold` |
| T-H05, inline wait of an action | `actions.inline_wait` |

These options of today's integration become `timing:` keys: the cloud backoff (T-S10,
`cloud_backoff_initial`) and its ceiling (T-S11, `cloud_backoff_max`), the reply window (T-A11,
`cloud_reply_timeout`), the request ceiling (T-A12, `cloud_slot_hard`) and the restart delay
after PowerLink is lost (T-N18, `master_restart_delay`). `options-and-state.md` section 2 lists
them. T-A11 and T-A12 start from 2 s and 10 s, not from the live 10 s and 30 s
(`timing-contract.md`, the notice at its top).

Two `advanced:` keys are not timing rows. Other documents name them, so they are fixed here:

| Key under `advanced:` | Values | Default | Defined in | Ruling |
|---|---|---|---|---|
| `ack_policy` | `spaced`, `prompt`. The three values underneath can also be set: `ack_spacing_ms`, `ack_before_commands`, `ack_through_post_delay` | `spaced` | `line-scheduler.md` section 3 | R-01 Not built yet: only `spaced` is accepted, any other value is refused (it would change nothing). |
| `image_ack` | `two_step`, `paired` | `two_step` | `timing-contract.md` X-2. `paired` is pyvisonic's form and is needed for oracle runs | R-02 Not built yet: only `two_step` is accepted, any other value is refused (it would change nothing). |

## 6. Full example for one panel

Secrets are references. No real value appears here. Repo test YAMLs use dummy literals and never
`!secret` (`docs/design/README.md`): on host the user code is the fixture code 1234, which is
the mock panel's first user. Lines marked CUTOVER hold a value that a migration from the old
integration decides. The schema default of every allow flag is off: the example turns most of
them on to show each one, and is not the default.

```yaml
esphome:
  name: visonic                 # R11: never "alarm". Part of every action name (question Q14)
  friendly_name: Visonic        # R12: prefix of every entity id

esp32:
  board: esp32dev
  framework:
    type: esp-idf               # R15

external_components:
  - source:
      type: local
      path: /path/to/visonic-esphome/components
    components: [visonic, visonic_core, visonic_home]

logger:
  level: INFO                   # R3: DEBUG at most

wifi:
  ssid: !secret wifi_ssid
  password: !secret wifi_password
  power_save_mode: none
  reboot_timeout: 0s            # R2: must be written. The value is chosen before cutover, not at it:
                                # with 0s here and on the API a node that loses Wi-Fi never restarts itself
                                # R10: no ap:, and no captive_portal: anywhere

api:
  reboot_timeout: 0s            # R1
  encryption:
    key: !secret visonic_api_key        # R6, R8: this firmware's own key. It is also the firmware update key
  custom_services: true         # R9
  homeassistant_services: true  # R9

ota:
  - platform: esphome
    encryption:                 # R7: encrypted uploads only, no password. The key is the API key (R8)

time:
  - platform: sntp              # wall clock for event times. CUTOVER: a server the device can reach
    servers: [!secret lan_ntp_server]

uart:
  id: panel_uart
  rx_pin: GPIO17                # as wired on your board
  tx_pin: GPIO16
  baud_rate: 9600               # R13: the boot baud. The firmware moves to 38400 itself
  rx_buffer_size: 2048          # R13
                                # R4: no debug:

visonic:
  uart_id: panel_uart
  panel:
    type: powermaster_30
    maps: [pmax_8_63]           # the default, written out
    download_code: !secret visonic_download_code   # 4 hex digits
    user_code: !secret visonic_user_code           # 4 digits. One of the panel's own user codes (R-03)
    panel_id: !secret visonic_panel_id             # 6 hex digits
  zones:
    slots: 36                   # zones in use plus a few spare
    # entities: [state, trigger, battery_low, trouble]   the default
    overrides:
      7: {device_class: door}   # example. The migration tool can print this map
  home_assistant:
    allow_arm: true             # code-less arm and disarm from Home Assistant
    allow_disarm: true          # with allow_arm it also allows a change of mode while armed
    allow_bypass: true          # zone bypass switches
    allow_mute: true            # mute a sounding siren
    allow_panic: true           # the panic command
    allow_siren: false
    allow_capture_request: true # camera PIR captures on request
  cloud:
    enabled: true
    host: !secret visonic_cloud_host     # no default
    port: 5001                           # no default
    https_port: 8443                     # no default
    tls_verify: none                     # no default. Or ca, with one pinned root
    # This example turns every cloud flag on. "On" means the cloud may ask. Every gate still
    # applies: one frame, the allowlist, the build's codes only, S3 before every login and
    # write, the login budget. The schema defaults stay off.
    allow_arm: true             # arm and disarm from the Visonic app
    allow_mute: true            # the mute list is empty until a capture adds the body
    allow_write: true
    allow_download: true
    allow_images: true
    allow_code_reads: true      # the cloud is sent what it asks for, codes included
    # start_id: 6000            CUTOVER: seed from the id Home Assistant has stored
  config:
    enabled: true               # the config engine, with writes and enrolment
    allow_write: true
    allow_enrol: true
    # entities: the default 8
  captures:
    slots: 2                    # the default: 2 slots of 16,384 bytes
    endpoint:
      enabled: true
      port: 8080
      token: !secret visonic_capture_token   # R8: 32 characters or more

# Stock ESPHome diagnostics. Not part of the component.
debug:
  update_interval: 60s

button:
  - platform: restart
    name: Restart

sensor:
  - platform: uptime
    name: Uptime
  - platform: wifi_signal
    name: Wi-Fi signal
  - platform: debug
    free:
      name: Heap free
    min_free:
      name: Heap low water
    block:
      name: Heap largest block

text_sensor:
  - platform: debug
    reset_reason:
      name: Reset reason
  - platform: wifi_info
    ip_address:
      name: IP address
```

The same file with `cloud`, `config` and `captures.endpoint` left out, and every flag left at
its default, is a panel that Home Assistant can watch and cannot command.

## 7. Host builds

The same schema is used on the host platform, with these differences:

| Topic | Host |
|---|---|
| Panel link | TCP to 127.0.0.1 with the record framing of `core-contracts.md` section 11. `uart_id` then names that adapter |
| Secrets | dummy literals (R18) |
| `cloud.host` | loopback only (R18) |
| `api:` | plaintext, and only with the loopback guard of spike B2 (finding H3). R6 is waived on host, because the encryption libraries need a download (B2 H9) |
| Capture endpoint | no HTTP server exists on host (B2 F5). `endpoint.enabled` builds a loopback listener that calls the same decision class |
| `timing:` | always allowed |
| R2, R10, R13, R15 | not applicable where the component they speak about is absent |

## 8. What the schema does not have, on purpose

| Not an option | Why |
|---|---|
| entity names | identity (`ha-surface.md` section 1) |
| a code typed in Home Assistant, or sent with a call | decided: Home Assistant sends no code. The firmware uses `panel.user_code` |
| a choice of which panel user's code is read from the panel (`panel.user_code_slot`) | retired on 17 Dec 2026. The code itself is in the YAML |
| emulation mode | the firmware always starts by EPROM download. Standard mode is a failure state, not a choice |
| a list of download codes to try | the firmware never guesses |
| time sync | off (plan) |
| sub-devices | decided: flat |
| a runtime switch for any allow flag | decided |
| the panel's event log, the PGM output, X10 | not ported. No consumer (`ha-platform-triage.md`). The event log is ruling R-39 and part of question Q19 |

## Changed in consolidation

End of Phase 1, 17 Dec 2026. No option was renamed and no default was changed.

| Where | Before | Now | Why |
|---|---|---|---|
| R3 | "logger level, and every per-tag level, is DEBUG or lower" | the global level only | the core package found that ESPHome refuses the per-tag case itself |
| R13 | receive ring only | also a transmit ring of at least 512 bytes, unless observer | the core package built that rule (`core-contracts.md` section 10.5) |
| R21 | "A candidate, not yet in `safety-gates.md`" | it is check m there | both documents had asked for it. They are one rule. Not built yet |
| Section 2, check map | "nine build checks, a to i" | thirteen, a to m, each with its rule | `safety-gates.md` grew after this file was written |
| Section 2, flag map | flat gate names (`allow_ha_arm` and so on), and "no gate yet" for four flags | each YAML path with its gate id | `safety-gates.md` now uses the YAML paths and has G-C23, G-N21, G-N22 and G-N23 |
| `cloud.film_connection` | not there | `per_file` (default) or `per_capture` | `film-streaming.md` section 8 asked for it |
| Section 3.7 | old names in brackets (`capture_slots`, `capture_slot_bytes`, `film_backpressure`) | removed | no document uses them any more |
| Section 5 | "values that the timing contract does not have yet" | the four values are rows T-H01, T-H02, T-H04 and T-H05 there | the timing contract added them |
| Section 5 | nothing on `ack_policy` and `image_ack` | both listed as `advanced:` keys | `line-scheduler.md` and `timing-contract.md` named them and no schema row existed |
| Section 6 | example flags marked "Q5" to "Q9" | a sentence that they are provisional answers, and that the schema default is off | the scheduler package read the example as the default |

### After the design answers, 17 Dec 2026

| Where | Before | Now | Why |
|---|---|---|---|
| `panel.user_code` | not there. The user code was read from the panel into RAM | a required secret, 4 digits | the design answer to R-03: "put the code in yaml config for the panel" |
| `panel.user_code_slot` | int, default 1, "which panel user's code is read into RAM for arm and disarm" | retired. The name is not used again | it has no job left |
| Section 1, item 7 | options reach the core as compiler flags | secrets never do | a flag is printed in build logs, and the build now holds two alarm codes |
| R22 | not there | the build must have curve P-256 on when the cloud role is on | the TLS probe: P-384 alone is refused |
| `cloud.tls_verify`, `cloud.ca_certificate` | "Whether `ca` can work against the real cloud is unverified" | the chain verifies against one root by host name. The value in the example YAML is ruling R-46 | the TLS probe |
| Example, `config.allow_enrol` | `false` | `true` | the design answer to Q8: all enabled in the example YAML |
| Example, the lines marked Q5 to Q9 | "provisional until the user has answered" | settled on 17 Dec 2026 | the design answers |

### After the closure packages, 17 Dec 2026

No rule and no option changed.

| Where | Before | Now | Why |
|---|---|---|---|
| Section 2, under the table | "Rows marked CC are built today. The others are not built yet" | all 22 are built, with two limits named | the firmware closure package. `make validate` |
| Section 3 | every option is in the design | the built schema has the options the build rules need. `components/README.md` lists the ones that are not in it yet, each with its phase | the same. Nothing in section 3 changed |

### Changed after the Phase 1 review, 18 Dec 2026

Five adversarial reviews (`docs/reviews/phase1/`). Two options are new, both allow flags, both
off in the schema: `cloud.allow_code_reads` and `cloud.allow_mute`. Two build rules changed.
No option was renamed.

| Where | Before | Now | Why |
|---|---|---|---|
| R7 | "an `ota:` entry of platform `esphome` has a `password`" | it has an `encryption:` block, and a password only in the one build that migrates a device | security review, finding M1: with a password alone the installed ESPHome still accepts a plaintext upload, and the API key alone opens the encrypted one |
| R8 | "the API key, the OTA password and the capture token are three different values" | two values. The API key is the OTA key | the same. The review's "give the OTA its own key" is refused by the installed ESPHome, which has one key per device |
| `cloud.allow_code_reads` | not there. A cloud read of a code-bearing setting needed no flag | new, off. On in the example YAML | security review, finding B1 |
| `cloud.allow_mute` | not there. A cloud mute rode on `cloud.allow_arm` | new, off | security review, finding M5 |
| `cloud.allow_download` | "the cloud may read panel settings in download mode" | says what it covers and what it does not | security review, finding B1: the old wording read as if it covered every settings read |
| Section 3.5 | no word on who the cloud is | port 5001 is not authenticated, and what that means for every flag | the same |
| `home_assistant.allow_arm` | arm | an arm while armed also needs `allow_disarm` | security review, finding M5 |
| Example, `allow_arm`, `allow_disarm`, `cloud.allow_arm` | "the user's decision" | "decided", with the source | cloud-ha review, finding 12: the three were in no decision record |
| Example, `ota:` | `password: !secret visonic_ota_password` | `encryption:` | R7 |
| Example, Wi-Fi `reboot_timeout` | "CUTOVER picks the value" | chosen before cutover | cloud-ha review, finding 2 |
| R5, R19 | a component with `uart_id` on the panel UART. Observer: flags off and cloud off | any writer or reader, by any YAML spelling. Observer: also no `tx_pin` | core review, finding 4 |

### Changed by the LTE work, 29 Dec 2026

Two options are new, `cloud.lte` and `update_needs_panel`, and two build rules, R24 and R25. Both
options are absent unless written, and nothing else changed. R23 (`components/README.md`) is not in
section 2.

### Changed by the Apple Home work, 30 Dec 2026

Two blocks are new, `apple_home` and `web`, and one build rule, R26. Both are absent unless
written. `docs/apple-home.md` has the design and `site/content/apple-home.md` the options. R10
stays as it is: it refuses ESPHome's `web_server`, which has no such sign-in.
