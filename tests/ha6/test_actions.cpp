// The capture endpoint's decisions, the job table, paging under the response limit, and the
// data actions. docs/design/ha-surface.md 7.4, 7.5, 9.

#include "rig.h"

using namespace ha6;
using vcore::PanelWord;

namespace {

constexpr const char *kToken = "dummy-capture-token-0123456789";

struct Endpoint {
  FakePanel panel;
  CaptureEndpoint endpoint;
  explicit Endpoint(const char *token = kToken) { endpoint.configure(token, &panel); }
};

int get(CaptureEndpoint &endpoint, const char *method, const char *path, const char *token, vcore::ms_t now) {
  VT_CHECK(endpoint.accept(now));
  const CaptureEndpoint::Reply reply =
      endpoint.decide(method, path, token, token != nullptr ? std::strlen(token) : 0, now);
  endpoint.end(now);
  return reply.status;
}

}  // namespace

// Round 2 (imgack): a capture endpoint whose server failed to start at boot is tried again,
// after 1 s, then twice as long each time up to 60 s, and not again once it started. Before,
// one failure left it off until the next reboot.
VT_TEST(r2_capture_endpoint_start_is_retried_with_backoff) {
  EndpointStartRetry r;
  vcore::ms_t now = 5000;
  VT_CHECK(r.due(now));
  r.failed(now);
  VT_CHECK(!r.due(now + 999));
  VT_CHECK(r.due(now + 1000));
  vcore::ms_t want = 1000;
  for (int i = 0; i < 10; i++) {
    now += r.wait();
    VT_CHECK(r.due(now));
    r.failed(now);
    want = want * 2 < kEndpointRetryMaxMs ? want * 2 : kEndpointRetryMaxMs;
    VT_CHECK(r.wait() == want);
    VT_CHECK(!r.due(now + r.wait() - 1));
  }
  VT_CHECK(r.wait() == kEndpointRetryMaxMs);
  VT_CHECK(r.failures() == 11);
  now += r.wait();
  VT_CHECK(r.due(now));
  r.started();
  VT_CHECK(r.is_started());
  VT_CHECK(!r.due(now + 1000000));
}

VT_TEST(gate_n15_capture_needs_token) {
  Endpoint e;
  e.panel.tick(1000);
  e.panel.come_up(PanelWord::kDisarmed, false);
  e.panel.start_capture(4, 1, vcore::CaptureOrigin::kHa);
  e.panel.tick(1500);
  vcore::CaptureFile file{};
  VT_CHECK(e.panel.list(&file, 1) == 1);
  char path[40];
  std::snprintf(path, sizeof(path), "/capture/%08x/1", static_cast<unsigned>(file.capture_id));
  VT_CHECK(get(e.endpoint, "GET", path, kToken, 2000) == 200);
  VT_CHECK(get(e.endpoint, "GET", path, nullptr, 2000) == 401);
  VT_CHECK(get(e.endpoint, "GET", path, "", 2000) == 401);
  VT_CHECK(get(e.endpoint, "GET", path, "dummy-capture-token-012345678X", 2000) == 401);
  VT_CHECK(get(e.endpoint, "GET", path, "dummy-capture-token-0123456789-and-more", 2000) == 401);
  // The token is checked before the method and the path: nothing else is learnt without it.
  VT_CHECK(get(e.endpoint, "POST", "/nothing", "wrong", 2000) == 401);
  // An empty configured token refuses everything, even an empty given token.
  Endpoint empty("");
  empty.panel.tick(1000);
  VT_CHECK(get(empty.endpoint, "GET", path, "", 2000) == 401);
  VT_CHECK(!token_matches("", "", 0));
  // A token of the longest length, and the same text with one more character after it.
  const char *longest = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
  const char *longer = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdefX";
  VT_CHECK(token_matches(longest, longest, 64));
  VT_CHECK(!token_matches(longest, longer, 65));
  VT_CHECK(!token_matches(longest, longest, 63));
  VT_CHECK(token_matches(kToken, kToken, std::strlen(kToken)));
}

