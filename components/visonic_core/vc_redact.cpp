// Mirrors the reference tree: pl31 codec redact_panel and
// mask_panel_id, pl31 session _mask_raw and _raw_for_log, panel_config/frames.py redact.
// The rule for the panel line (Redactor::panel_frame) is this repo's own (gate G-N13).
#include <cstring>

#include "vc_log.h"
#include "vc_panel_msg.h"

namespace vcore {

namespace {

constexpr uint8_t kStart = 0x0D;
constexpr uint8_t kEnd = 0x0A;

bool log_clear(ByteView p) {
  if (p.size < 2 || p[0] != kStart)
    return false;
  if (p[1] == 0x02 || p[1] == 0x06 || p[1] == 0xA2)
    return true;
  return p.size > 2 && ((p[1] == 0xB0 && p[2] == 0x01) || (p[1] == 0xAD && (p[2] == 0x0A || p[2] == 0x0B)));
}

bool touches(uint32_t addr, uint32_t count, const AddrRange *ranges, size_t range_count) {
  const uint32_t last = addr + count - 1;
  for (size_t i = 0; i < range_count; i++) {
    const uint32_t low = ranges[i].first <= ranges[i].second ? ranges[i].first : ranges[i].second;
    const uint32_t high = ranges[i].first <= ranges[i].second ? ranges[i].second : ranges[i].first;
    if (addr <= high && last >= low)
      return true;
  }
  return false;
}

void hide(bool *hidden, size_t size, size_t start, size_t stop) {
  for (size_t i = start; i < stop && i < size; i++)
    hidden[i] = true;
}

// Which bytes of a frame the settings rule hides.
void settings_mask(ByteView raw, const AddrRange *ranges, size_t range_count, bool ranges_known, bool *hidden) {
  const size_t size = raw.size;
  for (size_t i = 0; i < size; i++)
    hidden[i] = false;
  if (size == 0 || raw[0] != kStart) {
    hide(hidden, size, 0, size);
    return;
  }
  if (!msg_structure_ok(raw)) {
    hide(hidden, size, 2, raw[size - 1] == kEnd ? size - 1 : size);
    return;
  }
  const uint8_t type = raw[1];
  if (type == 0x24) {
    hide(hidden, size, 2, size - 2);
  } else if (type == 0x3B || type == 0x3D || type == 0x3F) {
    const uint32_t count = raw[4];
    if (count != 0 && (!ranges_known || touches(static_cast<uint32_t>(raw[2] | raw[3] << 8), count, ranges, range_count)))
      hide(hidden, size, 5, 5 + count);
  } else if (type == kMsgB0) {
    const size_t data_end = 5u + raw[4];
    if (raw[2] == kB0Write || raw[2] == kB0Delete)
      hide(hidden, size, 5, data_end < 7 ? data_end : 7);
    else if (raw[3] == kB0Settings || raw[3] == kB0Table)
      hide(hidden, size, 5 + 7, data_end);
  }
  for (size_t i = 0; i < size; i++) {
    if (hidden[i]) {
      hidden[size - 2] = true;
      break;
    }
  }
}

size_t put_text(char *out, size_t cap, size_t at, const char *text) {
  while (*text != '\0' && at + 1 < cap)
    out[at++] = *text++;
  return at;
}

size_t put_hex(char *out, size_t cap, size_t at, uint8_t value) {
  const char *digits = "0123456789abcdef";
  if (at + 1 < cap)
    out[at++] = digits[value >> 4];
  if (at + 1 < cap)
    out[at++] = digits[value & 0x0F];
  return at;
}

size_t put_number(char *out, size_t cap, size_t at, size_t value) {
  char digits[24];
  size_t count = 0;
  do {
    digits[count++] = static_cast<char>('0' + value % 10);
    value /= 10;
  } while (value != 0);
  while (count > 0 && at + 1 < cap)
    out[at++] = digits[--count];
  return at;
}

}  // namespace

size_t RedactedFrame::render(char *out, size_t cap) const {
  if (cap == 0)
    return 0;
  size_t at = 0;
  switch (style_) {
    case Style::kLengthOnly:
      at = put_text(out, cap, at, "<");
      at = put_number(out, cap, at, frame_size_);
      at = put_text(out, cap, at, " bytes>");
      break;
    case Style::kHidden:
      at = put_text(out, cap, at, "<redacted>");
      break;
    case Style::kMasked:
    case Style::kSummary:
      for (size_t i = 0; i < shown_count_; i++) {
        if (i > 0)
          at = put_text(out, cap, at, " ");
        at = hidden(i) ? put_text(out, cap, at, "**") : put_hex(out, cap, at, shown_[i]);
      }
      if (style_ == Style::kSummary && suffix_) {
        at = put_text(out, cap, at, " <");
        at = put_number(out, cap, at, summary_count_);
        at = put_text(out, cap, at, " bytes redacted>");
      }
      break;
  }
  out[at] = '\0';
  return at;
}

RedactedFrame Redactor::length_only(size_t frame_size) {
  RedactedFrame out;
  out.frame_size_ = static_cast<uint16_t>(frame_size > UINT16_MAX ? UINT16_MAX : frame_size);
  return out;
}

RedactedFrame Redactor::cloud_payload(ByteView payload) {
  RedactedFrame out = length_only(payload.size);
  out.style_ = RedactedFrame::Style::kSummary;
  const bool clear = log_clear(payload) && payload.size <= RedactedFrame::kMaxShown;
  const size_t keep = clear ? payload.size : (payload.size < 2 ? payload.size : 2);
  if (keep > 0)
    std::memcpy(out.shown_, payload.data, keep);
  out.shown_count_ = static_cast<uint16_t>(keep);
  const size_t hidden = payload.size > 2 ? payload.size - 2 : 0;
  out.summary_count_ = static_cast<uint16_t>(hidden > UINT16_MAX ? UINT16_MAX : hidden);
  out.suffix_ = !clear;
  return out;
}

RedactedFrame Redactor::masked(ByteView frame, const bool *hide_byte) {
  RedactedFrame out = length_only(frame.size);
  if (frame.size > RedactedFrame::kMaxShown) {
    // Too long to show byte by byte: nothing of it is shown.
    out.style_ = RedactedFrame::Style::kHidden;
    return out;
  }
  out.style_ = RedactedFrame::Style::kMasked;
  for (size_t i = 0; i < frame.size; i++) {
    if (hide_byte[i]) {
      out.mask_[i / 8] = static_cast<uint8_t>(out.mask_[i / 8] | (1u << (i % 8)));
      out.shown_[i] = 0;
    } else {
      out.shown_[i] = frame[i];
    }
  }
  out.shown_count_ = static_cast<uint16_t>(frame.size);
  return out;
}

RedactedFrame Redactor::settings_frame(ByteView frame, const AddrRange *ranges, size_t range_count, bool ranges_known) {
  bool hidden[RedactedFrame::kMaxShown] = {};
  if (frame.size > RedactedFrame::kMaxShown)
    return masked(frame, hidden);  // shown as nothing; the mask is not read
  settings_mask(frame, ranges, range_count, ranges_known, hidden);
  return masked(frame, hidden);
}

RedactedFrame Redactor::panel_frame(ByteView frame) {
  bool hidden[RedactedFrame::kMaxShown] = {};
  if (frame.size > RedactedFrame::kMaxShown)
    return masked(frame, hidden);
  settings_mask(frame, nullptr, 0, false, hidden);
  if (frame.size >= 2) {
    const uint8_t type = frame[1];
    if (type == 0xA0 || type == 0xA1 || type == 0xAA || type == 0xAB || type == 0xE1) {
      hide(hidden, frame.size, 2, frame[frame.size - 1] == kEnd ? frame.size - 1 : frame.size);
    }
  }
  return masked(frame, hidden);
}

RedactedFrame Redactor::cloud_frame(ByteView payload, ByteView raw, const char *panel_id) {
  RedactedFrame out = length_only(raw.size);
  if (!log_clear(payload) || payload.size > RedactedFrame::kMaxShown || raw.size > RedactedFrame::kMaxShown) {
    out.style_ = RedactedFrame::Style::kHidden;
    return out;
  }
  uint8_t masked_raw[RedactedFrame::kMaxShown];
  const size_t size = mask_panel_id_in(raw, panel_id, masked_raw, sizeof(masked_raw));
  if (size == 0 && raw.size != 0) {
    out.style_ = RedactedFrame::Style::kHidden;
    return out;
  }
  bool none[RedactedFrame::kMaxShown] = {};
  return masked(ByteView(masked_raw, size), none);
}

size_t mask_panel_id(const char *panel_id, char *out, size_t cap) {
  size_t at = put_text(out, cap, 0, "****");
  const size_t len = panel_id == nullptr ? 0 : std::strlen(panel_id);
  const size_t from = len > 2 ? len - 2 : 0;
  for (size_t i = from; i < len && at + 1 < cap; i++)
    out[at++] = panel_id[i];
  if (cap > 0)
    out[at] = '\0';
  return at;
}

size_t mask_panel_id_in(ByteView raw, const char *panel_id, uint8_t *out, size_t cap) {
  const size_t id_len = panel_id == nullptr ? 0 : std::strlen(panel_id);
  // The three forms of the id: as given, upper case, lower case.
  char forms[3][32];
  size_t form_count = 0;
  if (id_len > 0 && id_len < sizeof(forms[0])) {
    for (int kind = 0; kind < 3; kind++) {
      char *f = forms[form_count];
      for (size_t i = 0; i < id_len; i++) {
        char c = panel_id[i];
        if (kind == 1 && c >= 'a' && c <= 'z')
          c = static_cast<char>(c - 'a' + 'A');
        if (kind == 2 && c >= 'A' && c <= 'Z')
          c = static_cast<char>(c - 'A' + 'a');
        f[i] = c;
      }
      f[id_len] = '\0';
      bool seen = false;
      for (size_t k = 0; k < form_count; k++)
        seen = seen || std::strcmp(forms[k], f) == 0;
      if (!seen)
        form_count++;
    }
  }
  size_t at = 0;
  size_t i = 0;
  while (i < raw.size) {
    bool replaced = false;
    if (raw[i] == '#') {
      for (size_t k = 0; k < form_count && !replaced; k++) {
        if (i + 1 + id_len < raw.size && std::memcmp(raw.data + i + 1, forms[k], id_len) == 0 && raw[i + 1 + id_len] == '[') {
          char masked_id[40];
          const size_t n = mask_panel_id(forms[k], masked_id, sizeof(masked_id));
          if (at + n + 2 > cap)
            return 0;
          out[at++] = '#';
          std::memcpy(out + at, masked_id, n);
          at += n;
          out[at++] = '[';
          i += id_len + 2;
          replaced = true;
        }
      }
    }
    if (!replaced) {
      if (at >= cap)
        return 0;
      out[at++] = raw[i++];
    }
  }
  return at;
}

}  // namespace vcore
