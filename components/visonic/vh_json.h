#pragma once
// A JSON writer into one fixed buffer, for action responses (ha-surface.md 7.4).
//
// No heap. A value that does not fit sets `overflow` and writes nothing more, so a caller
// can write a whole record, ask whether it fitted, and if not go back to the mark it took
// before the record. That is the paging rule: records until the next one does not fit,
// then close the object with "next".
//
// Portable: no ESPHome include, so the native tests build it as it is.

#include <cstddef>
#include <cstdint>

namespace esphome::visonic {

class JsonOut {
 public:
  JsonOut(char *buffer, size_t cap) : buf_(buffer), cap_(cap) { clear(); }

  void clear();
  // Room kept back for the closing of the object and of one array: `]`, `,"next":-1}` and
  // the like. A record must fit with this much left, so the close always fits.
  static constexpr size_t kCloseReserve = 48;

  void begin_object();
  void end_object();
  void begin_array();
  void end_array();
  void key(const char *name);
  void str(const char *text);
  void str_n(const char *text, size_t length);
  void num(int64_t value);
  void boolean(bool value);
  void null();
  // A value that is already JSON text (an object kept from earlier). Written as it is.
  void raw_value(const char *json);
  // A key and its value in one call.
  void kv(const char *name, const char *text) {
    key(name);
    str(text);
  }
  void kn(const char *name, int64_t value) {
    key(name);
    num(value);
  }
  void kb(const char *name, bool value) {
    key(name);
    boolean(value);
  }

  // Where to go back to, and going back. A mark keeps the comma state too.
  struct Mark {
    size_t len;
    uint8_t depth;
    uint32_t first;
  };
  Mark mark() const { return Mark{len_, depth_, first_}; }
  void rewind(const Mark &at) {
    len_ = at.len;
    depth_ = at.depth;
    first_ = at.first;
    overflow_ = false;
    terminate_();
  }
  // True when the text written so far fits with the reserve left for the close.
  bool fits_with_reserve() const { return !overflow_ && len_ + kCloseReserve <= cap_; }

  bool overflow() const { return overflow_; }
  const char *data() const { return buf_; }
  size_t size() const { return len_; }
  size_t cap() const { return cap_; }

 private:
  void raw_(const char *text, size_t length);
  void raw_(char ch) { raw_(&ch, 1); }
  void comma_();
  void string_(const char *text, size_t length);
  void terminate_() {
    if (cap_ > 0)
      buf_[len_ < cap_ ? len_ : cap_ - 1] = '\0';
  }

  char *buf_;
  size_t cap_;
  size_t len_ = 0;
  bool overflow_ = false;
  bool after_key_ = false;
  uint8_t depth_ = 0;
  // One bit per nesting level: set while the next value at that level is the first.
  uint32_t first_ = 0;
};

}  // namespace esphome::visonic
