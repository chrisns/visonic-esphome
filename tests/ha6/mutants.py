#!/usr/bin/env python3
"""Planted mistakes in the Home Assistant surface and the command desk: the suites must
catch each one. This is the proof that every rule that guards safety has a test that fails
without it (the rule of the repo: a test that fails before the fix).

Each mutant is one text replacement in one file. The file is copied into a scratch tree,
changed, compiled, linked with the unchanged objects of everything else, and run. The
unchanged build must pass first, or nothing here means anything. A replacement that no
longer matches its file is an error: the list must follow the code.

    python3 -B tests/ha6/mutants.py --llvm "$LLVM" --gen tests/native/build/gen/full
"""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CORE = ROOT / "components" / "visonic_core"
SURFACE = ROOT / "components" / "visonic"
NATIVE = ROOT / "tests" / "native"
HA6 = ROOT / "tests" / "ha6"
BUILD = HA6 / "build" / "mutants"

# (name, file, text, replacement, the rule it breaks)
MUTANTS = [
    ("n24_mode_change_needs_one_flag", CORE / "vc_command_desk.cpp",
     "if (is_arm(request.command) && counts_as_armed(view) && !mode_change_allowed(request.origin, flags))",
     "if (false && is_arm(request.command) && counts_as_armed(view) && !mode_change_allowed(request.origin, flags))",
     "G-N24"),
    ("n24_line_down_counts_as_disarmed", CORE / "vc_command_desk.cpp",
     "  if (!view.line_up)\n    return true;\n  switch (view.word)", "  if (!view.line_up)\n    return false;\n  switch (view.word)",
     "G-N24, unknown counts as armed"),
    ("n02_flags_cross_origins", CORE / "vc_command_desk.cpp",
     "return ha ? flags.ha_arm : flags.cloud_arm;", "return flags.ha_arm || flags.cloud_arm;", "G-N02"),
    ("n26_home_rides_on_home_assistant", CORE / "vc_command_desk.cpp", "      return flags.arm;", "      return true;", "G-N26"),
    ("n26_the_page_has_apple_homes_flags", CORE / "vc_command_desk.cpp", "      return &flags.web;", "      return &flags.home;", "G-N26"),
    ("n03_siren_without_flag", CORE / "vc_command_desk.cpp", "return ha && flags.ha_siren;", "return ha;", "G-N03"),
    ("c25_mute_on_the_arm_flag", CORE / "vc_command_desk.cpp",
     "return ha ? flags.ha_mute : flags.cloud_mute;", "return ha ? flags.ha_mute : flags.cloud_arm;", "G-C25"),
    ("h05_sent_while_the_line_is_down", CORE / "vc_command_desk.cpp",
     "  if (!view.line_up && !view.restart_wait)\n    return Outcome::kNotReady;\n", "", "G-H05"),
    ("h06_sent_while_parked", CORE / "vc_command_desk.cpp",
     "    case LineHold::kParked:\n      return Outcome::kBusy;", "    case LineHold::kParked:\n      break;", "G-H06"),
    ("h03_bypass_while_armed", CORE / "vc_command_desk.cpp",
     "    if (!view.disarmed_idle_fresh)\n      return Outcome::kNotDisarmed;\n", "", "G-H03"),
    ("h03_a_waiting_bypass_is_never_judged", SURFACE / "vh_surface.cpp", "  desk_.tick(now);\n", "", "G-H03"),
    ("n23_capture_without_flag", CORE / "vc_command_desk.cpp",
     "return ha ? flags.ha_capture : true;", "return true;", "G-N23"),
    ("unknown_value_is_disarmed", SURFACE / "vh_rules.h",
     "inline constexpr uint8_t kUnknown = 100;", "inline constexpr uint8_t kUnknown = 0;", "ha-surface.md 4.2 rule 1"),
    ("link_off_shows_the_old_state", SURFACE / "vh_rules.cpp",
     "  if (!link_on)\n    return acp::kUnknown;\n", "", "ha-surface.md 4.2 rule 1"),
    ("someone_elses_session_is_held", SURFACE / "vh_rules.cpp",
     "return (view.own_session || own_recent) ? previous : acp::kUnknown;", "return previous;", "ha-surface.md 4.2 rule 4"),
    ("own_session_shows_unknown", SURFACE / "vh_rules.cpp",
     "return (view.own_session || own_recent) ? previous : acp::kUnknown;", "return acp::kUnknown;", "ha-surface.md 4.2 rule 3, S5"),
    ("frozen_detector_runs", SURFACE / "vh_rules.cpp",
     "  if (view.quiet_frozen)\n    return on_;\n", "", "T-H08 frozen"),
    ("blank_store_hides_every_slot", SURFACE / "vh_rules.cpp",
     "  *out = vcore::ZoneTableRecord::fallback(vcore::Status::kBlank);", "  *out = vcore::ZoneTableRecord{};",
     "G-N17, ha-surface.md 6 rule 2"),
    ("hold_waits_out_the_no_login_decision", SURFACE / "vh_rules.cpp",
     "  if (view.boot_no_login)\n    return HoldEnd::kNoLogin;\n", "", "ha-surface.md 6 row 4"),
    ("safe_to_update_ignores_the_word", SURFACE / "vh_rules.cpp",
     "view.ready_known && view.word == vcore::PanelWord::kDisarmed && !view.siren", "view.ready_known && !view.siren",
     "ha-surface.md safe_to_update"),
    ("safe_to_update_ignores_the_siren", SURFACE / "vh_rules.cpp",
     "view.word == vcore::PanelWord::kDisarmed && !view.siren &&", "view.word == vcore::PanelWord::kDisarmed &&",
     "ha-surface.md safe_to_update"),
    ("safe_to_update_ignores_the_alarm", SURFACE / "vh_rules.cpp",
     "view.alarm == vcore::AlarmKind::kNone;", "true;", "ha-surface.md safe_to_update"),
    ("safe_to_update_ignores_ready_known", SURFACE / "vh_rules.cpp",
     "const bool disarmed_idle = view.ready_known && ", "const bool disarmed_idle = ", "ha-surface.md safe_to_update"),
    ("boot_shows_the_base_default", SURFACE / "vh_surface.cpp",
     "  alarm_ = acp::kUnknown;\n  entities_.alarm(alarm_);", "  alarm_ = acp::kUnknown;\n  entities_.alarm(acp::kDisarmed);",
     "ha-surface.md 4.3"),
    ("trigger_fires_with_the_link_down", SURFACE / "vh_surface.cpp",
     "if (zone < 1 || zone > vcore::kZoneSlots || !link_.on())", "if (zone < 1 || zone > vcore::kZoneSlots)",
     "ha-surface.md 3.1"),
    ("refusal_is_silent", SURFACE / "vh_surface.cpp",
     '    events_.fire("esphome.visonic_command_failed", fields, 3);', "", "ha-surface.md 8.6"),
    ("token_not_checked", SURFACE / "vh_capture.cpp",
     "  if (!token_matches(token_, token, token_len)) {", "  if (false && !token_matches(token_, token, token_len)) {",
     "G-N15"),
    ("empty_token_opens", SURFACE / "vh_capture.cpp",
     "unsigned diff = conf_len == 0 ? 1U : 0U;", "unsigned diff = 0U;", "G-N15, an empty token refuses everything"),
    # Not a mutant: removing the length test of token_matches changes nothing, because the
    # fixed loop and the 64-character bound already refuse a shorter or a longer token. It
    # stays in the code as a second line, and the test of a 65-character token covers both.
    ("token_too_long_is_cut_to_64", SURFACE / "vh_capture.cpp",
     "  diff |= given_len != conf_len ? 1U : 0U;\n  diff |= given_len > kCaptureTokenMax ? 1U : 0U;\n", "", "G-N15"),
    ("slow_client_holds_the_slot", SURFACE / "vh_capture.cpp", "  if (now >= pin_until_) {", "  if (false) {", "T-H06"),
    ("dump_without_token", SURFACE / "vh_capture.cpp",
     "  if (!token_matches(token_, token, token_len)) {",
     "  if (!(path != nullptr && std::strcmp(path, kDumpPath) == 0) && !token_matches(token_, token, token_len)) {",
     "G-N15, the debug dump"),
    ("dump_slow_client_holds_the_endpoint", SURFACE / "vh_capture.cpp", "  if (pin_until_ <= now) {", "  if (false) {",
     "ha-surface.md 9.7, kDumpServeMs"),
    ("dump_eprom_gate_off", SURFACE / "vh_dump.cpp",
     "    if (map.is_secret_address(addr + i, 1))", "    if (false)", "ha-surface.md 9.7, S6"),
    ("dump_map_by_type_only", SURFACE / "vh_dump.cpp",
     "  return map.ok() && map.value.valid() && map.value.panel_type() == panel_type && map.value.revision() == revision;",
     "  return details_known;", "ha-surface.md 9.7, exact map only"),
    # The leak a reviewer planted, which the rig of round 4 missed: it gave the master no codes.
    ("dump_shows_the_master_download_code", SURFACE / "vh_dump.cpp",
     '      case 8: l.kv("baud", m.baud()); return kShown;',
     '      case 8: l.kv("baud", m.baud()); l.hex8(m.config().download_code[0]); l.hex8(m.config().download_code[1]); return kShown;',
     "ha-surface.md 9.7, S6, no codes"),
    ("dump_shows_the_config_engine_code", SURFACE / "vh_dump.cpp",
     '    case 0: l.kb("map_known", p.cfg->map().valid()); return kShown;',
     '    case 0: l.kb("map_known", p.cfg->map().valid()); l.hex8(p.cfg->options().download_code[0]); l.hex8(p.cfg->options().download_code[1]); return kShown;',
     "ha-surface.md 9.7, S6, no codes"),
    ("dump_shows_zone_names", CORE / "vc_decode.cpp",
     "                             {2304, ep_zone_data_, sizeof(ep_zone_data_)}};",
     "                             {2304, ep_zone_data_, sizeof(ep_zone_data_)},\n"
     "                             {6400, ep_zone_str_, sizeof(ep_zone_str_)}};",
     "ha-surface.md 9.7, S6, no names"),
    ("path_with_any_tail", SURFACE / "vh_capture.cpp",
     "if (digits == 0 || *at != '\\0' ||", "if (digits == 0 ||", "ha-surface.md 9.2"),
    ("identical_jobs_queue_twice", SURFACE / "vh_jobs.cpp",
     "&& same_request(entry.request, request))", "&& false)", "ha-surface.md 7.5"),
    ("write_job_leaves_no_marker", SURFACE / "vh_jobs.cpp",
     "  if (next->state == JobState::kRunning && job_writes(next->request.op))\n    mark_(*next, true);", "",
     "ha-surface.md 7.5, job_marker"),
    ("json_writes_past_the_buffer", SURFACE / "vh_json.cpp",
     "if (cap_ == 0 || len_ + length + 1 > cap_) {", "if (cap_ == 0 || len_ > cap_ + 64) {", "ha-surface.md 7.4"),
    ("page_grows_past_its_buffer", SURFACE / "vh_surface.cpp",
     "    if (any && !json_.fits_with_reserve()) {", "    if (false) {", "ha-surface.md 7.4 paging"),
    # The alarm narrator (ha-surface.md 8.8): each rule has a test that fails without it.
    ("narrator_restart_while_armed_is_an_arm", SURFACE / "vh_narrator.cpp",
     "    based_ = true;\n    word_ = view.word;", "    based_ = true;\n    word_ = PanelWord::kDisarmed;",
     "ha-surface.md 8.8 rule 1"),
    ("narrator_exit_delay_mistaken_delay_alarm_is_a_cause", SURFACE / "vh_narrator.cpp",
     "  latched_suspect_ = event.event_code == 3 && armed_seen_ && now - armed_at_ <= kExitEndDelayAlarmMs;",
     "  latched_suspect_ = false;", "ha-surface.md 8.8 rule 7, MO-10"),
    ("narrator_intruder_flag_is_an_alarm", SURFACE / "vh_narrator.cpp",
     "    case AlarmKind::kIntruder:  // MO-10: kept after a Delay Alarm with no breach\n    case AlarmKind::kTamper:\n      return false;",
     "    case AlarmKind::kIntruder:\n      return true;\n    case AlarmKind::kTamper:\n      return false;",
     "ha-surface.md 8.8 rule 6"),
    ("narrator_alarm_does_not_wait_for_its_cause", SURFACE / "vh_narrator.cpp",
     "      t.need = Need::kCause;\n      t.until = now + kCauseWaitMs;", "      t.until = now;",
     "ha-surface.md 8.8 rule 7"),
    ("narrator_disarm_does_not_wait_for_who", SURFACE / "vh_narrator.cpp",
     "      if (!own_who_(false, now, &t.who) && !panel_who_(false, before_(now), &t.who)) {\n        t.need = Need::kWho;",
     "      if (!own_who_(false, now, &t.who) && !panel_who_(false, before_(now), &t.who)) {\n        t.need = Need::kNone;",
     "ha-surface.md 8.8 rule 5"),
    ("narrator_cause_latched_after_coalescing", SURFACE / "vh_surface.cpp",
     "  narrator_.note_panel_event(event, now);\n", "", "ha-surface.md 8.8 rule 7"),
    ("narrator_later_alarm_event_replaces_the_cause", SURFACE / "vh_narrator.cpp",
     "    if (t.kind == Kind::kTriggered) {\n      episode_ = t.cause;\n      publish_cause_(t.cause);\n    }",
     "    if (t.kind == Kind::kTriggered) {\n      episode_ = t.cause;\n      publish_cause_(t.cause);\n    }\n    if (t.kind != Kind::kTriggered && latched_.have)\n      publish_cause_(latched_);",
     "ha-surface.md 2.4, the first cause stays"),
    ("narrator_event_first_alarm_is_never_told", SURFACE / "vh_narrator.cpp",
     "  if (!latched_suspect_ && sounds_(event.event_code) && (entry(word_) || (armed(word_) && event.event_code != 3)))\n    event_alarm_ = true;", "",
     "ha-surface.md 8.8 rule 6, MO-08"),
    ("narrator_late_delay_alarm_while_armed_is_an_alarm", SURFACE / "vh_narrator.cpp",
     "(armed(word_) && event.event_code != 3)", "armed(word_)",
     "ha-surface.md 8.8 rule 6, MO-10"),
    ("narrator_event_first_alarm_outlives_the_siren", SURFACE / "vh_narrator.cpp",
     "if (view.word == PanelWord::kDisarmed || view.word == PanelWord::kTriggered)\n    event_alarm_ = false;",
     "if (view.word == PanelWord::kDisarmed)\n    event_alarm_ = false;",
     "ha-surface.md 8.8 rule 6"),
    ("narrator_alarm_end_keeps_the_cause_it_was_queued_with", SURFACE / "vh_narrator.cpp",
     "      t.cause = episode_;\n    }\n    tell_(t);", "    }\n    tell_(t);",
     "ha-surface.md 8.8 rule 8"),
    ("narrator_queue_too_short", SURFACE / "vh_narrator.h",
     "static constexpr size_t kCap = 6;", "static constexpr size_t kCap = 4;",
     "ha-surface.md 8.8 rule 8"),
    ("narrator_alarm_without_event_has_no_cause", SURFACE / "vh_narrator.cpp",
     "        t.cause = fallback_cause_(t);\n", "",
     "ha-surface.md 8.8 rule 7, MO-35"),
    ("narrator_any_old_trigger_is_the_cause", SURFACE / "vh_narrator.cpp",
     "trigger_zone_ != 0 && trigger_at_ + kEntryZoneMs >= told.at", "trigger_zone_ != 0",
     "ha-surface.md 8.8 rule 7"),
    ("narrator_tamper_report_while_armed_is_an_alarm", SURFACE / "vh_narrator.cpp",
     "    return code == 8 || code == 9;", "    return true;",
     "ha-surface.md 8.8 rule 6"),
    ("panel_event_category_lost", SURFACE / "vh_event_text.cpp",
     "    {EventClass::kPower, false, {43, 54, 69}},", "    {EventClass::kTrouble, false, {43, 54, 69}},",
     "ha-surface.md 8.1 category"),
]

