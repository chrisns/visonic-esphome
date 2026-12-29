#include "va_https.h"

#include <cstring>
#include <utility>

#include "esphome/core/application.h"
#include "esphome/core/log.h"

#ifdef USE_HOST
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#ifdef USE_ESP32
#include <esp_timer.h>
#include <esp_tls.h>
#include <freertos/semphr.h>
#include <lwip/dns.h>
#include <lwip/sockets.h>
#include <lwip/tcpip.h>
#include <mbedtls/ssl.h>

// fixc (review 2, M4): these two switch certificate checks off for every esp-tls user in the
// image (OTA, http_request, MQTT). cloud.tls_verify: none is kept to the cloud's own
// connection, so neither may be on. Codegen refuses them in the YAML too.
#if defined(CONFIG_ESP_TLS_INSECURE) || defined(CONFIG_ESP_TLS_SKIP_SERVER_CERT_VERIFY)
#error "visonic: CONFIG_ESP_TLS_INSECURE and CONFIG_ESP_TLS_SKIP_SERVER_CERT_VERIFY must stay off"
#endif
#endif

namespace esphome::visonic {

static const char *const TAG = "visonic.https";

// ---------------------------------------------------------------------------- loop thread

vcore::Status HttpsWorker::submit(vcore::HttpsRequest &&request, vcore::JobId id) {
  if (!this->started_)
    return vcore::Status::kLinkDown;
  if (this->state_ != State::IDLE)
    return vcore::Status::kBusy;  // one job in flight. The request is left with the caller
  this->job_ = std::move(request);
  this->job_id_ = id;
  this->state_ = State::RUNNING;
#ifdef USE_VISONIC_SELF_TEST
  if (this->test_inline_) {
    this->run_job_();  // on the loop thread, on purpose: this is what the worker exists to avoid
    this->inline_done_ = true;
    return vcore::Status::kOk;
  }
#endif
#ifdef USE_HOST
  {
    std::lock_guard<std::mutex> lock(this->mutex_);
    this->have_job_ = true;
  }
  this->wake_.notify_one();
#endif
#ifdef USE_ESP32
#ifdef USE_VISONIC_LTE
  if (this->lte_ != nullptr)
    this->route_ = this->lte_->route();
#endif
  xQueueSend(this->start_queue_, &id, 0);  // depth 1 and we were idle: it cannot be full
#endif
  return vcore::Status::kOk;
}

bool HttpsWorker::take_done_() {
#ifdef USE_VISONIC_SELF_TEST
  if (this->inline_done_) {
    this->inline_done_ = false;
    return true;
  }
#endif
#ifdef USE_HOST
  std::lock_guard<std::mutex> lock(this->mutex_);
  if (!this->have_done_)
    return false;
  this->have_done_ = false;
  return true;
#endif
#ifdef USE_ESP32
  vcore::JobId id = 0;
  return xQueueReceive(this->done_queue_, &id, 0) == pdTRUE;
#endif
}

void HttpsWorker::poll(vcore::Core &core, vcore::ms_t now) {
  if (this->state_ != State::RUNNING || !this->take_done_())
    return;
  // The worker has let go of the job. End the loans first (here, on the loop thread),
  // then tell the core. The core drops the completion if it no longer wants this id.
  this->job_ = vcore::HttpsRequest{};
  // The buffer the worker filled is the completion's until it returns. The worker is idle,
  // so this thread may point it at the other buffer: a job that the completion starts
  // writes its reply there.
  const uint8_t *const reply = this->reply_[this->fill_];
  this->fill_ ^= 1;  // the next job writes into the other buffer
  this->state_ = State::IDLE;
  vcore::HttpsResult result;
  result.status = this->outcome_status_;
  result.reply = vcore::ByteView(reply, this->reply_len_);
  core.on_https_done(this->job_id_, result, now);
}

// ---------------------------------------------------------------------------- worker

void HttpsWorker::run_job_() {
  this->outcome_status_ = vcore::Status::kFailed;
  this->reply_len_ = 0;
#ifdef USE_VISONIC_SELF_TEST
  if (this->test_sleep_ms_ > 0) {
    // A stand-in for a slow TLS handshake: this thread is stuck for the whole time, or
    // until the job's own limit, whichever comes first.
    const uint32_t limit = this->job_.job_timeout_ms;
    if (limit != 0 && this->test_sleep_ms_ > limit) {
      std::this_thread::sleep_for(std::chrono::milliseconds(limit));
      this->fail_(vcore::Status::kTimeout);
      return;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(this->test_sleep_ms_));
    static const char CANNED[] = "HTTP/1.1 200 OK\r\n\r\n";
    std::memcpy(this->reply_[this->fill_], CANNED, sizeof(CANNED) - 1);
    this->reply_len_ = sizeof(CANNED) - 1;
    this->outcome_status_ = vcore::Status::kOk;
    return;
  }
#endif
  this->transport_();
}

#ifdef USE_HOST

void HttpsWorker::setup() {
  if (this->started_)
    return;
  std::thread worker([this]() { this->work_(); });
  worker.detach();  // it lives as long as the program
  this->started_ = true;
}

void HttpsWorker::work_() {
  for (;;) {
    {
      std::unique_lock<std::mutex> lock(this->mutex_);
      this->wake_.wait(lock, [this]() { return this->have_job_; });
      this->have_job_ = false;
    }
    this->run_job_();
    {
      std::lock_guard<std::mutex> lock(this->mutex_);
      this->have_done_ = true;
    }
    App.wake_loop_threadsafe();  // so the result is picked up without waiting out the loop interval
  }
}

// The time one job may still use. Every wait in the transport is cut to what is left of
// the job's limit and to the I/O timeout, whichever is shorter.
namespace {

class JobClock {
 public:
  JobClock(uint32_t job_timeout_ms, uint32_t io_timeout_ms)
      : end_(std::chrono::steady_clock::now() + std::chrono::milliseconds(job_timeout_ms)),
        bounded_(job_timeout_ms != 0),
        io_ms_(io_timeout_ms) {}

