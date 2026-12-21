// Mirrors the reference tree's pl31 keepalive and film modules.
// The JSON reader and the number rules are written fresh for this repo, to give the answers
// Python's json and float give on the replies the keep-alive can get.
#include "vc_http.h"

#include <cstring>

namespace vcore {

namespace {

const char kSep[] = "\r\n\r\n";

bool ascii_space(uint8_t c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }
// What Python's str.strip() removes from text decoded as Latin-1.
bool text_space(uint8_t c) { return ascii_space(c) || (c >= 0x1C && c <= 0x1F) || c == 0x85 || c == 0xA0; }

ByteView strip(ByteView t, bool (*space)(uint8_t)) {
  size_t from = 0, to = t.size;
  while (from < to && space(t[from]))
    from++;
  while (to > from && space(t[to - 1]))
    to--;
  return ByteView(t.data + from, to - from);
}

uint8_t lower(uint8_t c) { return c >= 'A' && c <= 'Z' ? static_cast<uint8_t>(c - 'A' + 'a') : c; }

bool equals_lower(ByteView t, const char *want) {
  const size_t n = std::strlen(want);
  if (t.size != n)
    return false;
  for (size_t i = 0; i < n; i++) {
    if (lower(t[i]) != static_cast<uint8_t>(want[i]))
      return false;
  }
  return true;
}

bool contains_lower(ByteView t, const char *want) {
  const size_t n = std::strlen(want);
  for (size_t i = 0; i + n <= t.size; i++) {
    bool same = true;
    for (size_t j = 0; j < n && same; j++)
      same = lower(t[i + j]) == static_cast<uint8_t>(want[j]);
    if (same)
      return true;
  }
  return false;
}

// Python's int(text, base) for base 10 or 16: white space around, a sign, digits with single
// underscores between them, and for base 16 an optional 0x. False when Python would raise.
bool py_int(ByteView text, int base, bool (*space)(uint8_t), int64_t *out) {
  ByteView t = strip(text, space);
  size_t i = 0;
  bool negative = false;
  if (i < t.size && (t[i] == '+' || t[i] == '-')) {
    negative = t[i] == '-';
    i++;
  }
  if (base == 16 && i + 1 < t.size && t[i] == '0' && (t[i + 1] == 'x' || t[i + 1] == 'X')) {
    i += 2;
    if (i < t.size && t[i] == '_')
      i++;
  }
  uint64_t value = 0;
  bool any = false, last_underscore = false;
  for (; i < t.size; i++) {
    const uint8_t c = t[i];
    if (c == '_') {
      if (!any || last_underscore)
        return false;
      last_underscore = true;
      continue;
    }
    const int d = base == 16 ? hex_value(c) : (is_digit(c) ? c - '0' : -1);
    if (d < 0)
      return false;
    if (value < (uint64_t{1} << 58))
      value = value * static_cast<unsigned>(base) + static_cast<unsigned>(d);
    else
      value = uint64_t{1} << 62;  // far past anything that matters here; saturate
    any = true;
    last_underscore = false;
  }
  if (!any || last_underscore)
    return false;
  *out = negative ? -static_cast<int64_t>(value) : static_cast<int64_t>(value);
  return true;
}

void put_json_string(ByteWriter &w, const char *text) {
  w.put('"');
  for (const char *p = text; *p != '\0'; p++) {
    const uint8_t c = static_cast<uint8_t>(*p);
    switch (c) {
      case '"':
        w.text("\\\"");
        break;
      case '\\':
        w.text("\\\\");
        break;
      case '\n':
        w.text("\\n");
        break;
      case '\r':
        w.text("\\r");
        break;
      case '\t':
        w.text("\\t");
        break;
      case '\b':
        w.text("\\b");
        break;
      case '\f':
        w.text("\\f");
        break;
      default:
        if (c < 0x20 || c > 0x7E) {
          w.text("\\u00");
          w.hex(ByteView(&c, 1), false);
        } else {
          w.put(c);
        }
    }
  }
  w.put('"');
}

void put_base64(ByteWriter &w, ByteView data) {
  const char *abc = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  for (size_t i = 0; i < data.size; i += 3) {
    const uint32_t b0 = data[i];
    const uint32_t b1 = i + 1 < data.size ? data[i + 1] : 0;
    const uint32_t b2 = i + 2 < data.size ? data[i + 2] : 0;
    const uint32_t v = b0 << 16 | b1 << 8 | b2;
    w.put(static_cast<uint8_t>(abc[(v >> 18) & 63]));
    w.put(static_cast<uint8_t>(abc[(v >> 12) & 63]));
    w.put(i + 1 < data.size ? static_cast<uint8_t>(abc[(v >> 6) & 63]) : '=');
    w.put(i + 2 < data.size ? static_cast<uint8_t>(abc[v & 63]) : '=');
  }
}

bool ascii_text(const char *text) {
  for (const char *p = text; *p != '\0'; p++) {
    if (static_cast<uint8_t>(*p) > 0x7F)
      return false;
  }
  return true;
}

Result<size_t> post(const HttpUrl &url, ByteView body, const char *middle, uint8_t *out, size_t cap) {
  ByteWriter w(out, cap);
  w.text("POST ");
  w.text(url.target);
  w.text(" HTTP/1.1\r\nHost: ");
  w.text(url.host_header);
  w.text("\r\n");
  w.text(middle);
  w.text("Content-Length: ");
  w.decimal(body.size);
  w.text("\r\nConnection: close\r\n\r\n");
  w.put(body);
  return w.result();
}

// ---------------------------------------------------------------------------- numbers

// A decimal number as digits and a power of ten: value = digits * 10^exp10.
struct Decimal {
  bool negative = false;
  bool nonfinite = false;  // inf or nan
  uint8_t digits[40] = {};  // the significant digits, leading zeros dropped, at most 40 kept
  size_t count = 0;
  int64_t exp10 = 0;
  bool truncated = false;  // digits past the 40th were not all zero
};

// Read digits (with underscores between them when `underscores`) into d. Returns how many
// digits were read, or -1 for a misplaced underscore.
long read_digits(ByteView t, size_t *i, bool underscores, Decimal *d, bool fraction) {
  long n = 0;
  bool last_underscore = false;
  while (*i < t.size) {
    const uint8_t c = t[*i];
    if (underscores && c == '_') {
      if (n == 0 || last_underscore)
        return -1;
      last_underscore = true;
      (*i)++;
      continue;
    }
    if (!is_digit(c))
      break;
    last_underscore = false;
    n++;
    (*i)++;
    const uint8_t v = static_cast<uint8_t>(c - '0');
    if (d->count == 0 && v == 0) {
      if (fraction)
        d->exp10--;
      continue;
    }
    if (d->count < sizeof(d->digits)) {
      d->digits[d->count++] = v;
      if (fraction)
        d->exp10--;
    } else {
      if (v != 0)
        d->truncated = true;
      if (!fraction)
        d->exp10++;
    }
  }
  return last_underscore ? -1 : n;
}

bool equals_nocase(ByteView t, const char *want) { return equals_lower(t, want); }

// Python's float(text) (underscores) or a JSON number (strict). False when it would raise.
bool parse_decimal(ByteView text, bool python_float, Decimal *d) {
  ByteView t = python_float ? strip(text, text_space) : text;
  size_t i = 0;
  if (i < t.size && (t[i] == '-' || (python_float && t[i] == '+'))) {
    d->negative = t[i] == '-';
    i++;
  }
  if (python_float) {
    const ByteView rest = t.skip(i);
    if (equals_nocase(rest, "inf") || equals_nocase(rest, "infinity") || equals_nocase(rest, "nan")) {
      d->nonfinite = true;
      return true;
    }
  }
  const long whole = read_digits(t, &i, python_float, d, false);
  if (whole < 0)
    return false;
  if (!python_float && whole > 1 && t[i - static_cast<size_t>(whole)] == '0')
    return false;  // JSON: no leading zero
  long frac = 0;
  if (i < t.size && t[i] == '.') {
    i++;
    frac = read_digits(t, &i, python_float, d, true);
    if (frac < 0 || (!python_float && frac == 0))
      return false;
  }
  if (whole == 0 && frac == 0)
    return false;
  if (i < t.size && (t[i] == 'e' || t[i] == 'E')) {
    i++;
    bool neg = false;
    if (i < t.size && (t[i] == '+' || t[i] == '-')) {
      neg = t[i] == '-';
      i++;
    }
    int64_t e = 0;
    long n = 0;
    bool last_underscore = false;
    while (i < t.size && (is_digit(t[i]) || (python_float && t[i] == '_'))) {
      if (t[i] == '_') {
        if (n == 0 || last_underscore)
          return false;
        last_underscore = true;
      } else {
        if (e < 100000000)
          e = e * 10 + (t[i] - '0');
        n++;
        last_underscore = false;
      }
      i++;
    }
    if (n == 0 || last_underscore)
      return false;
    d->exp10 += neg ? -e : e;
  }
  return i == t.size;
}

// round(min(max(value, 5), 60) * 1000) for a finite positive value, in integers. Python
// rounds the binary double; this rounds the decimal value half to even. They differ only on a
// value with more than three decimals that sits on half a millisecond.
int64_t clamped_ms(const Decimal &d) {
  const int64_t lead = static_cast<int64_t>(d.count) - 1 + d.exp10;  // power of ten of the first digit
  if (lead >= 2)
    return 60000;
  if (lead < -6)
    return 5000;
  // value * 1000 = digits * 10^(exp10 + 3)
  const int64_t shift = d.exp10 + 3;
  int64_t whole = 0;
  bool half = false, above_half = false;
  for (size_t k = 0; k < d.count; k++) {
    const int64_t power = static_cast<int64_t>(d.count - 1 - k) + shift;  // place of this digit
    if (power >= 0) {
      int64_t v = d.digits[k];
      for (int64_t p = 0; p < power; p++)
        v *= 10;
      whole += v;
    } else if (power == -1) {
      half = d.digits[k] >= 5;
      above_half = d.digits[k] > 5;
    } else if (d.digits[k] != 0) {
      above_half = above_half || half;
    }
  }
  if (d.truncated)
    above_half = above_half || half;
  if (half && (above_half || (whole % 2) != 0))
    whole++;
  if (whole < 5000)
    return 5000;
  return whole > 60000 ? 60000 : whole;
}

bool is_zero(const Decimal &d) { return d.count == 0; }

// Does the value become infinity, or zero, as a double?
bool overflows(const Decimal &d) {
  const int64_t lead = static_cast<int64_t>(d.count) - 1 + d.exp10;
  if (lead > 308)
    return true;
  if (lead < 308)
    return false;
  static const uint8_t kMax[] = {1, 7, 9, 7, 6, 9, 3, 1, 3, 4, 8, 6, 2, 3, 1, 5, 8};  // rounds to infinity from here
  for (size_t k = 0; k < sizeof(kMax); k++) {
    const uint8_t v = k < d.count ? d.digits[k] : 0;
    if (v != kMax[k])
      return v > kMax[k];
  }
  return true;
}
bool underflows(const Decimal &d) {
  const int64_t lead = static_cast<int64_t>(d.count) - 1 + d.exp10;
  if (lead < -324)
    return true;
  if (lead > -324)
    return false;
  return d.digits[0] < 2 || (d.digits[0] == 2 && d.count > 1 && d.digits[1] < 5);
}

int64_t interval_of(const Decimal &d) {
  if (d.nonfinite || d.negative || is_zero(d) || overflows(d) || underflows(d))
    return kKeepAliveDefaultMs;
  return clamped_ms(d);
}

// ---------------------------------------------------------------------------- JSON

// A JSON reader that checks the whole text and remembers only what the keep-alive asks.
class UpdateJson {
 public:
  explicit UpdateJson(ByteView text) : t_(text) {}
  UpdateReply run();

