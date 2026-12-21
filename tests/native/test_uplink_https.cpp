// The HTTPS side of the uplink on virtual time: the keep-alive (CL-09, R-15) and the streamed
// film posts (film-streaming.md section 14: FS-07, FS-08, FS-09, FS-19, FS-20, and gate G-C23),
// through the core's one HTTPS slot.
#include <cstdio>
#include <cstring>
#include <new>

#include "vt.h"
#include "vc_core.h"
#include "vc_http.h"
#include "vc_uplink_https.h"
#include "vt_stubs.h"

#if !defined(VT_BAREMETAL)

using vcore::ByteView;
using vcore::FilmOutcome;
using vcore::FilmPost;
using vcore::ms_t;
using vcore::Status;
using vcore::UplinkJobs;

namespace {

// A worker that answers each job from a script: how long it takes, and what comes back. The
// request is kept whole (head and body) so a test can compare it byte for byte.
class FakeWorker final : public vcore::HttpsJobs {
 public:
  struct Plan {
    uint32_t ms;
    Status status;
    const char *reply;
  };
  static constexpr size_t kPlans = 64;
  static constexpr size_t kKeep = 16384;

  Status submit(vcore::HttpsRequest &&request, vcore::JobId id) override {
    if (busy)
      return Status::kBusy;
    busy = true;
    id_ = id;
    len = 0;
    const ByteView parts[2] = {request.head.bytes(), request.body.bytes()};
    for (const ByteView &b : parts) {
      const size_t n = b.size < kKeep - len ? b.size : kKeep - len;
      if (n > 0)  // an empty view may carry a null pointer, which memcpy may not be given
        std::memcpy(last + len, b.data, n);
      len += n;
    }
    is_film = len > 20 && std::memcmp(last, "POST /scripts/pir_film", 22) == 0;
    // fixc (review 2, m3): with poll_ms or film_ms set, an unplanned job of that kind takes
    // that long; with overrun_ms the worker may run that far past its own job limit.
    const uint32_t fixed = is_film ? film_ms : poll_ms;
    const Plan p = next < planned ? plans[next++]
                   : fixed != 0   ? Plan{fixed, Status::kOk, is_film ? film_reply : default_reply}
                                  : Plan{50, Status::kOk, default_reply};
    const uint32_t cap = request.job_timeout_ms + overrun_ms;
    finish_at = *now + (p.ms > cap ? cap : p.ms);
    status_ = p.ms > cap ? Status::kTimeout : p.status;
    reply_ = status_ == Status::kOk ? p.reply : "";
    last_job_limit = request.job_timeout_ms;
    (is_film ? films : polls)++;
    if (!is_film) {
      if (poll_count < 64)
        poll_starts[poll_count++] = *now;
    }
    held = static_cast<vcore::HttpsRequest &&>(request);
    return Status::kOk;
  }
  void deliver(vcore::Core &core) {
    if (!busy || *now < finish_at)
      return;
    busy = false;
    held = vcore::HttpsRequest{};
    vcore::HttpsResult r;
    r.status = status_;
    std::strncpy(reply_buf, reply_, sizeof(reply_buf) - 1);
    r.reply = ByteView(reinterpret_cast<const uint8_t *>(reply_buf), std::strlen(reply_buf));
    core.on_https_done(id_, r, *now);
  }
  void plan(uint32_t ms, Status status, const char *reply) { plans[planned++] = Plan{ms, status, reply}; }

  const ms_t *now = nullptr;
  bool busy = false;
  ms_t finish_at = 0;
  Plan plans[kPlans] = {};
  size_t planned = 0, next = 0;
  const char *default_reply = "";
  const char *film_reply = "";
  uint32_t poll_ms = 0, film_ms = 0, overrun_ms = 0;
  uint32_t polls = 0, films = 0;
  ms_t poll_starts[64] = {};
  size_t poll_count = 0;
  uint32_t last_job_limit = 0;
  bool is_film = false;
  uint8_t last[kKeep] = {};
  size_t len = 0;

