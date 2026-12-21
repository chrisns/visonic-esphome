#!/bin/bash
# THE HOST PANEL LINK AGAINST THE MOCK PANEL: baud changes both ways.
#
# The host program (vcore-host, built by make host-build) connects its serial adapter to
# the mock panel's TCP server (tools/mock_panel) on 127.0.0.1 and plays a script through
# vcore::SerialPort: transmit() and set_baud(). The mock is the judge of what a BAUD record
# means (docs/design/mock-panel.md, section 5.2):
#
#   * a BAUD record says what rate the MASTER'S UART is at. It does not move the panel;
#   * the panel changes rate when it accepts the set-baud command, which is a frame like
#     any other, and it acknowledges that command at the old rate.
#
# The script goes 9600 -> 38400 -> 9600 and exchanges a frame at each rate. At four gates
# the program stops and this script reads the mock's own state through its control port:
# after the command and before the BAUD record the panel has already moved and the master
# has not, and a frame sent then gets no answer. A BAUD record on its own moves nothing at
# the panel. A rate that no panel has is refused by the adapter and never reaches the wire.
#
# Loopback only: the mock binds 127.0.0.1 in code, the program runs inside net_fence. Both
# are started here, stopped here by their own process ids, and the ports are picked by the
# system, so nothing else on this machine is touched.
set -u
cd "$(dirname "$0")"
root=$(cd ../.. && pwd)
program=.esphome/build/vcore-host/.pioenvs/vcore-host/program
if [ ! -x "$program" ]; then
  echo "panel-link: $program is missing. Run 'make host-build' first." >&2
  exit 2
fi
mkdir -p build
work=build/panel-link
rm -rf "$work"
mkdir -p "$work/gates" "$work/prefs"
/usr/bin/clang -dynamiclib -O1 -o build/net_fence.dylib net_fence.c || exit 2
fail=0
bad() {
  echo "panel-link: FAIL: $*" >&2
  fail=1
}
py() { PYTHONDONTWRITEBYTECODE=1 PYTHONPATH="$root/tools" python3 -B "$@"; }

# ---- the mock panel, on ports the system picks
(cd "$root/tools" && PYTHONDONTWRITEBYTECODE=1 exec python3 -B -m mock_panel serve --uart-port 0 --control-port 0 \
  --record "$OLDPWD/$work/recording.jsonl") > "$work/mock.out" 2> "$work/mock.err" &
mock=$!
program_pid=
stop_all() {
  [ -n "$program_pid" ] && kill "$program_pid" 2>/dev/null
  kill "$mock" 2>/dev/null
  wait 2>/dev/null
}
trap stop_all EXIT
for _ in $(seq 50); do
  grep -q uart_port "$work/mock.out" 2>/dev/null && break
  kill -0 "$mock" 2>/dev/null || break
  perl -e 'select(undef, undef, undef, 0.1)'
done
uart_port=$(py -c 'import json,sys; print(json.loads(open(sys.argv[1]).readline())["uart_port"])' "$work/mock.out" 2>/dev/null)
control_port=$(py -c 'import json,sys; print(json.loads(open(sys.argv[1]).readline())["control_port"])' "$work/mock.out" 2>/dev/null)
if [ -z "$uart_port" ] || [ -z "$control_port" ]; then
  echo "panel-link: the mock panel did not start:" >&2
  cat "$work/mock.err" >&2
  exit 2
fi

# control <command>: one command to the mock's control port, the reply as JSON on stdout.
control() {
  py -c 'import socket,sys
s = socket.create_connection(("127.0.0.1", int(sys.argv[1])), timeout=5)
s.sendall((sys.argv[2] + "\n").encode())
print(s.makefile().readline().strip())' "$control_port" "$1"
}
# state_is <where> <key=value>...: the mock's own state has these values.
state_is() {
  local where="$1" state
  shift
  state=$(control state)
  py -c 'import json,sys
state = json.loads(sys.argv[1])
wrong = [f"{k} is {state.get(k)!r}, expected {v}" for k, v in (pair.split("=") for pair in sys.argv[2:]) if str(state.get(k)) != v]
sys.exit("; ".join(wrong) if wrong else 0)' "$state" "$@" 2> "$work/state.err" || bad "$where: $(cat "$work/state.err")"
}

