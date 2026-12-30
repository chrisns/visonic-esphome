#include "hm_http.h"

#include <cstdlib>
#include <cstring>

namespace vhome {

void *(*g_realloc)(void *block, size_t size) = std::realloc;

bool Buffer::append(const void *data, size_t length) {
  if (failed_ || length > limit_ || length_ > limit_ - length) {
    failed_ = true;
    return false;
  }
  if (length_ + length > cap_) {
    size_t cap = cap_ == 0 ? 512 : cap_ * 2;
    while (cap < length_ + length)
      cap *= 2;
    if (cap > limit_)
      cap = limit_;
    auto *grown = static_cast<char *>(g_realloc(data_, cap));
    if (grown == nullptr) {
      failed_ = true;
      return false;
    }
    data_ = grown;
    cap_ = cap;
  }
  if (length != 0)
    std::memcpy(data_ + length_, data, length);
  length_ += length;
  return true;
}

void Buffer::drop_front(size_t length) {
  if (length >= length_) {
    length_ = 0;
    return;
  }
  std::memmove(data_, data_ + length, length_ - length);
  length_ -= length;
}

void Buffer::release() {
  std::free(data_);
  data_ = nullptr;
  length_ = 0;
  cap_ = 0;
  failed_ = false;
}

static bool same_name(const char *a, const char *b, size_t n) {
  for (size_t i = 0; i < n; i++) {
    const char x = a[i] >= 'A' && a[i] <= 'Z' ? static_cast<char>(a[i] + 32) : a[i];
    const char y = b[i] >= 'A' && b[i] <= 'Z' ? static_cast<char>(b[i] + 32) : b[i];
    if (x != y)
      return false;
  }
  return true;
}

bool Request::header(const char *name, char *out, size_t cap) const {
  const size_t n = std::strlen(name);
  size_t at = 0;
  while (at < head_len) {
    size_t end = at;
    while (end < head_len && head[end] != '\r')
      end++;
    if (end - at > n && head[at + n] == ':' && same_name(head + at, name, n)) {
      size_t from = at + n + 1;
      while (from < end && (head[from] == ' ' || head[from] == '\t'))
        from++;
      while (end > from && (head[end - 1] == ' ' || head[end - 1] == '\t'))
        end--;
      if (end - from >= cap)
        return false;
      std::memcpy(out, head + from, end - from);
      out[end - from] = '\0';
      return true;
    }
    at = end + 2;
  }
  return false;
}

Parse parse_request(char *data, size_t length, Request *out) {
  *out = Request{};
  size_t line = 0;  // where the first line ends
  size_t end = 0;   // where the head ends
  for (size_t i = 0; i + 1 < length; i++) {
    if (data[i] == '\0')
      return Parse::kBad;
    if (data[i] != '\r' || data[i + 1] != '\n')
      continue;
    if (line == 0)
      line = i;
    if (i + 3 < length && data[i + 2] == '\r' && data[i + 3] == '\n') {
      end = i;
      break;
    }
  }
  if (end == 0)
    return Parse::kMore;
  Request r;
  r.head = data + line + 2;
  r.head_len = end > line ? end - line - 2 : 0;
  char value[16];
  if (r.header("transfer-encoding", value, sizeof(value)))
    return Parse::kBad;
  size_t body = 0;
  if (r.header("content-length", value, sizeof(value))) {
    if (value[0] == '\0' || std::strlen(value) > 6)
      return Parse::kBad;
    for (const char *p = value; *p != '\0'; p++) {
      if (*p < '0' || *p > '9')
        return Parse::kBad;
      body = body * 10 + static_cast<size_t>(*p - '0');
    }
  }
  if (length < end + 4 + body)
    return Parse::kMore;
  r.body = reinterpret_cast<const uint8_t *>(data + end + 4);
  r.body_len = body;
  r.total = end + 4 + body;
  // METHOD SP target SP HTTP/1.x
  char *first = static_cast<char *>(std::memchr(data, ' ', line));
  if (first == nullptr)
    return Parse::kBad;
  char *target = first + 1;
  char *second = static_cast<char *>(std::memchr(target, ' ', static_cast<size_t>(data + line - target)));
  if (second == nullptr || data + line - second != 9 || std::memcmp(second + 1, "HTTP/1.", 7) != 0 || *target != '/')
    return Parse::kBad;
  *first = '\0';
  *second = '\0';
  r.method = data;
  r.path = target;
  char *mark = std::strchr(target, '?');
  if (mark != nullptr)
    *mark = '\0';
  r.query = mark != nullptr ? mark + 1 : second;
  *out = r;
  return Parse::kDone;
}

const char *query_value(const char *query, const char *name, size_t *length) {
  const size_t n = std::strlen(name);
  for (const char *p = query; *p != '\0';) {
    const char *end = std::strchr(p, '&');
    if (end == nullptr)
      end = p + std::strlen(p);
    if (static_cast<size_t>(end - p) > n && std::memcmp(p, name, n) == 0 && p[n] == '=') {
      *length = static_cast<size_t>(end - p) - n - 1;
      return p + n + 1;
    }
    p = *end == '&' ? end + 1 : end;
  }
  return nullptr;
}

const char *status_text(int status) {
  switch (status) {
    case 200: return "200 OK";
    case 204: return "204 No Content";
    case 207: return "207 Multi-Status";
    case 400: return "400 Bad Request";
    case 401: return "401 Unauthorized";
    case 403: return "403 Forbidden";
    case 404: return "404 Not Found";
    case 405: return "405 Method Not Allowed";
    case 413: return "413 Content Too Large";
    case 422: return "422 Unprocessable Entity";
    case 429: return "429 Too Many Requests";
    case 470: return "470 Connection Authorization Required";
    case 503: return "503 Service Unavailable";
    default: return "500 Internal Server Error";
  }
}

}  // namespace vhome
