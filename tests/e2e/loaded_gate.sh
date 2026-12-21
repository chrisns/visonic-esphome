#!/bin/bash
# The stall gate, ROUNDS times in a row, on a machine made busy on purpose.
#
#   tests/e2e/loaded_gate.sh [ROUNDS] [WORKERS]
#
# Two kinds of trouble at once, the two that made the gate flaky before Phase 7
# (the Phase 7 report section 1):
#   * tests/e2e/loadgen.py: WORKERS processes of bursty computation, with short-lived processes;
#   * VCORE_GATE_QOS=utility: the host program's threads take the utility QoS class, whose
#     timers macOS lets wake 30 to 50 ms late. That is what a time-shared loop thread suffered
#     on a busy machine, made to happen every time. Only the host program gets it: the mocks
#     keep their own timing, as they did when the gate was flaky. The loop thread then goes
#     into the real-time class, which is the fix under test; with VCORE_GATE_REALTIME=0 as
#     well, every gate run fails on the gap (the A/B in the report).
# Every round is a full `make stall-gate`: the six gate scenarios and the two planted 80 ms
# stalls, which must fail. The script stops at the first round that does not pass, and
# always stops the load it started.
set -u -o pipefail
cd "$(dirname "$0")/../.."
rounds=${1:-20}
workers=${2:-16}
log_dir=tests/e2e/build/loaded
mkdir -p "$log_dir"
export VCORE_GATE_QOS=utility
PYTHONDONTWRITEBYTECODE=1 python3 -B tests/e2e/loadgen.py --workers "$workers" --seconds 3600 --spawn &
load=$!
trap 'kill $load 2> /dev/null; wait $load 2> /dev/null' EXIT
# First the cause itself, so that the rounds below mean something: with late-waking timers and
# the loop thread time-shared, the gate must fail on the gap.
if VCORE_GATE_REALTIME=0 PYTHONDONTWRITEBYTECODE=1 python3 -B tests/e2e/runner.py tests/e2e/scenarios/gate_tls_slow_5.json \
    --out "$log_dir/time-shared" > "$log_dir/time-shared.txt" 2>&1; then
  echo "loaded gate: with the loop thread time-shared the gate PASSED: the late-waking timers did not bite, the rounds would prove nothing" >&2
  exit 1
fi
grep -q "the loop stood still" "$log_dir/time-shared.txt" || { echo "loaded gate: the time-shared control failed, but not on the gap" >&2; exit 1; }
echo "loaded gate: control: with the loop thread time-shared the gate failed on the gap ($(grep -o 'max_tick_gap_ms=[0-9]*' "$log_dir/time-shared.txt" | head -1))"
passed=0
for round in $(seq "$rounds"); do
  if make --no-print-directory stall-gate > "$log_dir/round-$round.log" 2>&1; then
    # Every counted run had the late-waking timers on: otherwise the round proves nothing.
    if grep -h "gate self-test RESULT" tests/e2e/build/gate_*/verdict.json | grep -q "late_waking=0"; then
      echo "loaded gate: round $round ran a gate without late-waking timers" >&2
      exit 1
    fi
    passed=$((passed + 1))
    echo "loaded gate: round $round of $rounds passed ($(uptime | sed 's/.*load averages*: //')): $(grep -h '^stall gate:' "$log_dir/round-$round.log" | cut -c1-140)"
  else
    echo "loaded gate: round $round of $rounds FAILED. Its log: $log_dir/round-$round.log" >&2
    grep -E 'FAIL|did not hold' "$log_dir/round-$round.log" | head -20 >&2
    exit 1
  fi
done
echo "loaded gate: $passed of $rounds rounds in a row passed under load ($workers load workers, the host program's timers waking late on purpose); the planted 80 ms stalls failed in every round"
