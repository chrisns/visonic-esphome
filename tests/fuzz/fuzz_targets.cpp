// libFuzzer targets for the codecs. One source, one target per build: the Makefile defines
// exactly one FUZZ_<NAME>. Each target feeds the input to its parser and checks the rules
// that must hold for any input; AddressSanitizer and UBSan check the rest.
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "fuzz_input.h"
#include "vc_aes.h"
#include "vc_cloud_frame.h"
#include "vc_cloud_gate.h"
#include "vc_dc09.h"
#include "vc_http.h"
#include "vc_log.h"
#include "vc_panel_frame.h"
#include "vc_panel_msg.h"
#include "vc_panel_reader.h"

using namespace vcore;

#define FUZZ_REQUIRE(cond) \
  do { \
    if (!(cond)) \
      std::abort(); \
  } while (0)

namespace {

[[maybe_unused]] void render_all(ByteView frame) {
  static char text[RedactedFrame::kMaxText];
  const AddrRange ranges[] = {{0x0100, 0x01FF}, {0x020E, 0x020F}};
  const RedactedFrame forms[] = {Redactor::cloud_payload(frame), Redactor::settings_frame(frame, ranges, 2, true),
                                 Redactor::settings_frame(frame, nullptr, 0, false), Redactor::panel_frame(frame)};
  for (const RedactedFrame &f : forms) {
    const size_t n = f.render(text, sizeof(text));
    FUZZ_REQUIRE(n < sizeof(text) && text[n] == '\0');
  }
}

#if defined(FUZZ_LINE)
class Check : public PanelReadSink {
 public:
  void on_read(const PanelReadEvent &e) override {
    FUZZ_REQUIRE(e.frame.size >= 2 && e.frame.size <= kPanelReaderBytes);
    FUZZ_REQUIRE(e.frame[0] == kPanelStart);
    // A valid frame ends with 0A. A damaged one may not: a known class is judged at its length.
    if (e.what == PanelRead::kFrame || e.what == PanelRead::kUnknownFrame)
      FUZZ_REQUIRE(e.frame[e.frame.size - 1] == kPanelEnd && e.frame.size >= 4);
    FUZZ_REQUIRE(!(e.what == PanelRead::kOverlong && e.ack_owed));
    render_all(e.frame);
  }
};
#endif

#if defined(FUZZ_UPLINK) || defined(FUZZ_CLOUD)
class Frames : public FrameSink {
 public:
  void on_frame(ByteView frame) override {
#if defined(FUZZ_UPLINK)
    FUZZ_REQUIRE(frame.size >= 4 && frame.size <= kPanelMaxFrame && frame[0] == kPanelStart && frame[frame.size - 1] == kPanelEnd);
#else
    FUZZ_REQUIRE(cloud_parse(frame).ok() && frame.size <= kCloudMaxLen + 10);
#endif
  }
};
#endif

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  const ByteView input(data, size);
#if defined(FUZZ_LINE)
  PanelReader reader;
  Check check;
  vfuzz::ChunkWalk walk(data, size);
  vfuzz::Chunk c{};
  uint64_t now = 0;
  while (walk.next(&c)) {
    if (c.reset) {
      reader.reset();
      continue;
    }
    now += c.wait_ms;
    reader.feed(ByteView(c.data, c.size), now, check);
    FUZZ_REQUIRE(reader.pending() <= kPanelMaxFrame + 1);
  }
#elif defined(FUZZ_UPLINK)
  static uint8_t buf[1024];
  UplinkReassembler reader(buf, sizeof(buf), static_cast<int64_t>(kPartialFrameMs), kPanelMaxFrame);
  Frames frames;
  vfuzz::ChunkWalk walk(data, size);
  vfuzz::Chunk c{};
  uint64_t now = 0;
  while (walk.next(&c)) {
    if (c.reset) {
      reader.reset();
      continue;
    }
    now += c.wait_ms;
    FUZZ_REQUIRE(reader.feed(ByteView(c.data, c.size), now, frames).ok());
    FUZZ_REQUIRE(reader.pending() < sizeof(buf) - 64);
  }
#elif defined(FUZZ_CLOUD)
  static uint8_t buf[vfuzz::kCloudMax + 128];
  CloudReader reader(buf, sizeof(buf), vfuzz::kCloudMax);
  Frames frames;
  vfuzz::ChunkWalk walk(data, size);
  vfuzz::Chunk c{};
  while (walk.next(&c)) {
    if (c.reset) {
      reader.reset();
      continue;
    }
    FUZZ_REQUIRE(reader.feed(ByteView(c.data, c.size), frames).ok());
    FUZZ_REQUIRE(reader.pending() <= vfuzz::kCloudMax);
  }
#elif defined(FUZZ_CLOUD_PARSE)
  const CloudFrame f = cloud_parse(input);
  if (f.ok()) {
    FUZZ_REQUIRE(f.payload.size <= size && f.msg_id >= 0 && f.msg_id <= 9999);
    SoftAesCbc aes;
    FUZZ_REQUIRE(aes.set_key(ByteView(vfuzz::kFixtureKey, 16)) == Status::kOk);
    static uint8_t work[70000];
    CloudFrame clear;
    if (cloud_unseal(f, aes, work, sizeof(work), &clear) == Status::kOk)
      FUZZ_REQUIRE(clear.trailer.size == kDc09StampLen);
    static uint8_t again[70000];
    // A clear frame built back from its parts parses to the same parts.
    char type[32], account[32], panel[32];
    if (f.type.size < sizeof(type) && f.account.size < sizeof(account) && f.panel_id.size < sizeof(panel) && f.has_account &&
        f.has_panel_id && f.header.size == 1 + f.account.size + 1 + f.panel_id.size && f.trailer.size == 0 &&
        f.type.size >= 4 && std::memcmp(f.type.data, "VIS-", 4) == 0 && std::memchr(f.type.data, 0, f.type.size) == nullptr &&
        std::memchr(f.account.data, 0, f.account.size) == nullptr && std::memchr(f.panel_id.data, 0, f.panel_id.size) == nullptr) {
      std::memcpy(type, f.type.data, f.type.size);
      type[f.type.size] = '\0';
      std::memcpy(account, f.account.data, f.account.size);
      account[f.account.size] = '\0';
      std::memcpy(panel, f.panel_id.data, f.panel_id.size);
      panel[f.panel_id.size] = '\0';
      const Result<size_t> built = cloud_build(type, f.msg_id, account, panel, f.payload, nullptr, again, sizeof(again));
      if (built.ok())
        FUZZ_REQUIRE(cloud_parse(ByteView(again, built.value)).ok());
    }
  }
#elif defined(FUZZ_CLASSIFY)
  const CloudVerdict v = cloud_classify(input);
  if (v.allowed()) {
    FUZZ_REQUIRE(size >= 4 && size <= kPanelMaxFrame && panel_frame_valid(input) && cloud_uplink_single(input));
    (void) cloud_line_single(input);
  }
  // The request and reply matchers take any split of the input.
  if (size >= 2) {
    const size_t cut = data[0] % size;
    (void) cloud_is_reply(ByteView(data, cut), ByteView(data + cut, size - cut));
  }
  render_all(input);
#elif defined(FUZZ_B0_WALKER)
  B0RecordWalker walk(input);
  B0Record r{};
  size_t used = 0;
  while (walk.next(&r)) {
    FUZZ_REQUIRE(r.payload.data >= data && r.payload.data + r.payload.size <= data + size);
    used++;
  }
  FUZZ_REQUIRE(used <= size / 4);
  (void) msg_parse_b0(input);
  (void) msg_parse_index_reply(input);
  (void) msg_parse_table_reply(input);
  (void) msg_parse_3f(input);
  (void) msg_parse_3c(input);
  (void) msg_is_valid(input);
  const B0Items items = b0_request_items(input);
  FUZZ_REQUIRE(items.count <= 256);
  ByteView records[64];
  size_t count = 0;
  (void) b0_reply_records(input, records, 64, &count);
  render_all(input);
#elif defined(FUZZ_DC09_UNSEAL)
  SoftAesCbc aes;
  FUZZ_REQUIRE(aes.set_key(ByteView(vfuzz::kFixtureKey, 16)) == Status::kOk);
  static uint8_t work[70000];
  ByteView got, stamp;
  if (dc09_unseal(aes, input, work, sizeof(work), &got, &stamp) == Status::kOk)
    FUZZ_REQUIRE(dc09_parse_stamp(stamp).ok());
  // Sealing the input as data and opening it again gives it back.
  static uint8_t text[140000];
  static const uint8_t kStamp[] = "_04:05:06,02-03-2001";
  struct Fixed : Random {
    uint32_t n = 0;
    uint32_t next_u32() override { return n++; }
  } random;
  const Result<size_t> sealed = dc09_seal(aes, input, ByteView(kStamp, kDc09StampLen), random, true, text, sizeof(text));
  FUZZ_REQUIRE(sealed.ok());
  FUZZ_REQUIRE(dc09_unseal(aes, ByteView(text, sealed.value), work, sizeof(work), &got, &stamp) == Status::kOk);
  // The data comes back from after the pad's bar: a bar in the data itself is the only way
  // it can be shorter, and then what comes back is a tail of it.
  FUZZ_REQUIRE(got.size <= size && std::memcmp(got.data, data + size - got.size, got.size) == 0);
#elif defined(FUZZ_HTTP_REPLY)
  static uint8_t work[kHttpMaxReply + 16];
  const Result<HttpReply> reply = http_parse_reply(input, work, sizeof(work));
  if (reply.ok())
    FUZZ_REQUIRE(reply.value.body.size <= kHttpMaxReply);
  (void) film_parse_reply(input, work, sizeof(work));
  const UpdateReply ka = keepalive_poll_result(input, work, sizeof(work));
  FUZZ_REQUIRE(ka.interval_ms >= 5000 && ka.interval_ms <= 60000);
#elif defined(FUZZ_UPDATE_JSON)
  const UpdateReply got = keepalive_parse_reply(input);
  FUZZ_REQUIRE(got.interval_ms >= 5000 && got.interval_ms <= 60000);
  FUZZ_REQUIRE(got.ok || (got.interval_ms == kKeepAliveDefaultMs && !got.connect));
#else
#error "define one FUZZ_<target>"
#endif
  return 0;
}