VT_TEST(capture_endpoint_answers_405_404_and_serves_in_chunks) {
  Endpoint e;
  e.panel.tick(1000);
  e.panel.come_up(PanelWord::kDisarmed, false);
  e.panel.start_capture(4, 1, vcore::CaptureOrigin::kHa);
  e.panel.tick(1500);
  vcore::CaptureFile file{};
  VT_CHECK(e.panel.list(&file, 1) == 1);
  char path[40];
  std::snprintf(path, sizeof(path), "/capture/%08x/1", static_cast<unsigned>(file.capture_id));
  VT_CHECK(get(e.endpoint, "PUT", path, kToken, 2000) == 405);
  // Unknown capture, unknown index, another path: the same 404.
  VT_CHECK(get(e.endpoint, "GET", "/capture/00000000/1", kToken, 2000) == 404);
  char other[40];
  std::snprintf(other, sizeof(other), "/capture/%08x/2", static_cast<unsigned>(file.capture_id));
  VT_CHECK(get(e.endpoint, "GET", other, kToken, 2000) == 404);
  VT_CHECK(get(e.endpoint, "GET", "/", kToken, 2000) == 404);
  VT_CHECK(get(e.endpoint, "GET", "/capture/../../secrets", kToken, 2000) == 404);
  // A served file: its bytes, in chunks of at most 1 KB, and nothing else.
  VT_CHECK(e.endpoint.accept(3000));
  const CaptureEndpoint::Reply reply = e.endpoint.decide("GET", path, kToken, std::strlen(kToken), 3000);
  VT_CHECK(reply.status == 200 && std::strcmp(reply.content_type, "image/jpeg") == 0 && reply.length == file.size);
  uint32_t total = 0;
  const uint8_t *data = nullptr;
  bool cut = false;
  size_t length = 0;
  while ((length = e.endpoint.next_chunk(&data, 3000, &cut)) > 0) {
    VT_CHECK(length <= kCaptureChunk);
    VT_CHECK(std::memcmp(data, file.data + total, length) == 0);
    total += static_cast<uint32_t>(length);
  }
  VT_CHECK(!cut && total == file.size);
  e.endpoint.end(3000);
  VT_CHECK(e.endpoint.stats().served == 1);
}

VT_TEST(capture_endpoint_serves_one_client_and_cuts_a_slow_one) {
  Endpoint e;
  e.panel.tick(1000);
  e.panel.come_up(PanelWord::kDisarmed, false);
  e.panel.start_capture(4, 1, vcore::CaptureOrigin::kHa);
  e.panel.tick(1500);
  vcore::CaptureFile file{};
  VT_CHECK(e.panel.list(&file, 1) == 1);
  char path[40];
  std::snprintf(path, sizeof(path), "/capture/%08x/1", static_cast<unsigned>(file.capture_id));
  // A second client while one is in hand: 503.
  VT_CHECK(e.endpoint.accept(2000));
  VT_CHECK(!e.endpoint.accept(2000));
  // The first says nothing for 2 s: dropped.
  VT_CHECK(!e.endpoint.read_expired(3999));
  VT_CHECK(e.endpoint.read_expired(4000));
  e.endpoint.end(4000);
  // A client that reads too slowly: the pin ends after 5 s and the response is cut.
  VT_CHECK(e.endpoint.accept(5000));
  VT_CHECK(e.endpoint.decide("GET", path, kToken, std::strlen(kToken), 5000).status == 200);
  const uint8_t *data = nullptr;
  bool cut = false;
  // The test files are under 1 KB, so the first chunk would be the whole file: the client
  // here asks for it only after the pin has run out.
  VT_CHECK(e.endpoint.next_chunk(&data, 10000, &cut) == 0 && cut);
  e.endpoint.end(10000);
  VT_CHECK(e.endpoint.stats().cut == 1 && e.endpoint.stats().served == 0);
  // Path rules.
  uint32_t id = 0;
  uint8_t index = 0;
  VT_CHECK(parse_capture_path("/capture/0a1b2c3d/12", &id, &index) && id == 0x0a1b2c3du && index == 12);
  VT_CHECK(!parse_capture_path("/capture/0A1B2C3D/1", &id, &index));  // lower-case hex only
  VT_CHECK(!parse_capture_path("/capture/0a1b2c3d/0", &id, &index));
  VT_CHECK(!parse_capture_path("/capture/0a1b2c3d/01", &id, &index));
  VT_CHECK(!parse_capture_path("/capture/0a1b2c3d/256", &id, &index));
  VT_CHECK(!parse_capture_path("/capture/0a1b2c3d/1/", &id, &index));
  VT_CHECK(!parse_capture_path("/capture/0a1b2c3/1", &id, &index));
}

