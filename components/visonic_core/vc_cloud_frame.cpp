// Mirrors the reference tree's pl31 codec.
#include "vc_cloud_frame.h"

#include <cstring>

#include "vc_aes.h"
#include "vc_dc09.h"

namespace vcore {

namespace {

constexpr uint16_t make_crc_entry(unsigned i) {
  unsigned crc = i;
  for (int bit = 0; bit < 8; bit++)
    crc = (crc & 1u) != 0 ? (crc >> 1) ^ 0xA001u : crc >> 1;
  return static_cast<uint16_t>(crc);
}

struct CrcTable {
  uint16_t v[256];
};
constexpr CrcTable make_crc_table() {
  CrcTable t{};
  for (unsigned i = 0; i < 256; i++)
    t.v[i] = make_crc_entry(i);
  return t;
}
constexpr CrcTable kCrc = make_crc_table();

bool all_hex(ByteView text) {
  for (size_t i = 0; i < text.size; i++) {
    if (hex_value(text[i]) < 0)
      return false;
  }
  return true;
}

unsigned hex4(const uint8_t *p) {
  unsigned value = 0;
  for (int i = 0; i < 4; i++)
    value = value * 16 + static_cast<unsigned>(hex_value(p[i]));
  return value;
}

bool ascii(const char *text) {
  for (const char *p = text; *p != '\0'; p++) {
    if (static_cast<uint8_t>(*p) > 0x7F)
      return false;
  }
  return true;
}

// The span every frame shares: "TYPE"ID[Rr]Lacct#panel[  (the type already carries any '*').
void put_span_head(ByteWriter &w, const char *type, bool star, int64_t msg_id, const char *account, const char *panel_id,
                   const char *receiver) {
  w.put('"');
  if (star)
    w.put('*');
  w.text(type);
  w.put('"');
  // Python's {:04d}: at least four characters, the sign counted among them.
  if (msg_id < 0) {
    w.put('-');
    w.decimal(static_cast<uint64_t>(-(msg_id + 1)) + 1u, 3);
  } else {
    w.decimal(static_cast<uint64_t>(msg_id), 4);
  }
  if (receiver != nullptr) {
    w.put('R');
    w.text(receiver);
  }
  w.put('L');
  w.text(account);
  w.put('#');
  w.text(panel_id);
  w.put('[');
}

// Wrap a span of `length` bytes already written at out + 9: the start byte, CRC and length,
// and the end byte.
Result<size_t> wrap(uint8_t *out, size_t cap, size_t length) {
  const uint16_t crc = crc16_arc(ByteView(out + kCloudHeader, length));
  // A length over 0xFFFF prints with more than four digits and would not fit the nine bytes
  // reserved in front: refuse it (the reader takes at most 0x400).
  if (length > 0xFFFF || kCloudHeader + length + 1 > cap)
    return Status::kOverflow;
  ByteWriter head(out, kCloudHeader);
  head.put(kCloudStart);
  head.hex16(crc, true);
  head.hex16(static_cast<uint16_t>(length), true);
  out[kCloudHeader + length] = kCloudEnd;
  return kCloudHeader + length + 1;
}

}  // namespace

uint16_t crc16_arc(ByteView data) {
  uint16_t crc = 0;
  for (size_t i = 0; i < data.size; i++)
    crc = static_cast<uint16_t>((crc >> 8) ^ kCrc.v[(crc ^ data.data[i]) & 0xFFu]);
  return crc;
}

int64_t cloud_next_msg_id(int64_t msg_id) { return msg_id >= kCloudMaxMsgId ? 1 : msg_id + 1; }

bool cloud_msg_id_ahead(int64_t a, int64_t b) {
  int64_t diff = (a - b) % kCloudMaxMsgId;
  if (diff < 0)
    diff += kCloudMaxMsgId;
  return diff > 0 && diff < kCloudMaxMsgId / 2;
}

Result<size_t> cloud_build(const char *type, int64_t msg_id, const char *account, const char *panel_id, ByteView payload,
                           const char *receiver, uint8_t *out, size_t cap) {
  if (std::strncmp(type, "VIS-", 4) != 0 || !ascii(type) || !ascii(account) || !ascii(panel_id) ||
      (receiver != nullptr && !ascii(receiver)))
    return Status::kBadArgument;
  if (cap < kCloudHeader + 1)
    return Status::kOverflow;
  ByteWriter span(out + kCloudHeader, cap - kCloudHeader - 1);
  put_span_head(span, type, false, msg_id, account, panel_id, receiver);
  span.put(payload);
  span.put(']');
  if (span.failed())
    return Status::kOverflow;
  return wrap(out, cap, span.size());
}

Result<size_t> cloud_build_sealed(const char *type, int64_t msg_id, const char *account, const char *panel_id,
                                  ByteView payload, AesCbc &cipher, ByteView timestamp, const char *receiver,
                                  Random &random, bool upper, uint8_t *out, size_t cap) {
  if (!ascii(type) || !ascii(account) || !ascii(panel_id) || (receiver != nullptr && !ascii(receiver)))
    return Status::kBadArgument;
  if (cap < kCloudHeader + 1)
    return Status::kOverflow;
  ByteWriter span(out + kCloudHeader, cap - kCloudHeader - 1);
  put_span_head(span, type, true, msg_id, account, panel_id, receiver);
  if (span.failed())
    return Status::kOverflow;
  const size_t head = span.size();
  const Result<size_t> sealed = dc09_seal(cipher, payload, timestamp, random, upper, out + kCloudHeader + head,
                                          cap - kCloudHeader - 1 - head);
  if (!sealed.ok())
    return sealed.status;
  return wrap(out, cap, head + sealed.value);
}

bool CloudFrame::type_is(const char *text) const { return type.equals(text_view(text)); }

CloudFrame cloud_parse(ByteView raw) {
  CloudFrame f;
  if (raw.size < kCloudHeader + 2 || raw[0] != kCloudStart || raw[raw.size - 1] != kCloudEnd) {
    f.why = CloudWhy::kDelimiters;
    return f;
  }
  if (!all_hex(ByteView(raw.data + 1, 4)) || !all_hex(ByteView(raw.data + 5, 4))) {
    f.why = CloudWhy::kHeader;
    return f;
  }
  const unsigned crc = hex4(raw.data + 1);
  const unsigned length = hex4(raw.data + 5);
  const ByteView span(raw.data + kCloudHeader, raw.size - kCloudHeader - 1);
  if (span.size != length) {
    f.why = CloudWhy::kLen;
    return f;
  }
  if (crc16_arc(span) != crc) {
    f.why = CloudWhy::kCrc;
    return f;
  }
  if (span.size == 0 || span[0] != '"') {
    f.why = CloudWhy::kNoType;
    return f;
  }
  const long q = find_byte(span, '"', 1);
  if (q < 0) {
    f.why = CloudWhy::kTypeUnterminated;
    return f;
  }
  const size_t qe = static_cast<size_t>(q);
  f.type = ByteView(span.data + 1, qe - 1);
  const long ib = find_byte(span, '[', qe);
  if (ib < 0) {
    f.why = CloudWhy::kNoBracket;
    return f;
  }
  if (qe + 5 > span.size || !is_digit(span[qe + 1]) || !is_digit(span[qe + 2]) || !is_digit(span[qe + 3]) ||
      !is_digit(span[qe + 4])) {
    f.why = CloudWhy::kMsgId;
    return f;
  }
  f.msg_id = (span[qe + 1] - '0') * 1000 + (span[qe + 2] - '0') * 100 + (span[qe + 3] - '0') * 10 + (span[qe + 4] - '0');
  const size_t ibe = static_cast<size_t>(ib);
  f.header = ibe > qe + 5 ? ByteView(span.data + qe + 5, ibe - qe - 5) : ByteView();
  // ^(?:R[^L#]*)?(?:L(?P<account>[^#]*))?(?:#(?P<panel>.*))?$ , greedy, as Python's re reads it.
  {
    const ByteView h = f.header;
    size_t p = 0;
    if (p < h.size && h[p] == 'R') {
      p++;
      while (p < h.size && h[p] != 'L' && h[p] != '#')
        p++;
    }
    bool has_account = false, has_panel = false;
    ByteView account, panel;
    if (p < h.size && h[p] == 'L') {
      const size_t from = ++p;
      while (p < h.size && h[p] != '#')
        p++;
      has_account = true;
      account = ByteView(h.data + from, p - from);
    }
    if (p < h.size && h[p] == '#') {
      const size_t from = ++p;
      while (p < h.size && h[p] != '\n')
        p++;
      has_panel = true;
      panel = ByteView(h.data + from, p - from);
    }
    // '$' is the end, or just before a newline that ends the text.
    const bool matched = p == h.size || (p + 1 == h.size && h[p] == '\n');
    if (matched) {
      f.has_account = has_account;
      f.account = account;
      f.has_panel_id = has_panel;
      f.panel_id = panel;
    }
  }
  const ByteView body = span.skip(ibe + 1);
  if (f.type.size >= 4 && std::memcmp(f.type.data, "VIS-", 4) == 0) {
    if (body.size == 0 || body[body.size - 1] != ']') {
      f.why = CloudWhy::kVisUnclosed;
      return f;
    }
    f.payload = body.first(body.size - 1);
  } else if (body.size > 0 && body[0] == ']') {
    f.payload = ByteView();
    f.trailer = body.skip(1);
  } else if (body.size > 0 && body[body.size - 1] == ']') {
    f.payload = body.first(body.size - 1);
  } else {
    f.payload = body;
  }
  return f;
}

Status cloud_unseal(const CloudFrame &frame, AesCbc &cipher, uint8_t *work, size_t cap, CloudFrame *out) {
  if (!frame.ok() || frame.type.size == 0 || frame.type[0] != '*')
    return Status::kNoDecrypt;
  ByteView data, stamp;
  const Status opened = dc09_unseal(cipher, frame.payload, work, cap, &data, &stamp);
  if (opened != Status::kOk)
    return opened;
  *out = frame;
  out->type = frame.type.skip(1);
  out->payload = data;
  out->trailer = stamp;
  return Status::kOk;
}

// ---------------------------------------------------------------------------- the reader

void CloudReader::drop(size_t count) {
  if (count > size_)
    count = size_;
  dropped_ += count;
  if (count < size_)
    std::memmove(buf_, buf_ + count, size_ - count);
  size_ -= count;
}

size_t CloudReader::header_len(size_t at) const {
  if (buf_[at] != kCloudStart || size_ < at + kCloudHeader + 1)
    return 0;
  if (buf_[at + kCloudHeader] != '"')
    return 0;
  if (!all_hex(ByteView(buf_ + at + 1, 4)) || !all_hex(ByteView(buf_ + at + 5, 4)))
    return 0;
  const size_t length = hex4(buf_ + at + 5);
  if (length < 2 || length > kCloudMaxLen || kCloudHeader + 1 + length > max_)
    return 0;
  return kCloudHeader + 1 + length;
}

long CloudReader::complete_frame_after(size_t start) const {
  const ByteView all(buf_, size_);
  for (long i = find_byte(all, kCloudStart, start); i >= 0; i = find_byte(all, kCloudStart, static_cast<size_t>(i) + 1)) {
    const size_t at = static_cast<size_t>(i);
    const size_t total = header_len(at);
    if (total != 0 && size_ >= at + total && cloud_parse(ByteView(buf_ + at, total)).ok())
      return i;
  }
  return -1;
}

Result<size_t> CloudReader::feed(ByteView chunk, FrameSink &sink) {
  if (chunk.size > cap_ - size_)
    return Status::kOverflow;
  if (chunk.size > 0)
    std::memcpy(buf_ + size_, chunk.data, chunk.size);
  size_ += chunk.size;
  size_t frames = 0;
  while (size_ > 0) {
    const long start = find_byte(ByteView(buf_, size_), kCloudStart);
    if (start < 0) {
      drop(size_);
      break;
    }
    drop(static_cast<size_t>(start));
    if (size_ < kCloudHeader + 1)
      break;
    const size_t total = header_len(0);
    if (total == 0) {
      drop(1);
      continue;
    }
    if (size_ < total) {
      const long later = complete_frame_after(1);
      if (later < 0)
        break;
      drop(static_cast<size_t>(later));
      continue;
    }
    if (!cloud_parse(ByteView(buf_, total)).ok()) {
      drop(1);
      continue;
    }
    sink.on_frame(ByteView(buf_, total));
    frames++;
    std::memmove(buf_, buf_ + total, size_ - total);
    size_ -= total;
  }
  if (size_ > max_)
    drop(size_ - max_);
  return frames;
}

}  // namespace vcore