 private:
  vcore::HttpsRequest held;
  vcore::JobId id_ = 0;
  Status status_ = Status::kOk;
  const char *reply_ = "";
  char reply_buf[512] = {};
};

const char kKaReply[] =
    "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 77\r\nConnection: close\r\n\r\n"
    "{\"cmds\":[{\"name\":\"connect\",\"params\":{\"port\":5001}}],\"ka_time\":10,\"version\":3}";
const char kFilmOk[] = "HTTP/1.1 200 OK\r\nContent-Type: text/xml\r\nContent-Length: 4\r\nConnection: close\r\n\r\n0 OK";
const char kFilmFatal[] = "HTTP/1.1 200 OK\r\nContent-Type: text/xml\r\nContent-Length: 21\r\nConnection: close\r\n\r\n4 Couldn't store data";

// The capture arena as the film side sees it: two slots, each with two spare bytes after the file.
class FakeArena final : public vcore::FilmSource {
 public:
  ByteView film_bytes(uint8_t slot) override { return ByteView(bytes[slot], size[slot]); }
  uint8_t *film_tail(uint8_t slot) override { return bytes[slot] + size[slot]; }
  void film_done(uint8_t slot, FilmOutcome outcome) override {
    if (dones < 64)
      done[dones++] = Done{slot, outcome};
  }
  void fill(uint8_t slot, uint16_t n, uint8_t seed) {
    size[slot] = n;
    for (uint16_t i = 0; i < n; i++)
      bytes[slot][i] = static_cast<uint8_t>(seed + i * 7);
  }
  struct Done {
    uint8_t slot;
    FilmOutcome outcome;
  };
  uint8_t bytes[4][12000] = {};
  uint16_t size[4] = {};
  Done done[64] = {};
  size_t dones = 0;
};

struct UplinkRig {
  UplinkRig() : serial(clock), tcp(clock), core(vcore::Ports{clock, random, store, log, serial, worker, tcp}) {
    worker.now = &clock.now;
    worker.default_reply = kKaReply;
    jobs.set_film_source(&arena);
    vcore::UplinkConfig c;
    c.host = "127.0.0.1";
    c.https_port = 8443;
    c.panel_id = "1a2b3c";
    core.tick(clock.now);
    VT_CHECK(jobs.start(c, clock.now) == Status::kOk);
  }
  void run_for(ms_t ms, ms_t step = 10) {
    const ms_t until = clock.now + ms;
    while (clock.now < until) {
      clock.now += step;
      worker.deliver(core);
      core.tick(clock.now);
      jobs.tick(clock.now);
    }
  }
  vt::VirtualClock clock;
  vt::SeqRandom random;
  vt::MemStore store;
  vt::RecordingLog log;
  vt::ScriptedSerial serial;
  FakeWorker worker;
  vt::ScriptedTcp tcp;
  vcore::Core core;
  UplinkJobs jobs{core.https(), random, log, core.timers()};
  FakeArena arena;
};

UplinkRig &rig() {
  alignas(UplinkRig) static unsigned char storage[sizeof(UplinkRig)];
  static UplinkRig *r = nullptr;
  if (r != nullptr)
    r->~UplinkRig();
  r = new (storage) UplinkRig();
  return *r;
}

FilmPost file(uint8_t slot, uint16_t index, uint16_t count, bool audio = false) {
  FilmPost f;
  f.slot = slot;
  f.zone_bcd = 0x03;
  f.uid = 0x11;
  f.index = index;
  f.count = count;
  f.audio = audio;
  return f;
}

}  // namespace

