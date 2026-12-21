// The C++ half of the differential (tests/fuzz/differential.py): reads input files and
// prints what the codecs make of each, one JSON line per file, for the Python reference to be
// compared with. Built natively, without the fuzzer.
//
//   replay classify FILE...   the cloud gate's classification of the bytes as one payload
//   replay uplink FILE...     the uplink's panel reassembler over the chunks of the file
//   replay line FILE...       the line's frame reader (R-33) over the chunks of the file
//   replay cloud FILE...      the cloud frame reader over the chunks of the file
#include <cstdio>
#include <cstring>

#include "fuzz_input.h"
#include "vc_cloud_frame.h"
#include "vc_cloud_gate.h"
#include "vc_panel_frame.h"
#include "vc_panel_reader.h"

using namespace vcore;

namespace {

uint8_t g_input[1 << 20];

void hex(ByteView b) {
  for (size_t i = 0; i < b.size; i++)
    std::printf("%02x", b[i]);
}

class Frames : public FrameSink {
 public:
  void on_frame(ByteView frame) override {
    if (count++ > 0)
      std::printf(",");
    hex(frame);
  }
  int count = 0;
};

class Events : public PanelReadSink {
 public:
  void on_read(const PanelReadEvent &e) override {
    // As pyvisonic shows them: a decoded frame, then its acknowledgement, then a fault.
    if (e.what == PanelRead::kFrame)
      item("F", e.frame);
    if (e.ack_owed)
      item("A", e.frame);
    if (e.counts_as_fault)
      item("C", e.frame);
  }
  void item(const char *kind, ByteView frame) {
    std::printf("%s%s", count++ > 0 ? "," : "", kind);
    hex(frame);
  }
  int count = 0;
};

template<typename Feed> void chunks(ByteView input, Feed feed) {
  vfuzz::ChunkWalk walk(input.data, input.size);
  vfuzz::Chunk c{};
  uint64_t now = 0;
  while (walk.next(&c)) {
    now += c.wait_ms;
    feed(c, now);
  }
}

}  // namespace

int main(int argc, char **argv) {
  if (argc < 2)
    return 2;
  const char *mode = argv[1];
  for (int a = 2; a < argc; a++) {
    FILE *f = std::fopen(argv[a], "rb");
    if (f == nullptr)
      return 2;
    const size_t size = std::fread(g_input, 1, sizeof(g_input), f);
    std::fclose(f);
    const ByteView input(g_input, size);
    std::printf("{\"file\":\"%s\",", argv[a]);
    if (std::strcmp(mode, "classify") == 0) {
      const CloudVerdict v = cloud_classify(input);
      static const char *const kWhy[] = {"allowed", "not_frame", "class", "kind", "length", "checksum", "not_single"};
      static const char *const kKind[] = {"", "read", "arm", "write", "download"};
      std::printf("\"why\":\"%s\",\"kind\":\"%s\",\"label\":\"%s\",\"single\":%s}\n", kWhy[static_cast<unsigned>(v.why)],
                  kKind[static_cast<unsigned>(v.kind)], v.allowed() ? v.label : "",
                  size >= 4 && cloud_uplink_single(input) ? "true" : "false");
    } else if (std::strcmp(mode, "uplink") == 0) {
      static uint8_t buf[1024];
      UplinkReassembler r(buf, sizeof(buf), static_cast<int64_t>(kPartialFrameMs), kPanelMaxFrame);
      Frames frames;
      std::printf("\"frames\":\"");
      chunks(input, [&](const vfuzz::Chunk &c, uint64_t now) {
        if (c.reset)
          r.reset();
        else
          (void) r.feed(ByteView(c.data, c.size), now, frames);
      });
      std::printf("\",\"dropped\":%llu,\"pending\":%zu}\n", static_cast<unsigned long long>(r.dropped()), r.pending());
    } else if (std::strcmp(mode, "line") == 0) {
      PanelReader r;
      Events events;
      std::printf("\"events\":\"");
      chunks(input, [&](const vfuzz::Chunk &c, uint64_t now) {
        if (c.reset)
          r.reset();
        else
          r.feed(ByteView(c.data, c.size), now, events);
      });
      std::printf("\",\"pending\":%zu}\n", r.pending());
    } else if (std::strcmp(mode, "cloud") == 0) {
      static uint8_t buf[vfuzz::kCloudMax + 128];
      CloudReader r(buf, sizeof(buf), vfuzz::kCloudMax);
      Frames frames;
      std::printf("\"frames\":\"");
      chunks(input, [&](const vfuzz::Chunk &c, uint64_t) {
        if (c.reset)
          r.reset();
        else
          (void) r.feed(ByteView(c.data, c.size), frames);
      });
      std::printf("\",\"dropped\":%llu,\"pending\":%zu}\n", static_cast<unsigned long long>(r.dropped()), r.pending());
    } else {
      return 2;
    }
  }
  return 0;
}
