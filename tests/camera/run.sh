#!/bin/bash
# The camera end-to-end test: Home Assistant 2026.11.0 from the 6b virtualenv adopts the camera
# host program (the real core against the mock panel and the mock cloud), over 127.0.0.1 only.
# Build first: tests/camera/build.sh (make camera-e2e does both). The virtualenv is the 6b
# contract's, made by hand as the head of tests/ha6b/run_contract.sh says.
#
# Loopback only: the program runs under the loopback guard (rig.py refuses to start it
# without), pytest-socket lets the test reach 127.0.0.1 and nothing else, and every proxy
# variable points at a dead local port. Every process is stopped by its pid (rig.py); nothing
# here kills by name, so a run of another worktree is never touched.
set -u
cd "$(dirname "$0")"
PY="${HA6_PY:-python3}"
if [ ! -x "$PY" ]; then
  echo "camera-e2e: no virtualenv at $PY. Make it as the head of tests/ha6b/run_contract.sh says." >&2
  exit 2
fi
command -v ffmpeg > /dev/null && command -v ffprobe > /dev/null || { echo "camera-e2e: ffmpeg and ffprobe are needed (the clip)" >&2; exit 2; }
export HTTP_PROXY=http://127.0.0.1:9 HTTPS_PROXY=http://127.0.0.1:9 ALL_PROXY=http://127.0.0.1:9 NO_PROXY=127.0.0.1,localhost
export http_proxy=$HTTP_PROXY https_proxy=$HTTPS_PROXY all_proxy=$ALL_PROXY no_proxy=$NO_PROXY
mkdir -p build/ha_config
PYTHONDONTWRITEBYTECODE=1 PYTEST_DISABLE_PLUGIN_AUTOLOAD=1 timeout 1500 "$PY" -B -m pytest -p no:cacheprovider \
  -p pytest_asyncio.plugin -p pytest_homeassistant.bootstrap -o asyncio_mode=auto -q "$@" 2>&1 | tee build/e2e.out
status=${PIPESTATUS[0]}
[ "$status" -eq 0 ] && echo "camera-e2e: passed"
exit "$status"