// CL-09: the request bytes, the interval from the reply, 10 s after a failure, the job limit.
VT_TEST(cl09_keepalive_request_interval_and_failures) {
  UplinkRig &r = rig();
  r.run_for(100);
  VT_CHECK(r.worker.polls == 1);
  VT_CHECK(r.worker.last_job_limit == vcore::kKeepAliveJobTimeoutMs);
  const char *head = "POST /scripts/update.php HTTP/1.1\r\nHost: 127.0.0.1:8443\r\nAccept: */*\r\nContent-Type: application/x-www-form-urlencoded\r\n";
  VT_CHECK(std::memcmp(r.worker.last, head, std::strlen(head)) == 0);
  VT_CHECK(std::strstr(reinterpret_cast<const char *>(r.worker.last), "\"panel_id\":\"1A2B3C\"") != nullptr);
  r.run_for(10050);
  VT_CHECK(r.worker.polls == 2);  // ka_time 10 s from the end of the last poll
  VT_CHECK(r.jobs.stats().polls_ok == 2 && r.jobs.stats().connect_asked);
  r.worker.plan(100, Status::kFailed, "");
  r.worker.plan(100, Status::kFailed, "");
  r.worker.plan(100, Status::kFailed, "");
  // Polls 3, 4 and 5 fail; each failure waits the default 10 s.
  r.run_for(30500);
  VT_CHECK(r.worker.polls == 5);
  VT_CHECK(r.jobs.stats().poll_failures_in_a_row == 3);
  const ms_t failed_at = r.clock.now;
  for (int i = 0; i < 200 && r.worker.polls < 6; i++)
    r.run_for(100);
  r.run_for(200);
  VT_CHECK(r.worker.polls == 6);
  VT_CHECK(r.clock.now - failed_at <= static_cast<ms_t>(vcore::kKeepAliveDefaultMs) + 500);
  VT_CHECK(r.jobs.stats().poll_failures_in_a_row == 0);
}

// R-15: no keep-alive while the panel is unreachable; it is back at once after.
VT_TEST(cl09_keepalive_stops_while_the_panel_is_unreachable) {
  UplinkRig &r = rig();
  r.run_for(100);
  r.jobs.set_panel_reachable(false, r.clock.now);
  r.run_for(60000);
  VT_CHECK(r.worker.polls == 1);
  r.jobs.set_panel_reachable(true, r.clock.now);
  r.run_for(100);
  VT_CHECK(r.worker.polls == 2);
}

// FS-20: each post is byte for byte what film_body and the reference's _post build.
VT_TEST(fs20_golden_film_request) {
  UplinkRig &r = rig();
  r.run_for(100);
  r.arena.fill(0, 10800, 3);
  VT_CHECK(r.jobs.post(file(0, 0, 11), r.clock.now));
  r.worker.plan(100, Status::kOk, kFilmOk);
  r.run_for(200);
  VT_CHECK(r.worker.films == 1);
  static uint8_t body[12000], want[13000];
  vcore::Result<vcore::HttpUrl> url = vcore::http_parse_url("https://127.0.0.1:8443/scripts/pir_film.php");
  const vcore::Result<size_t> b = vcore::film_body("1a2b3c", 0x03, 0, 11, r.arena.film_bytes(0), "image", "live", body, sizeof(body));
  const vcore::Result<size_t> w = vcore::film_request(url.value, ByteView(body, b.value), want, sizeof(want));
  VT_CHECK(b.ok() && w.ok());
  VT_CHECK(r.worker.len == w.value);
  VT_CHECK(std::memcmp(r.worker.last, want, w.value) == 0);
  VT_CHECK(r.worker.last_job_limit == vcore::kFilmJobTimeoutMs);
  VT_CHECK(r.arena.dones == 1 && r.arena.done[0].outcome == FilmOutcome::kPosted);
}