  // Milliseconds the next wait may take. 0: the job's limit has been reached.
  int next_wait_ms() const {
    int64_t wait = this->io_ms_ != 0 ? static_cast<int64_t>(this->io_ms_) : 3600000;
    if (this->bounded_) {
      const int64_t left =
          std::chrono::duration_cast<std::chrono::milliseconds>(this->end_ - std::chrono::steady_clock::now()).count();
      if (left <= 0)
        return 0;
      if (left < wait)
        wait = left;
    }
    return static_cast<int>(wait);
  }

  // Wait until `fd` is ready for `events`. kOk when it is. kTimeout when the I/O timeout
  // or the job's limit ran out first. kLinkDown when the wait itself failed.
  vcore::Status wait(int fd, short events) const {
    for (;;) {
      const int budget = this->next_wait_ms();
      if (budget == 0)
        return vcore::Status::kTimeout;
      pollfd item{};
      item.fd = fd;
      item.events = events;
      const int ready = ::poll(&item, 1, budget);
      if (ready > 0)
        return vcore::Status::kOk;  // readable, writable, or in error: the call that follows says which
      if (ready == 0)
        return vcore::Status::kTimeout;
      if (errno != EINTR)
        return vcore::Status::kLinkDown;
    }
  }

 private:
  std::chrono::steady_clock::time_point end_;
  bool bounded_;
  uint32_t io_ms_;
};

}  // namespace

// The stand-in transport: plain TCP to the loopback stub. The address is fixed in code.
// `host` in the request is ignored on purpose, so no configuration can aim this elsewhere.
// The socket never blocks: every step waits in poll() for at most the I/O timeout and at
// most what is left of the job's limit, the connect included. A peer that accepts nothing,
// answers nothing or never closes therefore costs the worker a bounded time.
void HttpsWorker::transport_() {
  if (this->stub_port_ == 0) {
    this->fail_(vcore::Status::kRefused);
    return;
  }
  const JobClock clock(this->job_.job_timeout_ms, this->job_.io_timeout_ms);
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    this->fail_(vcore::Status::kLinkDown);
    return;
  }
  ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
#ifdef SO_NOSIGPIPE
  int on = 1;
  ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
  sockaddr_in peer{};
  peer.sin_family = AF_INET;
  peer.sin_port = htons(this->stub_port_);
  peer.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  vcore::Status status = vcore::Status::kOk;
  if (::connect(fd, reinterpret_cast<const sockaddr *>(&peer), sizeof(peer)) != 0) {
    if (errno != EINPROGRESS) {
      status = vcore::Status::kLinkDown;
    } else {
      // The connect timeout: a peer that never answers the connect is given up here.
      status = clock.wait(fd, POLLOUT);
      if (status == vcore::Status::kOk) {
        int error = 0;
        socklen_t size = sizeof(error);
        if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) != 0 || error != 0)
          status = vcore::Status::kLinkDown;
      }
    }
  }
  for (const vcore::ByteView part : {this->job_.head.bytes(), this->job_.body.bytes()}) {
    size_t done = 0;
    while (status == vcore::Status::kOk && done < part.size) {
#ifdef MSG_NOSIGNAL
      const ssize_t n = ::send(fd, part.data + done, part.size - done, MSG_NOSIGNAL);
#else
      const ssize_t n = ::send(fd, part.data + done, part.size - done, 0);
#endif
      if (n > 0)
        done += static_cast<size_t>(n);
      else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
        status = clock.wait(fd, POLLOUT);
      else
        status = vcore::Status::kLinkDown;
    }
  }
  size_t have = 0;
  while (status == vcore::Status::kOk && have < REPLY_BYTES) {
    const ssize_t n = ::recv(fd, this->reply_[this->fill_] + have, REPLY_BYTES - have, 0);
    if (n > 0)
      have += static_cast<size_t>(n);
    else if (n == 0)
      break;  // the peer closed: that is the end of the reply
    else if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
      status = clock.wait(fd, POLLIN);
    else
      status = vcore::Status::kLinkDown;
  }
  // A buffer full is either the whole reply or the start of a longer one. One more byte
  // tells which. A reply that was cut is reported as that (kOverflow, with what fitted),
  // never as a whole reply.
  bool cut = false;
  while (status == vcore::Status::kOk && have == REPLY_BYTES) {
    uint8_t more = 0;
    const ssize_t n = ::recv(fd, &more, 1, 0);
    if (n > 0) {
      cut = true;
      break;
    }
    if (n == 0)
      break;
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
      status = clock.wait(fd, POLLIN);
    else
      status = vcore::Status::kLinkDown;
  }
  ::close(fd);
  if (status == vcore::Status::kOk && have == 0)
    status = vcore::Status::kFailed;  // closed without a word
  if (status == vcore::Status::kOk && cut)
    status = vcore::Status::kOverflow;
  this->outcome_status_ = status;
  this->reply_len_ = status == vcore::Status::kOk || status == vcore::Status::kOverflow ? have : 0;
}

