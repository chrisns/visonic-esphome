// The line's frame reader (PanelReader, ruling R-33) by hand: split, glued, truncated and
// damaged input, garbage, the 2 s rule, the 0xF0 limit, the F4 image frames and the two
// additions of the ruling. The differential against pyvisonic itself is tests/fuzz/diff.py.
// These need no file and also run bare-metal.
#include <cstring>

#include "vc_panel_frame.h"
#include "vc_panel_reader.h"
#include "vt.h"

using namespace vcore;

namespace {

struct Seen {
  PanelRead what;
  uint8_t bytes[256];
  size_t size;
  bool ack, plain, fault;
};

class Record : public PanelReadSink {
 public:
  void on_read(const PanelReadEvent &e) override {
    if (count >= 16)
      return;
    Seen &s = seen[count++];
    s.what = e.what;
    s.size = e.frame.size;
    std::memcpy(s.bytes, e.frame.data, e.frame.size);
    s.ack = e.ack_owed;
    s.plain = e.ack_plain;
    s.fault = e.counts_as_fault;
  }
  bool is(size_t i, PanelRead what, ByteView frame) const {
    return i < count && seen[i].what == what && ByteView(seen[i].bytes, seen[i].size).equals(frame);
  }
  Seen seen[16];
  size_t count = 0;
};

// A whole frame of a body, with the checksum in the standard form plus `delta`.
size_t frame(const uint8_t *body, size_t n, int delta, uint8_t *out) {
  out[0] = kPanelStart;
  std::memcpy(out + 1, body, n);
  out[n + 1] = static_cast<uint8_t>(panel_checksum(ByteView(body, n)) + delta);
  out[n + 2] = kPanelEnd;
  return n + 3;
}

const uint8_t kStatus[] = {0xA5, 0x00, 0x04, 0x00, 0x0A, 0x0D, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};  // 0A and 0D inside

}  // namespace

VT_TEST(reader_takes_a_frame_whole_split_and_glued) {
  uint8_t one[32];
  const size_t n = frame(kStatus, sizeof(kStatus), 0, one);
  VT_CHECK(n == 15);
  {  // whole
    PanelReader r;
    Record rec;
    r.feed(ByteView(one, n), 0, rec);
    VT_CHECK(rec.count == 1 && rec.is(0, PanelRead::kFrame, ByteView(one, n)) && rec.seen[0].ack && !rec.seen[0].plain);
    VT_CHECK(r.pending() == 0);
  }
  for (size_t cut = 1; cut < n; cut++) {  // split at every byte
    PanelReader r;
    Record rec;
    r.feed(ByteView(one, cut), 0, rec);
    VT_CHECK(rec.count == 0 && r.pending() == cut);
    r.feed(ByteView(one + cut, n - cut), 10, rec);
    VT_CHECK(rec.count == 1 && rec.is(0, PanelRead::kFrame, ByteView(one, n)));
  }
  {  // two glued with garbage in front and between
    uint8_t two[64];
    size_t m = 0;
    two[m++] = 0x55;
    two[m++] = 0x0A;
    std::memcpy(two + m, one, n);
    m += n;
    two[m++] = 0x00;
    std::memcpy(two + m, one, n);
    m += n;
    PanelReader r;
    Record rec;
    r.feed(ByteView(two, m), 0, rec);
    VT_CHECK(rec.count == 2 && rec.is(0, PanelRead::kFrame, ByteView(one, n)) && rec.is(1, PanelRead::kFrame, ByteView(one, n)));
    VT_CHECK(r.dropped() == 3);
  }
}