VT_TEST(capture_index_lists_what_the_endpoint_would_serve) {
  Rig rig;
  rig.boot_disarmed();
  rig.panel.start_capture(4, 2, vcore::CaptureOrigin::kPanel);
  rig.run(1000);
  rig.surface.act_capture_index(51);
  const Recorder::Response *answer = rig.rec.response(51);
  VT_CHECK(answer != nullptr && answer->ok);
  VT_CHECK(answer->json.find("\"zone\":4") != std::string::npos);
  VT_CHECK(answer->json.find("\"origin\":\"panel\"") != std::string::npos);
  VT_CHECK(answer->json.find("{\"index\":1,\"type\":\"image\"") != std::string::npos);
  VT_CHECK(answer->json.find("{\"index\":2,\"type\":\"image\"") != std::string::npos);
}

VT_TEST(zone_info_pages_and_every_page_fits) {
  Rig rig(Rig::all_flags(), 2048);
  rig.options.slots = 36;
  rig.boot_disarmed();
  int32_t first = 1;
  int pages = 0;
  int zones = 0;
  while (first != -1 && pages < 40) {
    rig.surface.act_zone_info(static_cast<uint32_t>(100 + pages), first);
    const Recorder::Response *answer = rig.rec.response(static_cast<uint32_t>(100 + pages));
    VT_CHECK(answer != nullptr && answer->ok);
    if (answer == nullptr)
      break;
    VT_CHECK(answer->json.size() < 2048);
    size_t at = 0;
    int on_page = 0;
    while ((at = answer->json.find("{\"zone\":", at)) != std::string::npos) {
      on_page++;
      at++;
    }
    VT_CHECK(on_page >= 1);
    zones += on_page;
    const size_t next = answer->json.rfind("\"next\":");
    first = std::atoi(answer->json.c_str() + next + 7);
    pages++;
  }
  VT_CHECK(zones == 36);
  VT_CHECK(pages > 1);
  rig.surface.act_zone_info(200, 0);
  VT_CHECK(!rig.rec.response(200)->ok);
}

VT_TEST(get_settings_pages_cover_the_map_under_the_limit) {
  Rig rig(Rig::all_flags(), 4096);
  rig.options.config_enabled = true;
  rig.boot_disarmed();
  int32_t cursor = 0;
  int pages = 0;
  int records = 0;
  size_t largest = 0;
  while (cursor != -1 && pages < 400) {
    const auto call = static_cast<uint32_t>(1000 + pages);
    rig.surface.act_get_settings(call, "panel", 0, cursor, 1);
    const Recorder::Response *answer = rig.rec.response(call);
    VT_CHECK(answer != nullptr && answer->ok);
    if (answer == nullptr || !answer->ok)
      break;
    largest = answer->json.size() > largest ? answer->json.size() : largest;
    size_t at = 0;
    while ((at = answer->json.find("{\"key\":", at)) != std::string::npos) {
      records++;
      at++;
    }
    const size_t next = answer->json.rfind("\"next\":");
    const int32_t was = cursor;
    cursor = std::atoi(answer->json.c_str() + next + 7);
    VT_CHECK(cursor == -1 || cursor > was);
    pages++;
  }
  VT_CHECK(records > 100);
  VT_CHECK(largest < 4096);
  // 4096 is a quarter of the 65,521 bytes the API carries, with room to spare.
  VT_CHECK(4096 * 4 < 65521);
  // No code-bearing setting is ever listed.
  for (const Recorder::Response &r : rig.rec.responses) {
    VT_CHECK(r.json.find("EE_USER_CODE") == std::string::npos);
    VT_CHECK(r.json.find("DOWNLOAD_CODE") == std::string::npos);
  }
  rig.surface.act_get_settings(2, "attic", 0, 0, 0);
  VT_CHECK(!rig.rec.response(2)->ok && rig.rec.response(2)->error.rfind("invalid: ", 0) == 0);
}