#endif  // USE_HOST

#ifdef USE_ESP32

// Static, so the stack is in the size gate's static RAM figure and creating the task cannot fail.
static StackType_t g_worker_stack[HttpsWorker::STACK_BYTES];  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
static StaticTask_t g_worker_tcb;                             // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

void HttpsWorker::setup() {
  if (this->started_)
    return;
  this->start_queue_ = xQueueCreate(1, sizeof(vcore::JobId));
  this->done_queue_ = xQueueCreate(1, sizeof(vcore::JobId));
  if (this->start_queue_ == nullptr || this->done_queue_ == nullptr) {
    ESP_LOGE(TAG, "no memory for the worker's queues");
    return;
  }
  // Priority 0, below the loop task (1): the worker never takes the CPU from the loop.
  xTaskCreateStatic(&HttpsWorker::task_entry_, "visonic_https", STACK_BYTES, this, tskIDLE_PRIORITY, g_worker_stack,
                    &g_worker_tcb);
  this->started_ = true;
}

void HttpsWorker::task_entry_(void *self) { static_cast<HttpsWorker *>(self)->work_(); }

void HttpsWorker::work_() {
  for (;;) {
    vcore::JobId id = 0;
    if (xQueueReceive(this->start_queue_, &id, portMAX_DELAY) != pdTRUE)
      continue;
    this->run_job_();
    xQueueSend(this->done_queue_, &id, portMAX_DELAY);
    App.wake_loop_threadsafe();
  }
}

