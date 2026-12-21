# Camera: a PIR capture end to end to Home Assistant

Written 19 Dec 2026 on branch `night-camera`. What was proved on this machine, how to run it
again, and the steps for the live system in the morning.

## 1. What the local run proves

`make camera-emu` boots the real ESP32 image in QEMU with a port forward to its endpoint and
checks esp_http_server itself: 401 for no, empty, short or long tokens, 404 for a capture it
does not hold, 405 for POST, and that neither a silent client nor an idle keep-alive client keeps
the next client out.

`make camera-e2e` (mk/camera.mk) builds `tests/camera/vcore-camera-host.yaml`: the real core on
the mock panel's line (host_serial, run_master), the API, the cloud uplink to the mock cloud
through the TLS shim, and the capture endpoint on 127.0.0.1. A real Home Assistant 2026.11.0
(pytest_homeassistant, the venv at a local Home Assistant virtualenv) adopts the node
and runs `ha-package/visonic_capture.yaml` as shipped, with only its four placeholders filled.
Everything binds to 127.0.0.1; the loopback guard refuses any other address.

`tests/camera/test_package_camera.py`, against a stand-in endpoint (seconds):

| test | proves |
|---|---|
| test_a_cut_response_leaves_no_half_picture | a response cut halfway leaves no file (curl writes a `.part`, removed on error, renamed only when whole) |
| test_a_busy_endpoint_is_asked_again | a 503 is tried again and the file is kept |
| test_a_refused_connection_is_tried_again | a refused connection is tried again (`--retry-connrefused`) |
| test_the_stills_can_be_seeded_for_local_file | `visonic_capture_seed` makes the still local_file needs before it starts |
| test_the_phone_gets_the_capture_with_its_picture | P7 calls `notify.visonic_phone` with the title, the message and `image: /api/camera_proxy/camera.visonic_<camera>` |

`tests/camera/test_camera_e2e.py`, the whole path (about 2 to 4 minutes each):

| test | proves |
|---|---|
| test_a_pir_capture_reaches_home_assistant | the mock panel streams 3 pictures and the audio (each sent three times, the firmware regime). Home Assistant gets 4 file events with `last` 0,0,0,1, one end event with 4 files, fetches every file byte for byte, every picture decodes as JPEG, the still camera shows picture 3, the clip is h264 with 3 frames, the phone notification is right, `sensor.last_capture` is right. The endpoint answers 401 with no token, an empty one, a short one, a long one, the wrong case, and does not serve a token in the query string. The token is in no event, trace or state. The mock panel records no violation |
| test_concurrent_fetches_while_ha_asks_for_a_capture | Home Assistant calls `request_capture` (allow_capture_request): the answer is `sent`, every file says origin `ha`. While the panel streams, two more clients fetch every file again and again, one sends wrong tokens, wrong methods and bad paths, one holds the endpoint's connection without a word. Every 200 is byte-exact, nothing wrong gets a 200, Home Assistant still gets every file and the clip, the panel line keeps every rule and no loop pass goes over 20 ms |
| test_a_slow_cloud_upload_does_not_starve_home_assistant | the cloud asks for the capture and holds every film post's reply for 5 s. Home Assistant still gets every file whole, the cloud holds the film, no TLS failure, no panel violation |

## 2. What was fixed on the way (each with a test that failed first)

| fix | test |
|---|---|
| a capture resent by the panel ended again with 0 files (two extra end events per capture) | native camera_a_resent_last_file_does_not_end_the_capture_again |
| `last` was always 0 on the file events | native camera_the_last_file_of_a_capture_is_marked_last |
| a fetch pin could lapse while the fetch was still sending | native camera_a_pin_holds_until_the_fetch_ends |
| `request_capture` answered `ignored_full` for every request that went out | native camera_a_capture_request_that_went_out_reads_sent |
| a capture Home Assistant asked for said origin `panel` | native camera_a_capture_home_assistant_asked_for_says_ha; the master side: camera_a_capture_request_notes_its_zone_for_home_assistant |
| the ESP32 endpoint's send timeout could run past the 5 s serve pin | none: code read only, see open issue 3 |
| on the ESP32, a client that connected and said nothing, or an idle keep-alive client, kept everyone else out (10 s and more, no answer): `lru_purge_enable` now on | `make camera-emu` checks `silent` and `keepalive`, both failed before (status 0 after 10 s) |
| the mock panel stalled a capture for ever after a late first ack under resends | mock test_resend_regime_goes_on_after_a_late_acknowledgement |
| the package left half files, gave up on a 503 or a refused connection, could not seed the stills, and put a text-only persistent notification instead of a push with the picture | test_package_camera.py, all five fail on the package of 194047a |

## 3. Morning steps on the live system

Do these after the firmware of this branch is on the board. The token is the one in the
firmware's secrets (`captures.endpoint.token`); it never goes in a YAML of Home Assistant.