 private:
  enum class Kind : uint8_t { kObject, kArray };
  struct Level {
    Kind kind;
    uint8_t role;  // 0 nothing, 1 the cmds array, 2 an element object of it
    bool name_connect;
  };
  void ws() {
    while (i_ < t_.size && (t_[i_] == ' ' || t_[i_] == '\t' || t_[i_] == '\n' || t_[i_] == '\r'))
      i_++;
  }
  bool string(char *decoded, size_t cap, size_t *len, bool *fits);
  bool literal(const char *word) {
    const size_t n = std::strlen(word);
    if (i_ + n > t_.size || std::memcmp(t_.data + i_, word, n) != 0)
      return false;
    i_ += n;
    return true;
  }

  ByteView t_;
  size_t i_ = 0;
};

// Reads a string at i_ (which is '"'). Decodes ASCII content into `decoded` while it fits.
bool UpdateJson::string(char *decoded, size_t cap, size_t *len, bool *fits) {
  i_++;
  *len = 0;
  *fits = true;
  while (i_ < t_.size) {
    uint8_t c = t_[i_++];
    uint32_t code = c;
    if (c == '"') {
      if (*len < cap)
        decoded[*len] = '\0';
      return true;
    }
    if (c < 0x20)
      return false;
    if (c == '\\') {
      if (i_ >= t_.size)
        return false;
      c = t_[i_++];
      switch (c) {
        case '"':
        case '\\':
        case '/':
          code = c;
          break;
        case 'b':
          code = '\b';
          break;
        case 'f':
          code = '\f';
          break;
        case 'n':
          code = '\n';
          break;
        case 'r':
          code = '\r';
          break;
        case 't':
          code = '\t';
          break;
        case 'u': {
          if (i_ + 4 > t_.size)
            return false;
          code = 0;
          for (int k = 0; k < 4; k++) {
            const int v = hex_value(t_[i_++]);
            if (v < 0)
              return false;
            code = code * 16 + static_cast<uint32_t>(v);
          }
          break;
        }
        default:
          return false;
      }
    }
    if (code > 0x7F || *len + 1 >= cap) {
      *fits = false;
    } else if (*fits) {
      decoded[(*len)++] = static_cast<char>(code);
    }
  }
  return false;
}

UpdateReply UpdateJson::run() {
  UpdateReply out;
  // Outside strings the text must be ASCII (this also refuses a byte order mark).
  Level stack[kJsonMaxDepth];
  size_t depth = 0;
  bool have_ka = false;
  int64_t ka_ms = kKeepAliveDefaultMs;
  bool connect = false;
  // What the value about to be read is: 0 nothing, 1 ka_time, 2 cmds, 3 the name of a cmds element.
  uint8_t pending = 0;
  ws();
  if (i_ >= t_.size || t_[i_] != '{')
    return out;  // not an object (or not JSON): a failed poll either way
  bool expect_value = true;
  bool after_value = false;
  for (;;) {
    ws();
    if (expect_value) {
      if (i_ >= t_.size)
        return out;
      const uint8_t c = t_[i_];
      const uint8_t role = pending;
      pending = 0;
      if (c == '{' || c == '[') {
        if (depth >= kJsonMaxDepth)
          return out;
        Level level{c == '{' ? Kind::kObject : Kind::kArray, 0, false};
        if (role == 2 && c == '[')
          level.role = 1;
        if (depth > 0 && stack[depth - 1].role == 1 && c == '{')
          level.role = 2;
        if (role == 2)
          connect = false;  // a later "cmds" replaces an earlier one
        if (role == 1)
          ka_ms = kKeepAliveDefaultMs, have_ka = true;
        stack[depth++] = level;
        i_++;
        ws();
        // An empty container closes at once.
        if (i_ < t_.size && t_[i_] == (c == '{' ? '}' : ']')) {
          i_++;
          depth--;
          expect_value = false;
          after_value = true;
          if (depth == 0)
            break;
          continue;
        }
        if (c == '{') {
          expect_value = false;  // a key comes next
          after_value = false;
          continue;
        }
        expect_value = true;
        continue;
      }
      if (c == '"') {
        char text[48];
        size_t len = 0;
        bool fits = true;
        if (!string(text, sizeof(text), &len, &fits))
          return out;
        if (role == 1) {
          Decimal d;
          have_ka = true;
          ka_ms = fits && parse_decimal(ByteView(reinterpret_cast<const uint8_t *>(text), len), true, &d)
                      ? interval_of(d)
                      : kKeepAliveDefaultMs;
        }
        if (role == 2)
          connect = false;
        if (role == 3)
          stack[depth - 1].name_connect = fits && len == 7 && std::memcmp(text, "connect", 7) == 0;
      } else if (literal("true") || literal("false") || literal("null") || literal("NaN") || literal("Infinity") ||
                 literal("-Infinity")) {
        if (role == 1)
          have_ka = true, ka_ms = kKeepAliveDefaultMs;
        if (role == 2)
          connect = false;
        if (role == 3)
          stack[depth - 1].name_connect = false;
      } else if (c == '-' || is_digit(c)) {
        size_t start = i_;
        while (i_ < t_.size && (is_digit(t_[i_]) || t_[i_] == '-' || t_[i_] == '+' || t_[i_] == '.' || t_[i_] == 'e' ||
                                t_[i_] == 'E'))
          i_++;
        Decimal d;
        if (!parse_decimal(ByteView(t_.data + start, i_ - start), false, &d))
          return out;
        if (role == 1)
          have_ka = true, ka_ms = interval_of(d);
        if (role == 2)
          connect = false;
        if (role == 3)
          stack[depth - 1].name_connect = false;
      } else {
        return out;
      }
      expect_value = false;
      after_value = true;
      continue;
    }
    if (depth == 0)
      return out;
    Level &top = stack[depth - 1];
    if (i_ >= t_.size)
      return out;
    const uint8_t c = t_[i_];
    if (after_value) {
      if (c == ',') {
        i_++;
        after_value = false;
        expect_value = top.kind == Kind::kArray;
        continue;
      }
      if (c == (top.kind == Kind::kObject ? '}' : ']')) {
        i_++;
        if (top.role == 2 && top.name_connect)
          connect = true;
        depth--;
        if (depth == 0)
          break;
        after_value = true;
        continue;
      }
      return out;
    }
    // A key, its colon, then a value.
    if (top.kind != Kind::kObject || c != '"')
      return out;
    char key[16];
    size_t len = 0;
    bool fits = true;
    if (!string(key, sizeof(key), &len, &fits))
      return out;
    ws();
    if (i_ >= t_.size || t_[i_] != ':')
      return out;
    i_++;
    const bool is = fits;
    if (depth == 1 && is && len == 7 && std::memcmp(key, "ka_time", 7) == 0)
      pending = 1;
    else if (depth == 1 && is && len == 4 && std::memcmp(key, "cmds", 4) == 0)
      pending = 2;
    else if (top.role == 2 && is && len == 4 && std::memcmp(key, "name", 4) == 0)
      pending = 3;
    expect_value = true;
  }
  ws();
  if (i_ != t_.size)
    return out;  // text after the value
  out.ok = true;
  out.interval_ms = have_ka ? ka_ms : kKeepAliveDefaultMs;
  out.connect = connect;
  return out;
}

}  // namespace

// ---------------------------------------------------------------------------- URL and requests

Result<HttpUrl> http_parse_url(const char *url) {
  HttpUrl out;
  const char *sep = std::strstr(url, "://");
  const char *rest = url;
  if (sep != nullptr) {
    out.tls = (sep - url == 5) && (std::strncmp(url, "https", 5) == 0 || std::strncmp(url, "HTTPS", 5) == 0);
    rest = sep + 3;
  }
  size_t net_len = std::strcspn(rest, "/?#");
  const char *path = rest + net_len;
  // The host and port: after any user part, a bracketed or a plain host.
  const char *host = rest;
  for (size_t k = 0; k < net_len; k++) {
    if (rest[k] == '@')
      host = rest + k + 1;
  }
  const size_t host_part = static_cast<size_t>(rest + net_len - host);
  size_t name_from = 0, name_len = 0, port_at = host_part;
  if (host_part > 0 && host[0] == '[') {
    const char *close = static_cast<const char *>(std::memchr(host, ']', host_part));
    if (close == nullptr)
      return Status::kBadArgument;
    name_from = 1;
    name_len = static_cast<size_t>(close - host) - 1;
    port_at = static_cast<size_t>(close - host) + 1;
  } else {
    const char *colon = static_cast<const char *>(std::memchr(host, ':', host_part));
    name_len = colon == nullptr ? host_part : static_cast<size_t>(colon - host);
    port_at = name_len;
  }
  if (name_len + 1 > sizeof(out.host))
    return Status::kOverflow;
  for (size_t k = 0; k < name_len; k++)
    out.host[k] = static_cast<char>(lower(static_cast<uint8_t>(host[name_from + k])));
  out.host[name_len] = '\0';
  bool has_port = false;
  int64_t port = 0;
  if (port_at < host_part && host[port_at] == ':') {
    const ByteView digits(reinterpret_cast<const uint8_t *>(host + port_at + 1), host_part - port_at - 1);
    if (digits.size > 0) {
      for (size_t k = 0; k < digits.size; k++) {
        if (!is_digit(digits[k]))
          return Status::kBadArgument;
        port = port * 10 + (digits[k] - '0');
        if (port > 65535)
          return Status::kBadArgument;
      }
      has_port = true;
    }
  }
  out.port = static_cast<uint16_t>(has_port ? port : (out.tls ? 443 : 80));
  // The request target: the path or "/", then the query. The fragment is not sent.
  const size_t path_len = std::strcspn(path, "?#");
  ByteWriter target(reinterpret_cast<uint8_t *>(out.target), sizeof(out.target) - 1);
  if (path_len == 0)
    target.put('/');
  else
    target.text(path, path_len);
  if (path[path_len] == '?') {
    const char *query = path + path_len + 1;
    const size_t query_len = std::strcspn(query, "#");
    if (query_len > 0) {
      target.put('?');
      target.text(query, query_len);
    }
  }
  if (target.failed())
    return Status::kOverflow;
  out.target[target.size()] = '\0';
  ByteWriter hh(reinterpret_cast<uint8_t *>(out.host_header), sizeof(out.host_header) - 1);
  const bool v6 = std::strchr(out.host, ':') != nullptr;
  if (v6)
    hh.put('[');
  hh.text(out.host);
  if (v6)
    hh.put(']');
  if (has_port) {
    hh.put(':');
    hh.decimal(static_cast<uint64_t>(port));
  }
  if (hh.failed())
    return Status::kOverflow;
  out.host_header[hh.size()] = '\0';
  return out;
}

Result<size_t> keepalive_body(const char *panel_id, ByteView random32, uint8_t *out, size_t cap) {
  char upper[64];
  const size_t n = std::strlen(panel_id);
  if (n + 1 > sizeof(upper))
    return Status::kBadArgument;
  for (size_t k = 0; k <= n; k++) {
    const char c = panel_id[k];
    upper[k] = c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
  }
  ByteWriter w(out, cap);
  w.text("{\"account\":\"000000\",\"hw_ver\":\"plink3_1\",\"iface\":\"eth0\",\"panel_id\":");
  put_json_string(w, upper);
  w.text(",\"sw_ver\":\"7.6.94.14\",\"token\":{\"value\":\"");
  put_base64(w, random32);
  w.text("\"},\"upgrade_status\":21,\"var_ver\":\"uk\",\"version\":3}");
  return w.result();
}

Result<size_t> keepalive_request(const HttpUrl &url, ByteView body, uint8_t *out, size_t cap) {
  return post(url, body, "Accept: */*\r\nContent-Type: application/x-www-form-urlencoded\r\n", out, cap);
}

Result<int64_t> film_camera_number(int64_t zone_bcd) {
  if ((zone_bcd >> 4) > 9 || (zone_bcd & 0x0F) > 9)
    return Status::kBadArgument;
  return zone_bcd;
}

Result<size_t> film_body(const char *serial, int64_t zone_bcd, int64_t index, int64_t count, ByteView data,
                         const char *file_type, const char *film_type, uint8_t *out, size_t cap) {
  const Result<int64_t> camera = film_camera_number(zone_bcd);
  if (!camera.ok() || !ascii_text(serial) || !ascii_text(file_type) || !ascii_text(film_type))
    return Status::kBadArgument;
  ByteWriter w(out, cap);
  w.text("version: 0\r\nserial: ");
  for (const char *p = serial; *p != '\0'; p++)
    w.put(static_cast<uint8_t>(*p >= 'a' && *p <= 'z' ? *p - 'a' + 'A' : *p));
  w.text("\r\ncamera: ");
  w.negative_decimal(camera.value);
  w.text("\r\ncameraTrigger: 0\r\nfilm: 0\r\nfile: 0\r\nindex: ");
  w.negative_decimal(index);
  w.text("\r\nframeNum: 0\r\nframeRate: 0\r\nfileType: ");
  w.text(file_type);
  w.text("\r\nfilmType: ");
  w.text(film_type);
  w.text("\r\nfilesCount: ");
  w.negative_decimal(count);
  w.text("\r\ndata: ");
  w.decimal(data.size);
  w.text("\r\n");
  w.put(data);
  w.text("\r\n");
  return w.result();
}

Result<size_t> film_request(const HttpUrl &url, ByteView body, uint8_t *out, size_t cap) {
  return post(url, body, "User-Agent: GPRS modem\r\nAccept: */*\r\nContent-Type: binary/octet-stream\r\n", out, cap);
}

// ---------------------------------------------------------------------------- replies

Result<HttpReply> http_parse_reply(ByteView raw, uint8_t *work, size_t cap) {
  const long sep = find_bytes(raw, text_view(kSep));
  if (sep < 0)
    return Status::kMalformed;
  const size_t head_len = static_cast<size_t>(sep) + 4;
  if (head_len > kHttpMaxReply)
    return Status::kMalformed;
  const ByteView head = raw.first(static_cast<size_t>(sep));
  // The status line: "HTTP/x" SP code [SP reason].
  const long eol = find_bytes(head, text_view("\r\n"));
  const ByteView status_line = eol < 0 ? head : head.first(static_cast<size_t>(eol));
  const long sp1 = find_byte(status_line, ' ');
  if (sp1 < 0 || status_line.size < 5 || std::memcmp(status_line.data, "HTTP/", 5) != 0)
    return Status::kMalformed;
  const long sp2 = find_byte(status_line, ' ', static_cast<size_t>(sp1) + 1);
  const size_t code_end = sp2 < 0 ? status_line.size : static_cast<size_t>(sp2);
  HttpReply reply;
  if (!py_int(ByteView(status_line.data + sp1 + 1, code_end - static_cast<size_t>(sp1) - 1), 10, text_space, &reply.status))
    return Status::kMalformed;
  // Headers: the last of each name wins.
  bool chunked = false, has_length = false;
  ByteView length_text;
  size_t at = eol < 0 ? head.size : static_cast<size_t>(eol) + 2;
  while (at <= head.size) {
    const long next = find_bytes(head, text_view("\r\n"), at);
    const size_t end = next < 0 ? head.size : static_cast<size_t>(next);
    const ByteView line(head.data + at, end - at);
    const long colon = find_byte(line, ':');
    if (colon >= 0) {
      const ByteView key = strip(line.first(static_cast<size_t>(colon)), text_space);
      const ByteView value = strip(line.skip(static_cast<size_t>(colon) + 1), text_space);
      if (equals_lower(key, "transfer-encoding"))
        chunked = contains_lower(value, "chunked");
      else if (equals_lower(key, "content-length")) {
        has_length = true;
        length_text = value;
      }
    }
    if (next < 0)
      break;
    at = end + 2;
  }
  size_t pos = head_len;
  if (chunked) {
    size_t total = 0;
    for (;;) {
      const long line_end = find_bytes(raw, text_view("\r\n"), pos);
      if (line_end < 0 || static_cast<size_t>(line_end) + 2 - pos > kHttpMaxReply)
        return Status::kMalformed;
      ByteView size_text(raw.data + pos, static_cast<size_t>(line_end) - pos);
      const long semi = find_byte(size_text, ';');
      if (semi >= 0)
        size_text = size_text.first(static_cast<size_t>(semi));
      size_text = strip(size_text, ascii_space);
      int64_t size = 0;
      if (size_text.size > 0 && !py_int(size_text, 16, ascii_space, &size))
        return Status::kMalformed;
      pos = static_cast<size_t>(line_end) + 2;
      if (size == 0)
        break;
      if (size < 0 || total + static_cast<uint64_t>(size) > kHttpMaxReply)
        return Status::kMalformed;
      const size_t n = static_cast<size_t>(size);
      if (raw.size - pos < n + 2)
        return Status::kMalformed;
      if (total + n > cap)
        return Status::kOverflow;
      std::memcpy(work + total, raw.data + pos, n);
      total += n;
      pos += n + 2;
    }
    reply.body = ByteView(work, total);
    return reply;
  }
  if (has_length) {
    int64_t length = 0;
    if (!py_int(length_text, 10, text_space, &length) || length < 0 || length > static_cast<int64_t>(kHttpMaxReply))
      return Status::kMalformed;
    if (raw.size - pos < static_cast<size_t>(length))
      return Status::kMalformed;
    reply.body = ByteView(raw.data + pos, static_cast<size_t>(length));
    return reply;
  }
  const size_t rest = raw.size - pos;
  reply.body = ByteView(raw.data + pos, rest < kHttpMaxReply ? rest : kHttpMaxReply);
  return reply;
}

UpdateReply keepalive_parse_reply(ByteView json) { return UpdateJson(json).run(); }

UpdateReply keepalive_poll_result(ByteView raw_reply, uint8_t *work, size_t cap) {
  const Result<HttpReply> reply = http_parse_reply(raw_reply, work, cap);
  if (!reply.ok() || reply.value.status != 200)
    return UpdateReply();
  return keepalive_parse_reply(reply.value.body);
}

FilmReply film_parse_reply(ByteView raw_reply, uint8_t *work, size_t cap) {
  FilmReply out;
  const Result<HttpReply> reply = http_parse_reply(raw_reply, work, cap);
  if (!reply.ok() || reply.value.status != 200)
    return out;
  out.ok = true;
  out.text = strip(reply.value.body, text_space);
  const long space = find_byte(out.text, ' ');
  const ByteView first = space < 0 ? out.text : out.text.first(static_cast<size_t>(space));
  out.fatal = first.size == 1 && (first[0] == '4' || first[0] == '5' || first[0] == '6');
  out.stored = out.text.equals(text_view("0 OK"));
  return out;
}

}  // namespace vcore
