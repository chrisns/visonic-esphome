// The panel frame layer against its vector families: checksums, frame validity, the length
// table, the uplink's reassembler (the cloud gate's second check), the settings side's
// builders, parsers and frame test, and the F4 CRC.
//
// frm_reader is the settings side's FrameReader. The firmware does not have that reader: the
// line has one, PanelReader (ruling R-33). The family is replayed here through a loop over
// msg_scan, which is the settings side's frame test that the firmware does keep.
#if !defined(VT_BAREMETAL)

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "vc_cloud_gate.h"
#include "vc_engine_frames.h"
#include "vc_panel_frame.h"
#include "vc_panel_msg.h"
#include "vc_panel_reader.h"
#include "vt.h"
#include "vt_vectors.h"

using namespace vcore;
using vt::vec_bool;
using vt::hex_equals;
using vt::hex_view;
using vt::vec_int;

namespace {

uint8_t g_a[70000];
uint8_t g_b[70000];
char g_text[70000];

// The frames a reader produced, joined as the vectors write them.
class Collect : public FrameSink {
 public:
  void on_frame(ByteView frame) override {
    if (used_ > 0)
      text_[used_++] = ',';
    for (size_t i = 0; i < frame.size && used_ + 2 < sizeof(text_); i++) {
      static const char *digits = "0123456789abcdef";
      text_[used_++] = digits[frame[i] >> 4];
      text_[used_++] = digits[frame[i] & 0x0F];
    }
    text_[used_] = '\0';
    count++;
  }
  const char *text() const { return text_; }
  void clear() {
    used_ = 0;
    text_[0] = '\0';
    count = 0;
  }
  int count = 0;

 private:
  char text_[70000] = "";
  size_t used_ = 0;
};
Collect g_collect;

// A list of numbers with commas, as text, for x_counts.
class Numbers {
 public:
  void add(int64_t n) {
    used_ += static_cast<size_t>(std::snprintf(text_ + used_, sizeof(text_) - used_, used_ > 0 ? ",%lld" : "%lld",
                                               static_cast<long long>(n)));
  }
  const char *text() const { return text_; }

 private:
  char text_[8192] = "";
  size_t used_ = 0;
};

}  // namespace

VT_TEST(codec_checksum_vectors) {
  vt::VectorFile file("codec_checksum");
  vt::JsonLine line;
  while (file.next(&line)) {
    const ByteView body = hex_view(line, "body", g_a, sizeof(g_a));
    VT_CHECK(vec_int(line, "x_cs", -1) == panel_checksum(body));
    VT_CHECK(vec_int(line, "x_alt", -1) == panel_checksum_plus_one(body));
    const Result<size_t> built = build_panel_frame(body, g_b, sizeof(g_b));
    VT_CHECK(built.ok() && hex_equals(line, "x_frame", ByteView(g_b, built.value)));
  }
  file.finish();
}

VT_TEST(codec_frame_valid_vectors) {
  vt::VectorFile file("codec_frame_valid");
  vt::JsonLine line;
  while (file.next(&line)) {
    const ByteView frame = hex_view(line, "frame", g_a, sizeof(g_a));
    VT_CHECK(panel_frame_valid(frame, vec_bool(line, "tolerant")) == vec_bool(line, "x_valid"));
  }
  file.finish();
}

VT_TEST(codec_length_table_vectors) {
  vt::VectorFile file("codec_length_table");
  vt::JsonLine line;
  while (file.next(&line)) {
    const int64_t cls = vec_int(line, "cls", -1), sub = vec_int(line, "sub", -1);
    VT_CHECK(cls >= 0 && cls <= 0xFF);
    const UplinkLength got = uplink_length(static_cast<uint8_t>(cls), static_cast<uint8_t>(sub < 0 ? 0 : sub));
    const bool known = cls == 0xF4 && sub < 0 ? false : got.known;
    VT_CHECK(known == vec_bool(line, "x_known"));
    if (known) {
      VT_CHECK(vec_int(line, "x_length", -1) == got.length && vec_int(line, "x_varpos", -1) == got.varpos);
      VT_CHECK(vec_int(line, "x_flexible", -1) == got.flexible && vec_bool(line, "x_check") == got.check);
    }
  }
  file.finish();
}