# ---- the frames, built by the mock's own wire code. The user code is the fixture's.
frames=$(py -c 'from mock_panel import wire
status = wire.frame(bytes.fromhex("a2 00 00 08 00 00 00 00 00 00 00 43"))
ack = wire.frame(b"\x02\x43")
def set_baud(rate):
    return wire.frame(bytes.fromhex("b0 00 41 0d 12 34 01 ff 28 0c 05 01 00") + rate.to_bytes(2, "big") + bytes.fromhex("00 05 43"))
print(status.hex(), ack.hex(), set_baud(38400).hex(), set_baud(9600).hex())')
read -r STATUS ACK TO_38400 TO_9600 <<< "$frames"
[ -n "${TO_9600:-}" ] || { echo "panel-link: could not build the frames" >&2; exit 2; }
# The panel's status frame starts like this, and its acknowledgement is one whole frame.
A5=0da5
# One exchange: ask for the status, take the acknowledgement and the status frame, acknowledge it.
# The panel wants 100 ms of quiet between two frames from its master.
exchange="wait:150;tx:$STATUS;rx:$ACK;rx:$A5;wait:150;tx:$ACK"

script="$exchange;gate:at9600"
# The baud rule of vc_ports.h on the real host adapter: straight after a frame was handed
# over, a change of rate is refused and the rate stays. The exchange then goes on as usual.
script="$script;wait:150;tx:$STATUS;busybaud:38400;rx:$ACK;rx:$A5;wait:150;tx:$ACK"
script="$script;wait:150;tx:$TO_38400;rx:$ACK;gate:commanded"   # acknowledged at the old rate. The panel has moved
script="$script;wait:150;tx:$STATUS;quiet:500"                   # the master has not: the panel hears noise and is silent
script="$script;baud:38400;$exchange;gate:at38400"
script="$script;wait:150;tx:$TO_9600;rx:$ACK;baud:9600;$exchange;gate:back"
script="$script;baud:38400;gate:alone"                           # a BAUD record alone moves nothing at the panel
script="$script;wait:150;tx:$STATUS;quiet:500;baud:9600;$exchange"
script="$script;badbaud:19200;badbaud:0;badbaud:115200;$exchange;gate:end"

env ESPHOME_PREFDIR="$PWD/$work/prefs" DYLD_INSERT_LIBRARIES="$PWD/build/net_fence.dylib" VCORE_SELFTEST=panel \
  VCORE_PANEL_PORT="$uart_port" VCORE_PANEL_SCRIPT="$script" VCORE_PANEL_GATES="$PWD/$work/gates" \
  "$program" > "$work/host.raw" 2>&1 &
program_pid=$!

# wait_gate <name>: until the program logs that it stands at the gate. False if it ended first.
wait_gate() {
  for _ in $(seq 120); do
    grep -q "panel self-test GATE $1\$" <(sed $'s/\x1b\\[[0-9;]*m//g' "$work/host.raw") && return 0
    grep -q "panel self-test RESULT" "$work/host.raw" && return 1
    kill -0 "$program_pid" 2>/dev/null || return 1
    perl -e 'select(undef, undef, undef, 0.1)'
  done
  return 1
}
open_gate() { : > "$work/gates/$1"; }

if wait_gate at9600; then
  state_is "after an exchange at 9600" baud=9600 master_baud=9600 client=True
  open_gate at9600
fi
if wait_gate commanded; then
  # The heart of it: the command moved the panel. No BAUD record has been sent yet.
  state_is "after the set-baud command, before any BAUD record" baud=38400 master_baud=9600
  open_gate commanded
fi
if wait_gate at38400; then
  state_is "after the BAUD record and an exchange at 38400" baud=38400 master_baud=38400
  open_gate at38400
fi
if wait_gate back; then
  state_is "after the command back, the BAUD record and an exchange at 9600" baud=9600 master_baud=9600
  open_gate back
fi
if wait_gate alone; then
  state_is "after a BAUD record with no command" baud=9600 master_baud=38400
  open_gate alone
fi
if wait_gate end; then
  state_is "at the end" baud=9600 master_baud=9600 client=True violations=0 unsatisfied=0
  violations=$(control violations)
  open_gate end
else
  violations=$(control violations)
fi
for _ in $(seq 60); do
  grep -q "panel self-test RESULT" "$work/host.raw" && break
  kill -0 "$program_pid" 2>/dev/null || break
  perl -e 'select(undef, undef, undef, 0.1)'
done
# The local-only rule, as run_host.sh checks it: no socket of the program that is not loopback.
if lsof -nP -a -p "$program_pid" -i 2>/dev/null | tail -n +2 | grep -v -E '127\.0\.0\.1|\[::1\]' > "$work/sockets"; then
  bad "the program holds a socket that is not loopback: $(cat "$work/sockets")"
fi
kill "$program_pid" 2>/dev/null
wait "$program_pid" 2>/dev/null
program_pid=
sed $'s/\x1b\\[[0-9;]*m//g' "$work/host.raw" > "$work/host.log"
rm -f "$work/host.raw"
control quit > /dev/null 2>&1
for _ in $(seq 30); do
  kill -0 "$mock" 2>/dev/null || break
  perl -e 'select(undef, undef, undef, 0.1)'
done
kill "$mock" 2>/dev/null
wait "$mock" 2>/dev/null
trap - EXIT

grep -h "panel self-test RESULT" "$work/host.log" | sed 's/^.*RESULT:/  RESULT:/'
grep -q "net_fence: active" "$work/host.log" || bad "the program ran without net_fence"
grep -q "net_fence: refused" "$work/host.log" && bad "the program tried to reach outside loopback"
grep -q "panel self-test RESULT: PASS" "$work/host.log" || bad "the panel self-test did not pass (tests/esphome/$work/host.log)"
# Six exchanges with two replies each and two set-baud acknowledgements: fourteen replies
# waited for and found. One BAUD record on connect and four changes. The three refused
# rates sent nothing, and neither did the one change asked for while a frame was on the
# wire: it was refused as busy, once of the one time it was asked.
result=$(grep -h "panel self-test RESULT" "$work/host.log")
case "$result" in
  *" exchanges=14 "*" baud_records=5 baud=9600 baud_refused_busy=1 of 1 asked connects=1 disconnects=0 protocol_errors=0 notes=0 "*) ;;
  *) bad "the counts of the run are not the expected ones: $result" ;;
