# camera (19 Dec 2026): a PIR capture from the mock panel through the firmware's capture spool
# and its token-protected endpoint to a real local Home Assistant running ha-package/
# visonic_capture.yaml (stills, the clip, the phone notification). 127.0.0.1 only.
# docs/design/camera-e2e.md has the steps for the live system.

CAMERA := tests/camera

# The host program (vcore-camera-host: the real core on the mock panel's line, with the API,
# the cloud uplink and the capture endpoint) and the loopback guard.
camera-host:
	$(CAMERA)/build.sh

# The package against a stand-in endpoint (seconds), then the whole path (minutes).
camera-e2e: camera-host
	HA6_PY="$(HA6_PY)" $(CAMERA)/run.sh test_package_camera.py
	HA6_PY="$(HA6_PY)" $(CAMERA)/run.sh test_camera_e2e.py

# Home Assistant's own camera_proxy API serves the capture's last picture, the URL the phone
# notification carries (round 2, camera2). The whole path again, a few minutes.
camera-ha-proxy: camera-host
	HA6_PY="$(HA6_PY)" $(CAMERA)/run.sh test_camera_proxy.py

# The board's own server (esp_http_server) in QEMU: refusals, a silent client, an idle
# keep-alive client. Uses the emu image of make emu-build.
camera-emu: emu-build
	$(PYRUN) $(CAMERA)/emu_endpoint.py

check: camera-e2e camera-ha-proxy camera-emu

INVENTORY += $(CAMERA):camera-e2e
