#!/bin/bash
# The one way this repo calls esphome: from this directory, with every download route
# closed and the compiler cache off.
#   esphome.sh compile <yaml>     esphome.sh config <yaml>
# Only "compile" and "config" are let through. Nothing here can upload, run or read logs.
set -eu
cd "$(dirname "$0")"
case "${1:-}" in
  compile | config) ;;
  *)
    echo "esphome.sh: only 'compile' and 'config' are allowed here" >&2
    exit 2
    ;;
esac
# A build that wants to download something fails at a dead local port instead of going out.
# VCORE_ALLOW_FETCH=1 lifts the fence, for a machine (CI on a cold cache) that has to fetch
# ESP-IDF and its toolchains once. It changes nothing else.
if [ "${VCORE_ALLOW_FETCH:-0}" != 1 ]; then
  export HTTP_PROXY=http://127.0.0.1:9 HTTPS_PROXY=http://127.0.0.1:9 ALL_PROXY=http://127.0.0.1:9
  export http_proxy=$HTTP_PROXY https_proxy=$HTTPS_PROXY all_proxy=$ALL_PROXY NO_PROXY=127.0.0.1,localhost
fi
# ccache and the host build's precompiled header do not mix when configs share a cache
# (spike B2, H10).
export CCACHE_DISABLE=1
mkdir -p build
# A device build takes its build secrets through `!secret` (rule R23). The YAMLs of this
# directory get theirs from build/secrets/, which is written here on every call:
#   secrets.yaml          dummy values only. The fixture codes of docs/design/INDEX.md
#                         section 12, and wrong values for the cases that must be refused.
#   <name>.yaml           one line, `<option>: !secret <name>`, for a YAML to merge in with
#                         `<<: !include build/secrets/<name>.yaml`
#   codes.yaml, panel.yaml  the two codes, and the two codes with the panel id
# ESPHome looks for secrets.yaml beside the file that holds the tag, so the tag has to be
# in a file of that directory. No secrets file exists outside build/, which git ignores.
./dummy_secrets.sh build/secrets
exec "${ESPHOME:-esphome}" "$@"
