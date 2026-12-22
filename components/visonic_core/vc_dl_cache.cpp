// The cloud's download cache, redesigned (vc_dl_cache.h). New design: no Python oracle.
#include "vc_dl_cache.h"

#include <cstring>

#include "vc_line.h"

namespace vcore {

void DownloadCache::Cycle::clear() {
  login.used = false;
  for (Answer &a : reads)
    a.used = false;
  read_count = 0;
}

bool DownloadCache::key_of(ByteView request, uint8_t key[4]) {
  if (request.size < 6 || request[1] != 0x3E)
    return false;
  key[0] = request[2];
  key[1] = request[3];
  key[2] = request[4];
  key[3] = request[5];  // fixc (review 2, M3c): the length's high byte is part of the key
  return true;
}

void DownloadCache::put(Answer &a, ByteView frame) {
  a.used = true;
  a.len = static_cast<uint8_t>(frame.size < sizeof(a.frame) ? frame.size : sizeof(a.frame));
  std::memcpy(a.frame, frame.data, a.len);
}

bool DownloadCache::servable(ms_t now) const {
  return committed_ && cache_.login.used && cache_.read_count > 0 && now - committed_at_ <= kDownloadCacheTtlMs;
}

CacheAnswer DownloadCache::decide(ByteView request, ms_t now, ByteView *reply) {
  if (request.size < 4)
    return CacheAnswer::kReal;
  const uint8_t cls = request[1];
  tick(now);
  if (cls == 0x09) {
    // The one decision of the cycle.
    if (!servable(now)) {
      local_ = false;
      return CacheAnswer::kReal;
    }
    local_ = true;
    local_last_ = now;
    stats_.hits++;
    *reply = ByteView(cache_.login.frame, cache_.login.len);
    return CacheAnswer::kReply;
  }
  if (!local_)
    return CacheAnswer::kReal;
  local_last_ = now;
  if (cls == 0x0F) {
    local_ = false;
    stats_.hits++;
    return CacheAnswer::kAck;
  }
  if (cls == 0x3E) {
    uint8_t key[4];
    if (key_of(request, key) && committed_) {
      for (size_t i = 0; i < cache_.read_count; i++) {
        const Answer &a = cache_.reads[i];
        if (a.used && std::memcmp(a.key, key, 4) == 0) {
          stats_.hits++;
          *reply = ByteView(a.frame, a.len);
          return CacheAnswer::kReply;
        }
      }
    }
    // Not answerable, and the panel is not in download mode: this must not reach it. The
    // next cycle goes to the panel and learns this read.
    stats_.misses++;
    committed_ = false;
    return CacheAnswer::kDrop;
  }
  // 0A, 0B, 24 inside a local cycle: the panel is not in the cloud's session.
  return CacheAnswer::kDrop;
}

void DownloadCache::real_login_written(ms_t) {
  record_.clear();
  recording_ = true;
}

void DownloadCache::real_answer(ByteView request, ByteView reply) {
  if (!recording_ || request.size < 2 || reply.size < 2)
    return;
  if (request[1] == 0x09 && reply[1] == 0x3C) {
    if (!record_.login.used)
      put(record_.login, reply);
    return;
  }
  uint8_t key[4];
  if (request[1] != 0x3E || reply[1] != 0x3F || !key_of(request, key))
    return;
  for (size_t i = 0; i < record_.read_count; i++) {
    if (std::memcmp(record_.reads[i].key, key, 4) == 0)
      return;  // the first answer stands
  }
  if (record_.read_count >= kDownloadCacheReads) {
    // More than fits: a cycle committed without the rest would be dropped half way next time.
    recording_ = false;
    return;
  }
  Answer &a = record_.reads[record_.read_count++];
  put(a, reply);
  std::memcpy(a.key, key, 4);
}

void DownloadCache::real_exit_written(ms_t now) {
  if (!recording_)
    return;
  recording_ = false;
  // A cycle commits only when it is whole: its login answer and at least one read. A probe
  // (09, 0F) does not, so it never makes the next 09 servable.
  if (!record_.login.used || record_.read_count == 0)
    return;
  cache_ = record_;
  committed_ = true;
  committed_at_ = now;
  stats_.commits++;
}

void DownloadCache::expire() {
  if (committed_ || recording_)
    stats_.expiries++;
  committed_ = false;
  cache_.clear();
  recording_ = false;
  // local_ stays (G-C20): a cycle that began from the cache stays off the panel.
}

void DownloadCache::tick(ms_t now) {
  if (local_ && now - local_last_ >= kCloudSessionIdleMs)
    local_ = false;
}

}  // namespace vcore
