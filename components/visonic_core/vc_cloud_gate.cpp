// Mirrors the reference tree's pl31 arbiter and session modules.
#include "vc_cloud_gate.h"

#include <cstring>

#include "vc_map.h"
#include "vc_panel_frame.h"
#include "vc_panel_reader.h"

namespace vcore {

namespace {

constexpr uint8_t kB0 = 0xB0;
constexpr uint8_t kAskList = 0x17;
constexpr uint8_t kInvalidCommand = 0x06;
constexpr uint8_t kSettings = 0x35;
constexpr uint8_t kTable = 0x42;
constexpr uint8_t kAccessDenied = 0x08;

const uint8_t kAckPlain[] = {0x0D, 0x02, 0xFD, 0x0A};
const uint8_t kAckPowerlink[] = {0x0D, 0x02, 0x43, 0xBA, 0x0A};

bool in(uint8_t cls, const uint8_t *set, size_t count) {
  for (size_t i = 0; i < count; i++) {
    if (set[i] == cls)
      return true;
  }
  return false;
}

const uint8_t kNeverForward[] = {0x02, 0xAB, 0x25, 0x33, 0x3C, 0x3F, 0xC0, 0xE0, 0xE1, 0xF1, 0xF4};
const uint8_t kDownloadTypes[] = {0x25, 0x33, 0x3C, 0x3F};
const uint8_t kNoHostAck[] = {0x02, 0x0B, 0xC0, 0xE1, 0xF4};
const uint8_t kDownloadRequests[] = {0x09, 0x0A, 0x0B, 0x0F, 0x24, 0x3E};
const uint8_t kNoReplyRequests[] = {0x0A, 0x0B, 0x0F, 0x24};

// What a B0 frame's length byte covers, or nothing when the frame is short.
bool b0_data(ByteView frame, ByteView *data) {
  if (frame.size < 6 || frame.size < 5u + frame[4])
    return false;
  *data = ByteView(frame.data + 5, frame[4]);
  return true;
}

void add_sorted(B0Items *items, uint16_t value) {
  size_t at = 0;
  while (at < items->count && items->items[at] < value)
    at++;
  if (at < items->count && items->items[at] == value)
    return;
  if (items->count >= sizeof(items->items) / sizeof(items->items[0]))
    return;
  for (size_t i = items->count; i > at; i--)
    items->items[i] = items->items[i - 1];
  items->items[at] = value;
  items->count++;
}

uint16_t u16_at(ByteView bytes, size_t at) { return static_cast<uint16_t>(bytes[at] | bytes[at + 1] << 8); }

bool b0_reply_matches(ByteView request, ByteView frame) {
  const uint8_t req_cmd = request[3], cmd = frame[3];
  if (cmd == kInvalidCommand)
    return true;
  const B0Items asked = b0_request_items(request);
  ByteView records[64];
  size_t count = 0;
  const bool have_records = b0_reply_records(frame, records, 64, &count);
  if (cmd == kSettings) {
    // A settings reply goes up only for an index the cloud listed. Several hold codes.
    if (!have_records)
      return false;
    for (size_t i = 0; i < count; i++) {
      if (records[i].size < 2)
        return false;
    }
    if (req_cmd == kSettings && asked.shape != B0Shape::kNone) {
      for (size_t i = 0; i < count; i++) {
        if (!asked.contains(u16_at(records[i], 0)))
          return false;
      }
      return true;
    }
    for (size_t i = 0; i < count; i++) {
      if (map_gate_index(u16_at(records[i], 0)))
        return false;
    }
  }
  if (req_cmd == kAskList)
    return asked.shape == B0Shape::kNone || asked.contains(cmd);
  if (cmd != req_cmd)
    return false;
  if (asked.shape == B0Shape::kNone || !have_records || req_cmd != kTable || frame[2] == 0x02)
    return true;
  for (size_t i = 0; i < count; i++) {
    if (records[i].size < 2)
      return false;
  }
  if (asked.shape == B0Shape::kTables) {
    for (size_t i = 0; i < count; i++) {
      if (!asked.contains(u16_at(records[i], 0)))
        return false;
    }
    return true;
  }
  const uint16_t table = asked.items[0], first = asked.items[1], last = asked.items[2];
  for (size_t i = 0; i < count; i++) {
    const ByteView r = records[i];
    if (u16_at(r, 0) != table)
      return false;
    if (r.size >= 14) {
      const uint32_t r_first = u16_at(r, 10), r_count = u16_at(r, 12);
      if (r_count != 0 && (r_first > last || r_first + r_count - 1 < first))
        return false;
    }
  }
  return true;
}

void set_label(CloudVerdict *v, const char *text, int first = -1, int second = -1, const char *tail = "") {
  ByteWriter w(reinterpret_cast<uint8_t *>(v->label), sizeof(v->label) - 1);
  w.text(text);
  const uint8_t bytes[2] = {static_cast<uint8_t>(first), static_cast<uint8_t>(second)};
  if (first >= 0) {
    w.put(' ');
    w.hex(ByteView(bytes, 1), false);
  }
  if (second >= 0) {
    w.put(' ');
    w.hex(ByteView(bytes + 1, 1), false);
  }
  w.text(tail);
  v->label[w.size()] = '\0';
}

bool starts_with(const char *text, const char *prefix) { return std::strncmp(text, prefix, std::strlen(prefix)) == 0; }

bool str_space(uint8_t c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f' || (c >= 0x1C && c <= 0x1F);
}

ByteView trim(ByteView text) {
  size_t from = 0, to = text.size;
  while (from < to && str_space(text[from]))
    from++;
  while (to > from && str_space(text[to - 1]))
    to--;
  return ByteView(text.data + from, to - from);
}

class LineCount : public PanelReadSink {
 public:
  explicit LineCount(ByteView want) : want_(want) {}
  void on_read(const PanelReadEvent &event) override {
    events_++;
    good_ = (event.what == PanelRead::kFrame || event.what == PanelRead::kUnknownFrame) && event.frame.equals(want_);
  }
  bool single() const { return events_ == 1 && good_; }

