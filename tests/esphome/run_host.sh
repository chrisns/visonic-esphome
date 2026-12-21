#!/bin/bash
# Run the ESPHome host binary and judge what it logs. Build it first (make host-build).
#
#   1. Plain run, twice: the core function runs inside ESPHome's loop (boot self-test), the
#      generated source is linked, the settings table that code generation made is the one
#      that runs and passes its lookup self-test, and the store keeps a record across a restart.
#   2. THE STALL TEST on real threads: the worker blocks for 5 s, the loop must keep ticking.
#   3. Its negative control: the same job on the loop thread must FAIL, for the right reason.
#   4. The link self-test: the TCP panel link and the HTTPS stand-in against loopback_peer.py.
#   5. The local-only guard: a build that names a non-loopback address makes no socket call.
#   6. The login budget on the real preference file: a damaged record, a lost one, a store
#      erased whole and a store nobody marked are an empty bucket. Only a store that holds
#      the first-flash marker and no budget is a full one.
#
# Every run: preferences under build/, loopback sockets only (checked with lsof), every
# program inside net_fence (which refuses non-loopback calls in the C library), a timeout,
# and each program is stopped by its own process id.
set -u
cd "$(dirname "$0")"
program=.esphome/build/vcore-host/.pioenvs/vcore-host/program
if [ ! -x "$program" ]; then
  echo "run_host: $program is missing. Run 'make host-build' first." >&2
  exit 2
fi
mkdir -p build
rm -rf build/prefs
mkdir -p build/prefs
fail=0
/usr/bin/clang -dynamiclib -O1 -o build/net_fence.dylib net_fence.c || exit 2
/usr/bin/clang -O1 -o build/net_fence_check net_fence_check.c || exit 2
# The fence itself, checked first: inside it a bind to "any address" must be refused.
if ! DYLD_INSERT_LIBRARIES="$PWD/build/net_fence.dylib" build/net_fence_check 2> build/net_fence_check.log; then
  echo "run_host: net_fence does not work on this machine. Not running anything." >&2
  exit 2
fi
if build/net_fence_check > /dev/null 2>&1; then
  echo "run_host: net_fence_check passes without the fence, so it proves nothing." >&2
  exit 2
fi

# run <log> <seconds> <line to wait for> [VAR=value...]
run() {
  local log="$1" seconds="$2" wanted="$3"
  shift 3
  env ESPHOME_PREFDIR="$PWD/build/prefs" DYLD_INSERT_LIBRARIES="$PWD/build/net_fence.dylib" "$@" "$program" > "$log.raw" 2>&1 &
  local pid=$!
  local waited=0
  while [ "$waited" -lt $((seconds * 4)) ]; do
    grep -q "$wanted" "$log.raw" 2>/dev/null && break
    kill -0 "$pid" 2>/dev/null || break
    perl -e 'select(undef, undef, undef, 0.25)'
    waited=$((waited + 1))
  done
  # Anything this program has open that is not loopback is a failure of the local-only rule.
  if lsof -nP -a -p "$pid" -i 2>/dev/null | tail -n +2 | grep -v -E '127\.0\.0\.1|\[::1\]' > "$log.sockets"; then
    echo "run_host: the program holds a socket that is not loopback:" >&2
    cat "$log.sockets" >&2
    fail=1
  fi
  kill "$pid" 2>/dev/null
  wait "$pid" 2>/dev/null
  sed $'s/\x1b\\[[0-9;]*m//g' "$log.raw" > "$log"   # the log without colour codes
  rm -f "$log.raw" "$log.sockets"
  if ! grep -q "net_fence: active" "$log"; then
    echo "run_host: the program ran without net_fence (see $log)" >&2
    fail=1
  fi
  if grep -q "net_fence: refused" "$log"; then
    echo "run_host: the program tried to reach outside loopback (see $log)" >&2
    fail=1
  fi
}

field() { sed -n "s/.*stall self-test RESULT:.* $1=\\([^ ]*\\).*/\\1/p" "$2" | head -1; }