1. Token file, once:
   `printf 'X-Capture-Token: %s\n' '<the token>' > /config/.visonic_capture_token` then
   `chmod 600 /config/.visonic_capture_token`.
2. Copy `ha-package/visonic_capture.yaml` to the packages folder and fill its four placeholders:
   the node name with `_`, the board's address, `captures.endpoint.port`, and a media folder that
   is not under `/config/www`. Set `cameras:` in the three automations (P2), for example
   `{4: lounge}`. Check the configuration, then restart Home Assistant.
3. For each camera zone: Developer tools, Actions, `shell_command.visonic_capture_seed` with
   `zone: N`. Then Settings, Devices, Add integration, Local file, path
   `<media>/stills/zone_NN.jpg`, name `Visonic <camera>`. Check the entity is
   `camera.visonic_<camera>`.
4. Make a notify group called `visonic_phone`, or change the P7 action to the phone's notify action.
5. From a LAN machine, check the endpoint refuses without the token:
   `curl -s -o /dev/null -w '%{http_code}\n' http://<board>:<port>/capture/00000000/1` gives 401.
   With the token file as the header it gives 404 (no such capture), never 200.
6. Ask for a capture: Developer tools, Actions, `esphome.<node>_request_capture` with
   `zone: N, frames: 3`, with "return response". Expect `result: sent`.
7. Watch: Developer tools, Events, listen to `esphome.visonic_capture_file`: one per file,
   origin `ha`, the last with `last: 1`, then one `esphome.visonic_capture` with the file count.
   The frames appear in `<media>/frames`, the camera entity shows the last picture, a clip
   appears in `<media>/clips`, and the phone gets "Alarm camera: <camera>" with the picture.
8. Walk past the PIR camera while armed if a real trigger is wanted: the same events, origin
   `panel`. If the cloud asks for pictures too, origin `cloud` and Home Assistant still gets them.
9. If a file is missing: the fetch automation's trace shows the curl return code (7 refused,
   22 an HTTP error, 28 a timeout). A file is held 30 s after it is offered: a fetch later than
   that gets 404 by design.

## 4. Open issues

1. A capture during the master's start-up download: the mock panel recorded an A2 into the
   master's own download session and a login during the image (rules S3 and S4), and every file
   was lost. Whether the real panel streams then is unknown. The tests wait for the download to
   end before a capture.
