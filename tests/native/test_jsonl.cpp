// The fixture reader: what it accepts, what it refuses, and one sample file.
#include <cstdint>
#include <cstdio>
#include <cstring>

#if !defined(VT_BAREMETAL)
#include <dirent.h>
#include <new>
#endif

#include "vt.h"
#include "vt_jsonl.h"

namespace {

bool parses(const char *text) {
  vt::JsonLine line;
  return line.parse(text, std::strlen(text));
}

}  // namespace

VT_TEST(jsonl_reads_strings_integers_and_booleans) {
  const char *text = R"({"id": "codec-0007", "fn": "checksum", "t_ms": 19600, "delta": -42, "ok": true, "bad": false, "hex": "0d02fd0a"})";
  vt::JsonLine line;
  VT_CHECK(line.parse(text, std::strlen(text)) && line.field_count() == 7);
  char id[32];
  VT_CHECK(line.get_str("id", id, sizeof(id)) && std::strcmp(id, "codec-0007") == 0);
  VT_CHECK(line.str_equals("fn", "checksum") && !line.str_equals("fn", "check"));
  int64_t number = 0;
  VT_CHECK(line.get_int("t_ms", &number) && number == 19600);
  VT_CHECK(line.get_int("delta", &number) && number == -42);
  bool flag = false;
  VT_CHECK(line.get_bool("ok", &flag) && flag);
  VT_CHECK(line.get_bool("bad", &flag) && !flag);
  uint8_t bytes[8];
  size_t count = 0;
  VT_CHECK(line.get_hex("hex", bytes, sizeof(bytes), &count) && count == 4);
  VT_CHECK(bytes[0] == 0x0d && bytes[1] == 0x02 && bytes[2] == 0xfd && bytes[3] == 0x0a);
  // Wrong type or missing key: every getter says no.
  VT_CHECK(!line.get_int("id", &number) && !line.get_bool("t_ms", &flag) && !line.get_str("ok", id, sizeof(id)));
  VT_CHECK(!line.has("missing") && !line.get_int("missing", &number) && line.has("hex"));
  VT_CHECK(!line.get_hex("hex", bytes, 3, &count));  // does not fit
  char tiny[4];
  VT_CHECK(!line.get_str("id", tiny, sizeof(tiny)));
}

VT_TEST(jsonl_decodes_escapes_and_limits) {
  // BS is a backslash. The unicode escapes are spelled in two pieces so that no tool or
  // compiler on the way turns them into the character before the reader sees them.
#define BS "\\"
  const char *text = R"({"a": "q\"b\\s\/n\nt\t", "big": 9223372036854775807, "small": -9223372036854775807, )"
                     R"("zero": 0, "e": "", "u1": ")" BS "u0041" R"(", "u2": ")" BS "u00e9" R"(", "u3": ")" BS
                     "u20AC" R"(", "raw": ")" "\xc3\xa9" R"("})";
  vt::JsonLine line;
  VT_CHECK(line.parse(text, std::strlen(text)));
  char out[32];
  VT_CHECK(line.get_str("a", out, sizeof(out)) && std::strcmp(out, "q\"b\\s/n\nt\t") == 0);
  VT_CHECK(line.get_str("u1", out, sizeof(out)) && std::strcmp(out, "A") == 0);
  VT_CHECK(line.get_str("u2", out, sizeof(out)) && std::strcmp(out, "\xc3\xa9") == 0);      // e acute, as UTF-8
  VT_CHECK(line.get_str("u3", out, sizeof(out)) && std::strcmp(out, "\xe2\x82\xac") == 0);  // the euro sign
  VT_CHECK(line.get_str("raw", out, sizeof(out)) && std::strcmp(out, "\xc3\xa9") == 0);     // UTF-8 passes through
  char three[3];
  VT_CHECK(!line.get_str("u3", three, sizeof(three)));  // three bytes and a NUL do not fit
  int64_t number = 0;
  VT_CHECK(line.get_int("big", &number) && number == INT64_MAX);
  VT_CHECK(line.get_int("small", &number) && number == -INT64_MAX);
  VT_CHECK(line.get_int("zero", &number) && number == 0);
  uint8_t bytes[2];
  size_t count = 9;
  VT_CHECK(line.get_hex("e", bytes, sizeof(bytes), &count) && count == 0);
  VT_CHECK(line.get_str("e", out, sizeof(out)) && out[0] == '\0');
  VT_CHECK(parses("{}") && parses("  { \"a\" : 1 }  ") && parses("{\"a\":1,\"b\":2}\r"));
}

