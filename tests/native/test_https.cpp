// HttpsSlot against the scripted worker: one job in hand, the request and its bytes on
// loan to the worker, completions taken by id only.
#include <cstring>

#include "vc_https.h"
#include "vt.h"
#include "vt_rig.h"

using namespace vcore;

namespace {

const uint8_t kHead[] = "POST /x HTTP/1.1\r\n\r\n";
const uint8_t kBody[] = {1, 2, 3, 4, 5, 6, 7, 8};

struct Client {
  vt::Rig rig;
  int lent = 0;   // loans that are out
  int calls = 0;  // completions
  Status status = Status::kOk;
  size_t reply_size = 0;
  char reply_start = '\0';
  int lent_at_completion = -1;
  ms_t at = 0;
  bool chain = false;  // start another job from inside the completion
  uint32_t chain_ms = 0;
  const char *chain_reply = "";
  bool reply_kept = false;  // after the chained start, the reply read the same as before it
  Result<JobId> chained = Status::kFailed;

  static void ended(void *self) { static_cast<Client *>(self)->lent--; }
  static void done(void *self, Status status, ByteView reply) {
    auto *client = static_cast<Client *>(self);
    client->calls++;
    client->status = status;
    client->reply_size = reply.size;
    client->reply_start = reply.empty() ? '\0' : static_cast<char>(reply[0]);
    client->lent_at_completion = client->lent;
    client->at = client->rig.clock.now;
    if (client->chain) {
      client->chain = false;
      uint8_t before[32];
      const size_t size = reply.size < sizeof(before) ? reply.size : sizeof(before);
      std::memcpy(before, reply.data, size);
      client->rig.https.plan(client->chain_ms, Status::kOk, client->chain_reply);
      client->chained = client->start(0);
      // The contract of vc_https.h: the next job is started, and this reply is still ours.
      client->reply_kept = reply.size == client->reply_size && std::memcmp(reply.data, before, size) == 0;
    }
  }

  uint32_t job_limit_ms = HttpsRequest::kDefaultJobTimeoutMs;  // the whole-job limit of the next request

  HttpsRequest request() {
    HttpsRequest out;
    out.host = "127.0.0.1";
    out.port = 8443;
    out.job_timeout_ms = job_limit_ms;
    out.head = Lease(ByteView(kHead, sizeof(kHead) - 1), &Client::ended, this);
    out.body = Lease(ByteView(kBody, sizeof(kBody)), &Client::ended, this);
    lent += 2;
    return out;
  }
  Result<JobId> start(uint32_t timeout_ms) {
    HttpsRequest req = request();
    return rig.core.https().start(std::move(req), timeout_ms, HttpsDone{&Client::done, this});
    // If the slot or the worker refused, `req` still holds the leases and ends them here.
  }
};

}  // namespace

VT_TEST(a_job_completes_once_at_its_time_with_the_loans_already_ended) {
  Client client;
  client.rig.https.plan(300, Status::kOk, "HTTP/1.1 200 OK\r\n\r\n");
  const Result<JobId> id = client.start(0);
  VT_CHECK(id.ok() && id.value != 0 && client.rig.core.https().waiting() && client.rig.core.https().current() == id.value);
  VT_CHECK(client.lent == 2 && client.calls == 0);  // the worker holds head and body
  VT_CHECK(client.rig.https.submitted == 1 && client.rig.https.last_id == id.value && client.rig.https.last_port == 8443);
  VT_CHECK(client.rig.https.last_head.view().equals(ByteView(kHead, sizeof(kHead) - 1)));
  client.rig.run();
  VT_CHECK(client.calls == 1 && client.status == Status::kOk && client.at == vt::Rig::kStart + 300);
  VT_CHECK(client.reply_size == 19 && client.reply_start == 'H');
  VT_CHECK(client.lent_at_completion == 0 && client.lent == 0);  // loans end before the completion is delivered
  const HttpsSlot::Stats &stats = client.rig.core.https().stats();
  VT_CHECK(stats.submitted == 1 && stats.completed == 1 && stats.dropped == 0);
  vt::check_at_rest(client.rig);
}

