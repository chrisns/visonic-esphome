#include "vt_jsonl.h"

#include <cstring>

#if !defined(VT_BAREMETAL)
#include <cstdio>
#endif

namespace vt {

namespace {

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r'; }

void skip_space(const char **at, const char *end) {
  while (*at < end && is_space(**at))
    (*at)++;
}

// `at` is just past an opening quote. On success it ends just past the closing quote.
bool scan_string(const char **at, const char *end, const char **content, size_t *len, bool *has_escape) {
  const char *start = *at;
  *has_escape = false;
  while (*at < end) {
    const char c = **at;
    if (c == '"') {
      *content = start;
      *len = static_cast<size_t>(*at - start);
      (*at)++;
      return true;
    }
    if (static_cast<unsigned char>(c) < 0x20)
      return false;  // a raw control character is not allowed inside a string
    if (c == '\\') {
      *has_escape = true;
      (*at)++;
      if (*at >= end)
        return false;
    }
    (*at)++;
  }
  return false;
}

int hex_digit(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  return -1;
}

}  // namespace

bool JsonLine::fail(const char *why) {
  error_ = why;
  count_ = 0;
  return false;
}

bool JsonLine::parse(const char *text, size_t len) {
  count_ = 0;
  error_ = "";
  const char *at = text;
  const char *end = text + len;
  skip_space(&at, end);
  if (at >= end || *at != '{')
    return fail("a line must be one object");
  at++;
  skip_space(&at, end);
  if (at < end && *at == '}') {
    at++;
  } else {
    for (;;) {
      skip_space(&at, end);
      if (at >= end || *at != '"')
        return fail("a key must be a string");
      at++;
      Field field{};
      bool escaped = false;
      if (!scan_string(&at, end, &field.key, &field.key_len, &escaped))
        return fail("unterminated key");
      if (escaped || field.key_len == 0)
        return fail("keys are plain, non-empty names");
      for (size_t i = 0; i < count_; i++) {
        if (fields_[i].key_len == field.key_len && std::memcmp(fields_[i].key, field.key, field.key_len) == 0)
          return fail("a key appears twice");
      }
      skip_space(&at, end);
      if (at >= end || *at != ':')
        return fail("a colon must follow the key");
      at++;
      skip_space(&at, end);
      if (at >= end)
        return fail("a value is missing");
      if (*at == '"') {
        at++;
        field.type = Type::kString;
        if (!scan_string(&at, end, &field.str, &field.str_len, &escaped))
          return fail("unterminated string");
      } else if (*at == '-' || (*at >= '0' && *at <= '9')) {
        field.type = Type::kInt;
        const bool negative = *at == '-';
        if (negative)
          at++;
        if (at >= end || *at < '0' || *at > '9')
          return fail("a minus sign with no digits");
        if (*at == '0' && at + 1 < end && at[1] >= '0' && at[1] <= '9')
          return fail("a number may not start with a zero");
        const char *digits = negative ? at - 1 : at;
        uint64_t magnitude = 0;
        bool big = false;
        while (at < end && *at >= '0' && *at <= '9') {
          const uint64_t digit = static_cast<uint64_t>(*at - '0');
          if (magnitude > (0x7FFFFFFFFFFFFFFFull - digit) / 10)
            big = true;  // past 63 bits: kept as digits, not as a number
          else
            magnitude = magnitude * 10 + digit;
          at++;
        }
        if (at < end && (*at == '.' || *at == 'e' || *at == 'E'))
          return fail("only integers: no fractions and no exponents");
        field.str = digits;
        field.str_len = static_cast<size_t>(at - digits);
        if (big)
          field.type = Type::kBigInt;
        else
          field.number = negative ? -static_cast<int64_t>(magnitude) : static_cast<int64_t>(magnitude);
      } else if (static_cast<size_t>(end - at) >= 4 && std::memcmp(at, "true", 4) == 0) {
        field.type = Type::kBool;
        field.number = 1;
        at += 4;
      } else if (static_cast<size_t>(end - at) >= 5 && std::memcmp(at, "false", 5) == 0) {
        field.type = Type::kBool;
        field.number = 0;
        at += 5;
      } else {
        return fail("a value must be a string, an integer or a boolean");  // no object, array or null
      }
      if (count_ == kMaxFields)
        return fail("too many fields in one line");
      fields_[count_++] = field;
      skip_space(&at, end);
      if (at < end && *at == ',') {
        at++;
        continue;
      }
      if (at < end && *at == '}') {
        at++;
        break;
      }
      return fail("a comma or a closing brace must follow the value");
    }
  }
  skip_space(&at, end);
  if (at != end)
    return fail("text after the object");
  return true;
}

const JsonLine::Field *JsonLine::find(const char *key) const {
  const size_t len = std::strlen(key);
  for (size_t i = 0; i < count_; i++) {
    if (fields_[i].key_len == len && std::memcmp(fields_[i].key, key, len) == 0)
      return &fields_[i];
  }
  return nullptr;
}

bool JsonLine::get_int(const char *key, int64_t *out) const {
  const Field *field = find(key);
  if (field == nullptr || field->type != Type::kInt)
    return false;
  *out = field->number;
  return true;
}

bool JsonLine::is_big_int(const char *key) const {
  const Field *field = find(key);
  return field != nullptr && field->type == Type::kBigInt;
}

bool JsonLine::is_hex(const char *key) const {
  const Field *field = find(key);
  if (field == nullptr || field->type != Type::kString || field->str_len % 2 != 0)
    return false;
  for (size_t i = 0; i < field->str_len; i++) {
    if (hex_digit(field->str[i]) < 0)
      return false;
  }
  return true;
}

bool JsonLine::is_string(const char *key) const {
  const Field *field = find(key);
  return field != nullptr && field->type == Type::kString;
}

bool JsonLine::get_digits(const char *key, char *out, size_t cap) const {
  const Field *field = find(key);
  if (field == nullptr || (field->type != Type::kInt && field->type != Type::kBigInt) || field->str_len + 1 > cap)
    return false;
  std::memcpy(out, field->str, field->str_len);
  out[field->str_len] = '\0';
  return true;
}

bool JsonLine::key_at(size_t index, char *out, size_t cap) const {
  if (index >= count_ || fields_[index].key_len + 1 > cap)
    return false;
  std::memcpy(out, fields_[index].key, fields_[index].key_len);
  out[fields_[index].key_len] = '\0';
  return true;
}

bool JsonLine::get_text(const char *key, char *out, size_t cap) const {
  const Field *field = find(key);
  if (field == nullptr || cap == 0)
    return false;
  if (field->type == Type::kString)
    return get_str(key, out, cap);
  if (field->type == Type::kBool) {
    const char *word = field->number != 0 ? "true" : "false";
    const size_t len = std::strlen(word);
    if (len + 1 > cap)
      return false;
    std::memcpy(out, word, len + 1);
    return true;
  }
  return get_digits(key, out, cap);
}

bool JsonLine::get_bool(const char *key, bool *out) const {
  const Field *field = find(key);
  if (field == nullptr || field->type != Type::kBool)
    return false;
  *out = field->number != 0;
  return true;
}

bool JsonLine::get_str(const char *key, char *out, size_t cap) const {
  const Field *field = find(key);
  if (field == nullptr || field->type != Type::kString || cap == 0)
    return false;
  size_t used = 0;
  for (size_t i = 0; i < field->str_len; i++) {
    char c = field->str[i];
    if (c == '\\') {
      if (++i >= field->str_len)
        return false;
      switch (field->str[i]) {
        case '"':
          c = '"';
          break;
        case '\\':
          c = '\\';
          break;
        case '/':
          c = '/';
          break;
        case 'n':
          c = '\n';
          break;
        case 't':
          c = '\t';
          break;
        case 'r':
          c = '\r';
          break;
        case 'u': {
          // Four hex digits. Written out as UTF-8. Surrogate halves are refused: no
          // fixture needs a character outside the basic plane.
          if (i + 4 >= field->str_len)
            return false;
          unsigned code = 0;
          for (size_t k = 1; k <= 4; k++) {
            const char digit = field->str[i + k];
            const int value = digit >= 'A' && digit <= 'F' ? digit - 'A' + 10 : hex_digit(digit);
            if (value < 0)
              return false;
            code = code * 16 + static_cast<unsigned>(value);
          }
          i += 4;
          if (code >= 0xD800 && code <= 0xDFFF)
            return false;
          if (code >= 0x80) {
            const size_t extra = code >= 0x800 ? 2 : 1;
            if (used + extra + 1 >= cap)
              return false;
            if (code >= 0x800) {
              out[used++] = static_cast<char>(0xE0 | (code >> 12));
              out[used++] = static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            } else {
              out[used++] = static_cast<char>(0xC0 | (code >> 6));
            }
            c = static_cast<char>(0x80 | (code & 0x3F));
          } else {
            c = static_cast<char>(code);
          }
          break;
        }
        default:
          return false;
      }
    }
    if (used + 1 >= cap)
      return false;
    out[used++] = c;
  }
  out[used] = '\0';
  return true;
}

bool JsonLine::str_equals(const char *key, const char *expected) const {
  char text[64];
  return get_str(key, text, sizeof(text)) && std::strcmp(text, expected) == 0;
}

bool JsonLine::get_hex(const char *key, uint8_t *out, size_t cap, size_t *len) const {
  const Field *field = find(key);
  if (field == nullptr || field->type != Type::kString || field->str_len % 2 != 0)
    return false;
  const size_t count = field->str_len / 2;
  if (count > cap)
    return false;
  for (size_t i = 0; i < count; i++) {
    const int high = hex_digit(field->str[2 * i]);
    const int low = hex_digit(field->str[2 * i + 1]);
    if (high < 0 || low < 0)
      return false;
    out[i] = static_cast<uint8_t>(high * 16 + low);
  }
  *len = count;
  return true;
}

bool JsonLines::next(JsonLine *line) {
  while (at_ < end_ && !failed_) {
    const char *start = at_;
    while (at_ < end_ && *at_ != '\n')
      at_++;
    const char *stop = at_;
    if (at_ < end_)
      at_++;  // past the newline
    line_number_++;
    const char *probe = start;
    while (probe < stop && (*probe == ' ' || *probe == '\t' || *probe == '\r'))
      probe++;
    if (probe == stop)
      continue;  // a blank line
    if (!line->parse(start, static_cast<size_t>(stop - start))) {
      failed_ = true;
      return false;
    }
    return true;
  }
  return false;
}

bool is_fixture_header(const JsonLine &line, const char *kind) {
  int64_t schema = 0;
  return line.get_int("schema", &schema) && schema == 1 && line.str_equals("kind", kind) && line.has("oracle_tag");
}

// ---------------------------------------------------------------- what a fixture must hold

namespace {

constexpr const char *kOracleTag = "esphome-port-oracle-1";

struct KindName {
  const char *name;
  FixtureKind kind;
};
constexpr KindName kKinds[] = {
    {"vectors", FixtureKind::kVectors},
    {"manifest", FixtureKind::kManifest},
    {"scrub-report", FixtureKind::kScrubReport},
    {"trace", FixtureKind::kTrace},
    {"scenario", FixtureKind::kScenario},
    {"recording", FixtureKind::kRecording},
    {"bench_trace", FixtureKind::kBenchTrace},
    {"mock_cloud_transcript", FixtureKind::kCloudTranscript},
    {"mock_cloud_verdict", FixtureKind::kCloudVerdict},
    {"map_expect", FixtureKind::kMapExpect},
};

constexpr const char *kChannels[] = {"panel", "cloud", "https", "state", "note", "host"};

}  // namespace

bool FixtureCheck::fail(const char *why) {
  error_ = why;
  return false;
}

bool FixtureCheck::is_trace() const {
  switch (kind_) {
    case FixtureKind::kTrace:
    case FixtureKind::kScenario:
    case FixtureKind::kRecording:
    case FixtureKind::kBenchTrace:
    case FixtureKind::kCloudTranscript:
      return true;
    case FixtureKind::kVectors:
    case FixtureKind::kManifest:
    case FixtureKind::kScrubReport:
    case FixtureKind::kCloudVerdict:
    case FixtureKind::kMapExpect:
      return false;
  }
  return false;
}

bool FixtureCheck::header(const JsonLine &line) {
  have_header_ = false;
  body_lines_ = 0;
  expected_count_ = -1;
  last_t_ms_ = 0;
  last_t_us_ = 0;
  fn_[0] = '\0';
  error_ = "";
  int64_t schema = 0;
  if (!line.get_int("schema", &schema) || schema != 1)
    return fail("the first line must be a header with schema 1");
  if (line.has("t_ms") || line.has("ch"))
    return fail("a header line has no t_ms and no ch");
  char kind[32];
  if (!line.get_str("kind", kind, sizeof(kind)))
    return fail("the header needs a kind");
  bool known = false;
  for (const KindName &entry : kKinds) {
    if (std::strcmp(entry.name, kind) == 0) {
      kind_ = entry.kind;
      known = true;
    }
  }
  if (!known)
    return fail("the header's kind is not one this repo writes");
  // Everything here is output of the reference at the oracle tag, except a bench capture,
  // which is a recording of real hardware and says so with "none".
  const char *tag = kind_ == FixtureKind::kBenchTrace ? "none" : kOracleTag;
  if (!line.str_equals("oracle_tag", tag))
    return fail(kind_ == FixtureKind::kBenchTrace ? "a bench trace has oracle_tag \"none\""
                                                  : "the header's oracle_tag is not the oracle tag");
  if (kind_ == FixtureKind::kVectors) {
    if (!line.get_str("fn", fn_, sizeof(fn_)) || fn_[0] == '\0')
      return fail("a vector file's header names its fn");
    if (!line.get_int("count", &expected_count_) || expected_count_ < 0)
      return fail("a vector file's header gives its count");
  }
  have_header_ = true;
  return true;
}

bool FixtureCheck::trace_line(const JsonLine &line) {
  int64_t t_ms = 0;
  if (!line.get_int("t_ms", &t_ms) || t_ms < 0)
    return fail("a trace line needs t_ms, an integer that is not negative");
  int64_t t_us = 0;
  const bool has_us = line.has("t_us");
  if (has_us) {
    if (!line.get_int("t_us", &t_us) || t_us < 0)
      return fail("t_us must be an integer that is not negative");
    if (t_us / 1000 != t_ms)
      return fail("t_ms must be t_us divided by 1000");
    if (t_us < last_t_us_)
      return fail("lines must be in time order (t_us went back)");
    last_t_us_ = t_us;
  } else if (kind_ == FixtureKind::kScenario || kind_ == FixtureKind::kRecording || kind_ == FixtureKind::kBenchTrace) {
    return fail("this kind of trace has t_us on every line");
  }
  if (t_ms < last_t_ms_)
    return fail("lines must be in time order (t_ms went back)");
  last_t_ms_ = t_ms;

  char ch[16];
  if (!line.get_str("ch", ch, sizeof(ch)))
    return fail("a trace line needs ch");
  bool known = false;
  for (const char *name : kChannels)
    known = known || std::strcmp(name, ch) == 0;
  if (!known)
    return fail("ch is not panel, cloud, https, state, note or host");
  const bool wire = std::strcmp(ch, "panel") == 0 || std::strcmp(ch, "cloud") == 0 || std::strcmp(ch, "https") == 0;

  if (line.has("dir")) {
    if (!line.str_equals("dir", "tx") && !line.str_equals("dir", "rx"))
      return fail("dir is tx or rx");
  } else if (wire || std::strcmp(ch, "host") == 0) {
    return fail("a panel, cloud, https or host line needs dir");
  }

  if (line.has("hex")) {
    if (!line.is_hex("hex"))
      return fail("hex must be lower-case hex digits in pairs");
  } else if (wire) {
    // A panel line without bytes is a link event: the master opened, re-rated or closed its port.
    if (std::strcmp(ch, "panel") != 0 || !line.str_equals("k", "link") || !line.is_string("ctl"))
      return fail("a panel, cloud or https line needs hex (or, on panel, k \"link\" and ctl)");
  }
  return true;
}

bool FixtureCheck::vector_line(const JsonLine &line) {
  if (!line.is_string("id") || line.str_equals("id", ""))
    return fail("a vector needs an id");
  if (!line.str_equals("fn", fn_))
    return fail("a vector's fn must be the fn of its file's header");
  if (!line.str_equals("src", "tests") && !line.str_equals("src", "designed"))
    return fail("a vector's src is tests or designed");
  bool synthetic = false;
  if (line.has("synthetic") && (!line.get_bool("synthetic", &synthetic) || !synthetic))
    return fail("synthetic is true or absent");
  return true;
}

bool FixtureCheck::body(const JsonLine &line) {
  if (!have_header_)
    return fail("a body line came before a good header");
  if (line.has("schema"))
    return fail("a second header line");
  body_lines_++;
  if (is_trace())
    return trace_line(line);
  switch (kind_) {
    case FixtureKind::kVectors:
      return vector_line(line);
    case FixtureKind::kManifest:
      if (!line.is_string("fn") || !line.is_string("file") || !line.is_string("ids"))
        return fail("a manifest line names fn, file and ids");
      return true;
    case FixtureKind::kScrubReport:
      if (!line.is_string("what") || !line.is_string("rule"))
        return fail("a scrub report line names what and rule");
      return true;
    case FixtureKind::kCloudVerdict:
      if (!line.is_string("kind"))
        return fail("a verdict line has a kind");
      return true;
    case FixtureKind::kMapExpect: {
      int64_t map = 0;
      if (!line.is_string("q") || !line.get_int("m", &map) || map < 0)
        return fail("an expectation line has q and m");
      return true;
    }
    case FixtureKind::kTrace:
    case FixtureKind::kScenario:
    case FixtureKind::kRecording:
    case FixtureKind::kBenchTrace:
    case FixtureKind::kCloudTranscript:
      break;  // handled above
  }
  return true;
}

bool FixtureCheck::finish() {
  if (!have_header_)
    return fail("the file has no header line");
  if (expected_count_ >= 0 && expected_count_ != body_lines_)
    return fail("the header's count is not the number of lines");
  return true;
}

#if !defined(VT_BAREMETAL)
JsonFile::JsonFile(const char *path) : file_(std::fopen(path, "rb")) {}

JsonFile::~JsonFile() {
  if (file_ != nullptr)
    std::fclose(static_cast<std::FILE *>(file_));
}

bool JsonFile::next(JsonLine *line) {
  if (file_ == nullptr || failed_)
    return false;
  while (std::fgets(buf_, static_cast<int>(sizeof(buf_)), static_cast<std::FILE *>(file_)) != nullptr) {
    line_number_++;
    size_t len = std::strlen(buf_);
    if (len + 1 == sizeof(buf_) && buf_[len - 1] != '\n') {
      failed_ = true;
      error_ = "a line is longer than the reader's buffer";
      return false;
    }
    while (len > 0 && (buf_[len - 1] == '\n' || buf_[len - 1] == '\r' || buf_[len - 1] == ' ' || buf_[len - 1] == '\t'))
      len--;
    if (len == 0)
      continue;  // a blank line
    len_ = len;
    if (!line->parse(buf_, len)) {
      failed_ = true;
      error_ = line->error();
      return false;
    }
    return true;
  }
  return false;
}

bool check_fixture_file(const char *path, JsonFile *reader, FixtureCheck *check, char *why, size_t why_cap) {
  why[0] = '\0';
  if (!reader->is_open()) {
    std::snprintf(why, why_cap, "%s: cannot be opened", path);
    return false;
  }
  JsonLine line;
  bool first = true;
  while (reader->next(&line)) {
    const bool ok = first ? check->header(line) : check->body(line);
    first = false;
    if (!ok) {
      std::snprintf(why, why_cap, "%s:%d: %s", path, reader->line_number(), check->error());
      return false;
    }
  }
  if (reader->failed()) {
    std::snprintf(why, why_cap, "%s:%d: %s", path, reader->line_number(), reader->error());
    return false;
  }
  if (!check->finish()) {
    std::snprintf(why, why_cap, "%s: %s", path, check->error());
    return false;
  }
  return true;
}

bool load_file(const char *path, char *buf, size_t cap, size_t *len) {
  std::FILE *file = std::fopen(path, "rb");
  if (file == nullptr)
    return false;
  const size_t got = std::fread(buf, 1, cap, file);
  const bool whole = std::feof(file) != 0;  // false when the file is larger than the buffer
  std::fclose(file);
  *len = got;
  return whole;
}
#endif

}  // namespace vt
