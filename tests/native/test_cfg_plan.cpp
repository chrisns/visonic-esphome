// The read planner of the config engine (vc_cfg_plan.h) against the eng_plan vectors, and
// gate G-K03: a merged read never bridges a secret byte.
#include <cstring>

#include "vc_cfg_plan.h"
#include "vt.h"
#include "vt_vectors.h"

using vcore::CfgSpan;
using vcore::MapAccess;
using vcore::MapSetting;
using vcore::PanelMap;
using vcore::Result;
using vcore::Status;

namespace {

PanelMap pm30() { return PanelMap::find(8, 63).value; }

}  // namespace

// Gate G-K03, on spans built by hand around the download code (0x20E, two bytes), which is
// secret on every panel whatever the map says.
VT_TEST(gate_k03_read_plan_never_covers_a_sensitive_byte) {
  const PanelMap map = pm30();
  CfgSpan spans[2] = {{0x200, 2}, {0x212, 1}};  // the gap 0x202..0x211 holds 0x20E
  CfgSpan out[4];
  Result<size_t> n = vcore::cfg_plan_reads(map, spans, 2, 64, out, 4);
  VT_CHECK(n.ok() && n.value == 2);
  VT_CHECK(out[0].addr == 0x200 && out[0].nbytes == 2 && out[1].addr == 0x212 && out[1].nbytes == 1);
  // The same spans away from any secret are merged.
  CfgSpan clear[2] = {{0x300, 2}, {0x312, 1}};
  n = vcore::cfg_plan_reads(map, clear, 2, 64, out, 4);
  VT_CHECK(n.ok() && n.value == 1 && out[0].addr == 0x300 && out[0].nbytes == 0x13);
  // A block is at most 0xB0 bytes.
  CfgSpan wide[2] = {{0x1000, 1}, {0x1000 + 0xB0, 1}};
  n = vcore::cfg_plan_reads(map, wide, 2, 0xB0, out, 4);
  VT_CHECK(n.ok() && n.value == 2);
  // Too many reads for the caller's room, an empty span, a span past the top: refused.
  CfgSpan far[3] = {{0x1000, 1}, {0x2000, 1}, {0x3000, 1}};
  VT_CHECK(vcore::cfg_plan_reads(map, far, 3, 16, out, 2).status == Status::kOverflow);
  CfgSpan empty[1] = {{0x1000, 0}};
  VT_CHECK(vcore::cfg_plan_reads(map, empty, 1, 16, out, 2).status == Status::kBadArgument);
  CfgSpan top[1] = {{0xFFFF, 2}};
  VT_CHECK(vcore::cfg_plan_reads(map, top, 1, 16, out, 2).status == Status::kBadArgument);
}

#if !defined(VT_BAREMETAL)
VT_TEST(eng_plan_vectors) {
  const PanelMap map = pm30();
  vt::VectorFile file("eng_plan");
  vt::JsonLine line;
  static char keys[1024], reads[512];
  int secrets = 0;
  while (file.next(&line)) {
    vt::str_of(line, "keys", keys, sizeof(keys));
    CfgSpan spans[32];
    size_t n = 0;
    vt::ListWalk walk(keys, '|');
    const char *item = nullptr;
    size_t len = 0;
    while (walk.next(&item, &len)) {
      char key[96];
      VT_CHECK(len < sizeof(key) && n < 32);
      if (len >= sizeof(key) || n >= 32)
        break;
      std::memcpy(key, item, len);
      key[len] = '\0';
      const Result<MapSetting> s = map.by_key(key);
      VT_CHECK(s.ok());
      if (!s.ok())
        continue;
      // The spans come the way the engine gets them: without a pass. None of these
      // settings is secret, so the gate hands every span out.
      secrets += vcore::map_is_secret(s.value) ? 1 : 0;
      const Result<MapAccess> at = vcore::map_access(s.value);
      VT_CHECK(at.ok());
      spans[n++] = CfgSpan{at.value.addr, at.value.nbytes};
    }
    CfgSpan out[32];
    const Result<size_t> got =
        vcore::cfg_plan_reads(map, spans, n, static_cast<uint16_t>(vt::vec_int(line, "merge_gap")), out, 32);
    VT_CHECK(got.ok());
    char text[512];
    size_t used = 0;
    for (size_t i = 0; got.ok() && i < got.value; i++)
      used += static_cast<size_t>(std::snprintf(text + used, sizeof(text) - used, "%s%u:%u", i == 0 ? "" : ",",
                                                static_cast<unsigned>(out[i].addr), static_cast<unsigned>(out[i].nbytes)));
    text[used] = '\0';
    vt::str_of(line, "x_reads", reads, sizeof(reads));
    VT_CHECK(std::strcmp(text, reads) == 0);
    if (std::strcmp(text, reads) != 0)
      std::printf("eng_plan %s: got %s, want %s\n", file.id(), text, reads);
  }
  file.finish();
  VT_CHECK(secrets == 0);
  std::printf("eng_plan: %d vectors, every span had through the gate without a pass\n", file.count());
}
#endif
