#!/usr/bin/env python3
"""Mutation check: plant one mistake at a time in a COPY of the core and require the
native suite to notice.

Each mutant is one textual change to a file of components/visonic_core. The copy lives in
tests/native/build/mutants/, the real sources are never touched.

A mutant is CAUGHT only when a test notices it: a named check of the suite fails, or a
sanitizer stops the run inside the core's own code (a use after free in vc_*.cpp is a test
noticing). Three other ways for a run to end are NOT a catch, and each fails this script:

  * the mutant does not compile. A warning that became an error is the compiler talking,
    not a test. Two mutants used to be "caught" this way (an unused function): reword such
    a mutant until it compiles. One kind of compile failure IS a catch: a static_assert
    in a file of tests/native that fails. That is a check of the suite, run by the compiler;
  * the suite does not end (a loop that a mutant made endless). The test that should have
    noticed must be written so that it ends and fails;
  * the suite dies some other way with no check failed.

A mutant that survives means the suite has a hole, and this script exits non-zero.

    python3 tests/native/mutants.py            # all mutants
    python3 tests/native/mutants.py https      # only those whose name contains "https"
    VT_MUTANT_JOBS=4 python3 tests/native/mutants.py   # four mutants built and run at once
"""

from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import queue
import shutil
import subprocess
import sys
import threading

ROOT = Path(__file__).resolve().parents[2]
CORE = ROOT / "components" / "visonic_core"
NATIVE = ROOT / "tests" / "native"
# VT_BUILD names another build directory than tests/native/build.
BUILD = Path(os.environ["VT_BUILD"]).resolve() if os.environ.get("VT_BUILD") else NATIVE / "build"
WORK = BUILD / "mutants"
# The settings table of the native builds (the Makefile generates it before this runs).
GEN = BUILD / "gen" / "full"
# How long one run of the suite may take. The unchanged suite needs a few seconds.
RUN_TIMEOUT_S = 120
CXX = (os.environ.get("LLVM") or os.path.dirname(shutil.which("clang++") or "/usr/bin/clang++")) + "/clang++"
FLAGS = (
    "-std=gnu++20 -fno-exceptions -fno-rtti -Wall -Wextra -Wconversion -Wswitch-enum -Werror -O1 -g "
    "-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
).split()