 private:
  ByteView want_;
  int events_ = 0;
  bool good_ = false;
};

}  // namespace

bool B0Items::contains(uint16_t value) const {
  for (size_t i = 0; i < count; i++) {
    if (items[i] == value)
      return true;
  }
  return false;
}

CloudVerdict cloud_classify(ByteView p) {
  CloudVerdict v;
  const size_t n = p.size;
  if (n < 4 || n > kPanelMaxFrame || p[0] != kPanelStart || p[n - 1] != kPanelEnd) {
    v.why = CloudRefusal::kNotFrame;
    return v;
  }
  const uint8_t cls = p[1];
  size_t expected = 0;
  CloudKind kind = CloudKind::kNone;
  if (cls == kB0 && n >= 6) {
    kind = p[2] == 0x01 ? CloudKind::kRead : (p[2] == 0x00 || p[2] == 0x04) ? CloudKind::kWrite : CloudKind::kNone;
    expected = 8u + p[4];
    set_label(&v, "b0", p[2], p[3]);
  } else if (cls == 0xA2) {
    kind = CloudKind::kRead;
    expected = 15;
    set_label(&v, "a2");
  } else if (cls == 0xAD && n >= 3 && p[2] == 0x0B) {
    kind = CloudKind::kRead;
    expected = 15;
    set_label(&v, "ad 0b");
  } else if (cls == 0xA1) {
    kind = CloudKind::kArm;
    expected = 15;
    set_label(&v, "a1");
  } else if (download_request_class(cls)) {
    kind = CloudKind::kDownload;
    expected = cls <= 0x1F ? 4 : 14;
    {
      ByteWriter w(reinterpret_cast<uint8_t *>(v.label), sizeof(v.label) - 1);
      w.hex(ByteView(&cls, 1), false);
      w.text(" (download)");
      v.label[w.size()] = '\0';
    }
  } else {
    v.why = CloudRefusal::kClass;
    return v;
  }
  if (kind == CloudKind::kNone) {
    v.why = CloudRefusal::kKind;
    return v;
  }
  if (n != expected) {
    v.why = CloudRefusal::kLength;
    return v;
  }
  if (!panel_frame_valid(p)) {
    v.why = CloudRefusal::kChecksum;
    return v;
  }
  if (!cloud_uplink_single(p)) {
    v.why = CloudRefusal::kNotSingle;
    return v;
  }
  // fixc (review 2, M3c and m4): a 3E carries its length in two bytes, low then high. It may
  // ask for 1 to kPanelMaxFrame - 7 bytes, what one 3F carries. A high byte, or a length of 0
  // (which reads as 256), is refused, so the code gate and the cache judge the whole length.
  // It comes after the checks above, which keep their reasons.
  if (cls == 0x3E && (p[5] != 0x00 || p[4] == 0x00 || p[4] > kPanelMaxFrame - 7)) {
    v.why = CloudRefusal::kLength;
    return v;
  }
  v.kind = kind;
  v.why = CloudRefusal::kAllowed;
  return v;
}

bool cloud_uplink_single(ByteView payload) { return UplinkReassembler::reads_as_one_frame(payload); }

bool cloud_line_single(ByteView payload) {
  uint8_t exact[kPanelMaxFrame + 2];
  if (payload.size < 4 || payload.size > kPanelMaxFrame)
    return false;
  std::memcpy(exact, payload.data, payload.size);
  exact[payload.size - 2] = panel_checksum(ByteView(payload.data + 1, payload.size - 3));
  const ByteView want(exact, payload.size);
  PanelReader reader;
  LineCount sink(want);
  reader.feed(want, 0, sink);
  return sink.single() && reader.pending() == 0;
}

B0Items b0_request_items(ByteView request) {
  B0Items out;
  ByteView data;
  if (!b0_data(request, &data) || data.size < 5 || data[1] != 0xFF || data[2] != 0x08)
    return out;
  const ByteView items(data.data + 5, data.size - 5 < data[4] ? data.size - 5 : data[4]);
  if (items.size != data[4] || items.size == 0)
    return out;
  const uint8_t cmd = request[3];
  if (cmd == kSettings) {
    if (items.size % 2 != 0)
      return out;
    out.shape = B0Shape::kIndexes;
    for (size_t i = 0; i + 1 < items.size; i += 2)
      add_sorted(&out, u16_at(items, i));
  } else if (cmd == kTable) {
    if (data[0] == 0x02 && items.size == 6) {
      out.shape = B0Shape::kRange;
      out.items[0] = u16_at(items, 0);
      out.items[1] = u16_at(items, 2);
      out.items[2] = u16_at(items, 4);
      out.count = 3;
    } else if (items.size % 2 == 0) {
      out.shape = B0Shape::kTables;
      for (size_t i = 0; i + 1 < items.size; i += 2)
        add_sorted(&out, u16_at(items, i));
    }
  } else if (cmd == kAskList) {
    out.shape = B0Shape::kSubs;
    for (size_t i = 0; i < items.size; i++)
      add_sorted(&out, items[i]);
  }
  return out;
}

bool b0_reply_records(ByteView frame, ByteView *payloads, size_t cap, size_t *count) {
  *count = 0;
  ByteView data;
  if (!b0_data(frame, &data))
    return false;
  size_t pos = 0;
  while (pos + 4 <= data.size) {
    const size_t stop = pos + 4 + data[pos + 3];
    if (stop > data.size)
      break;
    if (*count < cap)
      payloads[*count] = ByteView(data.data + pos + 4, stop - pos - 4);
    (*count)++;
    pos = stop;
  }
  return *count > 0;
}

bool cloud_is_reply(ByteView request, ByteView frame) {
  if (request.size < 2 || frame.size < 2)
    return false;
  const uint8_t req = request[1], cls = frame[1];
  if (cls == kAccessDenied)
    return true;
  if (req == 0xA2 || req == 0xA1)
    return cls == 0xA5;
  if (req == kB0) {
    if (cls != kB0 || frame.size < 4 || (frame[2] != 0x02 && frame[2] != 0x03) || request.size < 4)
      return false;
    return b0_reply_matches(request, frame);
  }
  if (req == 0xAD)
    return cls == 0xAD;
  if (req == 0x09 || req == 0x24)
    return cls == 0x3C;
  if (req == 0x3E)
    return cls == 0x3F && frame.size >= 5 && request.size >= 5 && std::memcmp(frame.data + 2, request.data + 2, 3) == 0;
  return false;
}

void f4_image_acks(uint8_t zone_bcd, uint8_t uid, uint8_t image_id, uint8_t first[13], uint8_t second[13]) {
  const uint8_t b07[9] = {0xF4, 0x07, 0x00, 0x01, 0x04, zone_bcd, uid, image_id, 0x00};
  const uint8_t b10[9] = {0xF4, 0x10, 0x00, 0x01, 0x04, 0x00, zone_bcd, uid, image_id};
  first[0] = second[0] = kPanelStart;
  std::memcpy(first + 1, b07, 9);
  std::memcpy(second + 1, b10, 9);
  f4_crc16(ByteView(b07, 9), first + 10);
  f4_crc16(ByteView(b10, 9), second + 10);
  first[12] = second[12] = kPanelEnd;
}

bool canonical_panel_ack(ByteView frame, ByteView *out) {
  if (frame.size < 4)
    return false;
  if (frame.equals(ByteView(kAckPlain, sizeof(kAckPlain))) || frame.equals(ByteView(kAckPowerlink, sizeof(kAckPowerlink))))
    *out = frame;
  else
    *out = frame.size == 5 ? ByteView(kAckPowerlink, sizeof(kAckPowerlink)) : ByteView(kAckPlain, sizeof(kAckPlain));
  return true;
}

bool never_forward_class(uint8_t cls) { return in(cls, kNeverForward, sizeof(kNeverForward)); }
bool download_class(uint8_t cls) { return in(cls, kDownloadTypes, sizeof(kDownloadTypes)); }
bool no_host_ack_class(uint8_t cls) { return in(cls, kNoHostAck, sizeof(kNoHostAck)); }
bool download_request_class(uint8_t cls) { return in(cls, kDownloadRequests, sizeof(kDownloadRequests)); }
bool no_reply_request_class(uint8_t cls) { return in(cls, kNoReplyRequests, sizeof(kNoReplyRequests)); }

ByteView synth_ack(ByteView payload) {
  if (payload.size > 1 && payload[1] >= 0x40)
    return ByteView(kAckPowerlink, sizeof(kAckPowerlink));
  return ByteView(kAckPlain, sizeof(kAckPlain));
}

bool is_disconnect(ByteView payload) {
  return payload.size >= 3 && payload[0] == 0x0D && payload[1] == 0xAD && payload[2] == 0x0A;
}

size_t parse_update_reply(ByteView text, UpdatePair *pairs, size_t cap) {
  const ByteView all = trim(text);
  size_t count = 0;
  size_t from = 0;
  while (from <= all.size) {
    long amp = find_byte(all, '&', from);
    const size_t end = amp < 0 ? all.size : static_cast<size_t>(amp);
    const ByteView part(all.data + from, end - from);
    const long eq = find_byte(part, '=');
    if (eq >= 0) {
      const ByteView key = trim(part.first(static_cast<size_t>(eq)));
      const ByteView value = trim(part.skip(static_cast<size_t>(eq) + 1));
      if (key.size > 0) {
        size_t at = 0;
        while (at < count && !pairs[at].key.equals(key))
          at++;
        if (at < count) {
          pairs[at].value = value;  // a repeated key keeps its first place
        } else if (count < cap) {
          pairs[count++] = UpdatePair{key, value};
        }
      }
    }
    if (amp < 0)
      break;
    from = end + 1;
  }
  return count;
}

int64_t backoff_base_ms(int64_t initial_ms, int64_t backoff_ms, const char *reason, bool stable) {
  if (stable && !starts_with(reason, "no ACK") && !starts_with(reason, "NAK"))
    return initial_ms;
  return backoff_ms;
}

int64_t backoff_next_ms(int64_t initial_ms, int64_t max_ms, int64_t backoff_ms, const char *reason, bool stable) {
  const int64_t doubled = backoff_base_ms(initial_ms, backoff_ms, reason, stable) * 2;
  return doubled < max_ms ? doubled : max_ms;
}

}  // namespace vcore