echo "== plain run: the core inside ESPHome's loop"
# The secrets this build was made with (vcore-host.yaml): the fixture download code and
# user code, and no panel id, key or token. The program says whether it holds them.
# The first-flash step: the marker that makes this store a new device (tools/first_boot.py).
python3 -B ../../tools/first_boot.py build/prefs/vcore-host.prefs > /dev/null || fail=1
run build/host-plain-1.log 10 "boot self-test:" VCORE_EXPECT_SECRETS=5678:1234:::
run build/host-plain-2.log 10 "boot self-test:" VCORE_EXPECT_SECRETS=5678:1235:::
grep -h "generated code\|boot self-test\|store self-test\|map self-test\|map lookup\|map [0-9]*: " build/host-plain-1.log build/host-plain-2.log | sed 's/^\[[0-9:]*\]/  /'
grep -q "boot self-test: PASS" build/host-plain-1.log || { echo "FAIL: the boot self-test did not pass" >&2; fail=1; }
grep -q "generated code 56434f52" build/host-plain-1.log || { echo "FAIL: the generated source was not linked" >&2; fail=1; }
grep -q "store self-test: boot 1 (the record was blank)" build/host-plain-1.log || { echo "FAIL: first boot should find a blank store" >&2; fail=1; }
# The settings table: the default list is one map, every setting of it is looked up at
# boot, and the table in the program is the one the generator reported for this build.
grep -q "map self-test: PASS maps=1 settings=4200 .* failures=0 .* text=1" build/host-plain-1.log || { echo "FAIL: the map self-test did not pass on the default table" >&2; fail=1; }
grep -q "map 0: pmax_8_63, 4200 settings" build/host-plain-1.log || { echo "FAIL: the default map is not in the program" >&2; fail=1; }
grep -q "a panel of type 255 revision 255 gives no-map" build/host-plain-1.log || { echo "FAIL: a panel that is not baked in did not get 'no-map'" >&2; fail=1; }
grep -q "map lookup: EE_BELL_TIME is setting 2821 at address 0x0104, 7 options, secret=0" build/host-plain-1.log || { echo "FAIL: the sample lookup gave another answer" >&2; fail=1; }
want_table=$(sed -n 's/.*"table_id": "0x\([0-9A-Fa-f]*\)".*/\1/p' .esphome/build/vcore-host/visonic_map_table.size.json | tr 'A-F' 'a-f')
got_table=$(sed -n 's/.*map self-test: PASS .* table=\([0-9a-f]*\) .*/\1/p' build/host-plain-1.log | head -1)
if [ -z "$want_table" ] || [ "$want_table" != "$got_table" ]; then
  echo "FAIL: the program holds settings table '$got_table', code generation reported '$want_table'" >&2
  fail=1
fi
grep -q "store self-test: boot 2 (the record was ok)" build/host-plain-2.log || { echo "FAIL: the record did not survive a restart" >&2; fail=1; }
# The build secrets: the codes of the YAML are in the program, as the bytes they should be.
# The second run names a wrong user code, and the program must say that one differs.
grep -h "build secrets self-test" build/host-plain-1.log build/host-plain-2.log | sed 's/^\[[0-9:]*\]/  /'
grep -q "build secrets self-test: PASS" build/host-plain-1.log || { echo "FAIL: the program does not hold the codes of its YAML" >&2; fail=1; }
said=$(grep -h "build secrets self-test: FAIL, these differ from what the test built with:" build/host-plain-2.log | sed 's/.*built with://' | tr -d ' ')
if [ "$said" != "user_code" ]; then
  echo "FAIL: a wrong expected user code was not noticed as that and nothing else ('$said'), so the check above proves nothing" >&2
  fail=1
fi