# (name, file, text to find, text to put in its place)
MUTANTS = [
    # The master's restart wait (boot-recovery.md rows R8 and R20): its frames are decoded,
    # and it stays closed to config.
    (
        'restart wait: the wait\'s frames are decoded as in its own stopped mode',
        'vc_decode.cpp',
        '  st_.set_mode(as_mode);\n',
        '',
    ),
    (
        'restart wait: a frame in the wait leaves the running mode behind',
        'vc_decode.cpp',
        '  st_.set_mode(wait);\n',
        '  (void) wait;\n',
    ),
    (
        'restart wait: the fresh decoded state opens the command freshness window',
        'vc_decoded_model.cpp',
        '    if (v.restart_wait) {\n      v.disarmed_idle_fresh = false;\n',
        '    if (v.restart_wait) {\n',
    ),
    (
        'G-H03: a bypass that waited goes to the panel without being judged again',
        'vc_command_desk.cpp',
        '  Outcome verdict = judge_command(entry->request, flags_, model_.view());\n',
        '  Outcome verdict = model_.view().disarmed_idle_stale ? Outcome::kNotDisarmed : Outcome::kOk;\n',
    ),
    (
        'G-H03: a bypass acts on an old state without asking the panel',
        'vc_command_desk.cpp',
        '    if (now < entry->until && model_.request_state(now))\n      return;\n    verdict = Outcome::kNotReady;',
        '    verdict = Outcome::kNotReady;',
    ),
    (
        'G-H03: a bypass waits for the panel for ever',
        'vc_command_desk.cpp',
        '    if (now < entry->until && model_.request_state(now))',
        '    if (model_.request_state(now))',
    ),
    # Phase 3a: the safety invariants at the line scheduler's admit path, the contention
    # matrix, and the decoder's heuristics. Each must be caught by the suite.
    (
        'line S3: a session is granted on a panel that is not disarmed',
        'vc_line.cpp',
        '  if (state_.s3_known() && !state_safe(now, ~static_cast<ms_t>(0)) &&',
        '  if (false && state_.s3_known() && !state_safe(now, ~static_cast<ms_t>(0)) &&',
    ),
    (
        'line S3: a session-less config write is admitted on a panel that is not disarmed',
        'vc_line.cpp',
        '      safe = safe && state_safe(now, kStateFreshMs);',
        '      safe = safe || state_safe(now, kStateFreshMs);',
    ),
    (
        'line S4: the master\'s poll is written inside a config session',
        'vc_line_matrix.cpp',
        '    /* M-POLL  */ {Dfr, Dfr, Dfr, Drp, Snd, Snd, Snd, Drp, Dfr, Nev, Nev, Snd},',
        '    /* M-POLL  */ {Snd, Dfr, Dfr, Drp, Snd, Snd, Snd, Drp, Dfr, Nev, Nev, Snd},',
    ),
    (
        'line S5: no hold after a session',
        'vc_line.cpp',
        '      return hold_open_ && now < session_end_ + kPostSessionHoldMs;',
        '      return false;',
    ),
    (
        'line S5: the session gap is one second',
        'vc_line.h',
        'inline constexpr ms_t kSessionGapMs = 10000;',
        'inline constexpr ms_t kSessionGapMs = 1000;',
    ),
    (
        'line S7: any owner may send with any origin',
        'vc_line.cpp',
        '  if (!owner_of_kind(r.kind, r.owner))\n    return Status::kRefused;\n  switch (r.owner) {',
        '  if (owner_of_kind(r.kind, r.owner))\n    return Status::kOk;\n  switch (r.owner) {',
    ),
    (
        'line: a cloud request is written into the master\'s download',
        'vc_line_matrix.cpp',
        '    /* C-A2    */ {Dfr, Dfr, Snd, Drp, Snd, Dfr, Snd, Drp, Dfr, Drp, Drp, Snd},',
        '    /* C-A2    */ {Dfr, Dfr, Snd, Snd, Snd, Dfr, Snd, Drp, Dfr, Drp, Drp, Snd},',
    ),
    (
        'line: the acknowledgement ring holds 8',
        'vc_line.h',
        'inline constexpr size_t kAckRingCap = 32;               // T-N25',
        'inline constexpr size_t kAckRingCap = 8;                // T-N25',
    ),
    (
        'decode H3: ALARM_DELAY alone triggers',
        'vc_panel_state.cpp',
        '(part_.intruder_confirmed || part_.was_entry_delay)',
        '(part_.intruder_confirmed || true)',
    ),
    (
        'decode H13: a panel event equal to the last one is raised again',
        'vc_decode.cpp',
        '  if (last_event_have_ && last_event_.name == name && last_event_.code == code)\n    return;',
        '  if (false)\n    return;',
    ),
    (
        'line S3: a config write is not checked again at the write',
        'vc_line.cpp',
        # fixm (review 2 F7): the request leaves the queue through forget_req, which wipes its bytes.
        '    if (!ok) {\n      forget_req(req);  // fixm (review 2 F7): the frame bytes are wiped too\n      stats_.refused++;',
        '    if (!ok && req.r.kind == LineKind::kGRd) {\n      forget_req(req);  // fixm (review 2 F7): the frame bytes are wiped too\n      stats_.refused++;',
    ),
    (
        'self-test: a stream that should only be counted is acknowledged all the same',
        'vc_selftest.cpp',
        '      stream_.chunks++;\n      if (stream_acks_)\n        acks_owed_++;',
        '      stream_.chunks++;\n      acks_owed_++;',
    ),
    (
        'https: a job with no limit of its own is accepted',
        'vc_https.cpp',
        'if (!request.head.active() || request.port == 0 || request.job_timeout_ms == 0)',
        'if (!request.head.active() || request.port == 0)',
    ),
    (
        'records: a zone table that cannot be read hides every zone',
        'vc_records.h',
        'all.slot[n] = static_cast<uint8_t>(ZoneShape::kUnknown);',
        'all.slot[n] = static_cast<uint8_t>(ZoneShape::kNotEnrolled);',
    ),
    (
        'records: an unknown baud record starts at 38400',
        'vc_records.h',
        'uint32_t first() const { return code == 2 ? kHigh : kLow; }',
        'uint32_t first() const { return code == 1 ? kLow : kHigh; }',
    ),
    (
        'map: a name that fits two options takes the last of them',
        'vc_map.cpp',
        '    if (hits > 1)\n      return Status::kBadValue;  // the name fits more than one option',
        '    if (hits > 1)\n      return found;',
    ),
    (
        'self-test: the echo run sends a chunk again after a short send',
        'vc_selftest.cpp',
        '    echo_.sent += static_cast<uint32_t>(taken.value);\n    if (taken.value < offered) {',
        '    echo_.sent += static_cast<uint32_t>(taken.value == offered ? taken.value : 0);\n    if (taken.value < offered) {',
    ),
    (
        'timers: equal deadlines run newest first',
        'vc_timers.cpp',
        'while (*at != nullptr && (*at)->deadline_ <= deadline)',
        'while (*at != nullptr && (*at)->deadline_ < deadline)',
    ),
    (
        'timers: run_due ignores its limit',
        'vc_timers.cpp',
        'while (ran < limit) {',
        'while (true) {\n    (void) limit;',
    ),
    (
        'executor: drain ignores the step grant',
        'vc_coro.cpp',
        'while (head_ != nullptr && steps_left_ > 0) {',
        'while (head_ != nullptr) {',
    ),
    (
        'ops: cancel destroys a coroutine while it runs',
        'vc_ops.cpp',
        '    if (exec_.draining()) {\n      slot.cancel_asked = true;',
        '    if (false) {\n      slot.cancel_asked = true;',
    ),
    (
        'ops: an operation starts inside the call that makes it',
        'vc_ops.cpp',
        '  exec_.timers().arm_at(kick_, exec_.now(), &OpTable::kicked, this);\n  return Started{Status::kOk, slot->ticket};',
        '  slot->started = true;\n  slot->task.start(exec_);\n  exec_.drain();\n  return Started{Status::kOk, slot->ticket};',
    ),
    (
        'ops: the completion runs before the slot is free',
        'vc_ops.cpp',
        '  slot.used = false;\n  slot.cancel_asked = false;\n  if (done.fn != nullptr)\n    done.fn(done.ctx, ticket, status);',
        '  if (done.fn != nullptr)\n    done.fn(done.ctx, ticket, status);\n  slot.used = false;\n  slot.cancel_asked = false;',
    ),
    (
        'https: a completion is taken whatever its id',
        'vc_https.cpp',
        '  if (id == 0 || id != current_) {',
        '  if (id == 0 || current_ == 0) {',
    ),
    (
        'https: the deadline stays armed after the job is done',
        'vc_https.cpp',
        '  current_ = 0;\n  timers_.disarm(deadline_);',
        '  current_ = 0;',
    ),
    (
        'https: the callback runs before the slot is reset',
        'vc_https.cpp',
        '  const HttpsDone done = take();\n  stats_.completed++;\n  if (done.fn != nullptr)\n    done.fn(done.ctx, result.status, result.reply);',
        '  stats_.completed++;\n  if (done_.fn != nullptr)\n    done_.fn(done_.ctx, result.status, result.reply);\n  (void) take();',
    ),
    (
        'store: the checksum is not checked',
        'vc_store.cpp',
        '      stored_crc != record_crc(key, record, total - 2))',
        '      (stored_crc != record_crc(key, record, total - 2) && false))',
    ),
    (
        'store: the checksum does not cover the key',
        'vc_store.cpp',
        '  return crc16(ByteView(record, covered), crc16(ByteView(key_bytes, sizeof(key_bytes))));',
        '  (void) key_bytes;\n  return crc16(ByteView(record, covered));',
    ),
    (
        'store: a newer version is read as if it were ours',
        'vc_store.cpp',
        '  if (record[1] > spec.version)\n    return Status::kCorrupt;',
        '',
    ),
    (
        'store: save does not sync',
        'vc_store.cpp',
        '  return store.sync();',
        '  return Status::kOk;',
    ),
    (
        'core: input runs the timers before it is handled',
        'vc_core.cpp',
        '    return;\n  self_test_.on_bytes(dir, bytes);',
        '    return;\n  (void) timers_.run_due(kMaxTimersPerEntry);\n  self_test_.on_bytes(dir, bytes);',
    ),
    (
        'core: a call from inside an entry point is let in',
        'vc_core.cpp',
        'accepted_(!core.in_entry_) {',
        'accepted_(true) {',
    ),
    (
        'core: time can run backwards',
        'vc_timers.h',
        '    if (now > now_)\n      now_ = now;',
        '    now_ = now;',
    ),
    (
        'self-test: the guard is made after the first wait',
        'vc_selftest.cpp',
        '  LineHold hold(*this, with_line);  // from here on every way out releases\n  co_await SleepUntil(exec_.now() + kPauseMs);',
        '  co_await SleepUntil(exec_.now() + kPauseMs);',
    ),
    (
        'self-test: an ack the port refused is never retried',
        'vc_selftest.cpp',
        '  if (chunk_bytes_ != 0)\n    flush_acks();  // an ack the port had no room for goes out as soon as it has',
        '',
    ),
    (
        'self-test: the stream consumer holds acks back for five chunks (133 ms)',
        'vc_selftest.cpp',
        '      stream_.chunks++;\n      if (stream_acks_)\n        acks_owed_++;',
        '      stream_.chunks++;\n      if (stream_acks_ && stream_.chunks % 5 == 0)\n        acks_owed_ += 5;',
    ),
    (
        'loopback guard: any address that starts with 127 passes',
        'vc_ports.cpp',
        '  return part == 3 && parts[0] == 127;',
        '  return parts[0] == 127;',
    ),
    (
        'lease: a moved-from lease still ends the loan',
        'vc_ports.h',
        '    other.active_ = false;\n    other.bytes_ = ByteView();',
        '    other.bytes_ = ByteView();',
    ),
    (
        'map: with no map the gate lets every address out',
        'vc_map.cpp',
        "    return true;  // nothing is known about this panel's memory, so nothing may leave",
        '    return false;',
    ),
    (
        'map: a number that is not one of the options is accepted',
        'vc_map.cpp',
        '    if (!in_options(shape, wide))\n      return Status::kBadValue;',
        '    if (false && !in_options(shape, wide))\n      return Status::kBadValue;',
    ),
    (
        'map: a panel type past one byte is cut down and matches',
        'vc_map.cpp',
        '    if (vm::kMaps[n].panel_type == panel_type && vm::kMaps[n].revision == revision)',
        '    if (vm::kMaps[n].panel_type == static_cast<uint8_t>(panel_type) && vm::kMaps[n].revision == static_cast<uint8_t>(revision))',
    ),
    (
        'executor: a sleep that is due carries on inside the step that awaited it',
        'vc_coro.cpp',
        '    chain->resume_soon(handle);\n    return;\n  }\n  chain->exec->timers().arm_at(chain->timer, deadline_, &SleepUntil::fired, this);',
        '    handle.resume();\n    return;\n  }\n  chain->exec->timers().arm_at(chain->timer, deadline_, &SleepUntil::fired, this);',
    ),
    (
        'executor: a busy wait carries on inside the step that awaited it',
        'vc_coro.cpp',
        '    status_ = Status::kBusy;\n    chain->resume_soon(handle);',
        '    status_ = Status::kBusy;\n    handle.resume();',
    ),
    (
        'executor: a child with no frame carries on inside the step that awaited it',
        'vc_coro.h',
        '        parent.promise().chain->resume_soon(parent);\n        return;',
        '        parent.resume();\n        return;',
    ),
    (
        'event: an event destroyed under its waiter leaves the waiter pointing at it',
        'vc_coro.cpp',
        '  if (waiter_ != nullptr)\n    waiter_->orphaned();\n}',
        '}',
    ),
    (
        'event: a wait that has ended keeps its pointer to the event',
        'vc_coro.cpp',
        '    event_->waiter_ = nullptr;\n    event_ = nullptr;\n  }\n  chain_->exec->timers().disarm(chain_->timer);',
        '    event_->waiter_ = nullptr;\n  }\n  chain_->exec->timers().disarm(chain_->timer);',
    ),
    (
        'event: a wait that was told busy keeps its pointer to the event',
        'vc_coro.cpp',
        '    event_ = nullptr;\n    status_ = Status::kBusy;',
        '    status_ = Status::kBusy;',
    ),
    (
        'event: a destroyed waiter stays registered',
        'vc_coro.cpp',
        '  if (event_ != nullptr)\n    event_->waiter_ = nullptr;\n}',
        '}',
    ),
    (
        'event: a settled wait keeps its timeout armed',
        'vc_coro.cpp',
        '    event_ = nullptr;\n  }\n  chain_->exec->timers().disarm(chain_->timer);\n}',
        '    event_ = nullptr;\n  }\n}',
    ),
    (
        'event: a second waiter pushes the first one out',
        'vc_coro.cpp',
        '  if (event_->waiter_ != nullptr) {',
        '  if (false) {',
    ),
    (
        'frame pool: a second release takes a block out of the count for ever',
        'vc_coro.cpp',
        '      if (!g_pool.used[i]) {\n        g_pool.stats.bad_release++;  // released twice: counted, and the pool stays whole\n        return;\n      }\n',
        '',
    ),
    (
        'ops: the ticket count wraps onto zero',
        'vc_ops.cpp',
        'next_ticket_ == ~Ticket{0} ? Ticket{1} : next_ticket_ + 1;',
        'next_ticket_ + 1;',
    ),
    (
        'ops: the oldest request is found by value, not by distance',
        'vc_ops.cpp',
        'static_cast<int16_t>(static_cast<uint16_t>(slot.order - oldest->order)) < 0',
        'slot.order < oldest->order',
    ),
    (
        'timers: disarm takes a timer out of another list',
        'vc_timers.cpp',
        '  if (timer.owner_ != this)\n    return;\n',
        '  if (timer.owner_ == nullptr)\n    return;\n',
    ),
    (
        'store: a record of version 0 is accepted',
        'vc_store.cpp',
        ' || record[1] == 0 ||',
        ' ||',
    ),
    (
        'store: the length byte of a record is not checked',
        'vc_store.cpp',
        'record[2] != spec.size || ',
        '',
    ),
    (
        'https: a job with nothing to send is accepted',
        'vc_https.cpp',
        'if (!request.head.active() || request.port == 0 || request.job_timeout_ms == 0)',
        'if (request.port == 0 || request.job_timeout_ms == 0)',
    ),
    (
        'https: a job limit too long to be one is accepted',
        'vc_https.cpp',
        '  if (request.job_timeout_ms > HttpsRequest::kMaxJobTimeoutMs)\n    return Status::kBadArgument;',
        '  (void) HttpsRequest::kMaxJobTimeoutMs;',
    ),
    (
        'serial: a frame handed over while another goes out does not wait its turn',
        'vc_ports.h',
        '    const uint64_t start = now_us > free_at_us_ ? now_us : free_at_us_;',
        '    const uint64_t start = now_us;',
    ),
    (
        'records: a login budget the store lost reads as a full bucket',
        'vc_records.h',
        '  if (load<StoreMarkRecord>(store).state != Status::kBlank)\n    return Loaded<LoginBudgetRecord>{LoginBudgetRecord{0}, Status::kCorrupt};  // it was written once, and is gone\n',
        '',
    ),
    (
        'records: a damaged login budget reads as a full bucket',
        'vc_records.h',
        'static LoginBudgetRecord fallback(Status) { return LoginBudgetRecord{0}; }',
        'static LoginBudgetRecord fallback(Status) { return LoginBudgetRecord{kFull}; }',
    ),
    (
        'records: a store with no first-boot marker reads as a new device with a full bucket',
        'vc_records.h',
        '  if (!first.stored() || !first.value.fresh())\n    return Loaded<LoginBudgetRecord>{LoginBudgetRecord{0}, Status::kCorrupt};  // nothing proves a new device\n',
        '  (void) first;\n',
    ),
    (
        'records: the first-boot marker is never spent',
        'vc_records.h',
        '    return save(store, FirstBootRecord{FirstBootRecord::kSpent});',
        '    return Status::kOk;',
    ),
    (
        'records: the mark beside the login budget is never written',
        'vc_records.h',
        '    const Status marked = save(store, StoreMarkRecord{StoreMarkRecord::kWritten});',
        '    const Status marked = Status::kOk;',
    ),
    (
        'map: an option name must match in letter case',
        'vc_map.cpp',
        'if (fold(*a) != fold(*b))',
        'if ((void) fold(*a), *a != *b)',
    ),
    (
        'map: the menu number of an option can never be left out',
        'vc_map.cpp',
        'if (same_label(pass == 0 ? text : without_ordinal(text), label)) {',
        'if ((void) without_ordinal(text), same_label(text, label)) {',
    ),
    (
        'map: the gate forgets the download code where the map does not list it',
        'vc_map.h',
        '  return !have_map || map_gate_address(addr, nbytes) || touches(ranges, count, addr, nbytes);',
        '  return !have_map || touches(ranges, count, addr, nbytes);',
    ),
    (
        'map: a setting over the download code is a secret only if its map says so',
        'vc_map.h',
        '  return (row_flags & visonic_map::kFlagSensitive) != 0 || map_gate_address(addr, nbytes) ||\n         touches(ranges, count, addr, nbytes);',
        '  return (row_flags & visonic_map::kFlagSensitive) != 0 || touches(ranges, count, addr, nbytes);',
    ),
    (
        'map: a setting is a secret by its flag only, the ranges are not asked',
        'vc_map.h',
        '  return (row_flags & visonic_map::kFlagSensitive) != 0 || map_gate_address(addr, nbytes) ||\n         touches(ranges, count, addr, nbytes);',
        '  (void) ranges;\n  (void) count;\n  return (row_flags & visonic_map::kFlagSensitive) != 0 || map_gate_address(addr, nbytes);',
    ),
    (
        'map: a setting is a secret by its ranges only, the flag is not asked',
        'vc_map.h',
        '  return (row_flags & visonic_map::kFlagSensitive) != 0 || map_gate_address(addr, nbytes) ||\n         touches(ranges, count, addr, nbytes);',
        '  (void) row_flags;\n  return map_gate_address(addr, nbytes) || touches(ranges, count, addr, nbytes);',
    ),
    (
        'map: a sensitive range ends one byte early',
        'vc_map.h',
        '    if (addr < ranges[n].end && ranges[n].start < end)',
        '    if (addr + 1 < ranges[n].end && ranges[n].start < end)',
    ),
    (
        "map: a range that runs past the top of panel memory is let through by the map's ranges",
        'vc_map.h',
        '  if (outside_memory(addr, nbytes))\n    return true;\n  const uint32_t end',
        '  const uint32_t end',
    ),
    (
        'map: an index past 16 bits is not refused',
        'vc_map.h',
        'return index > 0xFFFF || visonic_map::gate_index(index);',
        'return visonic_map::gate_index(index);',
    ),
    (
        'map: a secret travels by index',
        'vc_map.h',
        '  if (facts.secret || !facts.whole_byte)\n    return -1;',
        '  if (!facts.whole_byte)\n    return -1;',
    ),
    (
        'map: a route through an index the gate lists is used',
        'vc_map.h',
        '    if (map_gate_index(route.index))\n      return -1;\n',
        '',
    ),
    (
        'map: an index that is not proven is used without being trusted',
        'vc_map.h',
        '    if ((route.flags & visonic_map::kB0Verified) == 0 && !facts.trust_unverified)\n      return -1;\n',
        '',
    ),
    (
        "map: a table route is used for a panel setting and a single index for a zone's",
        'vc_map.h',
        '    if (table != (facts.number != 0))\n      return -1;\n',
        '    (void) table;\n',
    ),
    (
        'map: a secret gives its address without a pass',
        'vc_map.cpp',
        '  if (secret && !may_reach_secret)\n    return Status::kSecret;\n',
        '  (void) may_reach_secret;\n',
    ),
    (
        'map: the write check lets a secret through',
        'vc_map.cpp',
        '  if (!may_reach_secret && map_is_secret(s))\n    return Status::kSecret;\n  if (s.record_field())\n    return Status::kDeviceRecord;\n  // The value rules',
        '  (void) may_reach_secret;\n  if (s.record_field())\n    return Status::kDeviceRecord;\n  // The value rules',
    ),
    (
        'map: a code is decoded without a pass',
        'vc_map.cpp',
        '  if (!may_reach_secret && map_is_secret(s))\n    return Status::kSecret;\n  return map_decode(map_shape(s), raw, text, text_cap);',
        '  (void) may_reach_secret;\n  return map_decode(map_shape(s), raw, text, text_cap);',
    ),
    (
        'map: a list of settings holds the secrets unless told not to',
        'vc_map.h',
        '  bool no_secrets = true; ',
        '  bool no_secrets = false;',
    ),
    (
        'map: a setting that names nothing gives an address',
        'vc_map.cpp',
        'Result<MapAccess> access_of(const MapSetting &s, bool may_reach_secret, MapTrust trust) {\n  if (!s.valid())\n    return Status::kNotFound;',
        'Result<MapAccess> access_of(const MapSetting &s, bool may_reach_secret, MapTrust trust) {\n  if (!s.valid())\n    return MapAccess{};',
    ),
    (
        "core: the operation table is destroyed after the roles its guards refer to",
        "vc_core.h",
        "  HttpsSlot https_;\n  SelfTest self_test_;\n  PanelLink link_;  // Phase 3b\n  CfgEngine cfg_;   // Phase 5, wired at the integration: a role, so above ops_\n  OpTable ops_;\n",
        "  OpTable ops_;\n  HttpsSlot https_;\n  SelfTest self_test_;\n  PanelLink link_;  // Phase 3b\n  CfgEngine cfg_;   // Phase 5, wired at the integration: a role, so above ops_\n",
    ),
    # fixt, test review F5: the master, the config engine, the cloud side and the decoder.
    # Each changes what goes on the wire or what the firmware decides from the wire. Left out,
    # with the review's probes (the firmware's test review F5): m1 and m7 (no urgent EXIT
    # at the login cap: release_master_download writes the same EXIT), m13 (one more enrol
    # before Standard Plus: the same 19 enrols on the wire in 20 min) and m2 (the master's own
    # S3 check before a retry: the scheduler's grant refuses the login anyway; no wire change).
    (
        'master S7 (F5): a cloud-origin command rides on the master\'s frame',
        'vc_master.cpp',
        '  if (origin == Origin::kCloud)',
        '  if (false && origin == Origin::kCloud)',
    ),
    (
        'master BR-29 (F5): a faulted master retries at once',
        'vc_master.cpp',
        '  if (faulted_ && now < retry_at_)\n    return false;',
        '  if (false && faulted_ && now < retry_at_)\n    return false;',
    ),
    (
        'master S4 (F5): a command is accepted inside the master\'s own download',
        'vc_master.cpp',
        '  if (pm_download_mode_)',
        '  if (false && pm_download_mode_)',
    ),
    (
        'line S3 (F5): the grant takes a state as old as the stale limit',
        'vc_line.h',
        '  ms_t grant_age_ = kStateFreshMs;',
        '  ms_t grant_age_ = kStateStaleMs;',
    ),
    (
        'master G-N07 (F5): a fourth denied start login',
        'vc_master.cpp',
        '  if (start_denials_ >= kStartLoginFailLimit) {',
        '  if (start_denials_ > kStartLoginFailLimit) {',
    ),
    (
        'master T-N21 (F5): a fifth start login',
        'vc_master.cpp',
        '  if (start_logins_ >= kStartLoginMax) {',
        '  if (start_logins_ > kStartLoginMax) {',
    ),
    (
        'master (F5): the clock is written with time_sync off',
        'vc_master.cpp',
        '  if (!cfg_.time_sync || !cfg_.have_download_code)',
        '  if (!cfg_.have_download_code)',
    ),
    (
        'master MO-21 (F5): a bypass carries the user code',
        'vc_master.cpp',
        '0x19, 15, cfg_.download_code[0],',
        '0x19, 15, cfg_.user_code[0],',
    ),
    (
        'master P2 (F5): park does not release the line',
        'vc_master.cpp',
        '  line_.park(now);',
        '  (void) 0;',
    ),
    (
        'engine G-K01g (F5): a write is let through while the panel is armed',
        'vc_cfg_engine.cpp',
        '    return p.status == PartitionStatus::kDisarmed ? CfgCode::kOk : CfgCode::kNotDisarmed;  // G-K01g',
        '    return CfgCode::kOk;  // G-K01g',
    ),
    (
        'engine G-K13 (F5): access denied (08) to a session-less B0 write is retried',
        'vc_cfg_engine.cpp',
        '        if (frame.size > 1 && frame[1] == 0x08) {\n          final_ = CfgCode::kDenied;\n          return Step::kFinal;',
        '        if (frame.size > 1 && frame[1] == 0x08) {\n          final_ = CfgCode::kDenied;\n          return Step::kFailed;',
    ),
    (
        'engine T-N01 (F5): a session is asked for with the login budget spent',
        'vc_cfg_engine.cpp',
        '  if (line_.tokens() < need) {',
        '  if (false && line_.tokens() < need) {',
    ),
    (
        'engine G-K11 (F5): the automatic refresh ignores its hourly share of logins',
        'vc_cfg_engine.cpp',
        '  return !auto_session_known_ || exec_.now() - auto_session_at_ >= kConfigAutoSessionPeriodMs;',
        '  return true || !auto_session_known_ || exec_.now() - auto_session_at_ >= kConfigAutoSessionPeriodMs;',
    ),
    (
        'cloud side (F5): the image acknowledgement is let go while every slot is pinned',
        'vc_cloud_side.cpp',
        '    if (x.state == SlotState::kFree || (x.state == SlotState::kHeld && !shelf_.pinned(s, now)))',
        '    if (true || x.state == SlotState::kFree || (x.state == SlotState::kHeld && !shelf_.pinned(s, now)))',
    ),
    (
        'decode image (F5): a damaged file is acknowledged as good on its first try',
        'vc_decode.cpp',
        '      image_event(ImageState::kDelayed, false, zone, true, now);\n      image_ack(zone, img_.uid, img_.id, 1);',
        '      image_event(ImageState::kDelayed, false, zone, true, now);\n      image_ack(zone, img_.uid, img_.id, 0);',
    ),
    (
        'decode image (F5): a chunk out of sequence is taken',
        'vc_decode.cpp',
        '  if (sequence == img_.next_seq && img_.have + chunk.size <= img_.size) {',
        '  if (img_.have + chunk.size <= img_.size) {',
    ),
    (
        'decode B0 24 (F5): a partition not marked valid sets the state',
        'vc_decode.cpp',
        '  if ((flags & 0x80) == 0)\n    return;\n  const uint8_t s =',
        '  if (false)\n    return;\n  const uint8_t s =',
    ),
]