VT_TEST(a_job_never_completes_inside_start) {
  Client client;
  client.rig.https.plan(0, Status::kFailed, "");  // the worker is done at once
  VT_CHECK(client.start(0).ok() && client.calls == 0);
  client.rig.run();
  VT_CHECK(client.calls == 1 && client.status == Status::kFailed && client.reply_size == 0);
}

VT_TEST(one_job_in_hand_and_a_refused_request_is_untouched) {
  Client client;
  client.rig.https.plan(300, Status::kOk, "ok");
  VT_CHECK(client.start(0).ok());
  const Result<JobId> second = client.start(0);
  VT_CHECK(second.status == Status::kBusy);
  VT_CHECK(client.lent == 2);  // the refused request kept its leases and ended them itself
  VT_CHECK(client.rig.https.submitted == 1);
  client.rig.run();
  VT_CHECK(client.calls == 1 && client.lent == 0);

  HttpsRequest bad;  // no head, no port
  VT_CHECK(client.rig.core.https().start(std::move(bad), 0, HttpsDone{}).status == Status::kBadArgument);
  HttpsRequest no_port = client.request();
  no_port.port = 0;
  VT_CHECK(client.rig.core.https().start(std::move(no_port), 0, HttpsDone{}).status == Status::kBadArgument);
  VT_CHECK(no_port.head.active());  // NOLINT: refused, so not moved from
  HttpsRequest no_head;  // a port and a limit, and nothing to send
  no_head.host = "127.0.0.1";
  no_head.port = 8443;
  VT_CHECK(client.rig.core.https().start(std::move(no_head), 0, HttpsDone{}).status == Status::kBadArgument);
  VT_CHECK(client.rig.https.submitted == 1 && !client.rig.core.https().waiting());
}

VT_TEST(a_cancelled_job_is_never_reported_and_its_late_completion_is_dropped) {
  Client client;
  client.rig.https.plan(300, Status::kOk, "ok");
  const Result<JobId> first = client.start(0);
  client.rig.run_cadence(vt::Rig::kStart + 96);
  client.rig.core.https().cancel();
  client.rig.core.https().cancel();  // twice is harmless
  VT_CHECK(!client.rig.core.https().waiting() && client.calls == 0);
  VT_CHECK(client.lent == 2 && client.rig.https.busy());  // the worker cannot be stopped: it still reads the bytes

  // The slot is free but the worker is not: the request is refused and untouched.
  const Result<JobId> early = client.start(0);
  VT_CHECK(early.status == Status::kBusy && client.rig.https.refused == 1 && client.lent == 2);

  client.rig.run();
  VT_CHECK(client.calls == 0 && client.lent == 0);  // the loans came back, the completion went nowhere
  VT_CHECK(client.rig.core.https().stats().dropped == 1 && client.rig.core.https().stats().cancelled == 1);

  client.rig.https.plan(50, Status::kOk, "second");
  const Result<JobId> second = client.start(0);
  VT_CHECK(second.ok() && second.value > first.value);  // ids are not reused
  client.rig.run();
  VT_CHECK(client.calls == 1 && client.reply_size == 6);
  vt::check_at_rest(client.rig);
}

VT_TEST(a_job_that_outlives_its_deadline_reports_timeout_once) {
  Client client;
  client.rig.https.plan(15000, Status::kOk, "late");
  VT_CHECK(client.start(5000).ok());
  client.rig.run_cadence(vt::Rig::kStart + 4992);
  VT_CHECK(client.calls == 0);
  client.rig.run_cadence(vt::Rig::kStart + 5008);
  VT_CHECK(client.calls == 1 && client.status == Status::kTimeout && client.reply_size == 0);
  VT_CHECK(!client.rig.core.https().waiting() && client.lent == 2);  // given up, but the worker still has the bytes
  client.rig.run();
  VT_CHECK(client.calls == 1 && client.lent == 0);
  const HttpsSlot::Stats &stats = client.rig.core.https().stats();
  VT_CHECK(stats.timed_out == 1 && stats.dropped == 1 && stats.completed == 0);
  vt::check_at_rest(client.rig);
}

