#pragma once
// The capture endpoint's decisions, with no network code (ha-surface.md 9.1 and 9.2,
// film-streaming.md section 9). The ESP32 glue drives it from esp_http_server, the host
// glue from a loopback listener, the native tests directly.
//
//   GET /capture/<capture_id>/<index> with the header X-Capture-Token, and nothing else.
//   * The token is checked first, in constant time, against the build's token. Missing,
//     empty or wrong: 401. An empty configured token: 401 for everything (G-N15).
//   * Any method but GET: 405.
//   * Any other path, an unknown capture, an unknown index, a file that left the arena:
//     404, one answer for all four.
//   * A held file: 200, image/jpeg or audio/wav, its length, Cache-Control: no-store, the
//     bytes in 1 KB chunks straight from the arena. The slot is pinned for at most
//     kCaptureServePinMs (5 s): a slower client gets a cut response.
//   * One request at a time. A second client gets 503 with Retry-After: 1.
//   * A client has kCaptureRequestReadMs (2 s) to send its request line and its token.
//
//   GET /visonic/dump with the same header: the redacted debug dump (vh_dump.h), text/plain,
//   no length (the response ends when the connection closes, or with the last chunk). The
//   token is checked first, as for a capture. The body is rendered on the loop thread in
//   chunks into the server's own small buffer; the request holds the endpoint for at most
//   kDumpServeMs. Without dump parts configured: 404, as for any other path.
//
// Portable: no ESPHome include.

#include <cstddef>
#include <cstdint>

#include "esphome/components/visonic_core/vc_panel_model.h"

#include "vh_dump.h"

namespace esphome::visonic {

inline constexpr vcore::ms_t kCaptureServePinMs = 5000;    // T-H06
inline constexpr vcore::ms_t kCaptureRequestReadMs = 2000;  // T-H09
inline constexpr size_t kCaptureChunk = 1024;
// fixh (config-ha review F5): a request still marked in hand this long after its pin ran out
// is over. A server that streams from its own thread hands its end back to the loop, and
// that hand-over can time out (va_ha_http_esp32.cpp waits 1 s); a chunk may outlast the pin
// by its own 1 s send wait. Past both, the next client is not refused for ever.
inline constexpr vcore::ms_t kCaptureEndSlackMs = 3000;  // T-H10
inline constexpr size_t kCaptureTokenMax = 64;
// How long one dump may hold the endpoint. Past it the response is cut.
inline constexpr vcore::ms_t kDumpServeMs = 15000;

// The endpoint's server start is tried again when it fails at boot (no
// socket yet, low heap), after 1 s, then twice as long each time, at most 60 s. Before, one
// failure left the endpoint off until the next reboot.
inline constexpr vcore::ms_t kEndpointRetryFirstMs = 1000;
inline constexpr vcore::ms_t kEndpointRetryMaxMs = 60000;

class EndpointStartRetry {
 public:
  // True when a start should be tried now: never tried, or the backoff is over.
  bool due(vcore::ms_t now) const { return !started_ && (!tried_ || now - failed_at_ >= wait_); }
  void started() { started_ = true; }
  void failed(vcore::ms_t now) {
    wait_ = !tried_ ? kEndpointRetryFirstMs : (wait_ * 2 < kEndpointRetryMaxMs ? wait_ * 2 : kEndpointRetryMaxMs);
    tried_ = true;
    failed_at_ = now;
    failures_++;
  }
  bool is_started() const { return started_; }
  uint32_t failures() const { return failures_; }
  vcore::ms_t wait() const { return wait_; }

 private:
  bool started_ = false, tried_ = false;
  vcore::ms_t failed_at_ = 0, wait_ = 0;
  uint32_t failures_ = 0;
};

// Constant-time comparison of a given token with the configured one. The time depends on
// the length of the given token only, never on where the first difference is or on the
// configured value. An empty configured token matches nothing.
bool token_matches(const char *configured, const char *given, size_t given_len);

// Parse "/capture/<8 hex>/<index>". False for anything else.
bool parse_capture_path(const char *path, uint32_t *capture_id, uint8_t *index);

class CaptureEndpoint {
 public:
  void configure(const char *token, vcore::CaptureFiles *files) {
    token_ = token;
    files_ = files;
  }
  // The dump's inputs. Null (the default): /visonic/dump is a 404.
  void configure_dump(const DumpParts *parts) { dump_ = parts; }