2. The image acknowledgement can wait behind the acks of queued panel status frames (541 ms
   seen against the mock's 250 ms). The tests let the line settle 8 s after start-up to avoid it.
   The line scheduler's ack ordering is the place to fix it.
3. The ESP32 server (`va_ha_http_esp32.cpp`) runs in QEMU only for refusals and idle clients
   (`make camera-emu`). No capture is streamed there: the guest's instruction-count clock and
   the mock panel's wall clock do not agree, and a try ended with 14 mock violations and no
   file. The chunk loop and its send wait (`kSendWaitMs`, changed in this pass with no test
   that runs it) are first exercised by the morning's live capture.
4. The `lost` and `reason` fields of the end event (ha-surface.md) are never set by the core.
5. The mock cloud's own scripted reads fail during the board's start-up download in this rig.
   Not investigated. Seen: in the cloud test `settings.status` acked with no answer (1 of 14
   steps); in the hammer test `probe.exit` silent after 3 sends, and the script stopped after
   3 steps; in the PIR test `settings.status` silent after 3 sends.
6. The real core never answers `queued` or `ignored_full` to `request_capture`; it now says
   `sent` for every request the master wrote (the panel queues a second capture itself).
7. A Home Assistant tag lives 60 s. With P8 asking every camera zone during an alarm, a capture
   the panel makes of that zone on its own within the minute is labelled `ha`.
8. In the emulator the board wrote one preference item about once a minute for 44 minutes of
   guest time, while the line to the mock panel was failing (open issue 3). Which item, and
   whether a healthy line does the same, was not looked into. Worth a look at the live logs:
   `Writing 1 items` once a minute would be flash wear.
9. (Later analysis in section 5; not fixed.) Under a heavier hammer (three token clients fetching with no pause, a silent client every
   second) Home Assistant's fetch of one file was refused by the kernel six times running and
   the file was lost, in one run of two. That is the host listener (a backlog of 4, accepted
   once per loop pass), not the board's esp_http_server, which has its own backlog and now
   purges idle clients. The test runs at a moderate strength (two token clients with pauses, a
   silent hold every 5 s), which passed every time it ran. Only Home Assistant holds the token,
   so the token clients stand for nothing real; a flood of untokened connections on the LAN
   could still crowd Home Assistant out on the board. Not measured there.

## 5. Second camera investigation (20 Dec 2026)

| change | test |
|---|---|
| A cloud arm or disarm told `who=unknown` (or a keypad user) in `esphome.visonic_alarm_event`, and never showed in `last_command`: the cloud's frames go through the cloud role, not the command desk. The role now notes each arm, disarm and capture request it wrote (`take_written_command`), the cloud side passes them to the model (`kCloudCommand`), and the surface tells the narrator and `last_command` (`cloud:<command>:ok`). A cloud mute, a refused frame and an unwritten resend are not told. Capture files of a cloud request already said origin `cloud` (test_a_slow_cloud_upload_does_not_starve_home_assistant) | native gate_s7_written_cloud_commands_are_told_once, gate_s7_a_refused_or_mute_frame_is_not_told; ha6 narrator_a_cloud_arm_and_disarm_say_who_cloud |
| Nothing proved that Home Assistant itself serves the capture | camera-ha-proxy (`tests/camera/test_camera_proxy.py`): the real `http` component, an access token, GET of the notification's `image` URL (`/api/camera_proxy/camera.visonic_lounge`): 200, `image/jpeg`, decodes as 16x8 and equals the capture's third picture byte for byte. Before the capture the same URL serves the 320x240 seed, so a decodable JPEG alone proves nothing. A wrong token gets 401 |

The hammer flake (item 3 of this investigation), investigated and not fixed:

* Seen once in four runs of `test_concurrent_fetches_while_ha_asks_for_a_capture` at load 24 on the code of e7da8cf: Home Assistant's fetch of file 2 ended with curl 22 and the test failed on the missing file. curl 22 after `--retry 5` is either a 503 six times running or a 404, which curl does not retry.
* The host listener (`va_ha_http_host.cpp`) differs from the board: it takes the endpoint when a client connects, so a client that has connected and not yet sent its request turns every other connection away with 503 for up to 2 s (proved: a fetch while a silent client is connected answers 503). esp_http_server calls the handler, and so `accept()`, only once the request is read.
* A listener that took the endpoint only for a whole request (4 reading slots) was tried. The silent-client check then passed, and the hammer saw no 503 at all and about twice as many files served. But the hammer test failed in 4 runs of 5 with it, each time on Home Assistant's first fetch (curl 7, 55, 22), and the old listener passed 4 runs of 5. Most of these runs overlapped this pass's own `make quick` builds, so the comparison is confounded; run alone the new listener failed once (curl 55) and passed once. That first-fetch failure is not explained, so the change was not kept.
* Untested guess: the arena has 2 slots and takes the oldest held slot that no fetch pins when the next file arrives (`CloudSide::pick_slot`, `may_ack`), whether Home Assistant has fetched it or not, so a run of 503s could make Home Assistant miss its window and get 404. An instrumented run printed nothing, so there is no evidence for it.
* The hammer test now prints the fetch automation's traces (curl return codes) when a file is missing, so the next failure names its own cause.

Still open after this work:

1. Open issue 1 (a capture during the start-up download) is not fixed. `tests/camera/test_camera_download.py` is its reproduction and is not in `make check`: run alone it fails (20 Dec 04:05) with S3 `login_during_image` twice, S4 `foreign_frame_in_session` (an A2) twice, all four files `image_unacked`, the download started three times, and no clip. What the code does: during the master's download the line scheduler drops the image acknowledgement (`vc_line.cpp`, "The line is not ours", G-C21), so the panel's three sends of the first file can all fall inside the download and the capture is lost. The A2 of the first S4 violation is `A2 00 00 3F` at 9600 baud, 21 s in, while the panel streams file 1: the master's `send_restore_status` (vc_master.cpp, the non-Powerlink branch), not the image code. Which caller sent it was not proved; the likeliest is the reply timeout ("waiting for anything else clears the line and asks for the state again"), a download block request unanswered while the panel streamed. A stalled download alone sends no foreign frame (native fixt_f5_no_command_inside_the_masters_download, 5 minutes, `frames_in_session_foreign == 0`), so the image stream is what sets it off. The native PanelSim (`tests/native/vt_panel_sim.h`) sends no F4 image frames, so a native test needs that first; then gate the sender while the master's own download holds the line. Further parts of a fix: do not start the download login while `image_sequence_active` (rule S3 of the mock, `login_during_image`), and after the download ask the panel for a new capture of a zone whose capture was cut (the same pictures cannot be asked for again).
2. The hammer flake, above.
3. The camera rig uses fixed ports (API 6790, endpoint 6791) in every checkout. With two rigs running at once on one machine, a run once found 6791 taken ("cannot listen") and Home Assistant fetched another rig's files: the test failed on the clip. `rig.start` checks the ports are free, but another rig can bind in the 13 s before the program does. A rerun passed.
4. `CloudSide::feed` passing the cloud's commands to the model has no native test of its own. The role and the surface ends are tested; the end-to-end cloud rig does not arm.
