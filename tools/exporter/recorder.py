"""A pytest plugin that records the inputs the reference tests pass to the pure functions.

Loaded with ``-p recorder`` by export.py. It wraps the functions before any test module is
imported, notes each call's inputs as a flat object and never changes what the function returns.
Only inputs are kept. Expected outputs are computed later, from scrubbed inputs.

What is recorded:
    a call made from a test file (``test_*.py``), in any test;
    a call made from inside the reference while a test of an in-process file runs (the cloud gate
    tests drive the gate through fakes, so their inputs do not depend on timing);
    the feeds of a frame reader that only a synchronous test touched.
Calls made by socket-driven helpers are left out: their chunking changes from run to run.
"""
from __future__ import annotations

import inspect
import json
import os
import sys
import time
from pathlib import Path

import oracle

oracle.setup_imports()
import families  # noqa: E402
from families import arbiter, codec, film, frames, keepalive, session, smap_mod  # noqa: E402

TESTS = str(oracle.TREE / "tests") + os.sep
IN_PROCESS = {"test_arbiter.py"}  # files whose tests use in-process fakes only
ANY_CALLER = {"arb_classify", "arb_single", "arb_request_items", "arb_reply_records", "arb_is_reply", "sess_payload", "codec_redact"}


class Unrepresentable(Exception):
    """An input that a flat vector cannot hold (wrong type for a typed C++ entry point)."""


def hexb(value) -> str:
    if isinstance(value, (bytes, bytearray, memoryview)):
        return bytes(value).hex()
    raise Unrepresentable


def num(value) -> int:
    if isinstance(value, int) and not isinstance(value, bool) and -(2**62) < value < 2**62:
        return value
    raise Unrepresentable


def text(value) -> str:
    if isinstance(value, str) and "\n" not in value and value.isascii():
        return value
    raise Unrepresentable


def flag(value) -> bool:
    if isinstance(value, bool):
        return value
    raise Unrepresentable


def bytes_of_ints(value) -> str:
    # Only containers that can be read twice. Reading a generator here would empty it for the test.
    if isinstance(value, (bytes, bytearray, memoryview)):
        return bytes(value).hex()
    if isinstance(value, (list, tuple)):
        try:
            return bytes(value).hex()
        except (TypeError, ValueError) as err:
            raise Unrepresentable from err
    raise Unrepresentable


def ranges(value) -> str:
    if value is None:
        return "none"
    if not isinstance(value, (list, tuple)):
        raise Unrepresentable  # a one-shot iterable must be left untouched
    try:
        return ",".join(f"{num(a)}-{num(b)}" for a, b in value)
    except (TypeError, ValueError) as err:
        raise Unrepresentable from err


def digits(value) -> str:
    if isinstance(value, (bytes, bytearray)):
        value = bytes(value).decode("latin-1")
    return text(value)


def setting_fields(setting) -> dict:
    if type(setting).__name__ != "Setting" or not hasattr(setting, "bitoff"):  # any loaded copy of the class
        raise Unrepresentable
    out = {"s_type": text(setting.type), "s_bits": num(setting.bits), "s_bitoff": num(setting.bitoff), "s_sensitive": bool(setting.sensitive)}
    return out


def encode_fields(a: dict) -> dict:
    setting, value = a["setting"], a["value"]
    out = setting_fields(setting)
    if setting.min is not None:
        out["s_min"] = num(setting.min)
    if setting.max is not None:
        out["s_max"] = num(setting.max)
    if setting.options:
        out["s_options"] = ",".join(str(num(k)) for k in setting.options)
    if isinstance(value, bool):
        out.update(v_kind="bool", v_bool=value)
    elif isinstance(value, int):
        out.update(v_kind="int", v_int=num(value))
    elif isinstance(value, str):
        if setting.options and not smap_mod._INT_TEXT.fullmatch(value.strip()):
            raise Unrepresentable  # an option label: the vectors carry option numbers only
        out.update(v_kind="str", v_str=text(value))
    else:
        raise Unrepresentable
    if a.get("current") is not None:
        out["current"] = hexb(a["current"])
    return out


def json_body(value) -> str:
    try:
        return json.dumps(value, allow_nan=False, sort_keys=True)
    except (TypeError, ValueError) as err:
        raise Unrepresentable from err


def cloud_build_fields(a: dict) -> dict:
    out = {"type": text(a["msg_type"]), "msg_id": num(a["msg_id"]), "account": text(a["account"]), "panel_id": text(a["panel_id"]),
           "payload": hexb(a["payload"])}
    if a.get("receiver") is not None:
        out["receiver"] = text(a["receiver"])
    return out