VT_TEST(jsonl_refuses_everything_outside_the_flat_format) {
  const char *refused[] = {
      "",                           // nothing
      "[1, 2]",                     // not an object
      R"({"a": {"b": 1}})",         // nested object
      R"({"a": [1, 2]})",           // array
      R"({"a": null})",             // null
      R"({"a": 1.5})",              // fraction
      R"({"a": 1e3})",              // exponent
      R"({"a": 01})",               // leading zero
      R"({"a": -})",                // a sign and nothing else
      R"({"a": 1, "a": 2})",        // the same key twice
      R"({"a": 1,})",               // trailing comma
      R"({"a" 1})",                 // no colon
      R"({a: 1})",                  // bare key
      R"({"": 1})",                 // empty key
      R"({"a": "x})",               // unterminated string
      R"({"a": 1} x)",              // text after the object
      R"({"a": 1)",                 // unterminated object
      R"({"a": True})",             // not JSON's true
      R"({"a\n": 1})",              // escaped key
  };
  for (const char *text : refused) {
    vt::JsonLine line;
    VT_CHECK(!line.parse(text, std::strlen(text)));
    VT_CHECK(line.error()[0] != '\0' && line.field_count() == 0);
  }
  vt::JsonLine line;
  const char *hexes = R"({"odd": "abc", "upper": "0D", "bad": "zz", "esc": "\q", "half": ")" BS "ud83d"
                      R"(", "short": ")" BS "u00" R"(", "nothex": ")" BS "u00zz" R"("})";
  VT_CHECK(line.parse(hexes, std::strlen(hexes)));
  uint8_t bytes[4];
  size_t count = 0;
  char out[8];
  VT_CHECK(!line.get_hex("odd", bytes, 4, &count) && !line.get_hex("upper", bytes, 4, &count));
  VT_CHECK(!line.get_hex("bad", bytes, 4, &count));
  VT_CHECK(!line.get_str("esc", out, sizeof(out)) && !line.get_str("half", out, sizeof(out)));  // half a surrogate pair
  VT_CHECK(!line.get_str("short", out, sizeof(out)) && !line.get_str("nothex", out, sizeof(out)));
  // More fields than a line may have.
  char many[512] = "{";
  for (int i = 0; i < 25; i++) {
    char field[16];
    std::snprintf(field, sizeof(field), "%s\"k%d\": %d", i == 0 ? "" : ", ", i, i);
    std::strcat(many, field);
  }
  std::strcat(many, "}");
  VT_CHECK(!line.parse(many, std::strlen(many)));
}

VT_TEST(jsonl_walks_lines_and_stops_at_a_bad_one) {
  const char text[] = "{\"schema\": 1, \"kind\": \"vectors\", \"oracle_tag\": \"esphome-port-oracle-1\"}\n"
                      "\n"
                      "{\"id\": \"x-1\", \"n\": 1}\r\n"
                      "   \n"
                      "{\"id\": \"x-2\", \"n\": 2}";  // no newline at the end
  vt::JsonLines lines(text, sizeof(text) - 1);
  vt::JsonLine line;
  VT_CHECK(lines.next(&line) && vt::is_fixture_header(line, "vectors") && !vt::is_fixture_header(line, "trace"));
  int64_t n = 0;
  VT_CHECK(lines.next(&line) && line.get_int("n", &n) && n == 1 && lines.line_number() == 3);
  VT_CHECK(lines.next(&line) && line.get_int("n", &n) && n == 2 && lines.line_number() == 5);
  VT_CHECK(!lines.next(&line) && !lines.failed());

  const char broken[] = "{\"a\": 1}\n{\"a\": [1]}\n{\"a\": 3}\n";
  vt::JsonLines bad(broken, sizeof(broken) - 1);
  VT_CHECK(bad.next(&line));
  VT_CHECK(!bad.next(&line) && bad.failed() && bad.line_number() == 2);
  VT_CHECK(!bad.next(&line));  // it does not skip past the damage

  const char no_header[] = "{\"schema\": 2, \"kind\": \"trace\", \"oracle_tag\": \"t\"}";
  vt::JsonLines other(no_header, sizeof(no_header) - 1);
  VT_CHECK(other.next(&line) && !vt::is_fixture_header(line, "trace"));  // another schema version
}