VT_TEST(codec_panel_reader_vectors) {
  vt::VectorFile file("codec_panel_reader");
  vt::JsonLine line;
  static char chunks[70000], times[8192];
  while (file.next(&line)) {
    vt::str_of(line, "chunks", chunks, sizeof(chunks));
    vt::str_of(line, "t_ms", times, sizeof(times));
    UplinkReassembler reader(g_b, sizeof(g_b), vec_int(line, "max_gap_ms", -1), static_cast<size_t>(vec_int(line, "max_size")));
    g_collect.clear();
    Numbers counts;
    vt::ListWalk items(chunks, ','), at(times, ',');
    const char *item = nullptr, *t = nullptr;
    size_t len = 0, tlen = 0;
    while (items.next(&item, &len)) {
      VT_CHECK(at.next(&t, &tlen));
      const ms_t now = static_cast<ms_t>(std::strtoll(t, nullptr, 10));
      if (len == 1 && item[0] == 'R') {
        reader.reset();
        counts.add(0);
        continue;
      }
      size_t size = 0;
      VT_CHECK(vt::decode_hex(item, len, g_a, sizeof(g_a), &size));
      const Result<size_t> fed = reader.feed(ByteView(g_a, size), now, g_collect);
      VT_CHECK(fed.ok());
      counts.add(static_cast<int64_t>(fed.value));
    }
    VT_CHECK(vt::text_equals(line, "x_frames", g_collect.text(), std::strlen(g_collect.text())));
    VT_CHECK(vt::text_equals(line, "x_counts", counts.text(), std::strlen(counts.text())));
    VT_CHECK(vec_int(line, "x_dropped", -1) == static_cast<int64_t>(reader.dropped()));
    VT_CHECK(vec_int(line, "x_pending", -1) == static_cast<int64_t>(reader.pending()));
  }
  file.finish();
}

VT_TEST(frm_checksum_vectors) {
  vt::VectorFile file("frm_checksum");
  vt::JsonLine line;
  while (file.next(&line))
    VT_CHECK(vec_int(line, "x_cs", -1) == panel_checksum_carry(hex_view(line, "body", g_a, sizeof(g_a))));
  file.finish();
}

namespace {
void check_built(const vt::JsonLine &line, const Result<size_t> &got) {
  if (vec_bool(line, "x_ok")) {
    VT_CHECK(got.ok() && hex_equals(line, "x_frame", ByteView(g_b, got.ok() ? got.value : 0)));
  } else {
    VT_CHECK(!got.ok() && got.status == Status::kBadArgument);
  }
}
}  // namespace

VT_TEST(frm_builder_vectors) {
  static char text1[64], text2[64];
  {
    vt::VectorFile file("frm_build");
    vt::JsonLine line;
    while (file.next(&line))
      check_built(line, msg_build(vec_int(line, "ftype"), hex_view(line, "body", g_a, sizeof(g_a)), g_b, sizeof(g_b)));
    file.finish();
  }
  {
    vt::VectorFile file("frm_build_b0");
    vt::JsonLine line;
    while (file.next(&line))
      check_built(line, msg_build_b0(vec_int(line, "f1"), vec_int(line, "cmd"), hex_view(line, "data", g_a, sizeof(g_a)), g_b,
                                     sizeof(g_b)));
    file.finish();
  }
  {
    vt::VectorFile file("frm_read_req");
    vt::JsonLine line;
    while (file.next(&line))
      check_built(line, msg_read_req(vec_int(line, "addr"), vec_int(line, "n"), g_b, sizeof(g_b)));
    file.finish();
  }
  {
    vt::VectorFile file("frm_write_req");
    vt::JsonLine line;
    while (file.next(&line))
      check_built(line, msg_write_req(vec_int(line, "addr"), hex_view(line, "data", g_a, sizeof(g_a)), g_b, sizeof(g_b)));
    file.finish();
  }
  {
    vt::VectorFile file("frm_index_read");
    vt::JsonLine line;
    while (file.next(&line))
      check_built(line, msg_index_read_req(vec_int(line, "idx"), g_b, sizeof(g_b)));
    file.finish();
  }
  {
    vt::VectorFile file("frm_table_read");
    vt::JsonLine line;
    while (file.next(&line))
      check_built(line, msg_table_read_req(vec_int(line, "tbl"), vec_int(line, "first"), vec_int(line, "last"), g_b, sizeof(g_b)));
    file.finish();
  }
  static uint8_t dc[8], value[300];
  {
    vt::VectorFile file("frm_enrol");
    vt::JsonLine line;
    while (file.next(&line))
      check_built(line, msg_enrol_req(hex_view(line, "dc", dc, sizeof(dc)), vt::str_of(line, "prefix", text1, sizeof(text1)),
                                      vt::str_of(line, "id4", text2, sizeof(text2)), vec_int(line, "zone"), g_b, sizeof(g_b)));
    file.finish();
  }
  {
    vt::VectorFile file("frm_delete");
    vt::JsonLine line;
    while (file.next(&line))
      check_built(line, msg_delete_req(hex_view(line, "dc", dc, sizeof(dc)), vec_int(line, "devtype"), vec_int(line, "number"), g_b,
                                       sizeof(g_b)));
    file.finish();
  }
  {
    vt::VectorFile file("frm_partition");
    vt::JsonLine line;
    while (file.next(&line))
      check_built(line, msg_partition_req(hex_view(line, "dc", dc, sizeof(dc)), vec_int(line, "table"), vec_int(line, "number"),
                                          vec_int(line, "mask"), g_b, sizeof(g_b)));
    file.finish();
  }
  {
    vt::VectorFile file("frm_index_write");
    vt::JsonLine line;
    while (file.next(&line))
      check_built(line, msg_index_write_req(hex_view(line, "dc", dc, sizeof(dc)), vec_int(line, "idx"),
                                            hex_view(line, "value", value, sizeof(value)), g_b, sizeof(g_b)));
    file.finish();
  }
  {
    vt::VectorFile file("frm_table_write");
    vt::JsonLine line;
    while (file.next(&line))
      check_built(line, msg_table_write_req(hex_view(line, "dc", dc, sizeof(dc)), vec_int(line, "tbl"), vec_int(line, "element"),
                                            hex_view(line, "value", value, sizeof(value)), g_b, sizeof(g_b)));
    file.finish();
  }
}

