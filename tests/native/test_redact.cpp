// The redaction rules that need no vector file: gate G-N13 and the shape of a RedactedFrame.
// These also run bare-metal.
#include <cstring>

#include "vc_log.h"
#include "vc_panel_frame.h"
#include "vc_panel_msg.h"
#include "vt.h"

using namespace vcore;

namespace {

char g_text[RedactedFrame::kMaxText];

// The fixture codes (INDEX.md section 12) in every form a log line could carry them.
bool shows_a_code(const char *text) {
  static const char *const kForms[] = {"12 34", "56 78", "1234", "5678"};
  for (const char *form : kForms) {
    if (std::strstr(text, form) != nullptr)
      return true;
  }
  return false;
}

size_t frame_of(const char *hex_body, uint8_t *out) {
  uint8_t body[64];
  size_t n = 0;
  for (const char *p = hex_body; p[0] != '\0' && p[1] != '\0'; p += 2) {
    body[n++] = static_cast<uint8_t>(hex_value(static_cast<uint8_t>(p[0])) << 4 | hex_value(static_cast<uint8_t>(p[1])));
  }
  return build_panel_frame(ByteView(body, n), out, 80).value;
}

}  // namespace

VT_TEST(gate_n13_enrol_bypass_baud_frames_are_redacted) {
  // pyvisonic's send table with the fixture codes in place of its 99 99 and AA AA fields.
  static const char *const kFrames[] = {
      "ab0a00001234000000000043",              // enrol (the download code in this build: 56 78 below)
      "ab0a00005678000000000043",              // enrol with the download code
      "a10000051234070000000043",              // arm away
      "a100000b1234000000000043",              // mute
      "aa1234123456780000000043",              // bypass, PowerMax form
      "b000410d567801ff280c050100bbbb000543",  // set baud (B0 00 41, download code first)
      "b0003e0a123405ff08020300000143",        // siren (B0 00 3E, user code first)
      "b0004709123400ff080c02990743",          // siren mode
      "2400005678000000000000",                // download login
      "e1123443",                              // PowerLink bridge
      "a00000001234000000000043",              // event log request
  };
  for (const char *hex : kFrames) {
    uint8_t frame[80];
    const size_t n = frame_of(hex, frame);
    const RedactedFrame redacted = Redactor::panel_frame(ByteView(frame, n));
    redacted.render(g_text, sizeof(g_text));
    vt::g_where = hex;
    VT_CHECK(!shows_a_code(g_text));
    VT_CHECK(redacted.frame_size() == n);
    // The cloud's rule fails closed on all of them as well.
    Redactor::cloud_payload(ByteView(frame, n)).render(g_text, sizeof(g_text));
    VT_CHECK(!shows_a_code(g_text));
  }
  vt::g_where = "";
  // The control: a status request carries no code and is shown whole by both rules.
  uint8_t frame[80];
  const size_t n = frame_of("a200003f0000000000000043", frame);
  Redactor::panel_frame(ByteView(frame, n)).render(g_text, sizeof(g_text));
  VT_CHECK(std::strstr(g_text, "**") == nullptr);
  VT_CHECK(std::strstr(g_text, "a2 00 00 3f") != nullptr);
  // And a planted code in a class that shows its bytes is found by the scan.
  const size_t planted = frame_of("a20000123400000000000043", frame);
  Redactor::panel_frame(ByteView(frame, planted)).render(g_text, sizeof(g_text));
  VT_CHECK(shows_a_code(g_text));
}

VT_TEST(redacted_frame_text_forms) {
  char text[64];
  VT_CHECK(Redactor::length_only(17).render(text, sizeof(text)) == 10 && std::strcmp(text, "<17 bytes>") == 0);
  const uint8_t ack[] = {0x0D, 0x02, 0xFD, 0x0A};
  Redactor::cloud_payload(ByteView(ack, 4)).render(text, sizeof(text));
  VT_CHECK(std::strcmp(text, "0d 02 fd 0a") == 0);
  const uint8_t arm[] = {0x0D, 0xA1, 0x00, 0x00, 0x05, 0x12, 0x34};
  Redactor::cloud_payload(ByteView(arm, sizeof(arm))).render(text, sizeof(text));
  VT_CHECK(std::strcmp(text, "0d a1 <5 bytes redacted>") == 0);
  // A text buffer that is too small is cut, never overrun.
  char tiny[5];
  VT_CHECK(Redactor::cloud_payload(ByteView(ack, 4)).render(tiny, sizeof(tiny)) == 4 && std::strcmp(tiny, "0d 0") == 0);
  // Too long to show byte by byte: nothing is shown.
  static uint8_t big[RedactedFrame::kMaxShown + 1];
  big[0] = 0x0D;
  big[1] = 0x02;
  Redactor::settings_frame(ByteView(big, sizeof(big)), nullptr, 0, false).render(text, sizeof(text));
  VT_CHECK(std::strcmp(text, "<redacted>") == 0);
}