echo "== the login budget on the real preference file, damaged between runs"
# Review finding 8: "damaged", "lost" and "everything lost" must all be an empty bucket, and
# only a store that the first-flash step marked, and that never held a budget, a full one. The store here is ESPHome's own host preference file
# (key, one length byte, the bytes, for each record), not the in-memory double.
prefs=build/prefs/vcore-host.prefs
budget_line() { sed -n 's/.*login budget self-test: //p' "$1" | head -1; }
# edit_prefs <what>: change the file as damage would.
edit_prefs() {
  python3 -B - "$prefs" "$1" <<'PY'
import struct, sys
path, what = sys.argv[1], sys.argv[2]
raw = open(path, "rb").read()
records, at = {}, 0
while at + 5 <= len(raw):
    key, size = struct.unpack_from("<IB", raw, at)
    records[key] = bytearray(raw[at + 5 : at + 5 + size])
    at += 5 + size
BUDGET, MARK, FIRST = 0x56434F05, 0x56434F06, 0x56434F08
if BUDGET not in records or MARK not in records or FIRST not in records:
    sys.exit("run_host: the preference file holds no login budget, no mark or no first-boot marker")
if what == "flip":      # one bit of the stored token count
    records[BUDGET][3] ^= 0x04
elif what == "drop":    # the record gone, as NVS drops one that fails its check
    del records[BUDGET]
elif what == "wipe":    # budget, mark and marker gone: the store erased whole
    del records[BUDGET], records[MARK], records[FIRST]
elif what == "lost":    # budget and mark gone, the marker left as the firmware spent it
    del records[BUDGET], records[MARK]
with open(path, "wb") as out:
    for key, data in records.items():
        out.write(struct.pack("<IB", key, len(data)) + bytes(data))
PY
}
expect_budget() { # expect_budget <log> <what the line must start with> <why>
  local said
  said=$(budget_line "$1")
  echo "  $said"
  case "$said" in
    "$2"*) ;;
    *) echo "FAIL: login budget, $3: expected '$2...'" >&2; fail=1 ;;
  esac
}
# The two plain runs above were boots 1 and 2 of this store.
expect_budget build/host-plain-1.log "the record was never written, 30 of 30 tokens, then one spent and saved: ok" "first boot"
expect_budget build/host-plain-2.log "the record was ok, 29 of 30 tokens, then one spent and saved: ok" "second boot"
edit_prefs flip || fail=1
run build/host-budget-flip.log 10 "boot self-test:"
expect_budget build/host-budget-flip.log "the record was corrupt, 0 of 30 tokens" "a damaged record"
run build/host-budget-after.log 10 "boot self-test:"
expect_budget build/host-budget-after.log "the record was ok, 0 of 30 tokens" "the empty bucket was written down"
edit_prefs drop || fail=1
run build/host-budget-drop.log 10 "boot self-test:"
expect_budget build/host-budget-drop.log "the record was corrupt, 0 of 30 tokens" "a record the store lost, with the mark still there"
# With the mark gone as well: the marker was spent at the first save, so still empty.
edit_prefs lost || fail=1
run build/host-budget-lost.log 10 "boot self-test:"
expect_budget build/host-budget-lost.log "the record was corrupt, 0 of 30 tokens" "the budget and the mark gone, the marker spent"
run build/host-budget-relost.log 10 "boot self-test:"
expect_budget build/host-budget-relost.log "the record was ok, 0 of 30 tokens" "the empty bucket was written down again"
# The store erased whole: nothing proves a new device, so the bucket is empty (it used to be full).
edit_prefs wipe || fail=1
run build/host-budget-wipe.log 10 "boot self-test:"
expect_budget build/host-budget-wipe.log "the record was corrupt, 0 of 30 tokens" "the whole store erased"
# A store that holds nothing at all and was never marked, as a dead store reads.
: > "$prefs"
run build/host-budget-dead.log 10 "boot self-test:"
expect_budget build/host-budget-dead.log "the record was corrupt, 0 of 30 tokens" "an empty store that nobody marked"

echo "== stall test: the HTTPS job blocks the worker thread for 5 s"
run build/host-stall.log 30 "stall self-test RESULT" VCORE_SELFTEST=stall
grep -h "stall self-test RESULT" build/host-stall.log | sed 's/^.*RESULT:/  RESULT:/'
verdict=$(sed -n 's/.*stall self-test RESULT: \([A-Z]*\) .*/\1/p' build/host-stall.log | head -1)
gap=$(field max_tick_gap_ms build/host-stall.log)
gap_limit=${VCORE_STALL_MAX_GAP_MS:-50}
if [ "$verdict" != "PASS" ] || [ -z "$gap" ] || [ "$gap" -ge "$gap_limit" ]; then
  echo "FAIL: the stall test did not pass (verdict '$verdict', largest tick gap '$gap' ms, limit $gap_limit)" >&2
  fail=1
fi

echo "== negative control: the same job on the loop thread (must FAIL)"
run build/host-stall-inline.log 30 "stall self-test RESULT" VCORE_SELFTEST=stall-inline
grep -h "stall self-test RESULT" build/host-stall-inline.log | sed 's/^.*RESULT:/  RESULT:/'
verdict=$(sed -n 's/.*stall self-test RESULT: \([A-Z]*\) .*/\1/p' build/host-stall-inline.log | head -1)
gap=$(field max_tick_gap_ms build/host-stall-inline.log)
dropped=$(field dropped build/host-stall-inline.log)
# It must fail for the reason it is built to show: a gap of about the whole job, and lost bytes.
if [ "$verdict" != "FAIL" ] || [ -z "$gap" ] || [ "$gap" -lt 4500 ] || [ -z "$dropped" ] || [ "$dropped" -lt 10000 ]; then
  echo "FAIL: the negative control did not fail as it must (verdict '$verdict', gap '$gap' ms, dropped '$dropped')" >&2
  fail=1