esac
echo "  mock: $violations"
case "$violations" in
  *'"count":0'* | *'"count": 0'*) ;;
  *) bad "the mock panel recorded a broken rule: $violations" ;;
esac
# What the mock recorded: the link events are the master's rate, as the BAUD records gave it.
py - "$work/recording.jsonl" <<'EOF' || bad "the mock's recording does not show the expected link events"
import json, sys
lines = [json.loads(line) for line in open(sys.argv[1]) if line.strip()]
assert lines[0]["kind"] == "recording", lines[0]
links = [(o["ctl"], o["baud"]) for o in lines[1:] if o.get("k") == "link"]
want = [("open", 9600), ("baud", 9600), ("baud", 38400), ("baud", 9600), ("baud", 38400), ("baud", 9600), ("close", 0)]
assert links == want, links
rx = [o for o in lines[1:] if o.get("ch") == "panel" and o.get("dir") == "rx" and "hex" in o]
assert {o["baud"] for o in rx} == {9600, 38400}, "frames at both rates"
assert not any(o.get("garbled") for o in rx), "no frame reached the master at the wrong rate"
print("  recording: %d lines, link events %s" % (len(lines), " ".join("%s:%d" % link for link in links)))
EOF
[ "$fail" -eq 0 ] || exit 1
echo "panel-link: the adapter and the mock panel agree: BAUD is the master's own rate, the command moves the panel"