// Every key get_settings lists is one get_setting and set_setting take. The PowerMaster-30
// map has zone keys of 40 characters and more (the camera PIR settings), and option labels
// reach 47: a 40-byte key buffer refused them as `invalid`.
VT_TEST(every_listed_key_is_accepted_by_get_setting_and_set_setting) {
  Rig rig(Rig::all_flags(), 4096);
  rig.options.config_enabled = true;
  rig.options.config_allow_write = true;
  rig.options.inline_wait_ms = 20000;
  rig.boot_disarmed();
  rig.panel.set_job_ms(300);
  std::string longest;
  for (int zone = 1; zone <= 64; zone++) {
    int32_t cursor = 0;
    for (int page = 0; cursor != -1 && page < 50; page++) {
      const auto call = static_cast<uint32_t>(3000 + zone * 50 + page);
      rig.surface.act_get_settings(call, "zone", zone, cursor, 0);
      const Recorder::Response *answer = rig.rec.response(call);
      if (answer == nullptr || !answer->ok)
        break;
      size_t at = 0;
      while ((at = answer->json.find("{\"key\":\"", at)) != std::string::npos) {
        at += 8;
        const size_t end = answer->json.find('"', at);
        const std::string key = answer->json.substr(at, end - at);
        longest = key.size() > longest.size() ? key : longest;
      }
      cursor = std::atoi(answer->json.c_str() + answer->json.rfind("\"next\":") + 7);
    }
  }
  VT_CHECK(longest.size() >= 40);
  rig.surface.act_get_setting(71, longest.c_str(), rig.now);
  rig.run(400);
  VT_CHECK(rig.rec.response(71) != nullptr && rig.rec.response(71)->ok);
  const std::string label(47, 'x');
  rig.surface.act_set_setting(72, true, longest.c_str(), label.c_str(), rig.now);
  rig.run(400);
  VT_CHECK(rig.rec.response(72) != nullptr && rig.rec.response(72)->ok);
  // Longer than any key the request holds: refused whole, never cut to another key.
  const std::string too_long(sizeof(JobRequest::key), 'K');
  rig.surface.act_get_setting(73, too_long.c_str(), rig.now);
  VT_CHECK(rig.rec.response(73) != nullptr && rig.rec.response(73)->error.rfind("invalid: ", 0) == 0);
}

VT_TEST(jobs_wait_inline_then_answer_running_and_finish_by_event) {
  Rig rig;
  rig.options.config_enabled = true;
  rig.options.config_allow_write = true;
  rig.options.inline_wait_ms = 20000;
  rig.boot_disarmed();
  rig.panel.set_job_ms(300);
  rig.surface.act_get_setting(61, "EE_SQUAWK_OPTION", rig.now);
  VT_CHECK(rig.rec.response(61) == nullptr);
  rig.run(400);
  const Recorder::Response *answer = rig.rec.response(61);
  VT_CHECK(answer != nullptr && answer->ok && answer->json.find("\"state\":\"done\"") != std::string::npos);
  VT_CHECK(rig.rec.events_named("esphome.visonic_job_done") == 1);
  // A slow job: the call answers `running` at the inline limit, and job_status follows it.
  rig.panel.set_job_ms(25000);
  rig.surface.act_set_setting(62, true, "EE_SQUAWK_OPTION", "1", rig.now);
  rig.run(20100, 100);
  answer = rig.rec.response(62);
  VT_CHECK(answer != nullptr && answer->json.find("\"state\":\"running\"") != std::string::npos);
  const size_t at = answer != nullptr ? answer->json.find("\"job_id\":") : std::string::npos;
  const int job = at != std::string::npos ? std::atoi(answer->json.c_str() + at + 9) : 0;
  rig.surface.act_job_status(63, job);
  VT_CHECK(rig.rec.response(63) != nullptr && rig.rec.response(63)->json.find("\"state\":\"running\"") != std::string::npos);
  rig.run(5000, 100);
  rig.surface.act_job_status(64, job);
  VT_CHECK(rig.rec.response(64)->json.find("\"state\":\"done\"") != std::string::npos);
  VT_CHECK(rig.rec.response(64)->json.find("\"verified\":true") != std::string::npos);
  rig.surface.act_job_status(65, 12345);
  VT_CHECK(rig.rec.response(65)->error.rfind("unknown_job: ", 0) == 0);
}