else
  echo "  the negative control failed as it must: tick gap $gap ms, $dropped bytes dropped"
fi

echo "== link self-test: TCP panel link and HTTPS stand-in against a peer on 127.0.0.1"
python3 loopback_peer.py 6570 6571 > build/peer.log 2>&1 &
peer=$!
for _ in $(seq 40); do
  grep -q '"listening"' build/peer.log 2>/dev/null && break
  perl -e 'select(undef, undef, undef, 0.1)'
done
run build/host-link.log 20 "link self-test RESULT" VCORE_SELFTEST=link
kill "$peer" 2>/dev/null
wait "$peer" 2>/dev/null
grep -h "link self-test RESULT" build/host-link.log | sed 's/^.*RESULT:/  RESULT:/'
grep -q "link self-test RESULT: PASS" build/host-link.log || { echo "FAIL: the link self-test did not pass" >&2; fail=1; }
# What the peer saw is the other half of the evidence: the framing, the baud records, the tokens, the request.
peer_saw() { grep -q "$1" build/peer.log || { echo "FAIL: the peer did not see: $2" >&2; fail=1; }; }
peer_saw '"event": "baud", "baud": 9600' "the baud announced on connect"
peer_saw '"event": "baud", "baud": 38400' "the baud change"
peer_saw '"event": "data", "hex": "a5"' "the probe byte in a DATA record"
peer_saw '"event": "data", "hex": "a6"' "the release byte in a DATA record"
peer_saw '"first_line": "GET /vcore-selftest HTTP/1.1"' "the HTTP request the core built"
if grep -q "unknown_record" build/peer.log; then echo "FAIL: the peer received a record it does not know" >&2; fail=1; fi
echo "  peer saw: $(grep -c '"ch": "serial"' build/peer.log) serial events, $(grep -c '"ch": "https"' build/peer.log) https event(s)"

echo "== local-only guard: a build whose panel link address is not loopback"
guard=.esphome/build/vcore-host-guard/.pioenvs/vcore-host-guard/program
if [ ! -x "$guard" ]; then
  echo "FAIL: $guard is missing. Run 'make host-build' first." >&2
  fail=1
else
  program=$guard
  run build/host-guard.log 10 "Panel link: REFUSED"
  grep -h "REFUSED" build/host-guard.log | sed 's/^\[[0-9:]*\]/  /'
  grep -q "REFUSED: panel link address '192.0.2.1' is not loopback. No socket was opened." build/host-guard.log ||
    { echo "FAIL: the adapter did not refuse the address" >&2; fail=1; }
  grep -q "is not loopback (socket calls made: 0)" build/host-guard.log ||
    { echo "FAIL: the adapter made a socket call for a refused address" >&2; fail=1; }
fi

echo "== the codes are in no log line"
# Every log of every run above, the boot summary and dump_config included: neither fixture
# code may stand in it, as digits or as bytes. (A code inside a longer number or word is
# not a hit: the port 45678 is not the code 5678.)
leaks=$(grep -n -E '(^|[^0-9A-Za-z])(1234|5678|0x12, ?0x34|0x56, ?0x78|12 34|56 78)([^0-9A-Za-z]|$)' build/host-*.log || true)
if [ -n "$leaks" ]; then
  echo "FAIL: a fixture code is in a log:" >&2
  echo "$leaks" | head -5 >&2
  fail=1
else
  echo "  $(cat build/host-*.log | wc -l | tr -d ' ') log lines of $(ls build/host-*.log | wc -l | tr -d ' ') runs: no code in any of them"
fi
grep -q "Build secrets: download code set, user code set, panel id not set" build/host-*.log ||
  { echo "FAIL: dump_config does not say which secrets the build holds" >&2; fail=1; }
# The check must be able to fail: the same search finds a code that is put there.
if ! printf '[I][visonic]: user code 1234\n' | grep -q -E '(^|[^0-9A-Za-z])(1234|5678)([^0-9A-Za-z]|$)'; then
  echo "FAIL: the search for a code in the logs finds nothing even when one is there" >&2
  fail=1
fi

[ "$fail" -eq 0 ] || exit 1
echo "run_host: all host runs behaved as required"