VT_TEST(reader_takes_the_three_checksum_forms_on_every_class) {
  for (int delta = -2; delta <= 2; delta++) {
    uint8_t one[32];
    const size_t n = frame(kStatus, sizeof(kStatus), delta, one);
    PanelReader r;
    Record rec;
    r.feed(ByteView(one, n), 0, rec);
    VT_CHECK(rec.count == 1);
    const bool good = delta >= -1 && delta <= 1;
    // A known class at its length with a bad checksum: acknowledged, not decoded, a fault (R-33).
    VT_CHECK(rec.seen[0].what == (good ? PanelRead::kFrame : PanelRead::kDamaged));
    VT_CHECK(rec.seen[0].ack && rec.seen[0].fault == !good);
  }
  // A zero length class (06) with a bad checksum is damaged too, and acknowledged.
  const uint8_t timeout[] = {0x0D, 0x06, 0x00, 0x0A};
  PanelReader r;
  Record rec;
  r.feed(ByteView(timeout, 4), 0, rec);
  VT_CHECK(rec.count == 1 && rec.seen[0].what == PanelRead::kDamaged && rec.seen[0].ack && rec.seen[0].fault);
  // The panel's ACK wants no acknowledgement, valid or not.
  const uint8_t ack_bad[] = {0x0D, 0x02, 0x00, 0x0A};
  Record rec2;
  r.feed(ByteView(ack_bad, 4), 0, rec2);
  VT_CHECK(rec2.count == 1 && rec2.seen[0].what == PanelRead::kDamaged && !rec2.seen[0].ack);
}

VT_TEST(reader_reads_an_unknown_class_to_a_valid_0a_and_acknowledges_it_plainly) {
  // A1 is not in the receive table. An 0A with a bad checksum inside it does not end it.
  const uint8_t body[] = {0xA1, 0x00, 0x0A, 0x05, 0x12, 0x34, 0x07, 0x00, 0x00, 0x00, 0x00, 0x43};
  uint8_t one[32];
  const size_t n = frame(body, sizeof(body), 0, one);
  PanelReader r;
  Record rec;
  r.feed(ByteView(one, n), 0, rec);
  VT_CHECK(rec.count == 1 && rec.is(0, PanelRead::kUnknownFrame, ByteView(one, n)));
  VT_CHECK(rec.seen[0].ack && rec.seen[0].plain && !rec.seen[0].fault);
}

VT_TEST(reader_drops_a_partial_frame_after_two_seconds) {
  uint8_t one[32];
  const size_t n = frame(kStatus, sizeof(kStatus), 0, one);
  PanelReader r;
  Record rec;
  r.feed(ByteView(one, 6), 1000, rec);
  r.feed(ByteView(one + 6, n - 6), 1000 + kPartialFrameMs - 1, rec);
  VT_CHECK(rec.count == 1);
  r.feed(ByteView(one, 6), 5000, rec);
  r.feed(ByteView(one + 6, n - 6), 5000 + kPartialFrameMs, rec);  // the head is gone: the rest is garbage
  VT_CHECK(rec.count == 1 && r.dropped() >= 6);
}

VT_TEST(reader_never_resynchronises_inside_a_known_length) {
  // A status frame cut short is followed by a whole one: the reader reads on to the length it
  // expects, as pyvisonic does, and the next frame is lost with it (R-33, class c).
  uint8_t one[32], stream[64];
  const size_t n = frame(kStatus, sizeof(kStatus), 0, one);
  std::memcpy(stream, one, 5);
  std::memcpy(stream + 5, one, n);
  PanelReader r;
  Record rec;
  r.feed(ByteView(stream, 5 + n), 0, rec);
  VT_CHECK(rec.count == 1 && rec.seen[0].what == PanelRead::kDamaged && rec.seen[0].size == 15);
}

VT_TEST(reader_limits_a_frame_to_f0_bytes) {
  // An unknown class that never reaches a valid 0A: given up past 0xF0 bytes.
  static uint8_t junk[300];
  junk[0] = 0x0D;
  junk[1] = 0x77;
  for (size_t i = 2; i < sizeof(junk); i++)
    junk[i] = static_cast<uint8_t>(i & 0x7F) == 0x0A ? 0x0B : static_cast<uint8_t>(i & 0x7F);
  PanelReader r;
  Record rec;
  r.feed(ByteView(junk, sizeof(junk)), 0, rec);
  VT_CHECK(rec.count == 0 && r.pending() < 0xF2);
  // The same with an 0A as byte 0xF1: an overlong frame, a fault, no acknowledgement.
  junk[0xF0] = 0x0A;
  PanelReader r2;
  Record rec2;
  r2.feed(ByteView(junk, 0xF1), 0, rec2);
  VT_CHECK(rec2.count == 1 && rec2.seen[0].what == PanelRead::kOverlong && !rec2.seen[0].ack && rec2.seen[0].fault);
}