VT_TEST(a_reset_slot_ignores_everything_from_before) {
  Client client;
  client.rig.https.plan(100, Status::kOk, "old");
  const Result<JobId> old_id = client.start(0);
  client.rig.core.https().reset();
  // Completions that name no job in hand: the old id, an id never issued, and "none".
  HttpsResult result;
  result.status = Status::kOk;
  client.rig.core.on_https_done(old_id.value, result, client.rig.clock.now);
  client.rig.core.on_https_done(999, result, client.rig.clock.now);
  client.rig.core.on_https_done(0, result, client.rig.clock.now);
  VT_CHECK(client.calls == 0 && client.rig.core.https().stats().dropped == 3);
  client.rig.run();
  VT_CHECK(client.calls == 0 && client.rig.core.https().stats().dropped == 4 && client.lent == 0);
}

VT_TEST(a_stale_completion_cannot_pass_for_the_job_in_hand) {
  Client client;
  client.rig.https.plan(50, Status::kOk, "first");
  const Result<JobId> first = client.start(0);
  client.rig.core.https().cancel();
  client.rig.run();  // the worker finishes the cancelled job: dropped
  client.rig.https.plan(300, Status::kOk, "second reply");
  const Result<JobId> second = client.start(0);
  VT_CHECK(first.ok() && second.ok() && client.calls == 0);
  // While the second job is in hand, completions arrive that are not its own: the first
  // job's id again, and an id from the future. Neither may end the job in hand.
  HttpsResult stale;
  stale.status = Status::kFailed;
  client.rig.core.on_https_done(first.value, stale, client.rig.clock.now);
  client.rig.core.on_https_done(second.value + 1, stale, client.rig.clock.now);
  VT_CHECK(client.calls == 0 && client.rig.core.https().waiting());
  VT_CHECK(client.rig.core.https().current() == second.value);
  client.rig.run();
  VT_CHECK(client.calls == 1 && client.status == Status::kOk && client.reply_size == 12);  // its own result
  VT_CHECK(client.rig.core.https().stats().dropped == 3);
  vt::check_at_rest(client.rig);
}

VT_TEST(a_completion_may_start_the_next_job) {
  Client client;
  client.rig.https.plan(40, Status::kOk, "one");
  client.chain = true;
  VT_CHECK(client.start(0).ok());
  client.rig.run();
  VT_CHECK(client.chained.ok());  // the worker was free again by the time the completion ran
  VT_CHECK(client.calls == 2 && client.rig.https.submitted == 2 && client.lent == 0);
  vt::check_at_rest(client.rig);
}

VT_TEST(a_completion_that_starts_the_next_job_still_reads_its_own_reply) {
  // Review finding 2. Both steps are allowed: start the next job, then act on this
  // reply. The scripted worker writes the next reply at once, the worst it could do.
  Client client;
  client.rig.https.plan(40, Status::kOk, "HTTP/1.1 200 first");
  client.chain = true;
  client.chain_ms = 25;
  client.chain_reply = "HTTP/1.1 503 SECOND";
  VT_CHECK(client.start(0).ok());
  client.rig.run_cadence(vt::Rig::kStart + 48);
  VT_CHECK(client.calls == 1 && client.chained.ok() && client.reply_start == 'H' && client.reply_size == 18);
  VT_CHECK(client.reply_kept);  // the second job is running and the first reply did not change
  client.rig.run();
  VT_CHECK(client.calls == 2 && client.status == Status::kOk && client.reply_size == 19);  // and the second reply is its own
  vt::check_at_rest(client.rig);

  // The control: a worker with one reply buffer. The same test must notice, or the
  // check above says nothing.
  Client faulty;
  faulty.rig.https.one_reply_buffer = true;
  faulty.rig.https.plan(40, Status::kOk, "HTTP/1.1 200 first");
  faulty.chain = true;
  faulty.chain_ms = 25;
  faulty.chain_reply = "HTTP/1.1 503 SECOND";
  VT_CHECK(faulty.start(0).ok());
  faulty.rig.run();
  VT_CHECK(faulty.calls == 2 && faulty.chained.ok() && !faulty.reply_kept);
}