#if !defined(VT_BAREMETAL)
VT_TEST(jsonl_reads_the_sample_fixture_file) {
  static char text[2048];
  size_t len = 0;
  VT_CHECK(vt::load_file("tests/native/fixtures/sample.jsonl", text, sizeof(text), &len));
  vt::JsonLines lines(text, len);
  vt::JsonLine line;
  VT_CHECK(lines.next(&line) && vt::is_fixture_header(line, "trace"));
  int rows = 0, panel_bytes = 0;
  while (lines.next(&line)) {
    rows++;
    int64_t t_ms = -1;
    VT_CHECK(line.get_int("t_ms", &t_ms) && t_ms >= 0);
    if (line.str_equals("ch", "panel")) {
      uint8_t bytes[16];
      size_t count = 0;
      VT_CHECK(line.get_hex("hex", bytes, sizeof(bytes), &count) && count >= 4 && bytes[0] == 0x0d);
      panel_bytes += static_cast<int>(count);
    }
    if (line.str_equals("ch", "state")) {
      bool ready = false;
      VT_CHECK(line.str_equals("panel_id", "1A2B3C") && line.get_bool("ready", &ready) && ready);
    }
  }
  VT_CHECK(!lines.failed() && rows == 4 && panel_bytes == 9);
  char small[16];
  VT_CHECK(!vt::load_file("tests/native/fixtures/sample.jsonl", small, sizeof(small), &len));  // does not fit
  VT_CHECK(!vt::load_file("tests/native/fixtures/missing.jsonl", text, sizeof(text), &len));
}
#endif

VT_TEST(jsonl_keeps_an_integer_past_63_bits_as_digits) {
  // One committed vector file holds such values (a bit mask of a setting 64 bits wide or more).
  const char *text = R"({"big": 9223372036854775808, "huge": 2135987035920910082395021706169552114602704522356652769947041607822219725780640550022962086936575, "neg": -9223372036854775808, "max": 9223372036854775807})";
  vt::JsonLine line;
  VT_CHECK(line.parse(text, std::strlen(text)) && line.field_count() == 4);
  int64_t number = 0;
  VT_CHECK(line.is_big_int("big") && line.is_big_int("huge") && line.is_big_int("neg") && !line.is_big_int("max"));
  VT_CHECK(!line.get_int("big", &number) && !line.get_int("neg", &number));
  VT_CHECK(line.get_int("max", &number) && number == INT64_MAX);
  char digits[128];
  VT_CHECK(line.get_digits("big", digits, sizeof(digits)) && std::strcmp(digits, "9223372036854775808") == 0);
  VT_CHECK(line.get_digits("neg", digits, sizeof(digits)) && std::strcmp(digits, "-9223372036854775808") == 0);
  VT_CHECK(line.get_digits("max", digits, sizeof(digits)) && std::strcmp(digits, "9223372036854775807") == 0);
  VT_CHECK(line.get_digits("huge", digits, sizeof(digits)) && std::strlen(digits) == 97);
  char small[8];
  VT_CHECK(!line.get_digits("big", small, sizeof(small)) && !line.get_digits("missing", digits, sizeof(digits)));
  // Still an integer: a fraction or an exponent after many digits is refused.
  VT_CHECK(!parses(R"({"a": 92233720368547758080.5})") && !parses(R"({"a": 9223372036854775808e2})"));
  // The hex check takes any length and nothing but lower-case pairs.
  const char *hexes = R"({"ok": "0d0a", "empty": "", "odd": "0d0", "upper": "0D", "n": 5})";
  VT_CHECK(line.parse(hexes, std::strlen(hexes)));
  VT_CHECK(line.is_hex("ok") && line.is_hex("empty") && !line.is_hex("odd") && !line.is_hex("upper") && !line.is_hex("n"));
  VT_CHECK(line.is_string("ok") && !line.is_string("n") && !line.is_string("missing"));
}

