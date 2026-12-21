// The cloud side against its vector families: the PL3.1 frame (build, parse, reader), DC-09
// (keys, stamps, pad, AES, seal, unseal), the gates' pure functions and the session's.
#if !defined(VT_BAREMETAL)

#include <cstdio>
#include <cstring>

#include "vc_aes.h"
#include "vc_cloud_frame.h"
#include "vc_cloud_gate.h"
#include "vc_dc09.h"
#include "vc_panel_frame.h"
#include "vt.h"
#include "vt_vectors.h"

using namespace vcore;
using vt::hex_equals;
using vt::hex_view;
using vt::vec_bool;
using vt::vec_int;

namespace {

uint8_t g_a[70000];
uint8_t g_b[70000];
uint8_t g_c[70000];
char g_s1[4096], g_s2[4096], g_s3[4096], g_s4[4096];

// The random source of the vectors: bytes that count up from a start and wrap at 256.
class CountingRandom : public Random {
 public:
  explicit CountingRandom(int64_t start) : next_(static_cast<uint8_t>(start & 0xFF)) {}
  uint32_t next_u32() override { return next_++; }

 private:
  uint8_t next_;
};

class Collect : public FrameSink {
 public:
  void on_frame(ByteView frame) override {
    if (items_++ > 0)
      text_[used_++] = ',';
    for (size_t i = 0; i < frame.size; i++)
      used_ += static_cast<size_t>(std::snprintf(text_ + used_, sizeof(text_) - used_, "%02x", frame[i]));
  }
  void clear() {
    used_ = 0;
    items_ = 0;
    text_[0] = '\0';
  }
  const char *text() const { return text_; }
  size_t size() const { return used_; }

 private:
  char text_[70000] = "";
  size_t used_ = 0;
  size_t items_ = 0;
};
Collect g_collect;

}  // namespace

VT_TEST(codec_id_vectors) {
  {
    vt::VectorFile file("codec_crc16");
    vt::JsonLine line;
    while (file.next(&line))
      VT_CHECK(vec_int(line, "x_crc", -1) == crc16_arc(hex_view(line, "data", g_a, sizeof(g_a))));
    file.finish();
  }
  {
    vt::VectorFile file("codec_next_id");
    vt::JsonLine line;
    while (file.next(&line))
      VT_CHECK(vec_int(line, "x_next", -1) == cloud_next_msg_id(vec_int(line, "msg_id")));
    file.finish();
  }
  {
    vt::VectorFile file("codec_id_ahead");
    vt::JsonLine line;
    while (file.next(&line))
      VT_CHECK(vec_bool(line, "x_ahead") == cloud_msg_id_ahead(vec_int(line, "a"), vec_int(line, "b")));
    file.finish();
  }
}

VT_TEST(codec_cloud_build_vectors) {
  vt::VectorFile file("codec_cloud_build");
  vt::JsonLine line;
  while (file.next(&line)) {
    const Result<size_t> got = cloud_build(vt::str_of(line, "type", g_s1, sizeof(g_s1)), vec_int(line, "msg_id"),
                                           vt::str_of(line, "account", g_s2, sizeof(g_s2)),
                                           vt::str_of(line, "panel_id", g_s3, sizeof(g_s3)), hex_view(line, "payload", g_a, sizeof(g_a)),
                                           line.has("receiver") ? vt::str_of(line, "receiver", g_s4, sizeof(g_s4)) : nullptr, g_b,
                                           sizeof(g_b));
    VT_CHECK(got.ok() == vec_bool(line, "x_ok"));
    if (got.ok())
      VT_CHECK(hex_equals(line, "x_frame", ByteView(g_b, got.value)));
  }
  file.finish();
}

