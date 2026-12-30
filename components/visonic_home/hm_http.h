#pragma once
// HTTP/1.1, the part a server for Apple Home and one web page needs. A request is collected
// in a buffer that grows up to a limit, because Home may ask for hundreds of values in one
// line. No chunked request bodies: nobody sends them here, and they are refused.

#include <cstddef>
#include <cstdint>

#include "hm_json.h"

namespace vhome {

// Memory for the few buffers that grow. The ESP32 glue points it at PSRAM.
extern void *(*g_realloc)(void *block, size_t size);

class Buffer final : public TextSink {
 public:
  explicit Buffer(size_t limit) : limit_(limit) {}
  ~Buffer() { this->release(); }
  Buffer(const Buffer &) = delete;
  Buffer &operator=(const Buffer &) = delete;
  void write(const char *data, size_t length) override { (void) this->append(data, length); }
  // False, and failed() stays set: over the limit, or no memory.
  bool append(const void *data, size_t length);
  void drop_front(size_t length);
  void clear() {
    length_ = 0;
    failed_ = false;
  }
  void release();
  char *data() { return data_; }
  const char *data() const { return data_; }
  size_t size() const { return length_; }
  bool failed() const { return failed_; }

 private:
  char *data_ = nullptr;
  size_t length_ = 0, cap_ = 0, limit_;
  bool failed_ = false;
};

struct Request {
  const char *method = "";
  char *path = nullptr;   // zero ended, without the query
  char *query = nullptr;  // zero ended, "" when there is none
  const char *head = "";  // the header lines, for header()
  size_t head_len = 0;
  const uint8_t *body = nullptr;
  size_t body_len = 0;
  size_t total = 0;  // bytes of the buffer this request took
  // Copies a header's value. False: not there, or longer than cap - 1.
  bool header(const char *name, char *out, size_t cap) const;
};

enum class Parse : uint8_t { kMore = 0, kDone, kBad };
// Looks for one whole request at the start of `data`, and cuts it up in place.
Parse parse_request(char *data, size_t length, Request *out);

// The value of `name` in "a=1&b=2", not decoded. Nullptr: not there.
const char *query_value(const char *query, const char *name, size_t *length);

const char *status_text(int status);

}  // namespace vhome