namespace {

// Feed a header and body lines to a FixtureCheck. Returns the rule that was broken, or "".
const char *check_lines(const char *const *lines, size_t count) {
  static vt::FixtureCheck check;
  vt::JsonLine line;
  for (size_t i = 0; i < count; i++) {
    if (!line.parse(lines[i], std::strlen(lines[i])))
      return line.error();
    if (!(i == 0 ? check.header(line) : check.body(line)))
      return check.error();
  }
  return check.finish() ? "" : check.error();
}

template<size_t N> bool accepted(const char *const (&lines)[N]) { return check_lines(lines, N)[0] == '\0'; }
template<size_t N> bool refused(const char *const (&lines)[N]) { return check_lines(lines, N)[0] != '\0'; }

#define TAG R"("oracle_tag": "esphome-port-oracle-1")"

}  // namespace

VT_TEST(fixture_check_accepts_what_the_packages_emit) {
  // An oracle trace: t_us beside t_ms, the host channel, link events, notes and state without dir.
  const char *const scenario[] = {
      R"({"schema": 1, "kind": "scenario", )" TAG R"(, "id": "MO-01", "panel_baud": 9600, "download_code_given": true})",
      R"({"t_ms": 0, "t_us": 0, "ch": "note", "k": "script", "text": "host: start the master, saved baud 9600"})",
      R"({"t_ms": 0, "t_us": 12, "ch": "panel", "dir": "tx", "k": "link", "baud": 9600, "ctl": "open"})",
      R"({"t_ms": 1, "t_us": 1042, "ch": "panel", "dir": "tx", "hex": "0d02fd0a", "baud": 9600, "n": 1, "note": "x"})",
      R"({"t_ms": 1, "t_us": 1042, "ch": "state", "k": "master", "master": "up", "mode": "STARTING"})",
      R"({"t_ms": 2, "t_us": 2999, "ch": "host", "dir": "tx", "k": "event", "ev": "connection", "status": 1})",
      R"({"t_ms": 3, "t_us": 3000, "ch": "host", "dir": "rx", "k": "command", "cmd": "disarm", "result": "SUCCESS"})",
  };
  VT_CHECK(accepted(scenario));
  // A bench capture: its own kind, and the one place where the oracle tag is "none".
  const char *const bench[] = {
      R"({"schema": 1, "kind": "bench_trace", "oracle_tag": "none", "source": "vtap", "private": true})",
      R"({"t_ms": 0, "t_us": 0, "ch": "note", "dir": "rx", "hex": "", "note": "marker", "text": "start"})",
      R"({"t_ms": 120, "t_us": 120417, "ch": "panel", "dir": "tx", "hex": "0d02fd0a", "baud": 9600})",
  };
  VT_CHECK(accepted(bench));
  // A plain trace and a mock cloud transcript have t_ms only.
  const char *const plain[] = {
      R"({"schema": 1, "kind": "trace", )" TAG R"(})",
      R"({"t_ms": 5, "ch": "cloud", "dir": "rx", "hex": "0a"})",
      R"({"t_ms": 5, "ch": "https", "dir": "tx", "hex": ""})",
      R"({"t_ms": 9, "ch": "state", "online": true})",
  };
  VT_CHECK(accepted(plain));
  const char *const vectors[] = {
      R"({"schema": 1, "kind": "vectors", )" TAG R"(, "fn": "codec_crc16", "count": 2})",
      R"({"id": "codec-01-0001", "fn": "codec_crc16", "src": "designed", "data": "", "x_crc": 0})",
      R"({"id": "codec-01-0002", "fn": "codec_crc16", "src": "tests", "synthetic": true, "data": "00", "x_crc": 0})",
  };
  VT_CHECK(accepted(vectors));
  const char *const verdict[] = {
      R"({"schema": 1, "kind": "mock_cloud_verdict", )" TAG R"(})",
      R"({"kind": "summary", "ok": true, "findings": 0})",
  };
  VT_CHECK(accepted(verdict));
}

