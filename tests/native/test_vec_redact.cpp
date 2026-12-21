// The redaction rules against their vector families: the uplink's (codec_redact), the
// settings side's (frm_redact), the session's whole-frame rule (sess_log_raw) and the
// masked panel id (codec_mask_id). Every text is made by RedactedFrame::render.
#if !defined(VT_BAREMETAL)

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "vc_log.h"
#include "vt.h"
#include "vt_vectors.h"

using namespace vcore;
using vt::hex_equals;
using vt::hex_view;

namespace {
uint8_t g_a[70000];
uint8_t g_b[70000];
char g_text[RedactedFrame::kMaxText];
char g_s1[4096];

bool render_is(const vt::JsonLine &line, const RedactedFrame &frame) {
  const size_t n = frame.render(g_text, sizeof(g_text));
  return vt::text_equals(line, "x_text", g_text, n);
}
}  // namespace

VT_TEST(codec_redact_vectors) {
  vt::VectorFile file("codec_redact");
  vt::JsonLine line;
  while (file.next(&line))
    VT_CHECK(render_is(line, Redactor::cloud_payload(hex_view(line, "payload", g_a, sizeof(g_a)))));
  file.finish();
}

VT_TEST(codec_mask_id_vectors) {
  vt::VectorFile file("codec_mask_id");
  vt::JsonLine line;
  while (file.next(&line)) {
    char out[64];
    const size_t n = mask_panel_id(line.has("panel_id") ? vt::str_of(line, "panel_id", g_s1, sizeof(g_s1)) : nullptr, out, sizeof(out));
    VT_CHECK(vt::text_equals(line, "x_text", out, n));
  }
  file.finish();
}

VT_TEST(frm_redact_vectors) {
  vt::VectorFile file("frm_redact");
  vt::JsonLine line;
  while (file.next(&line)) {
    const ByteView frame = hex_view(line, "frame", g_a, sizeof(g_a));
    vt::str_of(line, "ranges", g_s1, sizeof(g_s1));
    AddrRange ranges[64];
    size_t count = 0;
    const bool known = std::strcmp(g_s1, "none") != 0;
    if (known) {
      vt::ListWalk walk(g_s1, ',');
      const char *item = nullptr;
      size_t len = 0;
      while (walk.next(&item, &len) && count < 64) {
        char *dash = nullptr;
        const unsigned long first = std::strtoul(item, &dash, 10);
        const unsigned long second = std::strtoul(dash + 1, nullptr, 10);
        ranges[count++] = AddrRange{static_cast<uint32_t>(first), static_cast<uint32_t>(second)};
      }
    }
    VT_CHECK(render_is(line, Redactor::settings_frame(frame, ranges, count, known)));
  }
  file.finish();
}

VT_TEST(sess_log_raw_vectors) {
  vt::VectorFile file("sess_log_raw");
  vt::JsonLine line;
  while (file.next(&line)) {
    const ByteView payload = hex_view(line, "payload", g_a, sizeof(g_a));
    const ByteView raw = hex_view(line, "raw", g_a + 35000, 35000);
    const char *id = line.has("panel_id") ? vt::str_of(line, "panel_id", g_s1, sizeof(g_s1)) : nullptr;
    const size_t n = mask_panel_id_in(raw, id, g_b, sizeof(g_b));
    VT_CHECK(n > 0 || raw.size == 0);
    VT_CHECK(hex_equals(line, "x_masked", ByteView(g_b, n)));
    VT_CHECK(render_is(line, Redactor::cloud_frame(payload, raw, id)));
  }
  file.finish();
}

#endif  // !VT_BAREMETAL
