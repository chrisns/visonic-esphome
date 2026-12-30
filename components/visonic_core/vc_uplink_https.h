#pragma once
// Mirrors the reference tree's pl31 keepalive and film modules.
//
// UplinkJobs: the policy over the one HTTPS worker (film-streaming.md section 8). Two kinds of
// job share it, one at a time:
//
//   keep-alive  POST update.php. The cloud shows the panel online only while these come, and
//               offline about 4 minutes after the last one. The interval is the reply's
//               ka_time clamped to 5 to 60 s, 10 s after a failure, and at least 30 s while a
//               capture is being posted. It runs from the end of one poll to the start of the
//               next. A due keep-alive goes before the next film file and before a retry.
//   film file   POST pir_film.php, one file of a capture per request, in index order. One
//               retry after 2 s, before the next file. A reply that starts 4, 5 or 6, or two
//               failures, ends the posting of that capture.
//
// Every request carries its own job limit (`job_timeout_ms`): 10 s for a keep-alive, 20 s for
// a file. The slot waits kHttpsSlotMarginMs longer than that limit. The next keep-alive attempt
// starts at most kKeepAliveMaxGapMs (90 s) after the one before, whatever the film upload does
// (T-N06), as long as the worker ends each job by its slot's deadline (fixc, review 2 m3): a
// keep-alive ends by 12 s, the next falls due at most 60 s later, and a file starts only if
// its own slot deadline is inside the 90 s, so the keep-alive never waits behind one past it.
//
// The keep-alive stops while the panel is unreachable, so the app shows the panel offline
// (R-15), and goes on while the 5001 link is paused for the master's own start.
//
// The file's bytes are not copied: the request's body is a lease on the capture arena, which
// Phase 3b owns. The arena gives each file two spare bytes after it, for the CRLF that closes
// the body (FilmSource below).

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"
#include "vc_http.h"
#include "vc_https.h"
#include "vc_ports.h"
#include "vc_time.h"
#include "vc_timers.h"

namespace vcore {

inline constexpr ms_t kKeepAliveMinMs = 5000;              // T-K01
inline constexpr ms_t kKeepAliveMaxMs = 60000;             // T-K02
inline constexpr unsigned kKeepAliveWarnAfter = 3;         // T-K04
inline constexpr uint32_t kKeepAliveJobTimeoutMs = 10000;  // T-K06
inline constexpr uint32_t kFilmJobTimeoutMs = 20000;       // T-F02
inline constexpr ms_t kFilmRetryDelayMs = 2000;            // T-F03
inline constexpr unsigned kFilmAttempts = 2;               // T-F03
inline constexpr ms_t kKeepAliveMaxGapMs = 90000;          // T-N06
inline constexpr ms_t kKeepAliveCaptureMs = 30000;         // T-N17
// New in Phase 4.
inline constexpr size_t kFilmQueueCap = 4;                 // files waiting to be posted
inline constexpr size_t kFilmHeadMax = 512;                // request line, headers and the thirteen lines
inline constexpr size_t kKeepAliveRequestMax = 512;
inline constexpr size_t kHttpWorkMax = 1024;               // a chunked reply is joined here (T-K05)
inline constexpr ms_t kHttpsSlotMarginMs = 2000;           // the slot waits this much longer than the worker's own limit

// How the cloud's part in one file ended. The arena keeps the file for Home Assistant either way.
enum class FilmOutcome : uint8_t {
  kPosted,     // "0 OK"
  kFailed,     // two failures
  kFatal,      // a reply of 4, 5 or 6, or an earlier file of the capture ended it
  kNotPosted,  // never sent: posting is off for this capture, or the zone is not BCD
};

// What the poster needs from the capture arena. Phase 3b implements it.
class FilmSource {
 public:
  // The file in arena slot `slot`, followed by two bytes the poster may write. The view does
  // not include them. The bytes stay put until film_done() for that slot.
  virtual ByteView film_bytes(uint8_t slot) = 0;
  virtual uint8_t *film_tail(uint8_t slot) = 0;  // the two spare bytes right after the file
  // The cloud is done with the file. The slot may be released once Home Assistant is too.
  virtual void film_done(uint8_t slot, FilmOutcome outcome) = 0;