VT_TEST(fixture_check_refuses_everything_else) {
#define HEAD(kind) R"({"schema": 1, "kind": ")" kind R"(", )" TAG "}"
  struct Case {
    const char *header;
    const char *line;  // a body line, or nullptr for a header that must be refused itself
  };
  const Case cases[] = {
      // headers
      {R"({"kind": "trace", )" TAG "}", nullptr},                                  // no schema
      {R"({"schema": 2, "kind": "trace", )" TAG "}", nullptr},                     // another schema
      {R"({"schema": 1, )" TAG "}", nullptr},                                      // no kind
      {R"({"schema": 1, "kind": "capture", )" TAG "}", nullptr},                   // a kind nobody writes
      {R"({"schema": 1, "kind": "trace"})", nullptr},                              // no oracle tag
      {R"({"schema": 1, "kind": "trace", "oracle_tag": "none"})", nullptr},        // "none" is for a bench trace only
      {R"({"schema": 1, "kind": "scenario", "oracle_tag": "esphome-port-oracle-2"})", nullptr},
      {R"({"schema": 1, "kind": "bench_trace", )" TAG "}", nullptr},               // a bench trace is not oracle output
      {R"({"schema": 1, "kind": "trace", "t_ms": 0, )" TAG "}", nullptr},          // a body line dressed as a header
      {R"({"schema": 1, "kind": "vectors", )" TAG R"(, "fn": "x"})", nullptr},     // vectors without a count
      {R"({"schema": 1, "kind": "vectors", )" TAG R"(, "count": 1})", nullptr},    // vectors without fn
      // trace lines
      {HEAD("trace"), R"({"ch": "note"})"},                                         // no t_ms
      {HEAD("trace"), R"({"t_ms": "5", "ch": "note"})"},                            // t_ms as text
      {HEAD("trace"), R"({"t_ms": -1, "ch": "note"})"},
      {HEAD("trace"), R"({"t_ms": 5})"},                                            // no ch
      {HEAD("trace"), R"({"t_ms": 5, "ch": "uart"})"},                              // a channel that does not exist
      {HEAD("trace"), R"({"t_ms": 5, "ch": "Panel", "dir": "tx", "hex": ""})"},
      {HEAD("trace"), R"({"t_ms": 5, "t_us": 4999, "ch": "note"})"},                // t_ms is not t_us / 1000
      {HEAD("trace"), R"({"t_ms": 5, "t_us": "5000", "ch": "note"})"},              // t_us as text
      {HEAD("trace"), R"({"t_ms": 5, "t_us": 9223372036854775808, "ch": "note"})"}, // t_us too large to be a time
      {HEAD("trace"), R"({"t_ms": 5, "ch": "panel", "hex": "0d"})"},                // a wire line without dir
      {HEAD("trace"), R"({"t_ms": 5, "ch": "host", "k": "event"})"},                // a host line without dir
      {HEAD("trace"), R"({"t_ms": 5, "ch": "panel", "dir": "in", "hex": "0d"})"},   // dir is tx or rx
      {HEAD("trace"), R"({"t_ms": 5, "ch": "note", "dir": ""})"},
      {HEAD("trace"), R"({"t_ms": 5, "ch": "panel", "dir": "tx"})"},                // no bytes and not a link event
      {HEAD("trace"), R"({"t_ms": 5, "ch": "cloud", "dir": "tx", "k": "link", "ctl": "open"})"},  // link events are panel only
      {HEAD("trace"), R"({"t_ms": 5, "ch": "panel", "dir": "tx", "hex": "0D"})"},   // upper-case hex
      {HEAD("trace"), R"({"t_ms": 5, "ch": "panel", "dir": "tx", "hex": "0d0"})"},  // half a byte
      {HEAD("trace"), R"({"t_ms": 5, "ch": "note", "hex": 13})"},                   // hex as a number
      {HEAD("trace"), R"({"schema": 1, "kind": "trace", )" TAG "}"},                // a second header
      {HEAD("scenario"), R"({"t_ms": 5, "ch": "note"})"},                           // an oracle trace always has t_us
      {HEAD("recording"), R"({"t_ms": 5, "ch": "note"})"},
      {R"({"schema": 1, "kind": "bench_trace", "oracle_tag": "none"})", R"({"t_ms": 5, "ch": "note"})"},
      // other kinds
      {HEAD("mock_cloud_verdict"), R"({"t_ms": 5, "step": "hello"})"},              // a verdict line has a kind
      {HEAD("manifest"), R"({"fn": "x", "file": "x.jsonl"})"},
      {HEAD("map_expect"), R"({"q": "row"})"},
  };
  for (const Case &entry : cases) {
    vt::g_where = entry.line != nullptr ? entry.line : entry.header;
    if (entry.line == nullptr) {
      const char *const lines[] = {entry.header};
      VT_CHECK(refused(lines));
    } else {
      const char *const lines[] = {entry.header, entry.line};
      VT_CHECK(refused(lines));
      const char *const header_only[] = {entry.header};
      VT_CHECK(accepted(header_only));  // so it was the body line that was refused
    }
  }
  vt::g_where = "";
  // Time may stand still and may not run back.
  const char *const back_ms[] = {HEAD("trace"), R"({"t_ms": 5, "ch": "note"})", R"({"t_ms": 5, "ch": "note"})",
                                 R"({"t_ms": 4, "ch": "note"})"};
  VT_CHECK(refused(back_ms));
  const char *const back_us[] = {HEAD("scenario"), R"({"t_ms": 5, "t_us": 5900, "ch": "note"})",
                                 R"({"t_ms": 5, "t_us": 5100, "ch": "note"})"};
  VT_CHECK(refused(back_us));
  // Vectors: the count, the family and the source are checked.
#define VHEAD R"({"schema": 1, "kind": "vectors", )" TAG R"(, "fn": "f", "count": 1})"
  const char *const short_count[] = {VHEAD};
  const char *const wrong_fn[] = {VHEAD, R"({"id": "f-1", "fn": "g", "src": "designed"})"};
  const char *const no_id[] = {VHEAD, R"({"fn": "f", "src": "designed"})"};
  const char *const odd_src[] = {VHEAD, R"({"id": "f-1", "fn": "f", "src": "live"})"};
  const char *const not_synthetic[] = {VHEAD, R"({"id": "f-1", "fn": "f", "src": "tests", "synthetic": false})"};
  const char *const too_many[] = {VHEAD, R"({"id": "f-1", "fn": "f", "src": "tests"})", R"({"id": "f-2", "fn": "f", "src": "tests"})"};
  VT_CHECK(refused(short_count) && refused(wrong_fn) && refused(no_id) && refused(odd_src) && refused(not_synthetic));
  VT_CHECK(refused(too_many));
  // A body line with no header before it.
  static vt::FixtureCheck fresh;
  vt::JsonLine line;
  const char *body = R"({"t_ms": 5, "ch": "note"})";
  VT_CHECK(line.parse(body, std::strlen(body)) && !fresh.body(line) && !fresh.finish());
}

