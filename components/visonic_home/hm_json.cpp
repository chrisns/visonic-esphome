#include "hm_json.h"

#include <cstdio>
#include <cstring>

#include "hm_tlv.h"

namespace vhome {

void JsonReader::space_() {
  while (at_ < length_ && (text_[at_] == ' ' || text_[at_] == '\t' || text_[at_] == '\n' || text_[at_] == '\r'))
    at_++;
}

static int hex_digit(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

bool JsonReader::string_() {
  // at_ is after the opening quote.
  size_t n = 0;
  auto put = [&](uint32_t c) {
    if (n + 1 >= cap_)
      return false;
    buffer_[n++] = static_cast<char>(c);
    return true;
  };
  while (at_ < length_) {
    const char c = text_[at_++];
    if (c == '"') {
      buffer_[n] = '\0';
      return true;
    }
    if (static_cast<uint8_t>(c) < 0x20)
      return false;
    if (c != '\\') {
      if (!put(static_cast<uint8_t>(c)))
        return false;
      continue;
    }
    if (at_ >= length_)
      return false;
    const char e = text_[at_++];
    uint32_t code = 0;
    switch (e) {
      case '"': case '\\': case '/': code = static_cast<uint8_t>(e); break;
      case 'b': code = '\b'; break;
      case 'f': code = '\f'; break;
      case 'n': code = '\n'; break;
      case 'r': code = '\r'; break;
      case 't': code = '\t'; break;
      case 'u': {
        for (int i = 0; i < 4; i++) {
          const int d = at_ < length_ ? hex_digit(text_[at_]) : -1;
          if (d < 0)
            return false;
          code = code << 4 | static_cast<uint32_t>(d);
          at_++;
        }
        if (code == 0 || (code >= 0xD800 && code <= 0xDFFF))
          code = '?';  // no name or value here needs one
        break;
      }
      default: return false;
    }
    bool ok = true;
    if (code < 0x80) {
      ok = put(code);
    } else if (code < 0x800) {
      ok = put(0xC0 | code >> 6) && put(0x80 | (code & 0x3F));
    } else {
      ok = put(0xE0 | code >> 12) && put(0x80 | ((code >> 6) & 0x3F)) && put(0x80 | (code & 0x3F));
    }
    if (!ok)
      return false;
  }
  return false;
}

JsonReader::Token JsonReader::value_() {
  if (at_ >= length_)
    return Token::kError;
  const char c = text_[at_];
  auto word = [&](const char *w, Token t) {
    const size_t n = std::strlen(w);
    if (length_ - at_ < n || std::memcmp(text_ + at_, w, n) != 0)
      return Token::kError;
    at_ += n;
    return t;
  };
  if (c == '{' || c == '[') {
    if (depth_ == kDepth)
      return Token::kError;
    at_++;
    stack_[depth_++] = c;
    first_ = true;
    want_key_ = c == '{';
    return c == '{' ? Token::kObject : Token::kArray;
  }
  first_ = false;
  want_key_ = depth_ > 0 && stack_[depth_ - 1] == '{';
  done_ = depth_ == 0;
  if (c == '"') {
    at_++;
    return string_() ? Token::kString : Token::kError;
  }
  if (c == 't')
    return word("true", Token::kTrue);
  if (c == 'f')
    return word("false", Token::kFalse);
  if (c == 'n')
    return word("null", Token::kNull);
  // A number. The fraction and the exponent are read and dropped.
  const bool minus = c == '-';
  if (minus)
    at_++;
  if (at_ >= length_ || text_[at_] < '0' || text_[at_] > '9')
    return Token::kError;
  uint64_t v = 0;
  for (; at_ < length_ && text_[at_] >= '0' && text_[at_] <= '9'; at_++) {
    const auto digit = static_cast<uint64_t>(text_[at_] - '0');
    if (v > (UINT64_MAX - digit) / 10)
      return Token::kError;
    v = v * 10 + digit;
  }
  if (at_ < length_ && text_[at_] == '.') {
    for (at_++; at_ < length_ && text_[at_] >= '0' && text_[at_] <= '9'; at_++) {
    }
  }
  if (at_ < length_ && (text_[at_] == 'e' || text_[at_] == 'E'))
    return Token::kError;
  whole_ = v;
  const int64_t most = v > INT64_MAX ? INT64_MAX : static_cast<int64_t>(v);
  number_ = minus ? -most : most;
  return Token::kNumber;
}

JsonReader::Token JsonReader::next() {
  space_();
  if (depth_ == 0) {
    if (done_)
      return at_ == length_ ? Token::kEnd : Token::kError;
    return value_();
  }
  if (at_ >= length_)
    return Token::kError;
  const bool object = stack_[depth_ - 1] == '{';
  const bool at_value = object && !want_key_;  // after a key
  if (text_[at_] == (object ? '}' : ']')) {
    if (at_value)
      return Token::kError;
    at_++;
    depth_--;
    first_ = false;
    want_key_ = depth_ > 0 && stack_[depth_ - 1] == '{';
    done_ = depth_ == 0;
    return object ? Token::kObjectEnd : Token::kArrayEnd;
  }
  if (!first_ && !at_value) {
    if (text_[at_] != ',')
      return Token::kError;
    at_++;
    space_();
    if (at_ >= length_ || text_[at_] == '}' || text_[at_] == ']')
      return Token::kError;
  }
  if (object && want_key_) {
    if (text_[at_] != '"')
      return Token::kError;
    at_++;
    if (!string_())
      return Token::kError;
    space_();
    if (at_ >= length_ || text_[at_] != ':')
      return Token::kError;
    at_++;
    want_key_ = false;
    first_ = false;
    return Token::kKey;
  }
  return value_();
}

bool JsonReader::skip() {
  int depth = 0;
  do {
    switch (next()) {
      case Token::kObject:
      case Token::kArray: depth++; break;
      case Token::kObjectEnd:
      case Token::kArrayEnd: depth--; break;
      case Token::kError:
      case Token::kEnd: return false;
      case Token::kKey:
      case Token::kString:
      case Token::kNumber:
      case Token::kTrue:
      case Token::kFalse:
      case Token::kNull: break;
    }
  } while (depth > 0);
  return depth == 0;
}

void JsonWriter::raw(const char *text) { sink_.write(text, std::strlen(text)); }

void JsonWriter::comma_() {
  if (comma_due_)
    sink_.write(",", 1);
  comma_due_ = true;
}

void JsonWriter::open_(char c) {
  comma_();
  sink_.write(&c, 1);
  comma_due_ = false;
}

void JsonWriter::close_(char c) {
  sink_.write(&c, 1);
  comma_due_ = true;
}

void JsonWriter::text_(const char *value) {
  sink_.write("\"", 1);
  const char *from = value;
  for (const char *p = value;; p++) {
    const auto c = static_cast<uint8_t>(*p);
    if (c != 0 && c >= 0x20 && c != '"' && c != '\\')
      continue;
    if (p != from)
      sink_.write(from, static_cast<size_t>(p - from));
    if (c == 0)
      break;
    char esc[8];
    const int n = c < 0x20 ? std::snprintf(esc, sizeof(esc), "\\u%04x", c) : std::snprintf(esc, sizeof(esc), "\\%c", c);
    sink_.write(esc, static_cast<size_t>(n));
    from = p + 1;
  }
  sink_.write("\"", 1);
}

void JsonWriter::key(const char *name) {
  comma_();
  text_(name);
  sink_.write(":", 1);
  comma_due_ = false;
}

void JsonWriter::str(const char *value) {
  comma_();
  text_(value);
}

void JsonWriter::num(int64_t value) {
  comma_();
  char out[24];
  const int n = std::snprintf(out, sizeof(out), "%lld", static_cast<long long>(value));
  sink_.write(out, static_cast<size_t>(n));
}

void JsonWriter::boolean(bool value) {
  comma_();
  raw(value ? "true" : "false");
}

void JsonWriter::null() {
  comma_();
  raw("null");
}

static const char BASE64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

size_t base64_encode(const uint8_t *data, size_t length, char *out, size_t cap) {
  if ((length + 2) / 3 * 4 + 1 > cap)
    return 0;
  size_t n = 0;
  for (size_t i = 0; i < length; i += 3) {
    const uint32_t v = static_cast<uint32_t>(data[i]) << 16 | (i + 1 < length ? static_cast<uint32_t>(data[i + 1]) << 8 : 0) |
                       (i + 2 < length ? data[i + 2] : 0);
    out[n++] = BASE64[v >> 18];
    out[n++] = BASE64[(v >> 12) & 63];
    out[n++] = i + 1 < length ? BASE64[(v >> 6) & 63] : '=';
    out[n++] = i + 2 < length ? BASE64[v & 63] : '=';
  }
  out[n] = '\0';
  return n;
}

int base64_decode(const char *text, uint8_t *out, size_t cap) {
  uint32_t v = 0;
  unsigned bits = 0;
  size_t n = 0;
  const char *p = text;
  for (; *p != '\0' && *p != '='; p++) {
    const char *at = std::strchr(BASE64, *p);
    if (at == nullptr)
      return -1;
    v = v << 6 | static_cast<uint32_t>(at - BASE64);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      if (n >= cap)
        return -1;
      out[n++] = static_cast<uint8_t>(v >> bits);
    }
  }
  while (*p == '=')
    p++;
  return *p == '\0' && (p - text) % 4 == 0 ? static_cast<int>(n) : -1;
}

}  // namespace vhome
