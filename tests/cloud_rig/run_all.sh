#!/bin/bash
# Run the Phase 4 end-to-end scenarios: the cloud rig against the strict mock cloud and the mock
# panel, through tests/e2e/runner.py, which reads both verdicts. One line per scenario, then a
# summary. Exit status 1 when any failed.
#   run_all.sh                 every scenario in scenarios/
#   run_all.sh p4_strict ...   only these
set -u
cd "$(dirname "$0")"
root=$(cd ../.. && pwd)
rig="$root/tests/native/build/cloud_rig/rig"
out="$root/tests/native/build/cloud_rig/runs"
[ -x "$rig" ] || { echo "cloud rig: build it first (tests/cloud_rig/build.sh)" >&2; exit 2; }
names=("$@")
if [ ${#names[@]} -eq 0 ]; then
  for f in scenarios/*.json; do names+=("$(basename "$f" .json)"); done
fi
fail=0
for n in "${names[@]}"; do
  mkdir -p "$out/$n"
  if PYTHONDONTWRITEBYTECODE=1 python3 -B "$root/tests/e2e/runner.py" "scenarios/$n.json" --program "$rig" --out "$out/$n" > "$out/$n/runner.txt" 2>&1; then
    verdict=pass
  else
    verdict=FAIL
    fail=1
  fi
  summary=$(tail -1 "$out/$n/cloud-verdict.jsonl" 2>/dev/null | python3 -c 'import json,sys
d = json.loads(sys.stdin.read() or "{}")
print(" ".join(f"{k}={d.get(k)}" for k in ("ok", "steps", "steps_failed", "findings", "sessions", "hangups", "redials", "polls", "max_poll_gap_ms", "film_posts", "films", "films_failed")))' 2>/dev/null)
  echo "phase4-e2e: $n: $verdict: $summary"
  [ "$verdict" = pass ] || sed 's/^/    /' "$out/$n/runner.txt" | grep -E "FAIL" | head -5
done
[ "$fail" -eq 0 ] && echo "phase4-e2e: every scenario passed" || echo "phase4-e2e: some scenarios FAILED"
exit "$fail"
