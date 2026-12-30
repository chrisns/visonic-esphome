#pragma once
// JSON, as little of it as HomeKit and the web page need. Reading: one token after another
// from a text that is held whole, no tree, no heap, no recursion. Writing: into a sink that
// takes any amount, because a bridge with many zones lists far more than fits a buffer.

#include <cstddef>
#include <cstdint>

namespace vhome {

class TextSink {
 public:
  virtual void write(const char *data, size_t length) = 0;

 protected:
  ~TextSink() = default;
};

class JsonReader {
 public:
  enum class Token : uint8_t { kObject, kObjectEnd, kArray, kArrayEnd, kKey, kString, kNumber, kTrue, kFalse, kNull, kEnd, kError };

  JsonReader(const char *text, size_t length, char *buffer, size_t cap)
      : text_(text), length_(length), buffer_(buffer), cap_(cap) {}
  Token next();
  // After kKey and kString: the text, zero ended. A string that does not fit is an error.
  const char *text() const { return buffer_; }
  // After kNumber. A fraction is cut off, and a number past the end of the type is its last one.
  int64_t number() const { return number_; }
  // The same without its sign, for a number that may need all 64 bits.
  uint64_t whole() const { return whole_; }
  // Skip the value that comes next, whatever it is. False on an error.
  bool skip();

 private:
  static constexpr uint8_t kDepth = 8;
  Token value_();
  bool string_();
  void space_();

  const char *text_;
  size_t length_;
  size_t at_ = 0;
  char *buffer_;
  size_t cap_;
  int64_t number_ = 0;
  uint64_t whole_ = 0;
  char stack_[kDepth] = {};
  uint8_t depth_ = 0;
  bool want_key_ = false;    // inside an object, before a key
  bool first_ = true;        // nothing yet in this container
  bool done_ = false;
};

class JsonWriter {
 public:
  explicit JsonWriter(TextSink &sink) : sink_(sink) {}
  void raw(const char *text);
  void begin_object() { open_('{'); }
  void end_object() { close_('}'); }
  void begin_array() { open_('['); }
  void end_array() { close_(']'); }
  void key(const char *name);
  void str(const char *value);
  void num(int64_t value);
  void boolean(bool value);
  void null();
  void kv(const char *name, const char *value) { key(name); str(value); }
  void kn(const char *name, int64_t value) { key(name); num(value); }
  void kb(const char *name, bool value) { key(name); boolean(value); }

 private:
  void open_(char c);
  void close_(char c);
  void comma_();
  void text_(const char *value);
  TextSink &sink_;
  bool comma_due_ = false;
};

}  // namespace vhome