# (module, attribute, family, converter from bound arguments to flat inputs)
TARGETS = [
    (codec, "crc16_arc", "codec_crc16", lambda a: {"data": hexb(a["data"])}),
    (codec, "panel_checksum", "codec_checksum", lambda a: {"body": hexb(a["body"])}),
    (codec, "panel_checksum_alt", "codec_checksum", lambda a: {"body": hexb(a["body"])}),
    (codec, "build_panel_frame", "codec_checksum", lambda a: {"body": hexb(a["cmd_and_data"])}),
    (codec, "panel_frame_valid", "codec_frame_valid", lambda a: {"frame": hexb(a["frame"]), "tolerant": flag(a["tolerant"])}),
    (codec, "redact_panel", "codec_redact", lambda a: {"payload": hexb(a["payload"])}),
    (codec, "next_msg_id", "codec_next_id", lambda a: {"msg_id": num(a["msg_id"])}),
    (codec, "msg_id_ahead", "codec_id_ahead", lambda a: {"a": num(a["a"]), "b": num(a["b"])}),
    (codec, "build_frame", "codec_cloud_build", cloud_build_fields),
    (codec, "parse_frame", "codec_cloud_parse", lambda a: {"raw": hexb(a["raw"])}),
    (arbiter, "classify_cloud_payload", "arb_classify", lambda a: {"payload": hexb(a["payload"])}),
    (arbiter, "is_single_frame", "arb_single", lambda a: {"payload": hexb(a["payload"])}),
    (arbiter, "b0_request_items", "arb_request_items", lambda a: {"request": hexb(a["request"])}),
    (arbiter, "b0_reply_records", "arb_reply_records", lambda a: {"frame": hexb(a["frame"])}),
    (arbiter, "is_reply", "arb_is_reply", lambda a: {"request": hexb(a["request"]), "frame": hexb(a["frame"])}),
    (arbiter, "f4_image_acks", "arb_image_acks", lambda a: {"zone_bcd": num(a["zone_bcd"]), "uid": num(a["uid"]), "image_id": num(a["image_id"])}),
    (session, "synth_ack", "sess_payload", lambda a: {"payload": hexb(a["payload"])}),
    (session, "is_disconnect", "sess_payload", lambda a: {"payload": hexb(a["payload"])}),
    (session, "parse_update_reply", "sess_update_reply", lambda a: {"text": text(a["text"])}),
    (frames, "checksum", "frm_checksum", lambda a: {"body": bytes_of_ints(a["body"])}),
    (frames, "build", "frm_build", lambda a: {"ftype": num(a["ftype"]), "body": hexb(a["body"])}),
    (frames, "build_b0", "frm_build_b0", lambda a: {"f1": num(a["f1"]), "cmd": num(a["cmd"]), "data": hexb(a["data"])}),
    (frames, "read_req", "frm_read_req", lambda a: {"addr": num(a["addr"]), "n": num(a["n"])}),
    (frames, "write_req", "frm_write_req", lambda a: {"addr": num(a["addr"]), "data": hexb(a["data"])}),
    (frames, "b0_read_index", "frm_index_read", lambda a: {"idx": num(a["idx"])}),
    (frames, "index_read_req", "frm_index_read", lambda a: {"idx": num(a["idx"])}),
    (frames, "table_read_req", "frm_table_read", lambda a: {"tbl": num(a["tbl"]), "first": num(a["first"]), "last": num(a["last"])}),
    (frames, "enrol_req", "frm_enrol", lambda a: {"dc": hexb(a["dc"]), "prefix": digits(a["prefix3"]), "id4": digits(a["id4"]), "zone": num(a["zone"])}),
    (frames, "delete_req", "frm_delete", lambda a: {"dc": hexb(a["dc"]), "devtype": num(a["devtype"]), "number": num(a["number"])}),
    (frames, "partition_req", "frm_partition", lambda a: {"dc": hexb(a["dc"]), "table": num(a["table"]), "number": num(a["number"]), "mask": num(a["mask"])}),
    (frames, "index_write_req", "frm_index_write", lambda a: {"dc": hexb(a["dc"]), "idx": num(a["idx"]), "value": hexb(a["value"])}),
    (frames, "table_write_req", "frm_table_write", lambda a: {"dc": hexb(a["dc"]), "tbl": num(a["tbl"]), "element": num(a["element"]), "value": hexb(a["value"])}),
    (frames, "is_valid", "frm_is_valid", lambda a: {"frame": hexb(a["frame"])}),
    (frames, "frame_type", "frm_predicates", lambda a: {"frame": hexb(a["frame"])}),
    (frames, "is_ack", "frm_predicates", lambda a: {"frame": hexb(a["frame"])}),
    (frames, "is_session_ack", "frm_predicates", lambda a: {"frame": hexb(a["frame"])}),
    (frames, "is_normal_ack", "frm_predicates", lambda a: {"frame": hexb(a["frame"])}),
    (frames, "is_busy", "frm_predicates", lambda a: {"frame": hexb(a["frame"])}),
    (frames, "parse_3f", "frm_parse_3f", lambda a: {"frame": hexb(a["frame"])}),
    (frames, "parse_3c", "frm_parse_3c", lambda a: {"frame": hexb(a["frame"])}),
    (frames, "parse_b0", "frm_parse_b0", lambda a: {"frame": hexb(a["frame"])}),
    (frames, "parse_b0_index", "frm_index_reply", lambda a: {"frame": hexb(a["frame"])}),
    (frames, "parse_index_reply", "frm_index_reply", lambda a: {"frame": hexb(a["frame"])}),
    (frames, "parse_table_reply", "frm_table_reply", lambda a: {"frame": hexb(a["frame"])}),
    (frames, "redact", "frm_redact", lambda a: {"frame": hexb(a["frame"]), "ranges": ranges(a["sensitive_ranges"])}),
    (film, "f4_crc16", "film_crc", lambda a: {"body": hexb(a["body"])}),
    (film, "camera_number", "film_camera", lambda a: {"zone_bcd": num(a["zone_bcd"])}),
    (film, "film_body", "film_body", lambda a: {"serial": text(a["serial"]), "zone_bcd": num(a["zone_bcd"]), "index": num(a["index"]),
                                                "count": num(a["count"]), "data": hexb(a["data"]), "file_type": text(a["file_type"]),
                                                "film_type": text(a["film_type"])}),
    (keepalive, "next_interval", "ka_interval", lambda a: {"body": json_body(a["reply"])}),
    (keepalive, "wants_connect", "ka_interval", lambda a: {"body": json_body(a["reply"])}),
    (smap_mod, "map_filename", "smap_filename", lambda a: {"ptype": num(a["panel_type"]), "rev": num(a["revision"])}),
    (smap_mod.SettingsMap, "decode", "smap_decode", lambda a: {**setting_fields(a["setting"]), "raw": hexb(a["raw"])}),
    (smap_mod.SettingsMap, "encode", "smap_encode", encode_fields),
]