# The self-test mutant that makes the guard too late needs the guard put back further down,
# so that the mutant still compiles and only its position has changed.
FOLLOW_UP = {
    "self-test: the guard is made after the first wait": (
        "  Result<uint32_t> answer = co_await answer_.wait(kAnswerTimeoutMs);\n  if (!answer.ok()) {",
        "  Result<uint32_t> answer = co_await answer_.wait(kAnswerTimeoutMs);\n"
        "  LineHold hold(*this, with_line);\n  if (!answer.ok()) {",
    ),
    # Members are initialised in the order they are declared: the constructor follows the
    # change, so that the mutant compiles and only the order of destruction has changed.
    "core: the operation table is destroyed after the roles its guards refer to": (
        "      https_(timers_, ports.https),\n      self_test_(exec_, ops_, ports.serial, https_, ports.store, ports.tcp),\n      link_(ports.serial, ports.store, ports.clock),\n      cfg_(exec_, ops_, link_.line, link_.state, CfgOptions()),\n      ops_(exec_) {",
        "      ops_(exec_),\n      https_(timers_, ports.https),\n      self_test_(exec_, ops_, ports.serial, https_, ports.store, ports.tcp),\n      link_(ports.serial, ports.store, ports.clock),\n      cfg_(exec_, ops_, link_.line, link_.state, CfgOptions()) {",
        "vc_core.cpp",
    ),
}


