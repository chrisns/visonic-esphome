#!/bin/bash
# The TCP client adapter (components/visonic/va_tcp.cpp) against a real peer on 127.0.0.1.
# See driver.cpp for what is checked and echo_server.py for the peer.
#
#   1. Build the adapter's own source with the core and the driver, under AddressSanitizer
#      and UBSan, and run it against echo_server.py.
#   2. THE CONTROL. Build the same against a copy of the adapter whose connect timeout is
#      taken out. The run must fail on the connect that is never answered. If it does
#      not, step 1 proves nothing about that timeout and this script fails.
#
# Loopback only. The peer is started here and stopped here: it ends when its input closes.
set -u
cd "$(dirname "$0")"
root=$(cd ../../.. && pwd)
llvm="${LLVM:-$(dirname "$(command -v clang++)")}"
out="$root/tests/native/build/tcp"
core="$root/components/visonic_core"
adapter="$root/components/visonic"
gen="$root/tests/native/build/gen/full"
mkdir -p "$out/inc/esphome/components" "$out/mutant"
ln -sfn "$core" "$out/inc/esphome/components/visonic_core"
if [ ! -f "$gen/visonic_map_table.h" ]; then
  echo "tcp-link: $gen/visonic_map_table.h is missing. Run 'make test' first, or use 'make tcp-link'." >&2
  exit 2
fi
flags=(-std=gnu++20 -fno-exceptions -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined
  -fno-omit-frame-pointer -Wall -Wextra -Werror -I"$PWD/../tsan/shim" -I"$out/inc" -I"$core" -I"$gen")

build() { # build <va_tcp.cpp> <its include dir> <binary>
  "$llvm/clang++" "${flags[@]}" -I"$2" driver.cpp "$1" "$core"/*.cpp "$gen/visonic_map_table.cpp" -o "$3"
}

# The peer. It reads from a pipe that this script holds open, and ends when the pipe closes.
mkfifo "$out/peer.in" 2>/dev/null || true
PYTHONDONTWRITEBYTECODE=1 python3 -B echo_server.py < "$out/peer.in" > "$out/peer.out" 2> "$out/peer.err" &
peer=$!
exec 9> "$out/peer.in"
stop_peer() {
  exec 9>&-
  kill "$peer" 2>/dev/null
  wait "$peer" 2>/dev/null
  rm -f "$out/peer.in"
}
trap stop_peer EXIT
for _ in $(seq 50); do
  [ -s "$out/peer.out" ] && break
  kill -0 "$peer" 2>/dev/null || break
  perl -e 'select(undef, undef, undef, 0.1)'
done
ports=$(python3 -B -c 'import json,sys
p = json.loads(open(sys.argv[1]).readline())
print(p["echo"], p["slow"], p["close"], p["reset"], p["hang"], p["dead"])' "$out/peer.out" 2>/dev/null)
if [ -z "$ports" ]; then
  echo "tcp-link: the echo server did not start:" >&2
  cat "$out/peer.err" >&2
  exit 2
fi

fail=0
echo "== the TCP client adapter against a peer on 127.0.0.1"
if ! build "$adapter/va_tcp.cpp" "$adapter" "$out/driver" 2> "$out/build.log"; then
  echo "tcp-link: the build failed:" >&2
  head -30 "$out/build.log" >&2
  exit 1
fi
# shellcheck disable=SC2086
ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 "$out/driver" $ports > "$out/out.txt" 2> "$out/err.txt"
status=$?
sed 's/^/  /' "$out/out.txt"
if [ "$status" -ne 0 ] || ! grep -q "tcp driver: .* PASS" "$out/out.txt"; then
  echo "tcp-link: FAIL (exit status $status)" >&2
  head -40 "$out/err.txt" >&2
  fail=1
fi

echo "== control: the same run with the connect timeout taken out of the adapter (must fail)"
python3 -B - "$adapter/va_tcp.cpp" "$out/mutant/va_tcp.cpp" <<'PY' || exit 2
import sys
text = open(sys.argv[1]).read()
old = "} else if (now >= this->connect_deadline_) {\n      // Nobody answered."
if text.count(old) != 1:
    sys.exit("tcp-link: the place to take the connect timeout out of is not in va_tcp.cpp exactly once")
open(sys.argv[2], "w").write(text.replace(old, "} else if (false && now >= this->connect_deadline_) {\n      // Nobody answered."))
PY
cp "$adapter/va_tcp.h" "$out/mutant/va_tcp.h"
if ! build "$out/mutant/va_tcp.cpp" "$out/mutant" "$out/driver-mutant" 2> "$out/build-mutant.log"; then
  echo "tcp-link: the control does not build:" >&2
  head -30 "$out/build-mutant.log" >&2
  exit 1
fi
# shellcheck disable=SC2086
"$out/driver-mutant" $ports > "$out/out-mutant.txt" 2> "$out/err-mutant.txt"
status=$?
if [ "$status" -eq 1 ] && grep -q "FAIL .*connect_timeouts == 1" "$out/out-mutant.txt"; then
  echo "  failed as it must: $(grep -c '^FAIL' "$out/out-mutant.txt") checks, the first: $(grep -m1 '^FAIL' "$out/out-mutant.txt" | sed 's/^FAIL [^ ]*: //' | cut -c1-90)"
else
  echo "tcp-link: FAIL: without a connect timeout the run still passed (exit status $status). The run above proves nothing about it." >&2
  fail=1
fi
[ "$fail" -eq 0 ] || exit 1
echo "tcp-link: connect, echo, back-pressure, both kinds of close, the connect timeout and reconnect all hold"
