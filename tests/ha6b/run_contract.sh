#!/bin/bash
# The Phase 6b contract test: Home Assistant 2026.11.0 from the test's own virtualenv adopts
# the host program over 127.0.0.1. Run `make ha6-host` first (make ha6-contract does).
#
# The virtualenv is made once, by hand, and never by this script:
#   python3.14 -m venv ../visonic-esphome-tools/ha-venv
#   ../visonic-esphome-tools/ha-venv/bin/python -m pip install -r tests/ha6b/requirements.txt
#
# Loopback only: the program runs under loopback_only.dylib (node.py refuses to start it
# without), pytest-socket lets the test reach 127.0.0.1 and nothing else, and every proxy
# variable points at a dead local port.
set -u
cd "$(dirname "$0")"
PY="${HA6_PY:-python3}"
if [ ! -x "$PY" ]; then
  echo "ha6-contract: no virtualenv at $PY. Make it as the head of tests/ha6b/run_contract.sh says." >&2
  exit 2
fi
"$PY" - <<'EOF' || { echo "ha6-contract: the virtualenv does not hold the pinned versions (requirements.txt)" >&2; exit 2; }
import homeassistant.const as c, importlib.metadata as m
assert c.__version__ == "2026.11.0", c.__version__
assert m.version("aioesphomeapi") == "46.25.0", m.version("aioesphomeapi")
EOF
export HTTP_PROXY=http://127.0.0.1:9 HTTPS_PROXY=http://127.0.0.1:9 ALL_PROXY=http://127.0.0.1:9 NO_PROXY=127.0.0.1,localhost
export http_proxy=$HTTP_PROXY https_proxy=$HTTPS_PROXY all_proxy=$ALL_PROXY
mkdir -p build/ha_config
PYTHONDONTWRITEBYTECODE=1 PYTEST_DISABLE_PLUGIN_AUTOLOAD=1 timeout 900 "$PY" -B -m pytest -p no:cacheprovider \
  -p pytest_asyncio.plugin -p pytest_homeassistant.bootstrap -o asyncio_mode=auto -q "$@" 2>&1 | tee build/contract.out
status=${PIPESTATUS[0]}
# Nothing may be left running.
if pgrep -f "vcore-ha-host/program" > /dev/null; then
  echo "ha6-contract: a host program is still running" >&2
  pkill -9 -f "vcore-ha-host/program"
  status=1
fi
[ "$status" -eq 0 ] && echo "ha6-contract: passed, and no host program is left running"
exit "$status"