FLAGS = ["-std=gnu++20", "-fno-exceptions", "-fno-rtti", "-Wall", "-Wextra", "-Wconversion", "-Wswitch-enum",
         "-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-fno-omit-frame-pointer",
         "-DUSE_VISONIC_FAKE_PANEL"]  # fmt: skip


# The trace walker and the master under it (tests/ha6/test_trace_events.cpp).
TRACE_SRC = ["vt_master.cpp", "vt_trace.cpp", "vt_stubs.cpp", "vt_jsonl.cpp"]


def sources(core: Path, surface: Path, gen: Path) -> list[Path]:
    return (
        sorted(core.glob("*.cpp"))
        + sorted(surface.glob("vh_*.cpp"))
        + sorted(HA6.glob("*.cpp"))
        + [NATIVE / "vt.cpp", NATIVE / "test_command_desk.cpp", gen / "visonic_map_table.cpp"]
        + [NATIVE / name for name in TRACE_SRC]
    )


def includes(tree: Path, gen: Path) -> list[str]:
    return [f"-I{tree / 'inc'}", f"-I{tree / 'visonic'}", f"-I{HA6}", f"-I{NATIVE}", f"-I{tree / 'visonic_core'}", f"-I{gen}"]


def make_tree(tree: Path) -> None:
    shutil.rmtree(tree, ignore_errors=True)
    (tree / "inc" / "esphome" / "components").mkdir(parents=True)
    shutil.copytree(CORE, tree / "visonic_core", ignore=shutil.ignore_patterns("__pycache__", "*.py"))
    (tree / "visonic").mkdir()
    for path in SURFACE.glob("vh_*"):
        shutil.copy2(path, tree / "visonic" / path.name)
    (tree / "inc" / "esphome" / "components" / "visonic_core").symlink_to(tree / "visonic_core")