 protected:
  ~FilmSource() = default;
};

// One file to post.
struct FilmPost {
  uint8_t slot = 0;        // arena slot that holds the bytes
  uint8_t zone_bcd = 0;
  uint8_t uid = 0;         // the capture id of the panel's header: with the zone, the capture's key
  uint16_t index = 0;      // 0 to count - 1: picture k is k - 1, the audio clip the last
  uint16_t count = 0;      // the declared count, the same in every post of the capture
  bool audio = false;
};

struct UplinkConfig {
  const char *host = nullptr;       // from the build configuration
  uint16_t https_port = 0;
  const char *keepalive_path = "/scripts/update.php";
  const char *film_path = "/scripts/pir_film.php";
  const char *panel_id = "";
  bool keepalive = true;
};

// The head of one pir_film.php request: request line, headers and the thirteen lines up to and
// including "data: <n>\r\n". Followed on the wire by the file's bytes and CRLF, it is byte for
// byte what film_request(film_body(...)) builds (test FS-20).
Result<size_t> film_post_head(const HttpUrl &url, const char *serial, uint8_t zone_bcd, int64_t index, int64_t count,
                              size_t data_len, bool audio, uint8_t *out, size_t cap);

class UplinkJobs {
 public:
  struct Stats {
    uint32_t polls = 0;
    uint32_t polls_ok = 0;
    uint32_t poll_failures_in_a_row = 0;
    uint32_t poll_failures = 0;  // every keep-alive that failed
    uint32_t posts = 0;
    uint32_t posts_ok = 0;
    uint32_t retries = 0;
    uint32_t films_ended = 0;   // captures whose posting ended early (fatal reply, two failures)
    uint32_t refused_busy = 0;  // the worker held a job: tried again later
    ms_t max_poll_gap_ms = 0;   // longest time between two keep-alive starts
    bool connect_asked = false; // the last reply carried a connect command
    bool have_poll_ok = false;  // haent: a keep-alive has succeeded, at last_poll_ok_ms
    ms_t last_poll_ok_ms = 0;
  };

  // `clock` is the core's notion of now: a completion carries no time.
  UplinkJobs(HttpsSlot &slot, Random &random, Log &log, const Timers &clock) : slot_(slot), random_(random), log_(log), clock_(clock) {}
  UplinkJobs(const UplinkJobs &) = delete;
  UplinkJobs &operator=(const UplinkJobs &) = delete;

  Status start(const UplinkConfig &config, ms_t now);
  void set_film_source(FilmSource *source) { source_ = source; }
  // R-15: no keep-alive while the panel is unreachable.
  void set_panel_reachable(bool reachable, ms_t now);

  // Queue one file. False when the queue is full: the caller keeps the file and tries again.
  bool post(const FilmPost &file, ms_t now);
  // A file that is not for the cloud: told back at once as kNotPosted.
  void skip(const FilmPost &file) {
    if (source_ != nullptr)
      source_->film_done(file.slot, FilmOutcome::kNotPosted);
  }
  bool film_busy() const { return film_count_ > 0 || film_in_flight_; }

  void tick(ms_t now);
  bool next_wake(ms_t *out) const;

  const Stats &stats() const { return stats_; }
  ms_t next_poll() const { return next_poll_; }

 private:
  enum class Job : uint8_t { kNone, kKeepAlive, kFilm };
  struct Ended {
    bool used = false;
    uint8_t zone = 0;
    uint8_t uid = 0;
  };

  static void done_cb(void *ctx, Status status, ByteView reply);
  static void lease_ended(void *ctx);
  void on_done(Status status, ByteView reply);
  bool start_keepalive(ms_t now);
  bool start_film(ms_t now);
  bool film_fits(ms_t now) const;  // fixc (m3): a file started now ends inside the keep-alive bound
  void film_finished(FilmOutcome outcome, bool end);
  bool capture_ended(uint8_t zone, uint8_t uid) const;
  void end_capture(uint8_t zone, uint8_t uid);
  void pop_film();

  HttpsSlot &slot_;
  Random &random_;
  Log &log_;
  const Timers &clock_;
  FilmSource *source_ = nullptr;
  UplinkConfig cfg_;
  HttpUrl ka_url_;
  HttpUrl film_url_;
  bool started_ = false;
  bool reachable_ = true;
  ms_t now_ = 0;
  Stats stats_;

  Job job_ = Job::kNone;
  ms_t next_poll_ = 0;
  ms_t last_poll_start_ = 0;
  bool polled_once_ = false;

  FilmPost films_[kFilmQueueCap];
  size_t film_head_ = 0, film_count_ = 0;
  bool film_in_flight_ = false;
  unsigned film_attempts_ = 0;
  ms_t film_not_before_ = 0;
  Ended ended_[2];
  size_t ended_next_ = 0;

  uint8_t ka_body_[256] = {};
  uint8_t ka_request_[kKeepAliveRequestMax] = {};
  uint8_t film_head_buf_[kFilmHeadMax] = {};
  uint8_t work_[kHttpWorkMax] = {};
  bool head_lent_ = false;
};

}  // namespace vcore