# (class, family, how to read the constructor settings back from an instance)
READERS = [
    (codec.Pl31Reassembler, "codec_cloud_reader", lambda r: {"max_buffer": r._max}),
    (codec.PanelFrameReassembler, "codec_panel_reader", lambda r: {"max_gap_ms": -1 if r._max_gap is None else round(r._max_gap * 1000), "max_size": r._max}),
    (frames.FrameReader, "frm_reader", lambda r: {"max_buffer": r._max}),
    (film.F4Assembler, "film_assembler", lambda r: {}),
]


class Recorder:
    def __init__(self) -> None:
        self.out = None
        self.current_file = ""
        self.current_async = False
        self.live: dict[int, dict] = {}
        self.outcomes: dict[str, dict[str, int]] = {}

    def emit(self, family: str, inputs: dict | None) -> None:
        if self.out is not None:
            self.out.write(json.dumps({"fn": family, "in": inputs} if inputs is not None else {"fn": family, "bad": True}, sort_keys=True) + "\n")


REC = Recorder()


def _from_test(depth: int = 2) -> bool:
    name = sys._getframe(depth).f_code.co_filename
    return name.startswith(TESTS) and os.path.basename(name).startswith("test_")


def _wrap_function(owner, attr: str, family: str, convert) -> None:
    original = owner.__dict__[attr] if isinstance(owner, type) else getattr(owner, attr)
    signature = inspect.signature(original)

    def wrapper(*args, **kwargs):
        if REC.current_file and (_from_test() or (family in ANY_CALLER and REC.current_file in IN_PROCESS)):
            try:
                bound = signature.bind(*args, **kwargs)
                bound.apply_defaults()
                REC.emit(family, convert(bound.arguments))
            except Unrepresentable:
                REC.emit(family, None)
            except Exception:  # noqa: BLE001 - recording must never change a test's outcome
                REC.emit(family, None)
        return original(*args, **kwargs)

    wrapper.__name__, wrapper.__doc__, wrapper.__wrapped__ = attr, original.__doc__, original
    setattr(owner, attr, wrapper)
    if not isinstance(owner, type):
        # other reference modules imported the name before it was wrapped: repoint them too
        for module in list(sys.modules.values()):
            file = getattr(module, "__file__", None) or ""
            if module is not owner and file.startswith(str(oracle.TREE)) and getattr(module, attr, None) is original:
                setattr(module, attr, wrapper)