VT_TEST(codec_cloud_parse_vectors) {
  static const char *const kWhy[] = {"",    "delimiters",       "header",     "len",    "crc",
                                     "no_type", "type_unterminated", "no_bracket", "msg_id", "vis_unclosed"};
  vt::VectorFile file("codec_cloud_parse");
  vt::JsonLine line;
  while (file.next(&line)) {
    const CloudFrame f = cloud_parse(hex_view(line, "raw", g_a, sizeof(g_a)));
    VT_CHECK(f.ok() == vec_bool(line, "x_ok"));
    if (!f.ok()) {
      VT_CHECK(line.str_equals("x_why", kWhy[static_cast<unsigned>(f.why)]));
      continue;
    }
    VT_CHECK(vt::text_equals(line, "x_type", reinterpret_cast<const char *>(f.type.data), f.type.size));
    VT_CHECK(vec_int(line, "x_msg_id", -1) == f.msg_id);
    VT_CHECK(vt::text_equals(line, "x_header", reinterpret_cast<const char *>(f.header.data), f.header.size));
    VT_CHECK(line.has("x_account") == f.has_account && line.has("x_panel_id") == f.has_panel_id);
    if (f.has_account)
      VT_CHECK(vt::text_equals(line, "x_account", reinterpret_cast<const char *>(f.account.data), f.account.size));
    if (f.has_panel_id)
      VT_CHECK(vt::text_equals(line, "x_panel_id", reinterpret_cast<const char *>(f.panel_id.data), f.panel_id.size));
    VT_CHECK(hex_equals(line, "x_payload", f.payload) && hex_equals(line, "x_trailer", f.trailer));
    VT_CHECK(line.has("x_cmd") == (f.panel_cmd() >= 0));
    if (f.panel_cmd() >= 0)
      VT_CHECK(vec_int(line, "x_cmd", -1) == f.panel_cmd());
  }
  file.finish();
}

VT_TEST(codec_cloud_reader_vectors) {
  vt::VectorFile file("codec_cloud_reader");
  vt::JsonLine line;
  static char chunks[70000], counts[8192];
  while (file.next(&line)) {
    vt::str_of(line, "chunks", chunks, sizeof(chunks));
    CloudReader reader(g_b, sizeof(g_b), static_cast<size_t>(vec_int(line, "max_buffer")));
    g_collect.clear();
    size_t used = 0;
    counts[0] = '\0';
    vt::ListWalk items(chunks, ',');
    const char *item = nullptr;
    size_t len = 0;
    while (items.next(&item, &len)) {
      int64_t n = 0;
      if (len == 1 && item[0] == 'R') {
        reader.reset();
      } else {
        size_t size = 0;
        VT_CHECK(vt::decode_hex(item, len, g_a, sizeof(g_a), &size));
        const Result<size_t> fed = reader.feed(ByteView(g_a, size), g_collect);
        VT_CHECK(fed.ok());
        n = static_cast<int64_t>(fed.value);
      }
      used += static_cast<size_t>(std::snprintf(counts + used, sizeof(counts) - used, used > 0 ? ",%lld" : "%lld",
                                                static_cast<long long>(n)));
    }
    VT_CHECK(vt::text_equals(line, "x_frames", g_collect.text(), g_collect.size()));
    VT_CHECK(vt::text_equals(line, "x_counts", counts, used));
    VT_CHECK(vec_int(line, "x_dropped", -1) == static_cast<int64_t>(reader.dropped()));
    VT_CHECK(vec_int(line, "x_pending", -1) == static_cast<int64_t>(reader.pending()));
  }
  file.finish();
}

VT_TEST(codec_cloud_seal_and_unseal_vectors) {
  static uint8_t key[64], stamp[64];
  {
    vt::VectorFile file("codec_cloud_seal");
    vt::JsonLine line;
    while (file.next(&line)) {
      SoftAesCbc aes;
      const bool keyed = aes.set_key(hex_view(line, "k", key, sizeof(key))) == Status::kOk;
      vt::str_of(line, "timestamp", reinterpret_cast<char *>(stamp), sizeof(stamp));
      CountingRandom random(vec_int(line, "rand_start"));
      Result<size_t> got = Status::kBadArgument;
      if (keyed)
        got = cloud_build_sealed(vt::str_of(line, "type", g_s1, sizeof(g_s1)), vec_int(line, "msg_id"),
                                 vt::str_of(line, "account", g_s2, sizeof(g_s2)), vt::str_of(line, "panel_id", g_s3, sizeof(g_s3)),
                                 hex_view(line, "payload", g_a, sizeof(g_a)), aes,
                                 ByteView(stamp, std::strlen(reinterpret_cast<char *>(stamp))),
                                 line.has("receiver") ? vt::str_of(line, "receiver", g_s4, sizeof(g_s4)) : nullptr, random,
                                 vec_bool(line, "upper"), g_b, sizeof(g_b));
      VT_CHECK(got.ok() == vec_bool(line, "x_ok"));
      if (got.ok())
        VT_CHECK(hex_equals(line, "x_frame", ByteView(g_b, got.value)));
    }
    file.finish();
  }
  {
    vt::VectorFile file("codec_cloud_unseal");
    vt::JsonLine line;
    while (file.next(&line)) {
      SoftAesCbc aes;
      VT_CHECK(aes.set_key(hex_view(line, "k", key, sizeof(key))) == Status::kOk);
      const CloudFrame f = cloud_parse(hex_view(line, "raw", g_a, sizeof(g_a)));
      CloudFrame clear;
      const bool ok = f.ok() && cloud_unseal(f, aes, g_b, sizeof(g_b), &clear) == Status::kOk;
      VT_CHECK(ok == vec_bool(line, "x_ok"));
      if (!ok) {
        // Which of the two failed: the frame, or its decryption.
        VT_CHECK(line.str_equals("x_err", f.ok() ? "Dc09Error" : "Pl31Error"));
        continue;
      }
      VT_CHECK(vt::text_equals(line, "x_type", reinterpret_cast<const char *>(clear.type.data), clear.type.size));
      VT_CHECK(hex_equals(line, "x_payload", clear.payload) && hex_equals(line, "x_trailer", clear.trailer));
    }
    file.finish();
  }
}

