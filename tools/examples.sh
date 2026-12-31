#!/bin/bash
# tools/examples.sh compile|config <yaml>...: build the example YAMLs of examples/ against
# this checkout, with dummy secrets. What `make examples`, `make compile CONFIG=...` and CI run.
#
#   * The component comes from this checkout: the examples' `visonic_source` substitution is
#     set to components/ here, so a build tests the code beside it and not a release.
#   * Dummy secrets are written to a git-ignored secrets.yaml beside each YAML, unless one is
#     already there (yours, which is left alone).
#   * Downloads are fenced off as in tests/esphome/esphome.sh, unless VCORE_ALLOW_FETCH=1
#     (CI on a cold cache sets it). Nothing here uploads, flashes or reads logs.
set -eu
repo=$(cd "$(dirname "$0")/.." && pwd)
case "${1:-}" in
  compile | config) action=$1 ;;
  *)
    echo "examples.sh: only 'compile' and 'config' are allowed here" >&2
    exit 2
    ;;
esac
shift
[ $# -gt 0 ] || { echo "examples.sh: name at least one YAML" >&2; exit 2; }
if [ "${VCORE_ALLOW_FETCH:-0}" != 1 ]; then
  export HTTP_PROXY=http://127.0.0.1:9 HTTPS_PROXY=http://127.0.0.1:9 ALL_PROXY=http://127.0.0.1:9
  export http_proxy=$HTTP_PROXY https_proxy=$HTTPS_PROXY all_proxy=$ALL_PROXY NO_PROXY=127.0.0.1,localhost
fi
export CCACHE_DISABLE=1

dummy_secrets() {
  # Made-up values only: the fixture codes of the test suites and the fixture panel id.
  local file=$1
  [ -e "$file" ] && return 0
  # The API key is 32 made-up bytes, encoded here so that no key-shaped string sits in git.
  local api_key
  api_key=$(printf 'vcore-dummy-key-0123456789abcdef' | base64)
  cat > "$file" <<EOF
# Dummy values written by tools/examples.sh for a test build. Nothing real. Not committed.
wifi_ssid: "dummy-ssid"
wifi_password: "dummy-password"
api_encryption_key: "$api_key"
visonic_download_code: "5678"
visonic_user_code: "1234"
visonic_capture_token: "dummy-capture-token-0123456789"
visonic_panel_id: "1A2B3C"
visonic_encryption_key: "000102030405060708090a0b0c0d0e0f"
visonic_home_setup_code: "031-45-154"
visonic_web_password: "correct horse battery"
EOF
}

status=0
for yaml in "$@"; do
  [ -f "$yaml" ] || { echo "examples.sh: no such file: $yaml" >&2; exit 2; }
  dummy_secrets "$(dirname "$yaml")/secrets.yaml"
  echo "examples.sh: $action $yaml"
  "${ESPHOME:-esphome}" -s visonic_source "$repo/components" "$action" "$yaml" || status=1
done
exit $status