namespace {

// fixc (review 2, M4): cloud.tls_verify: none, on this connection only. esp-tls has no
// per-connection way to skip the check. It calls a bundle's attach function after it has set
// "verify required", and this one sets "verify none" on the same connection's configuration
// instead of attaching a bundle. No global option changes, so no other esp-tls user of the
// image is touched.
esp_err_t verify_none_here(void *conf) {
  mbedtls_ssl_conf_authmode(static_cast<mbedtls_ssl_config *>(conf), MBEDTLS_SSL_VERIFY_NONE);
  return ESP_OK;
}

#if LWIP_TCPIP_CORE_LOCKING
// fixc (review 2, m3): the name lookup, bounded by the job's limit. esp-tls looks the name up
// with getaddrinfo, whose waits are lwIP's own and outside the limit. This asks lwIP directly
// and waits at most `wait_ms`. An answer that comes later is ignored: the generation it
// carries is no longer the current one. g_lookup is touched only under the tcpip core lock,
// except the semaphore.
struct NameLookup {
  SemaphoreHandle_t done = nullptr;
  StaticSemaphore_t done_buf;
  uint32_t generation = 0;
  bool found = false;
  ip_addr_t addr{};
};
NameLookup g_lookup;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

void lookup_done(const char *, const ip_addr_t *addr, void *arg) {
  // The tcpip thread, with the core lock held.
  if (static_cast<uint32_t>(reinterpret_cast<uintptr_t>(arg)) != g_lookup.generation)
    return;
  g_lookup.found = addr != nullptr;
  if (addr != nullptr)
    g_lookup.addr = *addr;
  xSemaphoreGive(g_lookup.done);
}

// The address of `host` as text in `out`. False: no answer within `wait_ms`.
bool look_up(const char *host, uint32_t wait_ms, char *out, size_t out_len) {
  ip_addr_t addr{};
  if (ipaddr_aton(host, &addr) != 0) {
    std::strncpy(out, host, out_len - 1);
    out[out_len - 1] = '\0';
    return true;
  }
  if (g_lookup.done == nullptr)
    g_lookup.done = xSemaphoreCreateBinaryStatic(&g_lookup.done_buf);
  xSemaphoreTake(g_lookup.done, 0);  // a give left by an answer that came too late
  LOCK_TCPIP_CORE();
  const uint32_t generation = ++g_lookup.generation;
  g_lookup.found = false;
  const err_t err = dns_gethostbyname(host, &addr, lookup_done, reinterpret_cast<void *>(static_cast<uintptr_t>(generation)));
  UNLOCK_TCPIP_CORE();
  bool found = err == ERR_OK;
  if (err == ERR_INPROGRESS) {
    const bool answered = xSemaphoreTake(g_lookup.done, pdMS_TO_TICKS(wait_ms)) == pdTRUE;
    LOCK_TCPIP_CORE();
    found = answered && g_lookup.found;
    addr = g_lookup.addr;
    g_lookup.generation++;  // from here on a late answer is ignored
    UNLOCK_TCPIP_CORE();
  }
  if (!found)
    return false;
  return ipaddr_ntoa_r(&addr, out, static_cast<int>(out_len)) != nullptr;
}
#endif

}  // namespace