def sources_of(core_dir: Path) -> list[Path]:
    return sorted(core_dir.glob("*.cpp")) + sorted(NATIVE.glob("*.cpp")) + [GEN / "visonic_map_table.cpp"]


# How many mutants are built and run at once (each in its own folder), and how many compilers
# may run at once over all of them. One at a time unless the environment says otherwise:
# `make check` sets VT_MUTANT_JOBS. Each run is the same build and the same suite whatever
# the number; only the wall time changes. The report is printed in the order of the list.
JOBS = max(1, int(os.environ.get("VT_MUTANT_JOBS", "1")))
COMPILERS = threading.BoundedSemaphore(max(1, int(os.environ.get("VT_MUTANT_COMPILERS", str(os.cpu_count() or 4)))))


def compile_objects(core_dir: Path, into: Path, errors: list[str], only: str | None = None) -> bool:
    """Compile the suite's sources to objects in `into`, several at a time.

    With `only` (the name of one core .cpp) just that file is compiled. The flags, the
    sources and the include paths are those of the sanitizer build, whichever way it goes.
    What the compiler says about a file that does not compile is added to `errors`.
    """
    into.mkdir(parents=True, exist_ok=True)
    wanted = [s for s in sources_of(core_dir) if only is None or s.name == only]

    def one(source: Path) -> bool:
        with COMPILERS:
            done = subprocess.run(
                [CXX, *FLAGS, f"-I{core_dir}", f"-I{NATIVE}", f"-I{GEN}", "-c", str(source), "-o", str(into / (source.name + ".o"))],
                capture_output=True, text=True, cwd=ROOT,
            )  # fmt: skip
        if done.returncode != 0:
            errors.append(done.stderr)
        return done.returncode == 0

    with ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
        return all(pool.map(one, wanted))