// FS-07: a failed post is retried once after 2 s, before the next file; two failures end the
// posting of that capture, and the rest of it is not posted.
VT_TEST(fs07_one_retry_then_the_capture_ends) {
  UplinkRig &r = rig();
  r.run_for(100);
  r.arena.fill(0, 1000, 1);
  r.arena.fill(1, 1000, 2);
  r.worker.plan(100, Status::kFailed, "");
  r.worker.plan(100, Status::kOk, kFilmOk);
  VT_CHECK(r.jobs.post(file(0, 0, 3), r.clock.now));
  VT_CHECK(r.jobs.post(file(1, 1, 3), r.clock.now));
  r.run_for(200);
  VT_CHECK(r.worker.films == 1);
  r.run_for(vcore::kFilmRetryDelayMs - 300);
  VT_CHECK(r.worker.films == 1);
  r.run_for(250);
  VT_CHECK(r.worker.films == 2);  // the retry of index 0, before index 1
  VT_CHECK(std::strstr(reinterpret_cast<const char *>(r.worker.last), "index: 0\r\n") != nullptr);
  r.run_for(400);
  VT_CHECK(r.worker.films == 3);  // then index 1
  // Two failures in a row: the capture ends.
  r.arena.fill(2, 1000, 3);
  r.arena.fill(3, 1000, 4);
  r.worker.plan(100, Status::kTimeout, "");
  r.worker.plan(100, Status::kTimeout, "");
  VT_CHECK(r.jobs.post(file(2, 2, 3), r.clock.now));
  r.run_for(3000);
  VT_CHECK(r.jobs.stats().films_ended == 1);
  const size_t done = r.arena.dones;
  VT_CHECK(r.jobs.post(file(3, 2, 3), r.clock.now));  // a later file of the same capture
  VT_CHECK(r.arena.dones == done + 1 && r.arena.done[done].outcome == FilmOutcome::kFatal);
}

// FS-08: a fatal reply ends the posting of the capture.
VT_TEST(fs08_fatal_reply_ends_the_capture) {
  UplinkRig &r = rig();
  r.run_for(100);
  r.arena.fill(0, 1000, 1);
  r.arena.fill(1, 1000, 2);
  r.worker.plan(100, Status::kOk, kFilmFatal);
  VT_CHECK(r.jobs.post(file(0, 0, 2), r.clock.now));
  VT_CHECK(r.jobs.post(file(1, 1, 2), r.clock.now));
  r.run_for(3000);
  VT_CHECK(r.worker.films == 1);
  VT_CHECK(r.arena.dones == 2 && r.arena.done[0].outcome == FilmOutcome::kFatal && r.arena.done[1].outcome == FilmOutcome::kFatal);
}

// FS-09: keep-alive priority and the 90 s bound. The worst case: a keep-alive that takes its
// whole 10 s, an interval of 60 s, and a film job of 20 s in the way.
VT_TEST(fs09_keepalive_goes_first_and_the_gap_is_bounded) {
  UplinkRig &r = rig();
  const char *slow =
      "HTTP/1.1 200 OK\r\nContent-Length: 14\r\nConnection: close\r\n\r\n{\"ka_time\":60}";
  r.worker.default_reply = slow;
  r.run_for(100);
  for (int i = 0; i < 12; i++) {
    r.arena.fill(static_cast<uint8_t>(i % 4), 1000, static_cast<uint8_t>(i));
    // Each file stalls the worker for its whole 20 s.
    r.worker.plan(30000, Status::kOk, kFilmOk);
    r.worker.plan(30000, Status::kOk, kFilmOk);
  }
  for (int i = 0; i < 12; i++) {
    while (!r.jobs.post(file(static_cast<uint8_t>(i % 4), static_cast<uint16_t>(i), 12), r.clock.now))
      r.run_for(500);
  }
  r.run_for(600000, 50);
  VT_CHECK(r.worker.poll_count >= 6);
  VT_CHECK(r.jobs.stats().max_poll_gap_ms <= vcore::kKeepAliveMaxGapMs);
  for (size_t i = 1; i < r.worker.poll_count; i++)
    VT_CHECK(r.worker.poll_starts[i] - r.worker.poll_starts[i - 1] <= vcore::kKeepAliveMaxGapMs);
}