  // A client connected. False: one is in hand, answer 503 with Retry-After: 1. A request whose
  // end never came back (its pin plus kCaptureEndSlackMs passed, or its request line never
  // came) is ended first, so one lost hand-over cannot wedge the endpoint (fixh, F5).
  bool accept(vcore::ms_t now);
  // The request has not been read in time: drop the client.
  bool read_expired(vcore::ms_t now) const;

  struct Reply {
    int status = 404;
    const char *content_type = "text/plain";
    uint32_t length = 0;
    bool dump = false;  // a 200 for the dump: the body comes from next_dump, its length is not known
  };
  // The request of the client in hand. A 200 pins the file until the serve deadline.
  Reply decide(const char *method, const char *path, const char *token, size_t token_len, vcore::ms_t now);

  // The next part of the body, at most kCaptureChunk bytes. 0 at the end, and 0 when the
  // serve pin has run out: then `cut` is set and the response must be closed unfinished.
  size_t next_chunk(const uint8_t **data, vcore::ms_t now, bool *cut);
  // The dump's next part: whole lines, at most `cap` bytes (cap must hold kDumpLineMax). 0
  // at the end, and 0 when kDumpServeMs has run out: then `cut` is set.
  size_t next_dump(char *out, size_t cap, vcore::ms_t now, bool *cut);
  bool dumping() const { return dumping_; }
  // The client is gone, or the body is complete. Releases the pin.
  void end(vcore::ms_t now);

  // For a server that streams from another thread (esp_http_server): what is being served
  // and until when the slot is pinned. Valid after a 200 until end() or finish().
  const vcore::CaptureFile &serving() const { return file_; }
  vcore::ms_t pin_until() const { return pin_until_; }
  // end() for such a server: it says itself whether the last byte went out. A late finish of
  // a request that accept() has already ended does nothing (fixh, F5).
  void finish(bool complete, vcore::ms_t now) {
    if (!busy_)
      return;
    sent_ = complete ? file_.size : 0;
    if (!complete)
      dump_done_ = false;
    end(now);
  }

  bool busy() const { return busy_; }
  struct Stats {
    uint32_t served = 0;
    uint32_t refused_token = 0;
    uint32_t not_found = 0;
    uint32_t busy = 0;
    uint32_t cut = 0;
    uint32_t read_timeouts = 0;
    uint32_t dumps = 0;  // dumps sent whole
  };
  const Stats &stats() const { return stats_; }
  void count_read_timeout() { stats_.read_timeouts++; }

 private:
  const char *token_ = "";
  vcore::CaptureFiles *files_ = nullptr;
  const DumpParts *dump_ = nullptr;
  DumpWriter writer_;
  bool dumping_ = false;
  bool dump_done_ = false;  // the writer reached its end (not cut)
  bool busy_ = false;
  vcore::ms_t accepted_ms_ = 0;
  bool serving_ = false;
  vcore::CaptureFile file_{};
  uint32_t sent_ = 0;
  vcore::ms_t pin_until_ = 0;
  Stats stats_{};
};

// A server that sends the whole dump in one go (the host listener, from one loop pass):
// `now()` is read before every chunk, so kDumpServeMs cuts a slow client, and the loop stops
// at the first `send(data, n)` that returns false (the client is gone). True: the last line
// went out.
template <class Now, class Send> bool serve_dump(CaptureEndpoint &endpoint, char *buf, size_t cap, Now now, Send send) {
  bool cut = false;
  size_t n = 0;
  while ((n = endpoint.next_dump(buf, cap, now(), &cut)) > 0) {
    if (!send(static_cast<const char *>(buf), n))
      return false;
  }
  return !cut;
}

}  // namespace esphome::visonic