// Integration (Phase 5 report): a raw set_setting is three sessions and waits the 10 s gap
// twice, more with retries. Its deadline is the long one, as the reference's (mgr-33): a
// change that takes 100 s ends done, not timeout.
VT_TEST(job_set_setting_has_the_long_deadline) {
  Rig rig;
  rig.options.config_enabled = true;
  rig.options.config_allow_write = true;
  rig.boot_disarmed();
  rig.panel.set_job_ms(100000);
  rig.surface.act_set_setting(81, true, "EE_SQUAWK_OPTION", "1", rig.now);
  rig.run(20100, 100);
  const auto *answer = rig.rec.response(81);
  const size_t at = answer != nullptr ? answer->json.find("\"job_id\":") : std::string::npos;
  const int job = at != std::string::npos ? std::atoi(answer->json.c_str() + at + 9) : 0;
  rig.run(85000, 500);
  rig.surface.act_job_status(82, job);
  VT_CHECK(rig.rec.response(82) != nullptr && rig.rec.response(82)->json.find("\"state\":\"done\"") != std::string::npos);
}

VT_TEST(job_table_dedupes_queues_and_refuses_a_fifth) {
  Rig rig;
  rig.options.config_enabled = true;
  rig.options.config_allow_enrol = true;
  rig.boot_disarmed();
  rig.panel.set_job_ms(60000);
  rig.surface.act_refresh_start(71, true, "core", rig.now);
  rig.surface.act_refresh_start(72, true, "core", rig.now);  // identical: the same job
  VT_CHECK(rig.rec.response(71)->json == rig.rec.response(72)->json);
  VT_CHECK(rig.panel.jobs_started() == 1);
  rig.surface.act_refresh_start(73, true, "panel", rig.now);
  rig.surface.act_refresh_start(74, true, "zone:3", rig.now);
  rig.surface.act_remove_start(75, true, "zone", 9, rig.now);
  VT_CHECK(rig.rec.response(75)->json.find("\"state\":\"queued\"") != std::string::npos);
  rig.surface.act_remove_start(76, true, "zone", 10, rig.now);
  VT_CHECK(!rig.rec.response(76)->ok && rig.rec.response(76)->error.rfind("queue_full: ", 0) == 0);
  // The running one ends at its own deadline: 300 s for a refresh.
  rig.run(300000, 1000);
  VT_CHECK(rig.rec.events_named("esphome.visonic_job_done") >= 1);
}

// Each job is cut at its own deadline: 60 s for a read, 300 s for the rest. The fake runs
// longer than both, so only the deadline can end them.
VT_TEST(jobs_end_at_their_own_deadline) {
  Rig rig;
  rig.options.config_enabled = true;
  rig.options.config_allow_write = true;
  rig.options.inline_wait_ms = 1000;
  rig.boot_disarmed();
  rig.panel.set_job_ms(1000000);
  const char *done = "esphome.visonic_job_done";
  rig.surface.act_get_setting(91, "EE_SQUAWK_OPTION", rig.now);
  rig.run(58000, 500);
  VT_CHECK(rig.rec.events_named(done) == 0);
  rig.run(3000, 500);
  VT_CHECK(rig.rec.events_named(done) == 1);
  VT_CHECK(!rig.rec.events.empty() && rig.rec.events.back().find("result=error error=timeout") != std::string::npos);
  rig.surface.act_refresh_start(92, true, "core", rig.now);
  rig.run(298000, 1000);
  VT_CHECK(rig.rec.events_named(done) == 1);
  rig.run(4000, 1000);
  VT_CHECK(rig.rec.events_named(done) == 2);
  VT_CHECK(!rig.rec.events.empty() && rig.rec.events.back().find("result=error error=timeout") != std::string::npos);
}

