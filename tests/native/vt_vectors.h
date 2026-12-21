#pragma once
// Reading the vector families of tests/vectors, and the inventory that proves every family
// is read by some test.
//
// A test opens a family with VectorFile, walks its lines and compares. When the walk ends
// cleanly the family is recorded as consumed, with the number of vectors read and the number
// that failed a check. After every test has run, vector_inventory() (called by main) reads
// MANIFEST.jsonl and fails when a family of it, or a .jsonl file of the directory, was read by
// no test and is not on the list of families that are not ported (kNotPorted in
// vt_vectors.cpp, each with its reason from the design's triage).
//
// None of this exists in the bare-metal build, which has no files.

#if !defined(VT_BAREMETAL)

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"
#include "vt.h"
#include "vt_jsonl.h"

namespace vt {

class VectorFile {
 public:
  // Opens tests/vectors/<family>.jsonl and checks its header.
  explicit VectorFile(const char *family);
  ~VectorFile();
  VectorFile(const VectorFile &) = delete;
  VectorFile &operator=(const VectorFile &) = delete;

  // The next vector, checked against the fixture rules. Sets vt::g_where to its id.
  bool next(JsonLine *line);
  // After the last line: the count is the header's, and the family is recorded as consumed.
  void finish();
  int count() const { return check_.body_lines(); }
  const char *id() const { return id_; }

 private:
  const char *family_;
  char path_[160];
  JsonFile *reader_ = nullptr;
  FixtureCheck check_;
  bool opened_ = false;
  int failures_before_ = 0;
  char id_[32] = "";
};

// Record a family as read by a test (VectorFile::finish does it; test_map.cpp's own reader too).
void vector_family_consumed(const char *family, int vectors, int failed_checks);

// The inventory. Prints one line per family and returns the number of problems.
int vector_inventory();

// Small readers of a vector's keys. A missing key gives the fallback (and is not a failure:
// "missing means none" in the format).
int64_t vec_int(const JsonLine &line, const char *key, int64_t fallback = 0);
bool vec_bool(const JsonLine &line, const char *key);
// Hex bytes into a static buffer of the caller's. False when the key is missing.
bool hex_of(const JsonLine &line, const char *key, uint8_t *out, size_t cap, size_t *len);
vcore::ByteView hex_view(const JsonLine &line, const char *key, uint8_t *out, size_t cap);
// The string value; "" when missing. The buffer is the caller's.
const char *str_of(const JsonLine &line, const char *key, char *out, size_t cap);
// Compares bytes with the hex string of a key.
bool hex_equals(const JsonLine &line, const char *key, vcore::ByteView bytes);
bool text_equals(const JsonLine &line, const char *key, const char *text, size_t len);

// Walks the items of a list value: "a,b,c" (or another separator). Empty text: no items.
class ListWalk {
 public:
  ListWalk(const char *text, char separator) : at_(text), sep_(separator) {}
  bool next(const char **item, size_t *len);

 private:
  const char *at_;
  char sep_;
  bool done_ = false;
  bool after_sep_ = false;
};

// Decodes len hex characters. False on a bad digit, odd length or overflow.
bool decode_hex(const char *text, size_t len, uint8_t *out, size_t cap, size_t *size);

}  // namespace vt

#endif  // !VT_BAREMETAL
