#include "vh_capture.h"

#include <cstring>

namespace esphome::visonic {

bool token_matches(const char *configured, const char *given, size_t given_len) {
  const size_t conf_len = configured != nullptr ? std::strlen(configured) : 0;
  // Always the same number of steps, whatever either value holds.
  unsigned diff = conf_len == 0 ? 1U : 0U;
  diff |= given_len != conf_len ? 1U : 0U;
  diff |= given_len > kCaptureTokenMax ? 1U : 0U;
  for (size_t n = 0; n < kCaptureTokenMax; n++) {
    const unsigned a = n < given_len && given != nullptr ? static_cast<unsigned char>(given[n]) : 0U;
    const unsigned b = n < conf_len ? static_cast<unsigned char>(configured[n]) : 0U;
    diff |= a ^ b;
  }
  return diff == 0;
}

static int hex_digit(char ch) {
  if (ch >= '0' && ch <= '9')
    return ch - '0';
  if (ch >= 'a' && ch <= 'f')
    return ch - 'a' + 10;
  return -1;
}

bool parse_capture_path(const char *path, uint32_t *capture_id, uint8_t *index) {
  static const char PREFIX[] = "/capture/";
  if (path == nullptr || std::strncmp(path, PREFIX, sizeof(PREFIX) - 1) != 0)
    return false;
  const char *at = path + sizeof(PREFIX) - 1;
  uint32_t id = 0;
  for (int n = 0; n < 8; n++) {
    const int digit = hex_digit(at[n]);
    if (digit < 0)
      return false;
    id = (id << 4) | static_cast<uint32_t>(digit);
  }
  at += 8;
  if (*at != '/')
    return false;
  at++;
  unsigned number = 0;
  int digits = 0;
  while (*at >= '0' && *at <= '9') {
    number = number * 10 + static_cast<unsigned>(*at - '0');
    digits++;
    at++;
    if (digits > 3)
      return false;
  }
  if (digits == 0 || *at != '\0' || number < 1 || number > 255 || (digits > 1 && at[-digits] == '0'))
    return false;
  *capture_id = id;
  *index = static_cast<uint8_t>(number);
  return true;
}

bool CaptureEndpoint::accept(vcore::ms_t now) {
  // fixh (F5): the end of the request in hand never came back. Its pin has run out, so its
  // bytes are no longer promised to it: end it, unfinished, and take the new client.
  const bool stale = serving_ || dumping_ ? now >= pin_until_ + kCaptureEndSlackMs
                              : now - accepted_ms_ >= kCaptureRequestReadMs + kCaptureEndSlackMs;
  if (busy_ && stale)
    end(now);
  if (busy_) {
    stats_.busy++;
    return false;
  }
  busy_ = true;
  serving_ = false;
  accepted_ms_ = now;
  return true;
}

bool CaptureEndpoint::read_expired(vcore::ms_t now) const {
  return busy_ && !serving_ && !dumping_ && now - accepted_ms_ >= kCaptureRequestReadMs;
}

CaptureEndpoint::Reply CaptureEndpoint::decide(const char *method, const char *path, const char *token,
                                               size_t token_len, vcore::ms_t now) {
  Reply reply{};
  // The token first, so that a caller without it learns nothing about what exists.
  if (!token_matches(token_, token, token_len)) {
    stats_.refused_token++;
    reply.status = 401;
    return reply;
  }
  if (method == nullptr || std::strcmp(method, "GET") != 0) {
    reply.status = 405;
    return reply;
  }
  if (path != nullptr && std::strcmp(path, kDumpPath) == 0 && dump_ != nullptr) {
    dumping_ = true;
    dump_done_ = false;
    writer_.start();
    pin_until_ = now + kDumpServeMs;
    reply.status = 200;
    reply.content_type = "text/plain; charset=utf-8";
    reply.dump = true;
    return reply;
  }
  uint32_t id = 0;
  uint8_t index = 0;
  vcore::CaptureFile file{};
  if (files_ == nullptr || !parse_capture_path(path, &id, &index) ||
      !files_->pin(id, index, now + kCaptureServePinMs, &file) || file.data == nullptr) {
    stats_.not_found++;
    reply.status = 404;
    return reply;
  }
  serving_ = true;
  file_ = file;
  sent_ = 0;
  pin_until_ = now + kCaptureServePinMs;
  reply.status = 200;
  reply.content_type = file.type == vcore::CaptureFileType::kAudio ? "audio/wav" : "image/jpeg";
  reply.length = file.size;
  return reply;
}

size_t CaptureEndpoint::next_chunk(const uint8_t **data, vcore::ms_t now, bool *cut) {
  *cut = false;
  if (!serving_ || sent_ >= file_.size)
    return 0;
  if (now >= pin_until_) {
    *cut = true;
    stats_.cut++;
    return 0;
  }
  const uint32_t left = file_.size - sent_;
  const size_t length = left < kCaptureChunk ? left : kCaptureChunk;
  *data = file_.data + sent_;
  sent_ += static_cast<uint32_t>(length);
  return length;
}

size_t CaptureEndpoint::next_dump(char *out, size_t cap, vcore::ms_t now, bool *cut) {
  *cut = false;
  if (!dumping_ || dump_ == nullptr || !writer_.open())
    return 0;
  if (pin_until_ <= now) {  // kDumpServeMs ran out
    *cut = true;
    stats_.cut++;
    writer_.stop();
    return 0;
  }
  DumpParts parts = *dump_;
  parts.endpoint = this;
  const size_t n = writer_.next(parts, out, cap);
  // The writer closed by itself: the last line has been handed out.
  dump_done_ = !writer_.open() && cap >= kDumpLineMax;
  return n;
}

void CaptureEndpoint::end(vcore::ms_t) {
  if (dumping_ && dump_done_)
    stats_.dumps++;
  dumping_ = false;
  dump_done_ = false;
  writer_.stop();
  if (serving_ && files_ != nullptr) {
    const bool complete = sent_ >= file_.size;
    if (complete)
      stats_.served++;
    files_->unpin(file_.capture_id, file_.index, complete);
  }
  serving_ = false;
  busy_ = false;
  file_ = vcore::CaptureFile{};
  sent_ = 0;
}

}  // namespace esphome::visonic