def _wrap_reader(cls, family: str, settings) -> None:
    feed, reset = cls.feed, getattr(cls, "reset", None)

    def note(self, item, from_test: bool) -> None:
        state = REC.live.get(id(self))
        if state is None:
            state = REC.live[id(self)] = {"obj": self, "family": family, "settings": settings(self), "items": [], "times": [],
                                          "ok": True, "fake_clock": getattr(self, "_clock", time.monotonic) is not time.monotonic, "last": None}
        if not from_test or REC.current_async or not REC.current_file:
            state["ok"] = False
        try:
            state["items"].append("R" if item is None else hexb(item))
        except Unrepresentable:
            try:
                state["items"].append(bytes(item).hex())
            except Exception:  # noqa: BLE001
                state["ok"] = False
        if hasattr(self, "_clock"):
            now = self._last if item is None else None
            state["times"].append(now)

    def feed_wrapper(self, data):
        from_test = _from_test()
        note(self, data, from_test)
        state = REC.live[id(self)]
        if hasattr(self, "_clock") and state["times"]:
            clock = self._clock
            seen = []
            self._clock = lambda: (seen.append(clock()), seen[-1])[1]
            try:
                return feed(self, data)
            finally:
                self._clock = clock
                state["times"][-1] = seen[0] if seen else None
        return feed(self, data)

    cls.feed = feed_wrapper
    if reset is not None:
        def reset_wrapper(self):
            note(self, None, _from_test())
            return reset(self)

        cls.reset = reset_wrapper


def _flush_readers() -> None:
    for state in REC.live.values():
        if not state["ok"] or not state["items"]:
            continue
        inputs = dict(state["settings"])
        key = "frames" if state["family"] == "film_assembler" else "chunks"
        if key == "frames" and "R" in state["items"]:
            continue
        inputs[key] = ",".join(state["items"])
        if state["family"] == "codec_panel_reader":
            gap = state["settings"]["max_gap_ms"]
            times, now, last = [], 0, None
            for seen in state["times"]:
                if seen is not None and last is not None:
                    delta = seen - last
                    if state["fake_clock"]:
                        now += round(delta * 1000)
                    elif gap >= 0 and delta * 1000 >= gap:
                        now += gap  # a real clock: only whether the stale rule fired is kept
                if seen is not None:
                    last = seen
                times.append(now)
            inputs["t_ms"] = ",".join(str(t) for t in times)
        REC.emit(state["family"], inputs)
    REC.live.clear()


_wrapped_copies: set[int] = set()


def _wrap_copies() -> None:
    """Some test files load a reference module a second time, by path and under their own name.

    Those copies hold their own functions and classes. Wrap them the same way.
    """
    known = {id(m) for m in (codec, arbiter, session, frames, film, keepalive, smap_mod)}
    by_file: dict[str, list] = {}
    for owner, attr, family, convert in TARGETS:
        module = sys.modules[owner.__module__] if isinstance(owner, type) else owner
        by_file.setdefault(module.__file__, []).append((owner.__name__ if isinstance(owner, type) else None, attr, family, convert))
    for module in list(sys.modules.values()):
        file = getattr(module, "__file__", None)
        if file not in by_file or id(module) in known or id(module) in _wrapped_copies:
            continue
        _wrapped_copies.add(id(module))
        for cls_name, attr, family, convert in by_file[file]:
            owner = getattr(module, cls_name, None) if cls_name else module
            if owner is not None and hasattr(owner, attr):
                _wrap_function(owner, attr, family, convert)


def pytest_configure(config) -> None:
    path = os.environ.get("VISONIC_RECORD_OUT")
    if not path:
        return
    REC.out = open(path, "a", encoding="utf-8")  # noqa: SIM115 - closed in pytest_unconfigure
    for owner, attr, family, convert in TARGETS:
        _wrap_function(owner, attr, family, convert)
    for cls, family, settings in READERS:
        _wrap_reader(cls, family, settings)


def pytest_collection_finish(session) -> None:
    if REC.out is not None:
        _wrap_copies()


def pytest_runtest_setup(item) -> None:
    REC.current_file = Path(str(item.fspath)).name
    REC.current_async = inspect.iscoroutinefunction(getattr(item, "obj", None))


def pytest_runtest_teardown(item) -> None:
    _flush_readers()
    REC.current_file = ""


def pytest_runtest_logreport(report) -> None:
    if report.when == "call" or (report.when == "setup" and report.outcome != "passed"):
        name = Path(report.nodeid.split("::")[0]).name
        REC.outcomes.setdefault(name, {"passed": 0, "failed": 0, "skipped": 0})[report.outcome] += 1


def pytest_unconfigure(config) -> None:
    if REC.out is not None:
        REC.out.write(json.dumps({"outcomes": REC.outcomes}, sort_keys=True) + "\n")
        REC.out.close()
        REC.out = None
