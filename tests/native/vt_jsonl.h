#pragma once
// A reader for the repo's fixture format (docs/design/README.md, "Fixture format"):
// JSON Lines, one flat object per line, values are strings, integers or booleans only.
// Bytes are lower-case hex strings.
//
// It is strict on purpose: a nested value, a float, a null or a repeated key is an error,
// not something to skip, because it means the fixture and its reader disagree.
// It parses from memory and keeps pointers into that text. No heap, no third-party parser.
// Reading a file is a separate helper that the bare-metal build does not have.
//
// Two layers:
//   JsonLine, JsonLines, JsonFile   the flat syntax, one line at a time;
//   FixtureCheck                    what a fixture of each kind must hold: its header, its
//                                   time keys, channel and direction, its counts.

#include <cstddef>
#include <cstdint>

namespace vt {

class JsonLine {
 public:
  static constexpr size_t kMaxFields = 24;

  // Parse one line (without its newline). False if it is not a flat JSON object.
  bool parse(const char *text, size_t len);
  const char *error() const { return error_; }

  size_t field_count() const { return count_; }
  bool has(const char *key) const { return find(key) != nullptr; }
  // Each getter is false when the key is missing or holds another type.
  // An integer that does not fit a signed 64-bit value is kept as its digits: get_int says
  // no for it, is_big_int says yes and get_digits hands the digits out.
  bool get_int(const char *key, int64_t *out) const;
  bool is_big_int(const char *key) const;
  // The digits of an integer of any size, with a leading '-' when negative, and a closing NUL.
  bool get_digits(const char *key, char *out, size_t cap) const;
  bool is_string(const char *key) const;
  // A string of lower-case hex digits in pairs (the empty string too), of any length.
  bool is_hex(const char *key) const;
  bool get_bool(const char *key, bool *out) const;
  // Copies the string, escapes decoded, with a closing NUL. False if it does not fit `cap`.
  bool get_str(const char *key, char *out, size_t cap) const;
  bool str_equals(const char *key, const char *expected) const;
  // Decodes a hex string into bytes. False on odd length, a non-hex or upper-case digit, or overflow.
  bool get_hex(const char *key, uint8_t *out, size_t cap, size_t *len) const;
  // The key of field number `index` (in the order of the line), with a closing NUL.
  bool key_at(size_t index, char *out, size_t cap) const;
  // The value as text, whatever its type: a string as it is, an integer as its digits,
  // a boolean as "true" or "false". For comparing a value with another line's.
  bool get_text(const char *key, char *out, size_t cap) const;

 private:
  enum class Type : uint8_t { kString, kInt, kBigInt, kBool };
  struct Field {
    const char *key;
    size_t key_len;
    Type type;
    const char *str;  // string content between the quotes, escapes not yet decoded. For an integer: its digits
    size_t str_len;
    int64_t number;  // the integer, or 0/1 for a boolean
  };
  const Field *find(const char *key) const;
  bool fail(const char *why);

  Field fields_[kMaxFields];
  size_t count_ = 0;
  const char *error_ = "";
};

// Walks the lines of a fixture held in memory. Blank lines are skipped.
class JsonLines {
 public:
  JsonLines(const char *text, size_t len) : at_(text), end_(text + len) {}

  // The next line into `line`. False at the end, or at a line that does not parse
  // (then failed() is true and line_number() names it).
  bool next(JsonLine *line);
  bool failed() const { return failed_; }
  int line_number() const { return line_number_; }