def static_assert_of_the_suite(errors: list[str]) -> str:
    """The first static_assert in a file of tests/native that the build failed on, or ""."""
    for report in errors:
        for line in report.splitlines():
            if "static assertion failed" in line and str(NATIVE) in line.split(": error")[0]:
                return line.strip()
    return ""


# How a run ended.
PASSED, CAUGHT, NOT_A_CATCH = "passed", "caught", "not a catch"


def link_and_run(objects: list[Path], binary: Path) -> tuple[str, str]:
    link = subprocess.run([CXX, *FLAGS, *map(str, objects), "-o", str(binary)], capture_output=True, text=True, cwd=ROOT)
    if link.returncode != 0:
        return NOT_A_CATCH, "does not link"
    try:
        run = subprocess.run(
            [str(binary)], capture_output=True, text=True, cwd=ROOT, timeout=RUN_TIMEOUT_S,
            env={**os.environ, "ASAN_OPTIONS": "detect_leaks=1:abort_on_error=0", "UBSAN_OPTIONS": "print_stacktrace=1"},
        )  # fmt: skip
    except subprocess.TimeoutExpired:
        return NOT_A_CATCH, f"the suite did not end in {RUN_TIMEOUT_S} s: no test noticed, it only hung"
    if run.returncode == 0:
        return PASSED, "passes"
    failed = [line for line in run.stdout.splitlines() if line.startswith("FAIL [")]
    if failed:
        return CAUGHT, f"{len(failed)} failed checks, first: {failed[0][:110]}"
    # No check failed. A sanitizer report is a catch when it is about the core's own code.
    report = run.stderr
    if "Sanitizer" in report or "runtime error" in report:
        frames = [line for line in report.splitlines() if "vc_" in line and (" in " in line or "runtime error" in line)]
        if frames:
            return CAUGHT, f"a sanitizer stopped it inside the core: {frames[0].strip()[:110]}"
        return NOT_A_CATCH, "a sanitizer stopped it, and not in the core's code"
    return NOT_A_CATCH, f"exit status {run.returncode} with no failed check"


