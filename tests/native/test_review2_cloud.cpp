// Fixes from the integration's second review (cloud), each with the reviewer's experiment made
// a test. B1: with cloud.allow_code_reads off (the schema default) a table read the gate cannot
// parse, or an ask list that names a code-bearing sub-command, must not carry a code up.
#include <chrono>
#include <cstdio>
#include <cstring>

#include "vt.h"
#include "vc_aes.h"
#include "vc_cloud_gate.h"
#include "vc_dc09.h"
#include "vc_panel_reader.h"
#include "vt_cloud_rig.h"

#if !VCORE_OBSERVER && !defined(VT_BAREMETAL)

using vcore::ByteView;
using vcore::CloudDrop;
using vcore::CloudFlags;
using vcore::ms_t;
using vt::CloudRig;

namespace {

struct Frame {
  uint8_t bytes[vcore::kPanelMaxFrame];
  size_t len = 0;
  Frame() = default;
  Frame(std::initializer_list<uint8_t> body) {
    uint8_t b[vcore::kPanelMaxFrame];
    size_t n = 0;
    for (uint8_t x : body)
      b[n++] = x;
    len = vt::panel_frame(b, n, bytes);
  }
  ByteView view() const { return ByteView(bytes, len); }
};

const Frame kStatusRead{0xA2, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
const Frame kArmAway{0xA1, 0x00, 0x00, 0x05, 0x12, 0x34, 0x07, 0x00, 0x00, 0x00, 0x00, 0x43};
const Frame kJunk{0x3D, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};  // refused class
const Frame kHangup{0xAD, 0x0A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
const Frame kA5{0xA5, 0x00, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43};
const Frame kEnter{0x09};
const Frame kExit{0x0F};
const uint8_t kPanelAckPl[] = {0x0D, 0x02, 0x43, 0xBA, 0x0A};

uint16_t ask(CloudRig &r, const Frame &f, ms_t run = 200, uint16_t id = 0) {
  const uint16_t got = r.peer.request(f.view(), id);
  r.run_for(run);
  return got;
}
void panel(CloudRig &r, const Frame &f) { r.panel(f.bytes, f.len); }
void panel_ack(CloudRig &r) { r.panel(kPanelAckPl, sizeof(kPanelAckPl)); }

bool cloud_got_bytes(const CloudRig &r, size_t from, uint8_t a, uint8_t b) {
  for (size_t i = from; i < r.peer.count; i++) {
    const vt::CloudPeer::Got &g = r.peer.got[i];
    if (std::strcmp(g.type, "VIS-BBA") != 0)
      continue;
    for (size_t k = 0; k + 1 < g.len; k++)
      if (g.payload[k] == a && g.payload[k + 1] == b)
        return true;
  }
  return false;
}

}  // namespace

VT_TEST(r2_unparsed_table_read_carries_no_code_with_code_reads_off) {
  CloudRig &r = vt::cloud_rig(CloudFlags());  // every flag off
  VT_CHECK(r.connect());
  const size_t base = r.peer.count;
  const Frame odd{0xB0, 0x01, 0x42, 0x08, 0x06, 0xFF, 0x08, 0x0C, 0x03, 0x0F, 0x00, 0x00, 0x43};
  const uint16_t id = ask(r, odd, 100);
  std::printf("R2-3: B0 written to the panel: %zu, ack %zu\n", r.wire_type(0xB0), r.peer.acks_for(id));
  panel_ack(r);
  const Frame reply{0xB0, 0x03, 0x42, 0x08, 0xFF, 0x08, 0x0C, 0x04, 0x0F, 0x00, 0x56, 0x78, 0x43};
  panel(r, reply);
  r.run_for(2000);
  const bool leaked = cloud_got_bytes(r, base, 0x56, 0x78);
  std::printf("R2-3: code bytes of table 0x000F reached the cloud: %d\n", leaked ? 1 : 0);
  VT_CHECK(!leaked);
}

// R2-4: schema defaults. An ask-list read (B0 01 17) naming sub-command 42: code_read() says 0,
// the matcher takes any 42 reply.
VT_TEST(r2_ask_list_for_42_carries_no_code_with_code_reads_off) {
  CloudRig &r = vt::cloud_rig(CloudFlags());
  VT_CHECK(r.connect());
  const size_t base = r.peer.count;
  const Frame ask17{0xB0, 0x01, 0x17, 0x06, 0x00, 0xFF, 0x08, 0x00, 0x01, 0x42, 0x43};
  const uint16_t id = ask(r, ask17, 100);
  std::printf("R2-4: B0 17 written: %zu, ack %zu\n", r.wire_type(0xB0), r.peer.acks_for(id));
  panel_ack(r);
  const Frame reply{0xB0, 0x03, 0x42, 0x08, 0xFF, 0x08, 0x0C, 0x04, 0x0F, 0x00, 0x56, 0x78, 0x43};
  panel(r, reply);
  r.run_for(2000);
  const bool leaked = cloud_got_bytes(r, base, 0x56, 0x78);
  std::printf("R2-4: code bytes reached the cloud: %d\n", leaked ? 1 : 0);
  VT_CHECK(!leaked);
}

#endif