VT_TEST(frm_is_valid_vectors) {
  vt::VectorFile file("frm_is_valid");
  vt::JsonLine line;
  while (file.next(&line))
    VT_CHECK(msg_is_valid(hex_view(line, "frame", g_a, sizeof(g_a))) == vec_bool(line, "x_valid"));
  file.finish();
}

namespace {
// The settings side's FrameReader, as a loop over msg_scan (frames.py FrameReader.feed).
struct ScanReader {
  uint8_t buf[70000];
  size_t size = 0;
  size_t max = 4096;
  int64_t dropped = 0;
  size_t feed(ByteView data, FrameSink &sink) {
    std::memcpy(buf + size, data.data, data.size);
    size += data.size;
    size_t frames = 0, pos = 0;
    const size_t end = size;
    while (pos < end) {
      const long start = find_byte(ByteView(buf, end), 0x0D, pos);
      if (start < 0) {
        dropped += static_cast<int64_t>(end - pos);
        pos = end;
        break;
      }
      dropped += start - static_cast<long>(pos);
      pos = static_cast<size_t>(start);
      const long found = msg_scan(ByteView(buf + pos, end - pos));
      if (found > 0) {
        sink.on_frame(ByteView(buf + pos, static_cast<size_t>(found)));
        frames++;
        pos += static_cast<size_t>(found);
      } else if (found == 0) {
        break;
      } else {
        dropped++;
        pos++;
      }
    }
    std::memmove(buf, buf + pos, size - pos);
    size -= pos;
    if (size > max) {
      dropped += static_cast<int64_t>(size - max);
      std::memmove(buf, buf + size - max, max);
      size = max;
    }
    return frames;
  }
  void reset() {
    dropped += static_cast<int64_t>(size);
    size = 0;
  }
};
ScanReader g_scan;
}  // namespace

VT_TEST(frm_reader_vectors) {
  vt::VectorFile file("frm_reader");
  vt::JsonLine line;
  static char chunks[70000];
  while (file.next(&line)) {
    const int64_t max = vec_int(line, "max_buffer");
    if (line.has("x_ok")) {
      VT_CHECK(!vec_bool(line, "x_ok") && max < static_cast<int64_t>(kMsgMaxFrame));
      continue;
    }
    VT_CHECK(max >= static_cast<int64_t>(kMsgMaxFrame));
    g_scan.size = 0;
    g_scan.dropped = 0;
    g_scan.max = static_cast<size_t>(max);
    g_collect.clear();
    Numbers counts;
    vt::str_of(line, "chunks", chunks, sizeof(chunks));
    vt::ListWalk items(chunks, ',');
    const char *item = nullptr;
    size_t len = 0;
    while (items.next(&item, &len)) {
      if (len == 1 && item[0] == 'R') {
        g_scan.reset();
        counts.add(0);
        continue;
      }
      size_t size = 0;
      VT_CHECK(vt::decode_hex(item, len, g_a, sizeof(g_a), &size));
      counts.add(static_cast<int64_t>(g_scan.feed(ByteView(g_a, size), g_collect)));
    }
    VT_CHECK(vt::text_equals(line, "x_frames", g_collect.text(), std::strlen(g_collect.text())));
    VT_CHECK(vt::text_equals(line, "x_counts", counts.text(), std::strlen(counts.text())));
    VT_CHECK(vec_int(line, "x_dropped", -1) == g_scan.dropped);
    VT_CHECK(vec_int(line, "x_pending", -1) == static_cast<int64_t>(g_scan.size));
  }
  file.finish();
}