def compile_one(cxx: str, src: Path, obj: Path, inc: list[str]) -> bool:
    obj.parent.mkdir(parents=True, exist_ok=True)
    result = subprocess.run([cxx, *FLAGS, *inc, "-c", str(src), "-o", str(obj)], capture_output=True, text=True, check=False)
    return result.returncode == 0


def build_and_run(cxx: str, objects: list[Path], out: Path) -> int:
    link = subprocess.run([cxx, "-fsanitize=address,undefined", *map(str, objects), "-o", str(out)],
                          capture_output=True, text=True, check=False)  # fmt: skip
    if link.returncode != 0:
        return -1
    run = subprocess.run([str(out)], capture_output=True, text=True, check=False, timeout=600,
                         env={"ASAN_OPTIONS": "detect_leaks=0:abort_on_error=0", "PATH": "/usr/bin:/bin"})  # fmt: skip
    return run.returncode


# How many mutants are built and run at once, each in its own tree. One at a time unless the
# environment says otherwise (`make check` sets VT_MUTANT_JOBS). The verdicts and the report,
# printed in the order of the list, are the same whatever the number.
JOBS = max(1, int(os.environ.get("VT_MUTANT_JOBS", "1")))


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--llvm", required=True)
    parser.add_argument("--gen", required=True)
    args = parser.parse_args()
    cxx = str(Path(args.llvm) / "clang++")
    gen = (ROOT / args.gen).resolve()

    # Every replacement must match its file once before anything is built.
    for name, path, old, _new, _rule in MUTANTS:
        count = path.read_text().count(old)
        if count != 1:
            print(f"mutants: {name}: the text to change is in {path.name} {count} times, not once", file=sys.stderr)
            return 1

    base = BUILD / "base"
    make_tree(base)
    inc = includes(base, gen)
    objects: dict[str, Path] = {}
    jobs = []
    for src in sources(base / "visonic_core", base / "visonic", gen):
        obj = base / "obj" / (src.parent.name + "__" + src.stem + ".o")
        objects[src.parent.name + "/" + src.name] = obj
        jobs.append((src, obj))
    with ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
        built = list(pool.map(lambda job: compile_one(cxx, job[0], job[1], inc), jobs))
    for (src, _obj), ok in zip(jobs, built):
        if not ok:
            print(f"mutants: the unchanged {src.name} does not compile", file=sys.stderr)
            return 1
    if build_and_run(cxx, list(objects.values()), base / "suite") != 0:
        print("mutants: the unchanged suites fail, so no mutant can be judged", file=sys.stderr)
        return 1

    def judge(mutant: tuple[str, Path, str, str, str]) -> str:
        """caught at compile time, missed or caught: one mutant in its own tree."""
        name, path, old, new, _rule = mutant
        tree = BUILD / name
        make_tree(tree)
        target = tree / ("visonic_core" if path.parent == CORE else "visonic") / path.name
        target.write_text(target.read_text().replace(old, new))
        tinc = includes(tree, gen)
        mutant_objects = dict(objects)
        # A header change reaches every file; a source change reaches its own object.
        changed = sources(tree / "visonic_core", tree / "visonic", gen) if path.suffix == ".h" else [target]
        try:
            for src in changed:
                key_dir = src.parent.name
                obj = tree / "obj" / (key_dir + "__" + src.stem + ".o")
                if not compile_one(cxx, src, obj, tinc):
                    return "compile"
                mutant_objects[key_dir + "/" + src.name] = obj
            return "missed" if build_and_run(cxx, list(mutant_objects.values()), tree / "suite") == 0 else "caught"
        finally:
            shutil.rmtree(tree, ignore_errors=True)

    missed = []
    with ThreadPoolExecutor(max_workers=JOBS) as pool:
        # map() hands the verdicts back in the order of the list, whatever finishes first.
        for (name, _path, _old, _new, rule), verdict in zip(MUTANTS, pool.map(judge, MUTANTS)):
            if verdict == "compile":
                print(f"  caught at compile time  {name}  ({rule})")
            elif verdict == "missed":
                missed.append((name, rule))
                print(f"  MISSED                  {name}  ({rule})")
            else:
                print(f"  caught                  {name}  ({rule})")
    if missed:
        print(f"mutants: {len(missed)} of {len(MUTANTS)} planted mistakes were not caught", file=sys.stderr)
        return 1
    print(f"ha6-mutants: all {len(MUTANTS)} planted mistakes were caught")
    return 0


if __name__ == "__main__":
    sys.exit(main())