VT_TEST(job_results_stay_a_minute_and_ids_start_at_random) {
  JobTable a;
  JobTable b;
  FakePanel panel;
  panel.tick(0);
  panel.come_up(PanelWord::kDisarmed, false);
  a.configure(&panel, nullptr, nullptr, 0x1234);
  b.configure(&panel, nullptr, nullptr, 0x9876);
  JobRequest request{};
  request.op = JobOp::kGetSetting;
  std::snprintf(request.key, sizeof(request.key), "EE_SQUAWK_OPTION");
  const JobTable::Started sa = a.submit(request, 0);
  VT_CHECK(sa.error == ErrorCode::kOk && sa.id != b.submit(request, 0).id);
  // Fill the table with finished jobs; a fifth waits until the oldest is kKeepMs old (one
  // minute since fixh, F6: it was ten).
  uint32_t ids[4] = {sa.id, 0, 0, 0};
  panel.tick(1000);
  // fixh (F6): keys the panel knows, so that these end done; an error with no result gives
  // way at once and is checked below.
  static const char *const kKnown[4] = {"", "EE_KP_BEEPS_VOL_LEVEL", "EE_CHIME_SIGNAL_VOL_LEVEL", "EE_VOICE_OPTIONS"};
  for (int n = 1; n < 4; n++) {
    std::snprintf(request.key, sizeof(request.key), "%s", kKnown[n]);
    ids[n] = a.submit(request, 1000 + static_cast<vcore::ms_t>(n)).id;
    panel.tick(2000 + 1000 * static_cast<vcore::ms_t>(n));
  }
  panel.tick(10000);
  for (uint32_t id : ids)
    VT_CHECK(a.find(id).found && (a.find(id).state == JobState::kDone || a.find(id).state == JobState::kError));
  std::snprintf(request.key, sizeof(request.key), "KEY_FIVE");
  VT_CHECK(a.submit(request, 1000 + JobTable::kKeepMs - 1000).error == ErrorCode::kQueueFull);
  const JobTable::Started fifth = a.submit(request, 1000 + JobTable::kKeepMs);
  VT_CHECK(fifth.error == ErrorCode::kOk);
  VT_CHECK(!a.find(ids[0]).found && a.find(ids[1]).found);
  // KEY_FIVE is a key the panel does not know: an error with no result, which gives way at
  // once to the next job although the others are not a minute old yet.
  panel.tick(2000 + JobTable::kKeepMs);
  VT_CHECK(a.find(fifth.id).state == JobState::kError);
  std::snprintf(request.key, sizeof(request.key), "KEY_SIX");
  VT_CHECK(a.submit(request, 2001 + JobTable::kKeepMs).error == ErrorCode::kOk);
  VT_CHECK(!a.find(fifth.id).found && a.find(ids[1]).found);
}

VT_TEST(a_write_job_leaves_a_marker_that_the_next_boot_reports) {
  Rig rig;
  rig.options.config_enabled = true;
  rig.options.config_allow_enrol = true;
  rig.boot_disarmed();
  rig.panel.set_job_ms(60000);
  rig.surface.act_enrol_start(81, true, 12, "123-4567", "Perimeter", "Hall", "off", "", rig.now);
  rig.run(100);
  const vcore::Loaded<JobMarkerRecord> marker = vcore::load<JobMarkerRecord>(rig.store);
  VT_CHECK(marker.stored() && marker.value.set() && marker.value.number == 12);
  // The firmware restarts in the middle of the job.
  Rig after;
  after.store.items = rig.store.items;
  after.options.config_enabled = true;
  after.start();
  VT_CHECK(after.rec.texts[static_cast<size_t>(Ent::kLastCommand)] == "ha_action:enrol_start:interrupted");
  after.panel_zones();
  after.panel.come_up(PanelWord::kDisarmed, true);
  after.run(50);
  after.surface.act_status(82, after.now);
  VT_CHECK(after.rec.response(82)->json.find("\"interrupted\":{\"op\":\"enrol_start\"") != std::string::npos);
  // A job that ends clears the marker. Reads leave none.
  rig.run(60000, 1000);
  VT_CHECK(!vcore::load<JobMarkerRecord>(rig.store).value.set());
}