VT_TEST(a_deadline_that_is_met_is_taken_down) {
  Client client;
  client.rig.https.plan(40, Status::kOk, "ok");
  VT_CHECK(client.start(5000).ok());
  VT_CHECK(client.rig.core.timers().armed_count() == 1);
  client.rig.run_cadence(vt::Rig::kStart + 48);
  VT_CHECK(client.calls == 1 && client.status == Status::kOk);
  VT_CHECK(client.rig.core.timers().armed_count() == 0);  // at once, not when it would have run out

  // A deadline left behind would end the NEXT job early. This one has no deadline of its
  // own and runs past the moment the first job's deadline would have struck.
  client.rig.https.plan(8000, Status::kOk, "slow but fine");
  VT_CHECK(client.start(0).ok());
  client.rig.run();
  VT_CHECK(client.calls == 2 && client.status == Status::kOk && client.reply_size == 13);
  VT_CHECK(client.rig.core.https().stats().timed_out == 0);
  vt::check_at_rest(client.rig);
}

// ---- the whole-job limit (docs/design/film-streaming.md section 8 needs a bound)

VT_TEST(a_job_past_its_own_limit_ends_with_timeout_and_frees_the_worker) {
  Client client;
  client.job_limit_ms = 2000;
  client.rig.https.plan(15000, Status::kOk, "never seen");  // the far end would take 15 s
  VT_CHECK(client.start(0).ok());                          // the slot sets no deadline of its own
  client.rig.run_cadence(vt::Rig::kStart + 1984);
  VT_CHECK(client.calls == 0 && client.rig.https.busy() && client.lent == 2);
  client.rig.run_cadence(vt::Rig::kStart + 2000);
  // At the limit, not at the fifteenth second: one completion, a timeout, no reply.
  VT_CHECK(client.calls == 1 && client.status == Status::kTimeout && client.reply_size == 0);
  VT_CHECK(client.at == vt::Rig::kStart + 2000 && client.rig.https.limited == 1);
  // The slot is free in both senses: nothing in hand, and the worker takes the next job.
  VT_CHECK(!client.rig.core.https().waiting() && !client.rig.https.busy());
  VT_CHECK(client.lent_at_completion == 0 && client.lent == 0);
  client.job_limit_ms = 5000;
  client.rig.https.plan(40, Status::kOk, "next");
  VT_CHECK(client.start(0).ok());
  client.rig.run();
  VT_CHECK(client.calls == 2 && client.status == Status::kOk && client.reply_size == 4);
  const HttpsSlot::Stats &stats = client.rig.core.https().stats();
  VT_CHECK(stats.completed == 2 && stats.timed_out == 0 && stats.dropped == 0);  // the worker reported it, not the slot
  vt::check_at_rest(client.rig);
}

VT_TEST(a_job_that_ends_inside_its_limit_is_not_touched_by_it) {
  Client client;
  client.job_limit_ms = 2000;
  client.rig.https.plan(1999, Status::kOk, "just in time");
  VT_CHECK(client.start(0).ok());
  client.rig.run();
  VT_CHECK(client.calls == 1 && client.status == Status::kOk && client.reply_size == 12);
  VT_CHECK(client.at == vt::Rig::kStart + 1999 && client.rig.https.limited == 0);
  vt::check_at_rest(client.rig);
}

VT_TEST(a_job_with_no_limit_is_refused_and_untouched) {
  Client client;
  client.job_limit_ms = 0;
  HttpsRequest unbounded = client.request();
  VT_CHECK(client.rig.core.https().start(std::move(unbounded), 5000, HttpsDone{}).status == Status::kBadArgument);
  VT_CHECK(unbounded.head.active() && unbounded.body.active());  // NOLINT: refused, so not moved from
  VT_CHECK(client.rig.https.submitted == 0 && !client.rig.core.https().waiting());
  VT_CHECK(client.rig.core.timers().armed_count() == 0);
}