def build_and_run(core_dir: Path, work: Path, changed: list[str] | None = None) -> tuple[str, str]:
    """How the suite ends with the core in `core_dir`: PASSED, CAUGHT or NOT_A_CATCH, and why.

    `changed` names the core files that differ from the unchanged core, or is None for the
    unchanged core itself. Objects of the unchanged core are built once, in WORK/obj-base, and
    kept. A mutant in a .cpp file recompiles that file only and links it with the kept objects,
    which is the build a full recompile would give. A mutant in a header recompiles everything.
    The mutant's objects and binary go in `work`, its own folder.
    """
    base = WORK / "obj-base"
    errors: list[str] = []
    if changed is None:
        if not compile_objects(core_dir, base, errors):
            return NOT_A_CATCH, "does not compile"
        return link_and_run(sorted(base.glob("*.o")), work / "suite")
    mutant = work / "obj-mutant"
    shutil.rmtree(mutant, ignore_errors=True)
    whole = any(not name.endswith(".cpp") for name in changed)
    if whole:
        built = compile_objects(core_dir, mutant, errors)
    else:
        built = all(compile_objects(core_dir, mutant, errors, name) for name in changed)
    if not built:
        refused = static_assert_of_the_suite(errors)
        if refused:
            return CAUGHT, f"a static_assert of the suite refuses it: {refused[-110:]}"
        return NOT_A_CATCH, "does not compile: that is the compiler, not a test. Reword the mutant"
    remade = {name + ".o" for name in changed}
    objects = sorted(mutant.glob("*.o")) if whole else [mutant / name for name in sorted(remade)] + [
        o for o in sorted(base.glob("*.o")) if o.name not in remade
    ]
    return link_and_run(objects, work / "suite")