VT_TEST(frm_predicate_vectors) {
  vt::VectorFile file("frm_predicates");
  vt::JsonLine line;
  while (file.next(&line)) {
    const ByteView f = hex_view(line, "frame", g_a, sizeof(g_a));
    const Result<uint8_t> type = msg_type(f);
    VT_CHECK(type.ok() == vec_bool(line, "x_ok"));
    if (type.ok())
      VT_CHECK(vec_int(line, "x_type", -1) == type.value);
    VT_CHECK(msg_is_ack(f) == vec_bool(line, "x_ack") && msg_is_session_ack(f) == vec_bool(line, "x_session_ack"));
    VT_CHECK(msg_is_normal_ack(f) == vec_bool(line, "x_normal_ack") && msg_is_busy(f) == vec_bool(line, "x_busy"));
  }
  file.finish();
}

VT_TEST(frm_parser_vectors) {
  {
    vt::VectorFile file("frm_parse_3f");
    vt::JsonLine line;
    while (file.next(&line)) {
      const Result<MemBlock> got = msg_parse_3f(hex_view(line, "frame", g_a, sizeof(g_a)));
      VT_CHECK(got.ok() == vec_bool(line, "x_ok"));
      if (got.ok())
        VT_CHECK(vec_int(line, "x_addr", -1) == got.value.addr && hex_equals(line, "x_data", got.value.data));
    }
    file.finish();
  }
  {
    vt::VectorFile file("frm_parse_3c");
    vt::JsonLine line;
    while (file.next(&line)) {
      const Result<PanelInfo> got = msg_parse_3c(hex_view(line, "frame", g_a, sizeof(g_a)));
      VT_CHECK(got.ok() == vec_bool(line, "x_ok"));
      if (got.ok())
        VT_CHECK(vec_int(line, "x_panel_type", -1) == got.value.panel_type && vec_int(line, "x_revision", -1) == got.value.revision);
    }
    file.finish();
  }
  {
    vt::VectorFile file("frm_parse_b0");
    vt::JsonLine line;
    while (file.next(&line)) {
      const Result<B0Message> got = msg_parse_b0(hex_view(line, "frame", g_a, sizeof(g_a)));
      VT_CHECK(got.ok() == vec_bool(line, "x_ok"));
      if (!got.ok())
        continue;
      VT_CHECK(vec_int(line, "x_f1", -1) == got.value.f1 && vec_int(line, "x_cmd", -1) == got.value.cmd);
      VT_CHECK(hex_equals(line, "x_data", got.value.data));
      B0RecordWalker walk(got.value.data);
      B0Record r{};
      int n = 0;
      size_t used = 0;
      g_text[0] = '\0';
      while (walk.next(&r)) {
        used += static_cast<size_t>(std::snprintf(g_text + used, sizeof(g_text) - used, "%s%u:%u:%u:", n > 0 ? "," : "", r.r0,
                                                  r.type, r.sub));
        for (size_t i = 0; i < r.payload.size; i++)
          used += static_cast<size_t>(std::snprintf(g_text + used, sizeof(g_text) - used, "%02x", r.payload[i]));
        n++;
      }
      VT_CHECK(vec_int(line, "x_n", -1) == n && vt::text_equals(line, "x_records", g_text, used));
    }
    file.finish();
  }
  {
    vt::VectorFile file("frm_index_reply");
    vt::JsonLine line;
    while (file.next(&line)) {
      const Result<IndexReply> got = msg_parse_index_reply(hex_view(line, "frame", g_a, sizeof(g_a)));
      VT_CHECK(got.ok() == vec_bool(line, "x_ok"));
      if (got.ok())
        VT_CHECK(vec_int(line, "x_index", -1) == got.value.index && vec_int(line, "x_dtype", -1) == got.value.dtype &&
                 hex_equals(line, "x_values", got.value.values));
    }
    file.finish();
  }
  {
    vt::VectorFile file("frm_table_reply");
    vt::JsonLine line;
    while (file.next(&line)) {
      const Result<TableReply> got = msg_parse_table_reply(hex_view(line, "frame", g_a, sizeof(g_a)));
      VT_CHECK(got.ok() == vec_bool(line, "x_ok"));
      if (!got.ok())
        continue;
      const TableReply &t = got.value;
      VT_CHECK(vec_int(line, "x_table", -1) == t.table && vec_int(line, "x_total", -1) == t.total &&
               vec_int(line, "x_bits", -1) == t.bits && vec_int(line, "x_dtype", -1) == t.dtype);
      VT_CHECK(vec_int(line, "x_first", -1) == t.first && vec_int(line, "x_count", -1) == t.count &&
               hex_equals(line, "x_values", t.values));
    }
    file.finish();
  }
}