VT_TEST(a_job_limit_too_long_to_be_a_limit_is_refused) {
  // Review finding 12: from 2^31 ms up the worker's own calls read the time as "none".
  const uint32_t limits[] = {0xFFFFFFFFu, 0x80000000u, 0x7FFFFFFFu, HttpsRequest::kMaxJobTimeoutMs + 1};
  for (const uint32_t limit : limits) {
    Client client;
    client.job_limit_ms = limit;
    HttpsRequest request = client.request();
    VT_CHECK(client.rig.core.https().start(std::move(request), 0, HttpsDone{}).status == Status::kBadArgument);
    VT_CHECK(request.head.active() && client.rig.https.submitted == 0);  // NOLINT: refused, so not moved from
  }
  Client client;
  client.job_limit_ms = HttpsRequest::kMaxJobTimeoutMs;  // the longest there is: taken
  client.rig.https.plan(10, Status::kOk, "ok");
  VT_CHECK(client.start(0).ok());
  client.rig.run();
  VT_CHECK(client.calls == 1 && client.status == Status::kOk);
}

VT_TEST(a_reply_that_does_not_fit_is_reported_as_cut_not_as_whole) {
  // Review finding 13: the first bytes of a long reply used to arrive with kOk.
  Client client;
  static char longer[200];
  std::memset(longer, 'x', sizeof(longer) - 1);
  longer[0] = 'H';
  client.rig.https.plan(20, Status::kOk, longer);  // 199 bytes into the scripted worker's 128
  VT_CHECK(client.start(0).ok());
  client.rig.run();
  VT_CHECK(client.calls == 1 && client.status == Status::kOverflow);
  VT_CHECK(client.reply_size == 128 && client.reply_start == 'H');  // what fitted is there to look at
  longer[128] = '\0';  // exactly a buffer full: whole
  client.rig.https.plan(20, Status::kOk, longer);
  VT_CHECK(client.start(0).ok());
  client.rig.run();
  VT_CHECK(client.calls == 2 && client.status == Status::kOk && client.reply_size == 128);
  client.rig.https.plan(20, Status::kFailed, longer);  // a job that failed stays failed
  VT_CHECK(client.start(0).ok());
  client.rig.run();
  VT_CHECK(client.calls == 3 && client.status == Status::kFailed);
}

VT_TEST(a_given_up_job_holds_the_worker_until_its_limit_and_no_longer) {
  // The slot gives up after 1 s. The worker cannot be interrupted, but it is bound by the
  // job's own limit of 3 s, not by the 15 s the far end would have taken.
  Client client;
  client.job_limit_ms = 3000;
  client.rig.https.plan(15000, Status::kOk, "never seen");
  VT_CHECK(client.start(1000).ok());
  client.rig.run_cadence(vt::Rig::kStart + 1008);
  VT_CHECK(client.calls == 1 && client.status == Status::kTimeout && client.at <= vt::Rig::kStart + 1008);
  VT_CHECK(client.rig.https.busy() && client.lent == 2);
  VT_CHECK(client.start(0).status == Status::kBusy);  // still held
  client.rig.run_cadence(vt::Rig::kStart + 2992);
  VT_CHECK(client.rig.https.busy());
  client.rig.run_cadence(vt::Rig::kStart + 3008);
  VT_CHECK(!client.rig.https.busy() && client.lent == 0 && client.calls == 1);  // free at the limit, its late answer dropped
  const HttpsSlot::Stats &stats = client.rig.core.https().stats();
  VT_CHECK(stats.timed_out == 1 && stats.dropped == 1 && stats.completed == 0);
  client.job_limit_ms = 5000;
  client.rig.https.plan(10, Status::kOk, "ok");
  VT_CHECK(client.start(0).ok());
  client.rig.run();
  VT_CHECK(client.calls == 2 && client.status == Status::kOk);
  vt::check_at_rest(client.rig);
}