VT_TEST(dc09_vectors) {
  static const char *const kReason[] = {"", "missing", "not hex", "wrong length"};
  static uint8_t key[64];
  {
    vt::VectorFile file("dc09_key");
    vt::JsonLine line;
    while (file.next(&line)) {
      vt::str_of(line, "text", g_s1, sizeof(g_s1));
      VT_CHECK(line.str_equals("x_reason", kReason[static_cast<unsigned>(dc09_key_problem(g_s1))]));
      const Result<size_t> got = dc09_parse_key(g_s1, key, sizeof(key));
      VT_CHECK(got.ok() == vec_bool(line, "x_ok"));
      if (got.ok())
        VT_CHECK(hex_equals(line, "x_key", ByteView(key, got.value)));
    }
    file.finish();
  }
  {
    vt::VectorFile file("dc09_timestamp_format");
    vt::JsonLine line;
    while (file.next(&line)) {
      char text[kDc09StampLen + 1];
      VT_CHECK(dc09_format_stamp(vec_int(line, "epoch_s"), text) == Status::kOk);
      VT_CHECK(vt::text_equals(line, "x_text", text, kDc09StampLen));
    }
    file.finish();
  }
  {
    vt::VectorFile file("dc09_timestamp_parse");
    vt::JsonLine line;
    while (file.next(&line)) {
      vt::str_of(line, "text", g_s1, sizeof(g_s1));
      const Result<int64_t> got = dc09_parse_stamp(text_view(g_s1));
      VT_CHECK(got.ok() == vec_bool(line, "x_ok"));
      if (got.ok())
        VT_CHECK(vec_int(line, "x_epoch_s", -1) == got.value);
    }
    file.finish();
  }
  {
    vt::VectorFile file("dc09_skew");
    vt::JsonLine line;
    while (file.next(&line))
      VT_CHECK(dc09_skew_ok(vec_int(line, "stamp_s"), vec_int(line, "now_s")) == vec_bool(line, "x_ok"));
    file.finish();
  }
  {
    vt::VectorFile file("dc09_pad");
    vt::JsonLine line;
    while (file.next(&line)) {
      const size_t n = dc09_pad_length(vec_int(line, "region_len"));
      VT_CHECK(vec_int(line, "x_pad_len", -1) == static_cast<int64_t>(n));
      CountingRandom random(vec_int(line, "rand_start"));
      dc09_make_pad(n, random, g_a);
      VT_CHECK(hex_equals(line, "x_pad", ByteView(g_a, n)));
    }
    file.finish();
  }
  {
    vt::VectorFile file("dc09_aes");
    vt::JsonLine line;
    while (file.next(&line)) {
      SoftAesCbc aes;
      const ByteView plain = hex_view(line, "plain", g_a, sizeof(g_a));
      const bool ok = aes.set_key(hex_view(line, "k", key, sizeof(key))) == Status::kOk &&
                      aes.encrypt(plain, g_b) == Status::kOk;
      VT_CHECK(ok == vec_bool(line, "x_ok"));
      if (!ok)
        continue;
      VT_CHECK(hex_equals(line, "x_cipher", ByteView(g_b, plain.size)));
      VT_CHECK(aes.decrypt(ByteView(g_b, plain.size), g_c) == Status::kOk && ByteView(g_c, plain.size).equals(plain));
    }
    file.finish();
  }
  {
    vt::VectorFile file("dc09_seal");
    vt::JsonLine line;
    while (file.next(&line)) {
      SoftAesCbc aes;
      vt::str_of(line, "timestamp", g_s1, sizeof(g_s1));
      CountingRandom random(vec_int(line, "rand_start"));
      Result<size_t> got = Status::kBadArgument;
      if (aes.set_key(hex_view(line, "k", key, sizeof(key))) == Status::kOk)
        got = dc09_seal(aes, hex_view(line, "data", g_a, sizeof(g_a)), text_view(g_s1), random, vec_bool(line, "upper"), g_b,
                        sizeof(g_b));
      VT_CHECK(got.ok() == vec_bool(line, "x_ok"));
      if (got.ok())
        VT_CHECK(vt::text_equals(line, "x_text", reinterpret_cast<const char *>(g_b), got.value));
    }
    file.finish();
  }
  {
    vt::VectorFile file("dc09_unseal");
    vt::JsonLine line;
    while (file.next(&line)) {
      SoftAesCbc aes;
      VT_CHECK(aes.set_key(hex_view(line, "k", key, sizeof(key))) == Status::kOk);
      vt::str_of(line, "text", g_s1, sizeof(g_s1));
      ByteView data, stamp;
      const bool ok = dc09_unseal(aes, text_view(g_s1), g_b, sizeof(g_b), &data, &stamp) == Status::kOk;
      VT_CHECK(ok == vec_bool(line, "x_ok"));
      if (ok)
        VT_CHECK(hex_equals(line, "x_data", data) &&
                 vt::text_equals(line, "x_stamp", reinterpret_cast<const char *>(stamp.data), stamp.size));
    }
    file.finish();
  }
}