#if !defined(VT_BAREMETAL)

namespace {

struct Walk {
  int files = 0;
  int failed = 0;
  int lines = 0;
  int traces = 0;
  int by_kind[10] = {};
};

// Every *.jsonl in one directory through the reader and the fixture rules.
void check_directory(const char *dir, Walk *walk) {
  DIR *handle = opendir(dir);
  VT_CHECK(handle != nullptr);
  if (handle == nullptr)
    return;
  static char path[512];
  static char why[256];
  while (const dirent *entry = readdir(handle)) {
    const size_t len = std::strlen(entry->d_name);
    if (len < 7 || std::strcmp(entry->d_name + len - 6, ".jsonl") != 0)
      continue;
    std::snprintf(path, sizeof(path), "%s/%s", dir, entry->d_name);
    static vt::FixtureCheck check;
    // The reader holds a whole line: it lives in static storage, one at a time.
    alignas(vt::JsonFile) static char storage[sizeof(vt::JsonFile)];
    vt::JsonFile *reader = new (storage) vt::JsonFile(path);
    walk->files++;
    if (!vt::check_fixture_file(path, reader, &check, why, sizeof(why))) {
      walk->failed++;
      std::printf("FAIL fixture %s\n", why);
    } else {
      walk->lines += check.body_lines();
      walk->traces += check.is_trace() ? 1 : 0;
      walk->by_kind[static_cast<int>(check.kind())]++;
    }
    reader->~JsonFile();
  }
  closedir(handle);
}

}  // namespace