def planted(name: str, file: str, find: str, replace: str) -> tuple[list[tuple[str, str]], list[str]] | str:
    """The edits of one mutant, as (file, new text) in the order they are written, and the
    files changed; or why the mutant cannot be planted in today's core."""
    text = (CORE / file).read_text()
    if text.count(find) != 1:
        return f"mutants: '{name}': the text to change occurs {text.count(find)} times in {file}"
    text = text.replace(find, replace)
    writes = []
    changed = [file]
    current = file
    if name in FOLLOW_UP:
        # A second change that the first one needs in order to compile: in the same
        # file, or in the file named third.
        find2, replace2, *other = FOLLOW_UP[name]
        if other:
            writes.append((file, text))
            current = other[0]
            text = (CORE / current).read_text()
            changed.append(current)
        if text.count(find2) != 1:
            return f"mutants: '{name}': the follow-up text is not in {current} exactly once"
        text = text.replace(find2, replace2)
    writes.append((current, text))
    return writes, changed


def run_mutant(slot: int, writes: list[tuple[str, str]], changed: list[str]) -> tuple[str, str]:
    """Plant one mutant in a fresh copy of the core in its own folder, build and run it."""
    work = WORK / f"slot{slot}"
    core_copy = work / "core"
    shutil.rmtree(core_copy, ignore_errors=True)
    shutil.copytree(CORE, core_copy, ignore=shutil.ignore_patterns("__pycache__"))
    for file, text in writes:
        (core_copy / file).write_text(text)
    return build_and_run(core_copy, work, changed)


