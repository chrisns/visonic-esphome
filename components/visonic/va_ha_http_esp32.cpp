// The capture endpoint on the ESP32: esp_http_server used directly (G0 section 2, spike B2 F7).
//
// The server runs its handlers in its own task. The capture arena and the decision class
// belong to the loop thread, so the handler hands its request over and waits for the
// answer: the loop thread decides, pins the file, and the handler streams the pinned bytes,
// which do not change while pinned. The release goes back the same way. A loop thread that
// does not answer within a second gets the client a 503.
#include "va_ha.h"

#if defined(USE_VISONIC_HA) && defined(USE_ESP32) && defined(USE_VISONIC_CAPTURE_ENDPOINT)

#include <condition_variable>
#include <cstring>
#include <mutex>

#include <esp_http_server.h>

#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace esphome::visonic {

static const char *const TAG = "visonic.capture";

namespace {

enum class Op : uint8_t { kNone, kDecide, kDumpNext, kFinish };

struct Mailbox {
  std::mutex lock;
  std::condition_variable ready;
  Op op = Op::kNone;
  bool done = false;
  char method[8] = "";
  char path[64] = "";
  char token[80] = "";
  size_t token_len = 0;
  bool complete = false;
  CaptureEndpoint::Reply reply{};
  vcore::CaptureFile file{};
  uint32_t serve_ms = 0;  // how long the pin has left, from the answer
  // kDumpNext: the handler's own buffer (on its stack, valid while it waits in post) and
  // what the loop thread wrote into it. No buffer of the dump's size exists.
  char *dump_out = nullptr;
  size_t dump_cap = 0;
  size_t dump_len = 0;
  bool dump_cut = false;
};
// The handler's chunk of the dump. On the server task's stack, never static.
constexpr size_t kDumpChunk = 512;
Mailbox mailbox;
// How long one chunk's send may block (esp_http_server's send_wait_timeout, in whole seconds).
constexpr uint32_t kSendWaitMs = 1000;
HaSurface *owner = nullptr;
httpd_handle_t server = nullptr;

// Post one operation to the loop thread and wait for it.
bool post(Op op) {
  std::unique_lock<std::mutex> guard(mailbox.lock);
  mailbox.op = op;
  mailbox.done = false;
  if (mailbox.ready.wait_for(guard, std::chrono::milliseconds(1000), [] { return mailbox.done; }))
    return true;
  // The loop thread has not taken it: withdraw it, so that it cannot pin a file that
  // nobody will release afterwards.
  mailbox.op = Op::kNone;
  return false;
}

esp_err_t handle(httpd_req_t *req) {
  {
    std::lock_guard<std::mutex> guard(mailbox.lock);
    const char *method = req->method == HTTP_GET ? "GET" : "OTHER";
    std::strncpy(mailbox.method, method, sizeof(mailbox.method) - 1);
    std::strncpy(mailbox.path, req->uri, sizeof(mailbox.path) - 1);
    mailbox.path[sizeof(mailbox.path) - 1] = '\0';
    mailbox.token[0] = '\0';
    mailbox.token_len = 0;
    if (httpd_req_get_hdr_value_str(req, "X-Capture-Token", mailbox.token, sizeof(mailbox.token)) == ESP_OK)
      mailbox.token_len = std::strlen(mailbox.token);
  }
  if (!post(Op::kDecide)) {
    httpd_resp_set_status(req, "503 Service Unavailable");
    httpd_resp_set_hdr(req, "Retry-After", "1");
    return httpd_resp_send(req, nullptr, 0);
  }
  const CaptureEndpoint::Reply reply = mailbox.reply;
  const vcore::CaptureFile file = mailbox.file;
  const uint32_t started = millis();
  const uint32_t serve_ms = mailbox.serve_ms;
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  if (reply.status != 200) {
    static const char *const STATUS[] = {"401 Unauthorized", "404 Not Found", "405 Method Not Allowed",
                                         "503 Service Unavailable"};
    const char *status = reply.status == 401   ? STATUS[0]
                         : reply.status == 405 ? STATUS[2]
                         : reply.status == 503 ? STATUS[3]
                                               : STATUS[1];
    httpd_resp_set_status(req, status);
    return httpd_resp_send(req, nullptr, 0);
  }
  httpd_resp_set_type(req, reply.content_type);
  bool complete = true;
  if (reply.dump) {
    // The dump: the loop thread renders each chunk into this buffer while the handler waits.
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"visonic-dump.txt\"");
    char chunk[kDumpChunk];
    while (true) {
      {
        std::lock_guard<std::mutex> guard(mailbox.lock);
        mailbox.dump_out = chunk;
        mailbox.dump_cap = sizeof(chunk);
        mailbox.dump_len = 0;
        mailbox.dump_cut = false;
      }
      const bool answered = post(Op::kDumpNext);
      size_t len = 0;
      bool cut = false;
      {
        std::lock_guard<std::mutex> guard(mailbox.lock);
        len = answered ? mailbox.dump_len : 0;
        cut = !answered || mailbox.dump_cut;
        mailbox.dump_out = nullptr;
        mailbox.dump_cap = 0;
      }
      if (cut || (len > 0 && httpd_resp_send_chunk(req, chunk, len) != ESP_OK)) {
        complete = false;
        break;
      }
      if (len == 0)
        break;
    }
    std::memset(chunk, 0, sizeof(chunk));
  }
  for (uint32_t sent = 0; !reply.dump && sent < file.size;) {
    // The pin runs out: cut the response. The panel is never held up for a slow client. A
    // chunk may block for the send wait, so none starts that could outlast the pin (camera,
    // 19 Dec 2026; the shelf also holds the pin until the end comes back, kShelfPinSlackMs).
    if (millis() - started + kSendWaitMs >= serve_ms) {
      complete = false;
      break;
    }
    const uint32_t chunk = file.size - sent < kCaptureChunk ? file.size - sent : static_cast<uint32_t>(kCaptureChunk);
    if (httpd_resp_send_chunk(req, reinterpret_cast<const char *>(file.data + sent), chunk) != ESP_OK) {
      complete = false;
      break;
    }
    sent += chunk;
  }
  if (complete)
    httpd_resp_send_chunk(req, nullptr, 0);
  {
    std::lock_guard<std::mutex> guard(mailbox.lock);
    mailbox.complete = complete;
  }
  post(Op::kFinish);
  return complete ? ESP_OK : ESP_FAIL;
}

}  // namespace

