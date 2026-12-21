// Mirrors the reference tree's pl31 dc09 module.
#include "vc_dc09.h"

#include <cstring>

#include "vc_codec.h"

namespace vcore {

namespace {

constexpr uint8_t kPadEnd = '|';

bool py_space(uint8_t c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }
// What Python's str.split() treats as white space, as far as ASCII goes.
bool str_space(uint8_t c) { return py_space(c) || (c >= 0x1C && c <= 0x1F); }

bool pad_forbidden(uint8_t c) { return c == '|' || c == '[' || c == ']'; }

// Days from 1970-01-01 to a civil date, and back (proleptic Gregorian calendar).
int64_t days_from_civil(int64_t y, unsigned m, unsigned d) {
  y -= m <= 2 ? 1 : 0;
  const int64_t era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? static_cast<unsigned>(-3) : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

void civil_from_days(int64_t z, int64_t *y, unsigned *m, unsigned *d) {
  z += 719468;
  const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = static_cast<unsigned>(z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  *d = doy - (153 * mp + 2) / 5 + 1;
  *m = mp < 10 ? mp + 3 : mp - 9;
  *y = static_cast<int64_t>(yoe) + era * 400 + (*m <= 2 ? 1 : 0);
}

unsigned days_in_month(int64_t y, unsigned m) {
  static const unsigned kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
  return m == 2 && leap ? 29 : kDays[m - 1];
}

unsigned two(ByteView t, size_t at) { return static_cast<unsigned>((t[at] - '0') * 10 + (t[at + 1] - '0')); }

}  // namespace

Dc09KeyProblem dc09_key_problem(const char *text) {
  size_t digits = 0;
  bool hex = true;
  for (const char *p = text == nullptr ? "" : text; *p != '\0'; p++) {
    const uint8_t c = static_cast<uint8_t>(*p);
    if (str_space(c))
      continue;
    digits++;
    if (hex_value(c) < 0)
      hex = false;
  }
  if (digits == 0)
    return Dc09KeyProblem::kMissing;
  if (!hex)
    return Dc09KeyProblem::kNotHex;
  if (digits != 32 && digits != 48 && digits != 64)
    return Dc09KeyProblem::kWrongLength;
  return Dc09KeyProblem::kNone;
}

Result<size_t> dc09_parse_key(const char *text, uint8_t *out, size_t cap) {
  if (dc09_key_problem(text) != Dc09KeyProblem::kNone)
    return Status::kBadArgument;
  size_t count = 0;
  int high = -1;
  for (const char *p = text; *p != '\0'; p++) {
    const uint8_t c = static_cast<uint8_t>(*p);
    if (str_space(c))
      continue;
    if (high < 0) {
      high = hex_value(c);
      continue;
    }
    if (count >= cap)
      return Status::kOverflow;
    out[count++] = static_cast<uint8_t>(high << 4 | hex_value(c));
    high = -1;
  }
  return count;
}

Status dc09_format_stamp(int64_t unix_s, char out[kDc09StampLen + 1]) {
  const int64_t day = unix_s >= 0 ? unix_s / 86400 : -((-unix_s + 86399) / 86400);
  const int64_t secs = unix_s - day * 86400;
  int64_t y = 0;
  unsigned m = 0, d = 0;
  civil_from_days(day, &y, &m, &d);
  if (y < 1 || y > 9999)
    return Status::kBadArgument;
  ByteWriter w(reinterpret_cast<uint8_t *>(out), kDc09StampLen);
  w.put('_');
  w.decimal(static_cast<uint64_t>(secs / 3600), 2);
  w.put(':');
  w.decimal(static_cast<uint64_t>(secs / 60 % 60), 2);
  w.put(':');
  w.decimal(static_cast<uint64_t>(secs % 60), 2);
  w.put(',');
  w.decimal(m, 2);
  w.put('-');
  w.decimal(d, 2);
  w.put('-');
  w.decimal(static_cast<uint64_t>(y), 4);
  out[kDc09StampLen] = '\0';
  return w.failed() ? Status::kOverflow : Status::kOk;
}

Result<int64_t> dc09_parse_stamp(ByteView t) {
  // _HH:MM:SS,MM-DD-YYYY, ASCII digits only.
  static const char kShape[] = "_dd:dd:dd,dd-dd-dddd";
  if (t.size != kDc09StampLen)
    return Status::kMalformed;
  for (size_t i = 0; i < kDc09StampLen; i++) {
    if (kShape[i] == 'd' ? !is_digit(t[i]) : t[i] != static_cast<uint8_t>(kShape[i]))
      return Status::kMalformed;
  }
  const unsigned hh = two(t, 1), mi = two(t, 4), ss = two(t, 7), mo = two(t, 10), dd = two(t, 13);
  const int64_t yyyy = two(t, 16) * 100 + two(t, 18);
  if (yyyy < 1 || mo < 1 || mo > 12 || dd < 1 || dd > days_in_month(yyyy, mo) || hh > 23 || mi > 59 || ss > 59)
    return Status::kMalformed;
  return days_from_civil(yyyy, mo, dd) * 86400 + hh * 3600 + mi * 60 + ss;
}

bool dc09_skew_ok(int64_t stamp_s, int64_t now_s) {
  const int64_t diff = stamp_s - now_s;
  return diff >= -kDc09SkewBehindS && diff <= kDc09SkewAheadS;
}

size_t dc09_pad_length(int64_t region_len) {
  const int64_t r = ((-(region_len % 16)) % 16 + 16) % 16;
  return r == 0 ? kAesBlock : static_cast<size_t>(r);
}

void dc09_make_pad(size_t count, Random &random, uint8_t *out) {
  size_t have = 0;
  while (have < count) {
    const uint8_t b = static_cast<uint8_t>(random.next_u32() & 0xFFu);
    if (!pad_forbidden(b))
      out[have++] = b;
  }
}

Result<size_t> dc09_seal(AesCbc &cipher, ByteView data, ByteView stamp, Random &random, bool upper, uint8_t *out,
                         size_t cap) {
  if (stamp.size != kDc09StampLen)
    return Status::kBadArgument;
  const size_t region = 1 + data.size + 1 + kDc09StampLen;
  const size_t pad = dc09_pad_length(static_cast<int64_t>(region));
  const size_t plain_size = pad + region;
  // The plain text is built in the second half of `out` and the hex is written over the
  // whole of it afterwards, from the front: each block is encrypted before its text lands.
  if (plain_size * 2 > cap)
    return Status::kOverflow;
  uint8_t *plain = out + plain_size;
  dc09_make_pad(pad, random, plain);
  ByteWriter w(plain + pad, region);
  w.put(kPadEnd);
  w.put(data);
  w.put(']');
  w.put(stamp);
  if (cipher.encrypt(ByteView(plain, plain_size), plain) != Status::kOk)
    return Status::kBadArgument;
  ByteWriter text(out, cap);
  for (size_t i = 0; i < plain_size; i++) {
    const uint8_t byte = plain[i];  // read before the text can reach it: text index 2i < plain_size + i
    text.hex(ByteView(&byte, 1), upper);
  }
  return text.result();
}

Status dc09_unseal(AesCbc &cipher, ByteView text, uint8_t *work, size_t cap, ByteView *data, ByteView *stamp) {
  size_t from = 0, to = text.size;
  while (from < to && py_space(text[from]))
    from++;
  while (to > from && py_space(text[to - 1]))
    to--;
  if (to == from || (to - from) % 2 != 0)
    return Status::kNoDecrypt;
  size_t size = 0;
  for (size_t i = from; i < to;) {
    if (py_space(text[i])) {
      i++;
      continue;
    }
    if (i + 1 >= to)
      return Status::kNoDecrypt;
    const int high = hex_value(text[i]), low = hex_value(text[i + 1]);
    if (high < 0 || low < 0)
      return Status::kNoDecrypt;
    if (size >= cap)
      return Status::kOverflow;
    work[size++] = static_cast<uint8_t>(high << 4 | low);
    i += 2;
  }
  if (size % kAesBlock != 0)
    return Status::kNoDecrypt;
  if (cipher.decrypt(ByteView(work, size), work) != Status::kOk)
    return Status::kNoDecrypt;
  if (size < kDc09StampLen + 1)
    return Status::kNoDecrypt;
  const ByteView found(work + size - kDc09StampLen, kDc09StampLen);
  if (!dc09_parse_stamp(found).ok() || work[size - kDc09StampLen - 1] != ']')
    return Status::kNoDecrypt;
  const ByteView body(work, size - kDc09StampLen - 1);
  const long bar = find_byte(body, kPadEnd);
  *data = bar >= 0 ? body.skip(static_cast<size_t>(bar) + 1) : ByteView();
  *stamp = found;
  return Status::kOk;
}

}  // namespace vcore