 private:
  const char *at_;
  const char *end_;
  int line_number_ = 0;
  bool failed_ = false;
};

// Every fixture file starts with a header line: {"schema": 1, "kind": "...", ...}.
bool is_fixture_header(const JsonLine &line, const char *kind);

// ---------------------------------------------------------------- what a fixture must hold

// The kinds of fixture file this repo writes, by the `kind` of the header line.
enum class FixtureKind : uint8_t {
  kVectors,          // tests/vectors/<family>.jsonl
  kManifest,         // tests/vectors/MANIFEST.jsonl
  kScrubReport,      // tests/vectors/SCRUB-REPORT.jsonl
  kTrace,            // a plain trace (docs/design/README.md)
  kScenario,         // an oracle trace (docs/design/trace-format.md)
  kRecording,        // a trace written by the mock panel's TCP server
  kBenchTrace,       // a decoded bench capture (bench/decode.py). The only kind with oracle_tag "none"
  kCloudTranscript,  // the mock cloud's transcript (docs/design/mock-cloud.md)
  kCloudVerdict,     // the mock cloud's verdict
  kMapExpect,        // tools/mapgen/expect.py, build output
};

// Checks one fixture file line by line. Feed it the header line, then every body line,
// then call finish(). The first rule a line breaks stops the check and error() names it.
//
// Every kind: the header has schema 1, a kind from the list above and the oracle tag
// ("none" for a bench trace and for nothing else), and no line has more than
// JsonLine::kMaxFields fields.
// A trace of any kind: each line has t_ms (an integer, not negative, never less than the
// line before), optionally t_us with t_us / 1000 == t_ms (required in a scenario, a
// recording and a bench trace), and ch, one of panel, cloud, https, state, note, host.
// dir is tx or rx: required on panel, cloud, https and host lines, allowed on the others.
// hex is lower-case hex: required on cloud and https lines and on a panel line that is not
// a link event.
// Vectors: each line has id, the header's fn and src (tests or designed), synthetic is
// true when present, and the header's count is the number of lines.
class FixtureCheck {
 public:
  bool header(const JsonLine &line);
  bool body(const JsonLine &line);
  bool finish();

  FixtureKind kind() const { return kind_; }
  bool is_trace() const;
  const char *error() const { return error_; }
  int body_lines() const { return body_lines_; }

 private:
  bool fail(const char *why);
  bool trace_line(const JsonLine &line);
  bool vector_line(const JsonLine &line);

  FixtureKind kind_ = FixtureKind::kTrace;
  bool have_header_ = false;
  const char *error_ = "";
  int body_lines_ = 0;
  int64_t expected_count_ = -1;  // vectors: the header's count
  int64_t last_t_ms_ = 0;
  int64_t last_t_us_ = 0;
  char fn_[48] = "";  // vectors: the header's fn
};

#if !defined(VT_BAREMETAL)
// Read a whole file into `buf`. False if it cannot be opened or does not fit.
bool load_file(const char *path, char *buf, size_t cap, size_t *len);

// Reads a fixture file one line at a time, so a file of any size needs one line's worth of
// memory. Blank lines are skipped. A line stays valid until the next call.
class JsonFile {
 public:
  static constexpr size_t kMaxLine = 32768;

  explicit JsonFile(const char *path);
  ~JsonFile();
  JsonFile(const JsonFile &) = delete;
  JsonFile &operator=(const JsonFile &) = delete;

  bool is_open() const { return file_ != nullptr; }
  // The next line into `line`. False at the end, at a line that does not parse, or at a
  // line longer than kMaxLine (then failed() is true and line_number() names it).
  bool next(JsonLine *line);
  bool failed() const { return failed_; }
  const char *error() const { return error_; }
  int line_number() const { return line_number_; }
  // The text of the line last returned by next(), without its line end. Valid until the next call.
  const char *text() const { return buf_; }
  size_t text_len() const { return len_; }

 private:
  void *file_ = nullptr;  // a FILE, kept out of this header
  size_t len_ = 0;
  int line_number_ = 0;
  bool failed_ = false;
  const char *error_ = "";
  char buf_[kMaxLine];
};

// Run a whole file through JsonFile and FixtureCheck. False with a reason in `why` (a
// buffer of at least 160 bytes) when the file cannot be opened, a line does not parse or a
// rule is broken. `reader` is the caller's, because it is too large for the stack.
bool check_fixture_file(const char *path, JsonFile *reader, FixtureCheck *check, char *why, size_t why_cap);
#endif

}  // namespace vt