VT_TEST(arb_classify_and_single_vectors) {
  static const char *const kKind[] = {"", "read", "arm", "write", "download"};
  static const char *const kWhy[] = {"", "not_frame", "class", "kind", "length", "checksum", "not_single"};
  int line_reader_refused = 0;
  {
    vt::VectorFile file("arb_classify");
    vt::JsonLine line;
    while (file.next(&line)) {
      const ByteView p = hex_view(line, "payload", g_a, sizeof(g_a));
      const CloudVerdict v = cloud_classify(p);
      VT_CHECK(v.allowed() == vec_bool(line, "x_allowed"));
      if (v.allowed()) {
        VT_CHECK(line.str_equals("x_kind", kKind[static_cast<unsigned>(v.kind)]) && line.str_equals("x_label", v.label));
        // R-33 option D: the gate asks the line's reader too. Count where it would refuse more.
        if (!cloud_line_single(p)) {
          line_reader_refused++;
          std::printf("     G-C04 line reader also refuses %s (%s)\n", file.id(), v.label);
        }
      } else {
        VT_CHECK(line.str_equals("x_why", kWhy[static_cast<unsigned>(v.why)]));
      }
    }
    file.finish();
  }
  std::printf("     G-C04: %d allowed payloads that the line reader does not read as one frame\n", line_reader_refused);
  {
    vt::VectorFile file("arb_single");
    vt::JsonLine line;
    while (file.next(&line))
      VT_CHECK(cloud_uplink_single(hex_view(line, "payload", g_a, sizeof(g_a))) == vec_bool(line, "x_single"));
    file.finish();
  }
}

VT_TEST(arb_b0_vectors) {
  static const char *const kShape[] = {"none", "indexes", "tables", "subs", "range"};
  {
    vt::VectorFile file("arb_request_items");
    vt::JsonLine line;
    while (file.next(&line)) {
      const B0Items got = b0_request_items(hex_view(line, "request", g_a, sizeof(g_a)));
      VT_CHECK(line.str_equals("x_shape", kShape[static_cast<unsigned>(got.shape)]));
      if (got.shape == B0Shape::kNone)
        continue;
      size_t used = 0;
      for (size_t i = 0; i < got.count; i++)
        used += static_cast<size_t>(std::snprintf(g_s1 + used, sizeof(g_s1) - used, i > 0 ? ",%u" : "%u", got.items[i]));
      VT_CHECK(vt::text_equals(line, "x_items", g_s1, used));
    }
    file.finish();
  }
  {
    vt::VectorFile file("arb_reply_records");
    vt::JsonLine line;
    while (file.next(&line)) {
      ByteView records[64];
      size_t count = 0;
      const bool ok = b0_reply_records(hex_view(line, "frame", g_a, sizeof(g_a)), records, 64, &count);
      VT_CHECK(ok == vec_bool(line, "x_ok"));
      if (!ok)
        continue;
      VT_CHECK(vec_int(line, "x_n", -1) == static_cast<int64_t>(count));
      g_collect.clear();
      for (size_t i = 0; i < count && i < 64; i++)
        g_collect.on_frame(records[i]);
      // An empty record is an empty item between commas, which the collector writes the same way.
      VT_CHECK(vt::text_equals(line, "x_records", g_collect.text(), g_collect.size()));
    }
    file.finish();
  }
  {
    vt::VectorFile file("arb_is_reply");
    vt::JsonLine line;
    while (file.next(&line)) {
      const ByteView request = hex_view(line, "request", g_a, sizeof(g_a));
      VT_CHECK(cloud_is_reply(request, hex_view(line, "frame", g_b, sizeof(g_b))) == vec_bool(line, "x_reply"));
    }
    file.finish();
  }
}