VT_TEST(status_is_small_and_names_no_code) {
  Rig rig;
  rig.boot_disarmed();
  rig.surface.act_status(91, rig.now);
  const Recorder::Response *answer = rig.rec.response(91);
  VT_CHECK(answer != nullptr && answer->ok && answer->json.size() < 1500);
  VT_CHECK(answer->json.find("\"code_doubt\":\"none\"") != std::string::npos);
  VT_CHECK(answer->json.find("\"allow_arm\":true") != std::string::npos);
}

VT_TEST(json_writer_never_overruns_and_rewinds_cleanly) {
  char buffer[64];
  JsonOut out(buffer, sizeof(buffer));
  out.begin_object();
  out.kv("a", "b\"c\\d\n");
  const JsonOut::Mark mark = out.mark();
  out.kv("long", "0123456789012345678901234567890123456789012345678901234567890123456789");
  VT_CHECK(out.overflow());
  out.rewind(mark);
  VT_CHECK(!out.overflow());
  out.kn("n", -5);
  out.end_object();
  VT_CHECK(std::strcmp(out.data(), "{\"a\":\"b\\\"c\\\\d\\u000a\",\"n\":-5}") == 0);
}

VT_TEST(config_entities_take_option_names_and_never_show_a_value_before_it_is_read) {
  Rig rig;
  rig.options.config_enabled = true;
  rig.boot_disarmed();
  VT_CHECK(rig.rec.option_counts[0] >= 2);
  VT_CHECK(rig.rec.selects[0] == -1 && rig.rec.switches[6] == -1);
  rig.surface.refresh_button(rig.now);
  rig.run(500);
  VT_CHECK(rig.rec.selects[0] == 0);
  VT_CHECK(rig.rec.switches[6] == 0 || rig.rec.switches[6] == 1);
  // Without config.allow_write a change is refused and the state stays.
  rig.surface.config_select(0, 1, rig.now);
  VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kLastCommand)] == "ha_entity:set_setting:gate_off");
  VT_CHECK(rig.rec.selects[0] == 0);
}

// haent: `Cloud state` shows the cloud side's word and `Cloud link` its verdict, and the
// `status` action carries both. Before haent the words were the old stage names, and the
// model never had anything but `off` to show.
VT_TEST(haent_cloud_entities_show_the_cloud_sides_verdict) {
  Rig rig;
  rig.options.cloud_enabled = true;
  rig.boot_disarmed();
  VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kCloudState)] == "off");
  VT_CHECK(rig.rec.binaries[static_cast<size_t>(Ent::kCloudLink)] == 1);
  rig.panel.edit().cloud_link = true;
  rig.panel.edit().cloud = vcore::CloudStage::kKeepAliveOk;
  rig.run(50);
  VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kCloudState)] == "keepalive_ok");
  VT_CHECK(rig.rec.binaries[static_cast<size_t>(Ent::kCloudLink)] == 2);
  rig.panel.edit().cloud = vcore::CloudStage::kErrorKeepAlive;
  rig.run(50);
  VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kCloudState)] == "error_keepalive_failed");
  rig.surface.act_status(93, rig.now);
  const Recorder::Response *answer = rig.rec.response(93);
  VT_CHECK(answer != nullptr && answer->ok && answer->json.size() < 1500);
  VT_CHECK(answer->json.find("\"cloud\":{\"link\":true,\"state\":\"error_keepalive_failed\"}") != std::string::npos);
}