def main() -> int:
    only = sys.argv[1] if len(sys.argv) > 1 else ""
    shutil.rmtree(WORK, ignore_errors=True)
    survivors = 0
    not_caught = 0
    ran = 0
    chosen = [m for m in MUTANTS if not only or only in m[0]]
    # Every mutant must apply to today's core before any is built.
    plans = []
    for name, file, find, replace in chosen:
        plan = planted(name, file, find, replace)
        if isinstance(plan, str):
            print(plan, file=sys.stderr)
            return 2
        plans.append((name, *plan))
    # The unchanged core must pass here first, or a "caught" below would mean nothing.
    core_copy = WORK / "core"
    shutil.copytree(CORE, core_copy, ignore=shutil.ignore_patterns("__pycache__"))
    how, why = build_and_run(core_copy, WORK)
    if how != PASSED:
        print(f"mutants: the unchanged core does not pass in this harness ({why})", file=sys.stderr)
        return 2
    slots: queue.SimpleQueue[int] = queue.SimpleQueue()
    for slot in range(JOBS):
        slots.put(slot)

    def one(plan: tuple[str, list[tuple[str, str]], list[str]]) -> tuple[str, str]:
        slot = slots.get()
        try:
            return run_mutant(slot, plan[1], plan[2])
        finally:
            slots.put(slot)

    with ThreadPoolExecutor(max_workers=JOBS) as pool:
        # map() hands the results back in the order of the list, whatever finishes first.
        for (name, _writes, _changed), (how, why) in zip(plans, pool.map(one, plans)):
            ran += 1
            if how == PASSED:
                survivors += 1
                print(f"SURVIVED  {name}", flush=True)
            elif how == NOT_A_CATCH:
                not_caught += 1
                print(f"NO CATCH  {name}: {why}", flush=True)
            else:
                print(f"caught    {name}: {why}", flush=True)
    shutil.rmtree(WORK, ignore_errors=True)
    print(
        f"mutants: {ran} planted, {ran - survivors - not_caught} caught by a test, {survivors} survived, "
        f"{not_caught} ended some other way (not compiled, hung, or died with no check failed)"
    )
    return 1 if survivors or not_caught else 0


if __name__ == "__main__":
    sys.exit(main())
