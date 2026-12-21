#include "vh_json.h"

#include <cstdio>
#include <cstring>

namespace esphome::visonic {

void JsonOut::clear() {
  len_ = 0;
  overflow_ = false;
  after_key_ = false;
  depth_ = 0;
  first_ = 1;
  terminate_();
}

void JsonOut::raw_(const char *text, size_t length) {
  if (overflow_)
    return;
  // One byte is kept for the closing zero, so data() is always a C string.
  if (cap_ == 0 || len_ + length + 1 > cap_) {
    overflow_ = true;
    return;
  }
  std::memcpy(buf_ + len_, text, length);
  len_ += length;
  terminate_();
}

void JsonOut::comma_() {
  if (after_key_) {
    after_key_ = false;
    return;
  }
  const uint32_t bit = 1u << depth_;
  if ((first_ & bit) != 0) {
    first_ &= ~bit;
  } else {
    raw_(',');
  }
}

void JsonOut::begin_object() {
  comma_();
  raw_('{');
  if (depth_ < 31)
    depth_++;
  first_ |= 1u << depth_;
}

void JsonOut::end_object() {
  if (depth_ > 0)
    depth_--;
  raw_('}');
}

void JsonOut::begin_array() {
  comma_();
  raw_('[');
  if (depth_ < 31)
    depth_++;
  first_ |= 1u << depth_;
}

void JsonOut::end_array() {
  if (depth_ > 0)
    depth_--;
  raw_(']');
}

void JsonOut::key(const char *name) {
  comma_();
  string_(name, name != nullptr ? std::strlen(name) : 0);
  raw_(':');
  after_key_ = true;
}

void JsonOut::str(const char *text) { str_n(text, text != nullptr ? std::strlen(text) : 0); }

void JsonOut::str_n(const char *text, size_t length) {
  comma_();
  string_(text, length);
}

void JsonOut::string_(const char *text, size_t length) {
  raw_('"');
  for (size_t n = 0; n < length; n++) {
    const char ch = text[n];
    const auto byte = static_cast<unsigned char>(ch);
    if (ch == '"' || ch == '\\') {
      const char pair[2] = {'\\', ch};
      raw_(pair, 2);
    } else if (byte < 0x20) {
      char esc[8];
      const int made = std::snprintf(esc, sizeof(esc), "\\u%04x", static_cast<unsigned>(byte));
      raw_(esc, made > 0 ? static_cast<size_t>(made) : 0);
    } else {
      raw_(ch);
    }
  }
  raw_('"');
}

void JsonOut::num(int64_t value) {
  comma_();
  char text[24];
  const int made = std::snprintf(text, sizeof(text), "%lld", static_cast<long long>(value));
  raw_(text, made > 0 ? static_cast<size_t>(made) : 0);
}

void JsonOut::boolean(bool value) {
  comma_();
  if (value) {
    raw_("true", 4);
  } else {
    raw_("false", 5);
  }
}

void JsonOut::raw_value(const char *json) {
  comma_();
  raw_(json, json != nullptr ? std::strlen(json) : 0);
}

void JsonOut::null() {
  comma_();
  raw_("null", 4);
}

}  // namespace esphome::visonic