void HaSurface::endpoint_loop_(vcore::ms_t now) {
  if (!options_.endpoint_enabled)
    return;
  if (!endpoint_started_) {
    if (!endpoint_start_.due(now))
      return;
    owner = this;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = endpoint_port_;
    config.ctrl_port = static_cast<uint16_t>(endpoint_port_ + 1);
    config.max_open_sockets = 1;  // one client at a time
    config.recv_wait_timeout = 2;  // T-H09: 2 s to send the request
    // One chunk may block this long. It is checked against the pin before each chunk, so a
    // send can outlast the pin by at most this much: on the unverified list until hardware.
    config.send_wait_timeout = kSendWaitMs / 1000;
    // A connection that sent nothing, or was answered and stays open idle, holds the one
    // socket for ever: recv_wait_timeout only bounds a request that has started, and the
    // server stops accepting while every socket is taken. With the purge, a new client closes
    // the idle one. A response being sent is never purged: the server task is busy in the
    // handler then and accepts nothing (camera, 19 Dec 2026, tests/camera/emu_endpoint.py).
    config.lru_purge_enable = true;
    config.uri_match_fn = httpd_uri_match_wildcard;
    if (httpd_start(&server, &config) != ESP_OK) {
      endpoint_start_.failed(now);
      ESP_LOGE(TAG, "capture endpoint: the server did not start (try %u), next try in %u ms", (unsigned) endpoint_start_.failures(),
               (unsigned) endpoint_start_.wait());
      return;
    }
    endpoint_start_.started();
    endpoint_started_ = true;
    for (httpd_method_t method : {HTTP_GET, HTTP_POST, HTTP_PUT, HTTP_DELETE, HTTP_HEAD}) {
      httpd_uri_t uri{};
      uri.uri = "/*";
      uri.method = method;
      uri.handler = handle;
      httpd_register_uri_handler(server, &uri);
    }
    ESP_LOGI(TAG, "capture endpoint on port %u", (unsigned) endpoint_port_);
  }
  std::unique_lock<std::mutex> guard(mailbox.lock, std::try_to_lock);
  if (!guard.owns_lock() || mailbox.op == Op::kNone || mailbox.done)
    return;
  if (mailbox.op == Op::kDecide) {
    if (!endpoint_.accept(now)) {
      mailbox.reply = CaptureEndpoint::Reply{503, "text/plain", 0};
    } else {
      mailbox.reply = endpoint_.decide(mailbox.method, mailbox.path, mailbox.token, mailbox.token_len, now);
      if (mailbox.reply.status == 200) {
        mailbox.file = endpoint_.serving();
        mailbox.serve_ms = static_cast<uint32_t>(endpoint_.pin_until() - now);
      } else {
        endpoint_.end(now);
      }
    }
    std::memset(mailbox.token, 0, sizeof(mailbox.token));
  } else if (mailbox.op == Op::kDumpNext) {
    mailbox.dump_len = mailbox.dump_out != nullptr
                           ? endpoint_.next_dump(mailbox.dump_out, mailbox.dump_cap, now, &mailbox.dump_cut)
                           : 0;
  } else if (mailbox.op == Op::kFinish) {
    endpoint_.finish(mailbox.complete, now);
  }
  mailbox.op = Op::kNone;
  mailbox.done = true;
  guard.unlock();
  mailbox.ready.notify_all();
}

}  // namespace esphome::visonic

#elif defined(USE_VISONIC_HA) && defined(USE_ESP32)

namespace esphome::visonic {
void HaSurface::endpoint_loop_(vcore::ms_t) {}
}  // namespace esphome::visonic

#endif