// The call path: look the name up, connect with esp-tls, send the bytes the core built,
// read the reply. Server verification follows cloud.tls_verify, on this connection only.
//
// The whole-job limit (fixc, review 2 m3): the name lookup waits at most what is left of the
// limit. The connect (TCP connect and TLS handshake) gets half of what is then left as
// esp-tls's timeout: esp-tls checks it between steps, and a step may itself wait that long,
// so the two halves together stay inside the limit. Before each write and read the socket's
// own timeout is set to what is left. A job that reaches its limit ends with kTimeout. The
// CPU time of the handshake's own arithmetic is not bounded here: the slot's margin
// (kHttpsSlotMarginMs) is for that. Never run on a device.
void HttpsWorker::transport_() {
  if (this->job_.host == nullptr || this->job_.port == 0) {
    this->fail_(vcore::Status::kBadArgument);
    return;
  }
  const int64_t started_ms = esp_timer_get_time() / 1000;
  const uint32_t job_ms = this->job_.job_timeout_ms;
  const uint32_t io_ms = this->job_.io_timeout_ms;
  // Milliseconds the next call may take. 0: the limit has been reached.
  auto next_wait_ms = [started_ms, job_ms, io_ms]() -> uint32_t {
    uint32_t wait = io_ms != 0 ? io_ms : 3600000;
    if (job_ms != 0) {
      const int64_t used = esp_timer_get_time() / 1000 - started_ms;
      if (used >= static_cast<int64_t>(job_ms))
        return 0;
      const uint32_t left = job_ms - static_cast<uint32_t>(used);
      if (left < wait)
        wait = left;
    }
    return wait;
  };
  // What a failed call means. esp-tls gives "want read" or "want write" when the socket's
  // own timeout ran out, and its timeout code when the handshake did. Each of those is a
  // wait that ran out of time, as on host, and not a dead link (review finding 14).
  auto failed_as = [&next_wait_ms](ssize_t code) -> vcore::Status {
    if (next_wait_ms() == 0 || code == ESP_TLS_ERR_SSL_WANT_READ || code == ESP_TLS_ERR_SSL_WANT_WRITE ||
        code == ESP_TLS_ERR_SSL_TIMEOUT)
      return vcore::Status::kTimeout;
    return vcore::Status::kLinkDown;
  };
  esp_tls_cfg_t config = {};
  // fixc (review 2, M4): the check of the server's certificate, for this connection only.
  if (this->ca_pem_ != nullptr) {
    config.cacert_buf = reinterpret_cast<const unsigned char *>(this->ca_pem_);
    config.cacert_bytes = std::strlen(this->ca_pem_) + 1;  // a PEM's length counts its NUL
  } else {
#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
    config.crt_bundle_attach = &verify_none_here;
#else
    this->fail_(vcore::Status::kBadArgument);  // codegen turns the bundle option on for `none`
    return;
#endif
  }
  // The name the certificate must carry, and the SNI, whatever address is dialled.
  config.common_name = this->job_.host;
  const char *dial = this->job_.host;
#ifdef USE_VISONIC_LTE
  ifreq interface{};
  if (this->lte_ != nullptr) {
    if (this->route_.interface[0] == '\0' || (this->route_.lte && this->route_.address == 0)) {
      this->fail_(vcore::Status::kLinkDown);
      return;
    }
    std::strncpy(interface.ifr_name, this->route_.interface, sizeof(interface.ifr_name) - 1);
    config.if_name = &interface;
  }
  const bool over_lte = this->lte_ != nullptr && this->route_.lte;
#else
  constexpr bool over_lte = false;
#endif
#if LWIP_TCPIP_CORE_LOCKING
  char address[48];
#ifdef USE_VISONIC_LTE
  if (over_lte) {
    // The name was looked up over LTE by the LteLink. The certificate is still checked
    // against the name.
    const uint32_t a = this->route_.address;
    std::snprintf(address, sizeof(address), "%u.%u.%u.%u", (unsigned) (a >> 24), (unsigned) ((a >> 16) & 0xFF),
                  (unsigned) ((a >> 8) & 0xFF), (unsigned) (a & 0xFF));
    dial = address;
  }
#endif
  if (!over_lte) {
    const uint32_t wait = next_wait_ms();
    if (wait == 0 || !look_up(this->job_.host, wait, address, sizeof(address))) {
      this->fail_(next_wait_ms() == 0 ? vcore::Status::kTimeout : vcore::Status::kLinkDown);
      return;
    }
    dial = address;
  }
#endif
  const uint32_t connect_wait_ms = next_wait_ms();
  if (connect_wait_ms == 0) {
    this->fail_(vcore::Status::kTimeout);
    return;
  }
  config.timeout_ms = static_cast<int>(connect_wait_ms / 2 > 0 ? connect_wait_ms / 2 : 1);
  const int64_t connect_started_ms = esp_timer_get_time() / 1000;
  esp_tls_t *tls = esp_tls_init();
  if (tls == nullptr) {
    this->fail_(vcore::Status::kNoMemory);
    return;
  }
  vcore::Status status = vcore::Status::kLinkDown;
  size_t have = 0;
  if (esp_tls_conn_new_sync(dial, static_cast<int>(std::strlen(dial)), this->job_.port, &config, tls) == 1) {
    int fd = -1;
    const bool have_fd = esp_tls_get_conn_sockfd(tls, &fd) == ESP_OK && fd >= 0;
    // Give the next write or read what is left of the job. False: nothing is left.
    auto arm = [&next_wait_ms, have_fd, fd](int option) -> bool {
      const uint32_t wait = next_wait_ms();
      if (wait == 0)
        return false;
      if (have_fd) {
        timeval limit{};
        limit.tv_sec = static_cast<time_t>(wait / 1000);
        limit.tv_usec = static_cast<suseconds_t>((wait % 1000) * 1000);
        lwip_setsockopt(fd, SOL_SOCKET, option, &limit, sizeof(limit));
      }
      return true;
    };
    status = vcore::Status::kOk;
    for (const vcore::ByteView part : {this->job_.head.bytes(), this->job_.body.bytes()}) {
      size_t done = 0;
      while (status == vcore::Status::kOk && done < part.size) {
        if (!arm(SO_SNDTIMEO)) {
          status = vcore::Status::kTimeout;
          break;
        }
        const ssize_t n = esp_tls_conn_write(tls, part.data + done, part.size - done);
        if (n > 0)
          done += static_cast<size_t>(n);
        else
          status = failed_as(n);
      }
    }
    while (status == vcore::Status::kOk && have < REPLY_BYTES) {
      if (!arm(SO_RCVTIMEO)) {
        status = vcore::Status::kTimeout;
        break;
      }
      const ssize_t n = esp_tls_conn_read(tls, this->reply_[this->fill_] + have, REPLY_BYTES - have);
      if (n > 0)
        have += static_cast<size_t>(n);
      else if (n == 0)
        break;
      else
        status = failed_as(n);
    }
    // As on host: a buffer full is checked for more, and a cut reply is kOverflow.
    if (status == vcore::Status::kOk && have == REPLY_BYTES && arm(SO_RCVTIMEO)) {
      uint8_t more = 0;
      if (esp_tls_conn_read(tls, &more, 1) > 0)
        status = vcore::Status::kOverflow;
    }
    if (status == vcore::Status::kOk && have == 0)
      status = vcore::Status::kFailed;
  } else if (next_wait_ms() == 0 ||
             esp_timer_get_time() / 1000 - connect_started_ms >= static_cast<int64_t>(config.timeout_ms)) {
    status = vcore::Status::kTimeout;  // the connect used up its time: the I/O timeout or the job's limit
  }
  esp_tls_conn_destroy(tls);
  this->outcome_status_ = status;
  this->reply_len_ = status == vcore::Status::kOk || status == vcore::Status::kOverflow ? have : 0;
}

#endif  // USE_ESP32

}  // namespace esphome::visonic