// The kind alone sends the owner to the keypad: "communication" can be one contact with a flat
// battery that the panel no longer hears. The zones behind it are listed.
VT_TEST(night_trouble_detail_lists_the_zones) {
  Rig rig;
  rig.options.trouble_detail = true;
  // All 36 slots enrolled, in the stored table and in the panel's own list.
  vcore::ZoneTableRecord table{};
  for (unsigned z = 1; z <= rig.options.slots; z++) {
    table.set(z, vcore::ZoneShape::kContact);
    rig.panel.set_zone(z, vcore::SensorKind::kMagnet, true);
  }
  VT_CHECK(vcore::save(rig.store, table) == vcore::Status::kOk);
  rig.start();
  rig.panel.come_up(vcore::PanelWord::kDisarmed, true);
  rig.run(50);
  const auto &text = rig.rec.texts[static_cast<size_t>(Ent::kTroubleDetail)];
  // A flat battery with no panel trouble stays on the zone's own sensor.
  rig.panel.set_zone_flag(2, "battery_low", true);
  rig.run(50);
  VT_CHECK(text == "none");
  rig.panel.set_zone_flag(3, "missing", true);
  rig.panel.set_zone_flag(3, "battery_low", true);
  rig.panel.edit().trouble = true;
  rig.panel.edit().trouble_kind = vcore::TroubleKind::kCommunication;
  rig.run(50);
  VT_CHECK(text == "communication (missing: 3; low battery: 2, 3)");
  // One zone heals: the text follows with the kind unchanged.
  rig.panel.set_zone_flag(3, "missing", false);
  rig.run(50);
  VT_CHECK(text == "communication (low battery: 2, 3)");
  rig.panel.set_zone_flag(1, "inactive", true);
  rig.panel.set_zone_flag(4, "tamper", true);
  rig.run(50);
  VT_CHECK(text == "communication (inactive: 1; tamper: 4; low battery: 2, 3)");
  // Every zone in every list: cut at a whole number, inside Home Assistant's 255 characters.
  for (unsigned z = 1; z <= rig.options.slots; z++) {
    for (const char *flag : {"missing", "inactive", "tamper", "battery_low"})
      rig.panel.set_zone_flag(z, flag, true);
  }
  rig.run(50);
  VT_CHECK(text.size() < 160);
  VT_CHECK(text.substr(0, 27) == "communication (missing: 1, ");
  VT_CHECK(rig.options.slots == 36);
  VT_CHECK(text.size() > 100 && text.substr(text.size() - 6) == ", ...)");
  rig.panel.edit().trouble = false;
  rig.panel.edit().trouble_kind = vcore::TroubleKind::kNone;
  rig.run(50);
  VT_CHECK(text == "none");
}

// haent: `Trouble detail` names the kind as pyvisonic does (it read `panel` for every kind),
// and the `status` action names the inputs that set it: the bit behind `Panel trouble`.
VT_TEST(haent_trouble_detail_and_status_name_the_kind_and_the_bit) {
  Rig rig;
  rig.options.trouble_detail = true;
  rig.boot_disarmed();
  VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kTroubleDetail)] == "none");
  rig.panel.edit().trouble = true;
  rig.panel.edit().trouble_kind = vcore::TroubleKind::kBattery;
  rig.panel.edit().trouble_sources = vcore::kTroubleFromStatusFlag | vcore::kTroubleFromPanelBattery;
  rig.run(50);
  VT_CHECK(rig.rec.binaries[static_cast<size_t>(Ent::kPanelTrouble)] == 2);
  VT_CHECK(rig.rec.texts[static_cast<size_t>(Ent::kTroubleDetail)] == "battery");
  rig.surface.act_status(94, rig.now);
  const Recorder::Response *answer = rig.rec.response(94);
  VT_CHECK(answer != nullptr && answer->ok && answer->json.size() < 1500);
  VT_CHECK(answer->json.find("\"trouble\":{\"known\":true,\"kind\":\"battery\",\"sources\":\"status_flag+panel_battery\"}") !=
           std::string::npos);
}