// fixc (review 2, m3): the 90 s bound must hold when the worker keeps its job limit only to the
// slot's margin (kHttpsSlotMarginMs). The first keep-alive answers ka_time 60 at its slot
// deadline (12 s), three files of 19.9 s follow, and the fourth runs to its slot deadline
// (22 s): it started at 71.7 s, just before the keep-alive fell due, and the gap was 93.7 s.
VT_TEST(fixc_m3_keepalive_gap_holds_with_a_worker_that_runs_to_its_slot_deadline) {
  UplinkRig &r = rig();
  r.worker.overrun_ms = vcore::kHttpsSlotMarginMs;
  r.worker.default_reply = "HTTP/1.1 200 OK\r\nContent-Length: 14\r\nConnection: close\r\n\r\n{\"ka_time\":60}";
  r.worker.poll_ms = vcore::kKeepAliveJobTimeoutMs + vcore::kHttpsSlotMarginMs;
  r.worker.film_ms = vcore::kFilmJobTimeoutMs + vcore::kHttpsSlotMarginMs;  // stored, at its slot deadline
  r.worker.film_reply = kFilmOk;
  r.run_for(100);  // the first keep-alive is in hand
  r.worker.plan(19900, Status::kOk, kFilmOk);
  r.worker.plan(19900, Status::kOk, kFilmOk);
  r.worker.plan(19900, Status::kOk, kFilmOk);
  for (int i = 0; i < 4; i++) {
    r.arena.fill(static_cast<uint8_t>(i), 1000, static_cast<uint8_t>(i));
    VT_CHECK(r.jobs.post(file(static_cast<uint8_t>(i), static_cast<uint16_t>(i), 12), r.clock.now));
  }
  for (int i = 4; i < 12; i++) {
    while (!r.jobs.post(file(static_cast<uint8_t>(i % 4), static_cast<uint16_t>(i), 12), r.clock.now))
      r.run_for(500);
  }
  r.run_for(600000, 50);
  std::printf("fixc m3: %zu polls, %u films, max gap %lld ms\n", r.worker.poll_count, r.worker.films,
              static_cast<long long>(r.jobs.stats().max_poll_gap_ms));
  VT_CHECK(r.worker.poll_count >= 6);
  VT_CHECK(r.worker.films >= 12);  // the files still go
  VT_CHECK(r.jobs.stats().max_poll_gap_ms <= vcore::kKeepAliveMaxGapMs);
  for (size_t i = 1; i < r.worker.poll_count; i++)
    VT_CHECK(r.worker.poll_starts[i] - r.worker.poll_starts[i - 1] <= vcore::kKeepAliveMaxGapMs);
}

// T-N17: while a capture is being posted the interval is at least 30 s.
VT_TEST(fs09_keepalive_slows_down_during_a_capture) {
  UplinkRig &r = rig();
  r.run_for(100);  // the first poll, done at about 160: the next is due 10 s later
  r.arena.fill(0, 1000, 1);
  r.worker.plan(9000, Status::kFailed, "");   // the file
  r.worker.plan(50, Status::kOk, kKaReply);   // the keep-alive that falls due in the retry wait
  r.worker.plan(9000, Status::kFailed, "");   // the retry
  VT_CHECK(r.jobs.post(file(0, 0, 1), r.clock.now));
  r.run_for(10400);
  VT_CHECK(r.worker.polls == 2);
  VT_CHECK(r.jobs.next_poll() >= r.clock.now + vcore::kKeepAliveCaptureMs - 1000);
}

// G-C23 and FS-19: nothing is posted without cloud.allow_images. (The CloudUplink checks the
// flag: tests/native/test_cloud_uplink.cpp. Here the poster's own refusal of a zone that is
// not BCD, FS-26.)
VT_TEST(fs26_zone_not_bcd_is_not_posted) {
  UplinkRig &r = rig();
  r.run_for(100);
  r.arena.fill(0, 1000, 1);
  FilmPost f = file(0, 0, 1);
  f.zone_bcd = 0x1A;
  VT_CHECK(r.jobs.post(f, r.clock.now));
  r.run_for(3000);
  VT_CHECK(r.worker.films == 0);
  VT_CHECK(r.arena.dones == 1 && r.arena.done[0].outcome == FilmOutcome::kNotPosted);
}

#endif  // !VT_BAREMETAL