VT_TEST(reader_frames_the_image_acknowledgements_as_13_bytes) {
  // F4 07 and F4 10 hold an 0A inside a valid 13 byte frame in 12 of 52 live cases.
  const uint8_t b07[] = {0xF4, 0x07, 0x00, 0x01, 0x04, 0x0A, 0x01, 0x0A, 0x00};
  uint8_t one[13];
  one[0] = 0x0D;
  std::memcpy(one + 1, b07, 9);
  f4_crc16(ByteView(b07, 9), one + 10);
  one[12] = 0x0A;
  PanelReader r;
  Record rec;
  r.feed(ByteView(one, 13), 0, rec);
  VT_CHECK(rec.count == 1 && rec.is(0, PanelRead::kFrame, ByteView(one, 13)) && !rec.seen[0].ack);
  // A bad CRC: damaged, no acknowledgement, no fault (F4).
  one[10] ^= 1;
  Record rec2;
  r.feed(ByteView(one, 13), 0, rec2);
  VT_CHECK(rec2.count == 1 && rec2.seen[0].what == PanelRead::kDamaged && !rec2.seen[0].ack && !rec2.seen[0].fault);
}

VT_TEST(reader_drops_an_unknown_image_subtype_to_its_0a_and_reads_on) {
  const uint8_t odd[] = {0x0D, 0xF4, 0x42, 0x01, 0x02, 0x0A};
  uint8_t stream[32];
  std::memcpy(stream, odd, sizeof(odd));
  const size_t n = frame(kStatus, sizeof(kStatus), 0, stream + sizeof(odd));
  PanelReader r;
  Record rec;
  r.feed(ByteView(stream, sizeof(odd) + n), 0, rec);
  VT_CHECK(rec.count == 2 && rec.seen[0].what == PanelRead::kDamaged && !rec.seen[0].ack && !rec.seen[0].fault);
  VT_CHECK(rec.is(1, PanelRead::kFrame, ByteView(stream + sizeof(odd), n)));
}

VT_TEST(reader_takes_a_short_3f_where_it_is_valid) {
  // 3F 0A 00 08 <8 data> is 15 bytes; a panel may end it up to five bytes early.
  const uint8_t body[] = {0x3F, 0x00, 0x06, 0x08, 0x11, 0x22, 0x33, 0x44, 0x55};
  uint8_t one[32];
  const size_t n = frame(body, sizeof(body), 0, one);
  PanelReader r;
  Record rec;
  r.feed(ByteView(one, n), 0, rec);
  VT_CHECK(rec.count == 1 && rec.is(0, PanelRead::kFrame, ByteView(one, n)));
}

VT_TEST(reader_ignores_00_and_fd_as_a_class) {
  const uint8_t bytes[] = {0x0D, 0x00, 0x0D, 0xFD, 0x0D, 0x06, 0xF9, 0x0A};
  PanelReader r;
  Record rec;
  r.feed(ByteView(bytes, sizeof(bytes)), 0, rec);
  VT_CHECK(rec.count == 1 && rec.is(0, PanelRead::kFrame, ByteView(bytes + 4, 4)));
  VT_CHECK(!PanelReader::wants_ack(0x00) && !PanelReader::wants_ack(0xFD) && PanelReader::wants_ack(0xA1));
  VT_CHECK(!PanelReader::wants_ack(0x02) && !PanelReader::wants_ack(0xF4) && PanelReader::wants_ack(0xA5));
}