VT_TEST(arb_small_vectors) {
  {
    vt::VectorFile file("arb_image_acks");
    vt::JsonLine line;
    while (file.next(&line)) {
      uint8_t first[13], second[13];
      f4_image_acks(static_cast<uint8_t>(vec_int(line, "zone_bcd")), static_cast<uint8_t>(vec_int(line, "uid")),
                    static_cast<uint8_t>(vec_int(line, "image_id")), first, second);
      VT_CHECK(hex_equals(line, "x_first", ByteView(first, 13)) && hex_equals(line, "x_second", ByteView(second, 13)));
    }
    file.finish();
  }
  {
    vt::VectorFile file("arb_canonical_ack");
    vt::JsonLine line;
    while (file.next(&line)) {
      ByteView out;
      const bool sent = canonical_panel_ack(hex_view(line, "ack", g_a, sizeof(g_a)), &out);
      VT_CHECK(hex_equals(line, "x_relayed", sent ? out : ByteView()));
    }
    file.finish();
  }
  {
    vt::VectorFile file("arb_class_sets");
    vt::JsonLine line;
    while (file.next(&line)) {
      const uint8_t c = static_cast<uint8_t>(vec_int(line, "cls"));
      VT_CHECK(vec_int(line, "cls") >= 0 && vec_int(line, "cls") <= 0xFF);
      VT_CHECK(never_forward_class(c) == vec_bool(line, "x_never_forward") && download_class(c) == vec_bool(line, "x_download_type"));
      VT_CHECK(no_host_ack_class(c) == vec_bool(line, "x_no_host_ack") &&
               download_request_class(c) == vec_bool(line, "x_download_request") &&
               no_reply_request_class(c) == vec_bool(line, "x_no_reply_request"));
    }
    file.finish();
  }
}

VT_TEST(sess_vectors) {
  {
    vt::VectorFile file("sess_payload");
    vt::JsonLine line;
    while (file.next(&line)) {
      const ByteView p = hex_view(line, "payload", g_a, sizeof(g_a));
      VT_CHECK(hex_equals(line, "x_ack", synth_ack(p)) && is_disconnect(p) == vec_bool(line, "x_disconnect"));
    }
    file.finish();
  }
  {
    vt::VectorFile file("sess_update_reply");
    vt::JsonLine line;
    while (file.next(&line)) {
      vt::str_of(line, "text", g_s1, sizeof(g_s1));
      UpdatePair pairs[32];
      const size_t n = parse_update_reply(text_view(g_s1), pairs, 32);
      VT_CHECK(vec_int(line, "x_n", -1) == static_cast<int64_t>(n));
      size_t used = 0;
      for (size_t i = 0; i < n; i++)
        used += static_cast<size_t>(std::snprintf(g_s2 + used, sizeof(g_s2) - used, "%s%.*s=%.*s", i > 0 ? "\n" : "",
                                                  static_cast<int>(pairs[i].key.size), reinterpret_cast<const char *>(pairs[i].key.data),
                                                  static_cast<int>(pairs[i].value.size),
                                                  reinterpret_cast<const char *>(pairs[i].value.data)));
      VT_CHECK(vt::text_equals(line, "x_pairs", g_s2, used));
    }
    file.finish();
  }
  {
    vt::VectorFile file("sess_delays");
    vt::JsonLine line;
    while (file.next(&line)) {
      vt::str_of(line, "reason", g_s1, sizeof(g_s1));
      const int64_t initial = vec_int(line, "initial_ms", 10000), max = vec_int(line, "max_ms", 300000);
      const int64_t back = vec_int(line, "backoff_ms");
      const bool stable = vec_bool(line, "stable");
      VT_CHECK(vec_int(line, "x_base_ms", -1) == backoff_base_ms(initial, back, g_s1, stable));
      VT_CHECK(vec_int(line, "x_next_ms", -1) == backoff_next_ms(initial, max, back, g_s1, stable));
    }
    file.finish();
  }
}

#endif  // !VT_BAREMETAL
