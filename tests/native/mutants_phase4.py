#!/usr/bin/env python3
"""Phase 4 mutants: take each cloud gate out of a COPY of the core, one at a time, and
require the native suite to fail. This is the failing-first proof of every gate test in
tests/native/test_cloud_gates.cpp, test_cloud_link.cpp and test_dl_cache.cpp: with the
gate gone the test is red, with it in place the test is green.

It uses the harness of tests/native/mutants.py unchanged (same rules for what counts as
caught), with its own list and its own work folder.

    python3 tests/native/mutants_phase4.py            # all of them
    python3 tests/native/mutants_phase4.py G-C24      # only those whose name contains G-C24
"""

from __future__ import annotations

import sys
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import mutants  # noqa: E402

mutants.WORK = mutants.BUILD / "mutants-phase4"

R = "vc_cloud_role.cpp"
L = "vc_cloud_link.cpp"
C = "vc_dl_cache.cpp"

PHASE4 = [
    ("G-C01 to G-C04: the class, length, checksum and one-frame test is skipped", R,
     "  if (!v.allowed() || !cloud_line_single(payload)) {", "  if (false && (!v.allowed() || !cloud_line_single(payload))) {"),
    ("G-C05: any arm mode byte passes with the flag", R,
     "      return arm_mode_allowed(mode) && flags_.allow_arm;", "      return (arm_mode_allowed(mode) || mode != 0) && flags_.allow_arm;"),
    ("G-C05: an arm passes without the flag", R,
     "      return arm_mode_allowed(mode) && flags_.allow_arm;", "      return arm_mode_allowed(mode);"),
    ("G-C25: a cloud mute rides on the arm flag", R,
     "        return flags_.allow_mute;  // G-C25: never on the arm flag", "        return flags_.allow_mute || flags_.allow_arm;"),
    ("G-C25: every B0 00 3E body counts as a mute", R,
     "      if (mute_body_listed(payload))", "      if (payload[3] == 0x3E)"),
    ("G-C06: writes pass without the flag", R,
     "      return flags_.allow_write;   // G-C06, every other 3E body included", "      return true;"),
    ("G-C07: downloads pass without the flag", R,
     "      return flags_.allow_download;  // G-C07", "      return true;"),
    ("G-C24: code reads are not looked at", R,
     "  const int code = flags_.allow_code_reads ? 0 : code_read(payload);", "  const int code = 0;"),
    ("G-C24: the sensitive record of a mixed read goes up", R,
     # fixt: the anchor follows the integration, which also withholds with code reads off.
     "  if ((t.withhold || !flags_.allow_code_reads) && sensitive_record(frame)) {",
     "  if (false && (t.withhold || !flags_.allow_code_reads) && sensitive_record(frame)) {"),
    ("G-C22: requests are admitted while paused", R,
     "  if (paused_) {\n    drop(CloudDrop::kPaused);\n    return;\n  }\n  if (flags_.dry_run) {\n    drop(CloudDrop::kDryRun);\n    log_",
     "  if (flags_.dry_run) {\n    drop(CloudDrop::kDryRun);\n    log_"),
    ("G-C14: dry run writes", R,
     "  if (flags_.dry_run) {\n    drop(CloudDrop::kDryRun);\n    log_", "  if (false) {\n    drop(CloudDrop::kDryRun);\n    log_"),
    ("G-C08: a request that was never written is acknowledged when it ends", R,
     "  if (t.written && !t.acked && link_.up())\n    ack_synth(t, now);\n  if (t.written)",
     "  if (!t.acked && link_.up()) {\n    t.written = true;\n    ack_synth(t, now);\n  }\n  if (t.written)"),
    ("G-C11: a remembered arm is written again", R,
     "    if (r.kind != CloudKind::kRead || (r.answered && now - r.at < kCloudDedupeMs)) {",
     "    if (r.answered && now - r.at < kCloudDedupeMs) {"),
    ("G-C11: a read answered moments ago is written again", R,
     "    if (r.kind != CloudKind::kRead || (r.answered && now - r.at < kCloudDedupeMs)) {",
     "    if (r.kind != CloudKind::kRead) {"),
    ("G-C20: a cached cycle goes to the panel", R,
     "    if (answer != CacheAnswer::kReal) {", "    if (false && answer != CacheAnswer::kReal) {"),
    ("G-C20: a cycle that began from the cache goes to the panel once the cache expired", C,
     "  // local_ stays (G-C20): a cycle that began from the cache stays off the panel.", "  local_ = false;"),
    ("CL-04: a probe commits the cache (the reference's fault)", C,
     "  if (!record_.login.used || record_.read_count == 0)\n    return;", "  if (!record_.login.used)\n    return;"),
    ("CL-04: a miss does not send the next cycle to the panel", C,
     "    stats_.misses++;\n    committed_ = false;", "    stats_.misses++;"),
    ("G-N10: a second login inside the cloud's session is let through", R,
     "    if (session_ticket_ != 0) {\n      drop(CloudDrop::kSecondLogin);", "    if (false) {\n      drop(CloudDrop::kSecondLogin);"),
    ("G-C09: the scheduler's cloud queue is not bounded", "vc_line.cpp",
     "count(LineOwner::kCloud, false) >= kCloudQueueCap", "count(LineOwner::kCloud, false) >= 64"),
    ("G-C12: a frame from an earlier connection is taken", L,
     "      if (s.connection != connection_) {", "      if (false) {"),
    ("G-C12: a stamp outside the window is taken", L,
     "  if (!stamp.ok() || !dc09_skew_ok(stamp.value, wall_s(now)))", "  if (!stamp.ok())"),
    ("G-C12: a clear frame is taken while a key is set", L,
     "    if (cfg_.cipher != nullptr && (type_in(frame, \"VIS-BBA\", \"VIS-ACK\") || type_in(frame, \"ACK\", \"DUH\")))",
     "    if (false)"),
    ("G-C17: the disconnect is passed on as a request", L,
     "    if (is_disconnect(f.payload)) {", "    if (false) {"),
    ("T-S01: the redial after a hang-up waits the reference's 10 s", L,
     "    not_before_ = now + kCloudRedialAfterHangupMs;", "    not_before_ = now + 10000;"),
    ("T-S01: the fast redial follows a hang-up with no request too", L,
     "  if (why == CloudClose::kHangup && session_requests_ > 0) {", "  if (why == CloudClose::kHangup) {"),
    ("T-S05: no resend of an unacknowledged frame", L,
     "  if (pending_.used && now - pending_.sent_at >= kCloudAckTimeoutMs) {", "  if (false) {"),
    ("T-U01: ids pass the mark while the store fails", L,
     "  // A failed write leaves the old mark. Ids behind it may still go.\n  return behind;", "  return true;"),
    ("T-A13: no synthetic acknowledgement", R,
     "    if (!t.acked && now - t.written_at >= kCloudSynthAckMs)\n      ack_synth(t, now);  // T-A13", "    if (false)\n      ack_synth(t, now);"),
]

# A mutant that needs a second change to show: the probe's commit is guarded twice, at the
# commit and in servable(). Both go.
FOLLOW_UP = {
    "CL-04: a probe commits the cache (the reference's fault)":
        ("return committed_ && cache_.login.used && cache_.read_count > 0 &&", "return committed_ && cache_.login.used &&"),
}

if __name__ == "__main__":
    mutants.MUTANTS[:] = PHASE4
    mutants.FOLLOW_UP.clear()
    mutants.FOLLOW_UP.update(FOLLOW_UP)
    sys.exit(mutants.main())
