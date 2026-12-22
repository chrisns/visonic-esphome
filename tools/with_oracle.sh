#!/bin/sh
# Run a command with the reference tree checked out for just that long, for example:
#   tools/with_oracle.sh make check
# It makes a throwaway worktree of the oracle tag, points VISONIC_ORACLE_TREE at it and removes
# it afterwards. VISONIC_ORACLE_REPO is the clone that has the tag (default: visonic beside this repo).
set -eu
[ $# -gt 0 ] || { echo "usage: tools/with_oracle.sh COMMAND [ARG...]" >&2; exit 2; }
repo=${VISONIC_ORACLE_REPO:-$(cd "$(dirname "$0")/../.." && pwd)/visonic}
base=$(mktemp -d "${TMPDIR:-/tmp}/visonic-oracle.XXXXXX")
base=$(cd "$base" && pwd -P)
cleanup() {
  git -C "$repo" worktree remove --force "$base/tree" 2>/dev/null || true
  rmdir "$base" 2>/dev/null || true
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
git -C "$repo" worktree add --quiet --detach "$base/tree" esphome-port-oracle-1
VISONIC_ORACLE_TREE="$base/tree" "$@"