VT_TEST(xport_auto_ack_is_the_line_readers_acknowledgement_table) {
  // The config link's set is pyvisonic's "ackneeded false" list. The line reader's table must
  // say the same for every class, except the two values that never start a frame at all.
  vt::VectorFile file("xport_auto_ack");
  vt::JsonLine line;
  while (file.next(&line)) {
    const int64_t cls = vec_int(line, "cls", -1);
    VT_CHECK(cls >= 0 && cls <= 0xFF);
    const uint8_t c = static_cast<uint8_t>(cls);
    const bool want = vec_bool(line, "x_auto_ack");
    if (c == 0x00 || c == 0xFD)
      VT_CHECK(want && !PanelReader::wants_ack(c));
    else
      VT_CHECK(PanelReader::wants_ack(c) == want);
    VT_CHECK(no_host_ack_class(c) == !want);
  }
  file.finish();
}

VT_TEST(film_crc_vectors) {
  vt::VectorFile file("film_crc");
  vt::JsonLine line;
  while (file.next(&line)) {
    uint8_t crc[2];
    f4_crc16(hex_view(line, "body", g_a, sizeof(g_a)), crc);
    VT_CHECK(hex_equals(line, "x_crc", ByteView(crc, 2)));
  }
  file.finish();
}

VT_TEST(eng_frames_vectors) {
  vt::VectorFile file("eng_frames");
  vt::JsonLine line;
  static const char *const kWhy[] = {"busy", "ignored", "blocked", "ended", "other"};
  while (file.next(&line)) {
    const ByteView f = hex_view(line, "frame", g_a, sizeof(g_a));
    VT_CHECK(engine_login_answer(f) == vec_bool(line, "x_login_answer"));
    VT_CHECK(engine_session_over(f) == vec_bool(line, "x_session_over"));
    VT_CHECK(engine_session_over_shared(f) == vec_bool(line, "x_session_over_shared"));
    VT_CHECK(line.str_equals("x_why", kWhy[static_cast<unsigned>(engine_why(f))]));
  }
  file.finish();
}

VT_TEST(eng_describe_vectors) {
  static const char *const kKinds[] = {"", "zone", "keyfob", "keypad", "siren", "pendant", "user", "pgm", "x10"};
  const PanelMap map = PanelMap::find(8, 63).value;
  vt::VectorFile file("eng_describe");
  vt::JsonLine line;
  static char kind_text[32], want[32];
  while (file.next(&line)) {
    vt::str_of(line, "kind", kind_text, sizeof(kind_text));
    MapKind kind = static_cast<MapKind>(0xFF);
    for (unsigned k = 1; k < sizeof(kKinds) / sizeof(kKinds[0]); k++) {
      if (std::strcmp(kKinds[k], kind_text) == 0)
        kind = static_cast<MapKind>(k);
    }
    const Result<DeviceRecord> got = engine_describe(map, kind, hex_view(line, "record", g_a, sizeof(g_a)));
    VT_CHECK(got.ok());
    if (!got.ok())
      continue;
    const DeviceRecord &d = got.value;
    VT_CHECK(d.present == vec_bool(line, "x_present") && d.enrolled == vec_bool(line, "x_enrolled") &&
             d.pre_enrolled == vec_bool(line, "x_pre_enrolled") && vec_int(line, "x_rf_class", -1) == d.rf_class);
    VT_CHECK(d.has_prefix == line.has("x_prefix") && d.has_enrol_id == line.has("x_enrol_id"));
    if (d.has_prefix)
      VT_CHECK(std::strcmp(vt::str_of(line, "x_prefix", want, sizeof(want)), d.prefix) == 0);
    if (d.has_enrol_id)
      VT_CHECK(std::strcmp(vt::str_of(line, "x_enrol_id", want, sizeof(want)), d.enrol_id) == 0);
  }
  file.finish();
}

#endif  // !VT_BAREMETAL