VT_TEST(every_committed_fixture_file_parses) {
  Walk walk;
  check_directory("tests/vectors", &walk);
  const int vector_files = walk.files;
  check_directory("tests/scenarios", &walk);
  const int scenario_files = walk.files - vector_files;
  check_directory("tests/native/fixtures", &walk);
  std::printf("     fixtures: %d files, %d body lines, %d of them traces\n", walk.files, walk.lines, walk.traces);
  VT_CHECK(walk.failed == 0);
  // The counts are floors: a directory that went missing or empty must not pass as "all fine".
  VT_CHECK(vector_files >= 78 && scenario_files >= 36 && walk.files - vector_files - scenario_files >= 5);
  VT_CHECK(walk.by_kind[static_cast<int>(vt::FixtureKind::kVectors)] >= 76);
  VT_CHECK(walk.by_kind[static_cast<int>(vt::FixtureKind::kManifest)] == 1);
  VT_CHECK(walk.by_kind[static_cast<int>(vt::FixtureKind::kScrubReport)] == 1);
  VT_CHECK(walk.by_kind[static_cast<int>(vt::FixtureKind::kScenario)] >= 36);
  VT_CHECK(walk.by_kind[static_cast<int>(vt::FixtureKind::kBenchTrace)] >= 1);
  VT_CHECK(walk.by_kind[static_cast<int>(vt::FixtureKind::kRecording)] >= 1);
  VT_CHECK(walk.by_kind[static_cast<int>(vt::FixtureKind::kCloudTranscript)] >= 1);
  VT_CHECK(walk.by_kind[static_cast<int>(vt::FixtureKind::kCloudVerdict)] >= 1);
  VT_CHECK(walk.lines > 25000);
}

VT_TEST(the_file_reader_stops_at_a_bad_or_overlong_line) {
  alignas(vt::JsonFile) static char storage[sizeof(vt::JsonFile)];
  static vt::FixtureCheck check;
  char why[200];
  vt::JsonFile *missing = new (storage) vt::JsonFile("tests/native/fixtures/missing.jsonl");
  VT_CHECK(!missing->is_open() && !vt::check_fixture_file("missing.jsonl", missing, &check, why, sizeof(why)));
  missing->~JsonFile();
  // A source file is not a fixture: the first line fails to parse and the reader says where.
  vt::JsonFile *source = new (storage) vt::JsonFile("tests/native/vt.h");
  vt::JsonLine line;
  VT_CHECK(source->is_open() && !source->next(&line) && source->failed() && source->line_number() == 1);
  VT_CHECK(!source->next(&line));
  source->~JsonFile();
}
#endif
