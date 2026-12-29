// Mirrors the reference tree's pl31 keepalive and film modules. The
// film side is redesigned for streaming (film-streaming.md section 5): one file at a time, with
// the count the panel declared.
#include "vc_uplink_https.h"

#include <cstring>

#include "vc_codec.h"

namespace vcore {

namespace {

Result<HttpUrl> url_of(const char *host, uint16_t port, const char *path) {
  char text[200];
  ByteWriter w(reinterpret_cast<uint8_t *>(text), sizeof(text) - 1);
  w.text("https://");
  w.text(host);
  w.put(':');
  w.decimal(port);
  w.text(path);
  if (w.failed())
    return Status::kOverflow;
  text[w.size()] = '\0';
  return http_parse_url(text);
}

}  // namespace

Result<size_t> film_post_head(const HttpUrl &url, const char *serial, uint8_t zone_bcd, int64_t index, int64_t count,
                              size_t data_len, bool audio, uint8_t *out, size_t cap) {
  // The thirteen lines, with an empty file: film_body writes "data: 0\r\n" then CRLF. The real
  // length goes in, and the trailing CRLF is the file's, not the head's.
  uint8_t lines[300];
  const Result<size_t> body = film_body(serial, zone_bcd, index, count, ByteView(), audio ? "audio" : "image", "live", lines, sizeof(lines));
  if (!body.ok())
    return body.status;
  // Cut "data: 0\r\n\r\n" off the end and write the real "data: <n>\r\n".
  static const char kTail[] = "data: 0\r\n\r\n";
  const size_t tail = sizeof(kTail) - 1;
  if (body.value < tail || std::memcmp(lines + body.value - tail, kTail, tail) != 0)
    return Status::kMalformed;
  ByteWriter w(out, cap);
  const size_t lines_len = body.value - tail;
  char digits[24];
  ByteWriter d(reinterpret_cast<uint8_t *>(digits), sizeof(digits));
  d.decimal(data_len);
  const size_t content = lines_len + 6 + d.size() + 2 + data_len + 2;
  w.text("POST ");
  w.text(url.target);
  w.text(" HTTP/1.1\r\nHost: ");
  w.text(url.host_header);
  w.text("\r\nUser-Agent: GPRS modem\r\nAccept: */*\r\nContent-Type: binary/octet-stream\r\nContent-Length: ");
  w.decimal(content);
  w.text("\r\nConnection: close\r\n\r\n");
  w.put(ByteView(lines, lines_len));
  w.text("data: ");
  w.decimal(data_len);
  w.text("\r\n");
  return w.result();
}

Status UplinkJobs::start(const UplinkConfig &config, ms_t now) {
  cfg_ = config;
  const Result<HttpUrl> ka = url_of(config.host, config.https_port, config.keepalive_path);
  const Result<HttpUrl> film = url_of(config.host, config.https_port, config.film_path);
  if (!ka.ok() || !film.ok())
    return Status::kBadArgument;
  ka_url_ = ka.value;
  film_url_ = film.value;
  started_ = true;
  now_ = now;
  next_poll_ = now;
  return Status::kOk;
}

void UplinkJobs::set_panel_reachable(bool reachable, ms_t now) {
  if (reachable && !reachable_)
    next_poll_ = now;  // back at once
  reachable_ = reachable;
}

bool UplinkJobs::post(const FilmPost &file, ms_t now) {
  now_ = now;
  if (source_ == nullptr)
    return false;
  if (capture_ended(file.zone_bcd, file.uid) || !film_camera_number(file.zone_bcd).ok()) {
    source_->film_done(file.slot, capture_ended(file.zone_bcd, file.uid) ? FilmOutcome::kFatal : FilmOutcome::kNotPosted);
    return true;
  }
  if (film_count_ >= kFilmQueueCap)
    return false;
  films_[(film_head_ + film_count_) % kFilmQueueCap] = file;
  film_count_++;
  return true;
}

bool UplinkJobs::capture_ended(uint8_t zone, uint8_t uid) const {
  for (const Ended &e : ended_) {
    if (e.used && e.zone == zone && e.uid == uid)
      return true;
  }
  return false;
}

void UplinkJobs::end_capture(uint8_t zone, uint8_t uid) {
  ended_[ended_next_] = Ended{true, zone, uid};
  ended_next_ = (ended_next_ + 1) % 2;
  stats_.films_ended++;
}

void UplinkJobs::pop_film() {
  film_head_ = (film_head_ + 1) % kFilmQueueCap;
  film_count_--;
  film_attempts_ = 0;
  film_in_flight_ = false;
}

// ---------------------------------------------------------------------------- jobs

void UplinkJobs::lease_ended(void *ctx) { static_cast<UplinkJobs *>(ctx)->head_lent_ = false; }

void UplinkJobs::done_cb(void *ctx, Status status, ByteView reply) { static_cast<UplinkJobs *>(ctx)->on_done(status, reply); }

bool UplinkJobs::start_keepalive(ms_t now) {
  uint8_t token[32];
  for (size_t i = 0; i < sizeof(token); i += 4) {
    const uint32_t r = random_.next_u32();
    std::memcpy(token + i, &r, 4);
  }
  const Result<size_t> body = keepalive_body(cfg_.panel_id, ByteView(token, sizeof(token)), ka_body_, sizeof(ka_body_));
  if (!body.ok())
    return false;
  const Result<size_t> request = keepalive_request(ka_url_, ByteView(ka_body_, body.value), ka_request_, sizeof(ka_request_));
  if (!request.ok())
    return false;
  HttpsRequest r;
  r.host = cfg_.host;
  r.port = cfg_.https_port;
  r.job_timeout_ms = kKeepAliveJobTimeoutMs;
  r.io_timeout_ms = kKeepAliveJobTimeoutMs;
  r.head = Lease(ByteView(ka_request_, request.value));
  const Result<JobId> job = slot_.start(static_cast<HttpsRequest &&>(r), kKeepAliveJobTimeoutMs + kHttpsSlotMarginMs, HttpsDone{&UplinkJobs::done_cb, this});
  if (!job.ok()) {
    stats_.refused_busy++;
    return false;
  }
  if (polled_once_ && now - last_poll_start_ > stats_.max_poll_gap_ms)
    stats_.max_poll_gap_ms = now - last_poll_start_;
  polled_once_ = true;
  last_poll_start_ = now;
  stats_.polls++;
  job_ = Job::kKeepAlive;
  return true;
}

// fixc (review 2, m3): the keep-alive bound counts the slot's margin, not only the worker's
// own limit. A file goes only if its slot deadline falls inside kKeepAliveMaxGapMs from the
// start of the last keep-alive: whatever the worker does up to that deadline, the next
// keep-alive does not wait past the bound behind it.
bool UplinkJobs::film_fits(ms_t now) const {
  if (!cfg_.keepalive || !reachable_ || !polled_once_)
    return true;
  return now + static_cast<ms_t>(kFilmJobTimeoutMs + kHttpsSlotMarginMs) <= last_poll_start_ + kKeepAliveMaxGapMs;
}

bool UplinkJobs::start_film(ms_t now) {
  if (source_ == nullptr || film_count_ == 0 || now < film_not_before_ || !film_fits(now))
    return false;
  const FilmPost &f = films_[film_head_];
  const ByteView data = source_->film_bytes(f.slot);
  uint8_t *tail = source_->film_tail(f.slot);
  const Result<size_t> head = film_post_head(film_url_, cfg_.panel_id, f.zone_bcd, f.index, f.count, data.size, f.audio,
                                             film_head_buf_, sizeof(film_head_buf_));
  if (!head.ok() || tail == nullptr || tail != data.data + data.size) {
    // Nothing can be sent for this file.
    source_->film_done(f.slot, FilmOutcome::kNotPosted);
    pop_film();
    return false;
  }
  tail[0] = '\r';
  tail[1] = '\n';
  HttpsRequest r;
  r.host = cfg_.host;
  r.port = cfg_.https_port;
  r.job_timeout_ms = kFilmJobTimeoutMs;
  r.io_timeout_ms = kFilmJobTimeoutMs;
  r.head = Lease(ByteView(film_head_buf_, head.value), &UplinkJobs::lease_ended, this);
  r.body = Lease(ByteView(data.data, data.size + 2));
  const Result<JobId> job = slot_.start(static_cast<HttpsRequest &&>(r), kFilmJobTimeoutMs + kHttpsSlotMarginMs, HttpsDone{&UplinkJobs::done_cb, this});
  if (!job.ok()) {
    stats_.refused_busy++;
    return false;
  }
  head_lent_ = true;
  film_in_flight_ = true;
  film_attempts_++;
  stats_.posts++;
  job_ = Job::kFilm;
  return true;
}

void UplinkJobs::film_finished(FilmOutcome outcome, bool end) {
  const FilmPost f = films_[film_head_];
  pop_film();
  if (end)
    end_capture(f.zone_bcd, f.uid);
  if (source_ != nullptr)
    source_->film_done(f.slot, outcome);
  // The rest of an ended capture is not posted (film.py:292-293).
  if (end) {
    size_t kept = 0;
    FilmPost keep[kFilmQueueCap];
    while (film_count_ > 0) {
      const FilmPost g = films_[film_head_];
      film_head_ = (film_head_ + 1) % kFilmQueueCap;
      film_count_--;
      if (g.zone_bcd == f.zone_bcd && g.uid == f.uid)
        source_->film_done(g.slot, FilmOutcome::kFatal);
      else
        keep[kept++] = g;
    }
    film_head_ = 0;
    for (size_t i = 0; i < kept; i++)
      films_[i] = keep[i];
    film_count_ = kept;
  }
}

void UplinkJobs::on_done(Status status, ByteView reply) {
  const Job job = job_;
  job_ = Job::kNone;
  if (clock_.now() > now_)
    now_ = clock_.now();
  const ms_t now = now_;
  if (job == Job::kKeepAlive) {
    const UpdateReply r = status == Status::kOk ? keepalive_poll_result(reply, work_, sizeof(work_)) : UpdateReply();
    ms_t interval = static_cast<ms_t>(kKeepAliveDefaultMs);
    if (status == Status::kOk && r.ok) {
      stats_.polls_ok++;
      stats_.have_poll_ok = true;
      stats_.last_poll_ok_ms = now;
      if (stats_.poll_failures_in_a_row >= kKeepAliveWarnAfter)
        log_.text(LogLevel::kInfo, "cloud: the keep-alive works again");
      stats_.poll_failures_in_a_row = 0;
      stats_.connect_asked = r.connect;
      interval = static_cast<ms_t>(r.interval_ms);
    } else {
      stats_.poll_failures_in_a_row++;
      stats_.poll_failures++;
      // Why, at WARN (the board logs at INFO, which hides esp-tls): the first few in a row,
      // then one in 6 (about a minute), so a dead cloud does not flood the log.
      if (stats_.poll_failures_in_a_row <= kKeepAliveWarnAfter || stats_.poll_failures_in_a_row % 6 == 0) {
        if (status != Status::kOk)
          log_.number(LogLevel::kWarn, "cloud: keep-alive failed, transport status", static_cast<int64_t>(status));
        else
          log_.number(LogLevel::kWarn, "cloud: keep-alive reply not understood, reply bytes", static_cast<int64_t>(reply.size));
      }
      if (stats_.poll_failures_in_a_row == kKeepAliveWarnAfter)
        log_.text(LogLevel::kWarn, "cloud: the keep-alive failed 3 times in a row; the app shows the panel offline about 4 minutes after the last good one");
    }
    if (film_busy() && interval < kKeepAliveCaptureMs)
      interval = kKeepAliveCaptureMs;  // T-N17
    next_poll_ = now + interval;
    return;
  }
  if (job != Job::kFilm || film_count_ == 0)
    return;
  film_in_flight_ = false;
  const FilmReply r = status == Status::kOk ? film_parse_reply(reply, work_, sizeof(work_)) : FilmReply();
  if (r.ok) {
    if (r.stored)
      stats_.posts_ok++;
    // A reply that is not "0 OK" and not fatal: this file is not stored, the next one goes.
    film_finished(r.fatal ? FilmOutcome::kFatal : r.stored ? FilmOutcome::kPosted : FilmOutcome::kFailed, r.fatal);
    return;
  }
  if (film_attempts_ < kFilmAttempts) {
    stats_.retries++;
    film_not_before_ = now + kFilmRetryDelayMs;  // the worker is free meanwhile: a due keep-alive takes it
    return;
  }
  film_finished(FilmOutcome::kFailed, true);
}

void UplinkJobs::tick(ms_t now) {
  now_ = now;
  if (!started_ || job_ != Job::kNone || slot_.waiting())
    return;
  if (cfg_.keepalive && reachable_ && now >= next_poll_) {
    if (start_keepalive(now))
      return;
  }
  (void) start_film(now);
}

bool UplinkJobs::next_wake(ms_t *out) const {
  if (!started_ || job_ != Job::kNone)
    return false;
  ms_t at = cfg_.keepalive && reachable_ ? next_poll_ : static_cast<ms_t>(-1);
  // A file that does not fit waits for the next keep-alive, whose wake is already taken.
  if (film_count_ > 0 && film_fits(film_not_before_ > now_ ? film_not_before_ : now_))
    at = film_not_before_ < at ? film_not_before_ : at;
  if (at == static_cast<ms_t>(-1))
    return false;
  *out = at < now_ ? now_ : at;
  return true;
}

}  // namespace vcore
