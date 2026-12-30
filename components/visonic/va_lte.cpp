#include "va_lte.h"

#ifdef USE_VISONIC_LTE

#include <atomic>
#include <cerrno>
#include <cstring>

#include <esp_netif.h>
#include <esp_netif_net_stack.h>
#include <fcntl.h>
#include <lwip/netif.h>
#include <lwip/pbuf.h>
#include <lwip/sockets.h>
#include <lwip/tcpip.h>

#include "esphome/core/log.h"

namespace esphome::visonic {

static const char *const TAG = "visonic.lte";

static constexpr vcore::ms_t DNS_WAIT_MS = 5000;
static constexpr vcore::ms_t DNS_RETRY_MS = 5000;
static constexpr vcore::ms_t DNS_REFRESH_MS = 6 * 3600 * 1000;       // while LTE only stands by
static constexpr vcore::ms_t DNS_REFRESH_IN_USE_MS = 10 * 60 * 1000;
static constexpr vcore::ms_t PROBE_WAIT_MS = 10000;

// ---------------------------------------------------------------------------- the guard
//
// Everything here runs with lwIP's core lock held: the tcpip thread and the socket calls hold
// it, and the loop thread takes it to change the rules.
namespace {
vcore::LteRules g_rules;                      // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
netif *g_ppp = nullptr;                       // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
netif_output_fn g_ppp_output = nullptr;       // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)
std::atomic<uint32_t> g_dropped_out{0}, g_dropped_in{0}, g_passed_out{0}, g_passed_in{0};  // NOLINT
std::atomic<uint32_t> g_bytes_out{0}, g_bytes_in{0};                                       // NOLINT

struct CoreLock {
  CoreLock() { LOCK_TCPIP_CORE(); }
  ~CoreLock() { UNLOCK_TCPIP_CORE(); }
};

// lwIP names every PPP interface "pp" (ppp_netif_init_cb).
bool is_ppp(const netif *n) { return n != nullptr && n->name[0] == 'p' && n->name[1] == 'p'; }

err_t guarded_output(netif *n, pbuf *p, const ip4_addr_t *to) {
  uint8_t head[vcore::kLteGuardBytes];
  const uint16_t have = pbuf_copy_partial(p, head, sizeof(head), 0);
  if (g_ppp_output == nullptr || !vcore::lte_may_send(g_rules, vcore::ByteView(head, have))) {
    g_dropped_out++;
    return ERR_RTE;
  }
  g_passed_out++;
  g_bytes_out += p->tot_len;
  return g_ppp_output(n, p, to);
}
#if LWIP_IPV6
err_t no_output_ip6(netif *, pbuf *, const ip6_addr_t *) {
  g_dropped_out++;
  return ERR_RTE;
}
#endif
}  // namespace

// The linker sends every call of ip4_input and ip6_input here. Only PPP packets are looked at.
extern "C" {
err_t __real_ip4_input(struct pbuf *p, struct netif *inp);  // NOLINT(bugprone-reserved-identifier)
err_t __wrap_ip4_input(struct pbuf *p, struct netif *inp);  // NOLINT(bugprone-reserved-identifier)
err_t __wrap_ip4_input(struct pbuf *p, struct netif *inp) {  // NOLINT(bugprone-reserved-identifier)
  if (is_ppp(inp)) {
    g_bytes_in += p->tot_len;
    uint8_t head[vcore::kLteGuardBytes];
    const uint16_t have = pbuf_copy_partial(p, head, sizeof(head), 0);
    if (!vcore::lte_may_receive(g_rules, vcore::ByteView(head, have))) {
      g_dropped_in++;
      pbuf_free(p);
      return ERR_OK;
    }
    g_passed_in++;
  }
  return __real_ip4_input(p, inp);
}
#if LWIP_IPV6
err_t __real_ip6_input(struct pbuf *p, struct netif *inp);  // NOLINT(bugprone-reserved-identifier)
err_t __wrap_ip6_input(struct pbuf *p, struct netif *inp);  // NOLINT(bugprone-reserved-identifier)
err_t __wrap_ip6_input(struct pbuf *p, struct netif *inp) {  // NOLINT(bugprone-reserved-identifier)
  if (is_ppp(inp)) {
    g_bytes_in += p->tot_len;
    g_dropped_in++;
    pbuf_free(p);
    return ERR_OK;
  }
  return __real_ip6_input(p, inp);
}
#endif
}

void LteLink::push_rules_() {
  CoreLock lock;
  g_rules = this->rules_;
}

LteLink::Stats LteLink::stats() const {
  Stats s;
  s.lookups = this->lookups_;
  s.lookups_failed = this->lookups_failed_;
  s.dropped_out = g_dropped_out.load();
  s.dropped_in = g_dropped_in.load();
  s.passed_out = g_passed_out.load();
  s.passed_in = g_passed_in.load();
  s.bytes_out = g_bytes_out.load();
  s.bytes_in = g_bytes_in.load();
  return s;
}

// ---------------------------------------------------------------------------- the links

void LteLink::poll_links_() {
  static const char *const KEYS[2] = {"WIFI_STA_DEF", "PPP_DEF"};
  for (int i = 0; i < 2; i++) {
    esp_netif_t *handle = esp_netif_get_handle_from_ifkey(KEYS[i]);
    bool up = false;
    char name[8] = "";
    if (handle != nullptr) {
      esp_netif_ip_info_t ip{};
      up = esp_netif_is_netif_up(handle) && esp_netif_get_ip_info(handle, &ip) == ESP_OK && ip.ip.addr != 0 &&
           esp_netif_get_netif_impl_name(handle, name) == ESP_OK && name[0] != '\0';
      if (i == 1) {
        auto *impl = static_cast<netif *>(esp_netif_get_netif_impl(handle));
        CoreLock lock;
        // As soon as the interface exists, which is before the modem has dialled.
        if (impl != nullptr && is_ppp(impl) && impl->output != &guarded_output) {
          g_ppp = impl;
          g_ppp_output = impl->output;
          impl->output = &guarded_output;
        }
#if LWIP_IPV6
        if (impl != nullptr && is_ppp(impl))
          impl->output_ip6 = &no_output_ip6;
#endif
        up = up && impl != nullptr && impl == g_ppp && impl->output == &guarded_output;
      }
    }
    std::strncpy(this->name_[i], up ? name : "", sizeof(this->name_[i]) - 1);
    const bool changed = up != this->up_[i];
    if (changed) {
      this->up_[i] = up;
      ESP_LOGI(TAG, "%s is %s", i == 0 ? "Wi-Fi" : "LTE", up ? "up" : "down");
    }
    if (i == 0)
      continue;
    if (changed) {
      // The carrier's servers come with each connection, and an address found over the last
      // one is asked for again at once. It stays usable meanwhile.
      this->end_lookup_();
      this->dns_next_ = 0;
      this->rules_.port[0] = this->ports_[0];
      this->rules_.port[1] = this->ports_[1];
      this->rules_.dns[0] = this->rules_.dns[1] = 0;
      this->push_rules_();
    }
    // The servers are stored a moment after the link comes up: read until they are there.
    if (up && this->rules_.dns[0] == 0 && this->rules_.dns[1] == 0) {
      for (int k = 0; k < 2; k++) {
        esp_netif_dns_info_t dns{};
        if (esp_netif_get_dns_info(handle, k == 0 ? ESP_NETIF_DNS_MAIN : ESP_NETIF_DNS_BACKUP, &dns) == ESP_OK &&
            dns.ip.type == ESP_IPADDR_TYPE_V4)
          this->rules_.dns[k] = lwip_ntohl(dns.ip.u_addr.ip4.addr);
      }
      if (this->rules_.dns[0] != 0 || this->rules_.dns[1] != 0)
        this->push_rules_();
    }
  }
}

Route LteLink::route() const {
  Route r;
  r.lte = this->on_lte();
  const int i = r.lte ? 1 : 0;
  if (this->up_[i])
    std::strncpy(r.interface, this->name_[i], sizeof(r.interface) - 1);
  r.address = r.lte ? this->address_ : 0;
  return r;
}

bool LteLink::bind_to(int fd, const char *interface) {
  if (interface == nullptr || interface[0] == '\0')
    return false;
  ifreq to{};
  std::strncpy(to.ifr_name, interface, sizeof(to.ifr_name) - 1);
  return ::setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, &to, sizeof(to)) == 0;
}

static int open_nonblocking(int type) {
  const int fd = ::socket(AF_INET, type, 0);
  if (fd < 0)
    return -1;
  const int flags = ::fcntl(fd, F_GETFL, 0);
  if (flags >= 0 && ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0)
    return fd;
  ::close(fd);
  return -1;
}

static sockaddr_in to_address(uint32_t ipv4, uint16_t port) {
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  a.sin_addr.s_addr = htonl(ipv4);
  return a;
}

// ---------------------------------------------------------------------------- the lookup

void LteLink::end_lookup_() {
  if (this->dns_fd_ >= 0)
    ::close(this->dns_fd_);
  this->dns_fd_ = -1;
  if (this->rules_.dns_local_port != 0) {
    this->rules_.dns_local_port = 0;
    this->push_rules_();
  }
}

void LteLink::ask_(vcore::ms_t now, uint32_t random) {
  uint32_t server = this->rules_.dns[this->dns_turn_ & 1];
  if (server == 0)
    server = this->rules_.dns[0] != 0 ? this->rules_.dns[0] : this->rules_.dns[1];
  this->dns_turn_++;
  this->dns_next_ = now + DNS_RETRY_MS;
  this->lookups_++;
  uint8_t query[300];
  this->dns_id_ = static_cast<uint16_t>(random);
  const size_t size = vcore::dns_build_query(this->dns_id_, this->host_, query, sizeof(query));
  this->dns_fd_ = server == 0 || size == 0 ? -1 : open_nonblocking(SOCK_DGRAM);
  // A random local port as well as a random id: a forged answer has to guess both.
  const uint16_t local = static_cast<uint16_t>(49152 + ((random >> 16) & 0x3FFF));
  const sockaddr_in from = to_address(0, local);
  const sockaddr_in to = to_address(server, 53);
  bool ok = this->dns_fd_ >= 0 && bind_to(this->dns_fd_, this->name_[1]) &&
            ::bind(this->dns_fd_, reinterpret_cast<const sockaddr *>(&from), sizeof(from)) == 0 &&
            ::connect(this->dns_fd_, reinterpret_cast<const sockaddr *>(&to), sizeof(to)) == 0;
  if (ok) {
    this->rules_.dns_local_port = local;
    this->push_rules_();
    ok = ::send(this->dns_fd_, query, size, 0) == static_cast<ssize_t>(size);
  }
  if (!ok) {
    this->lookups_failed_++;
    this->end_lookup_();
    return;
  }
  this->dns_until_ = now + DNS_WAIT_MS;
}

void LteLink::poll_lookup_(vcore::ms_t now, uint32_t random) {
  if (!this->up_[1] || this->host_ == nullptr)
    return;
  uint32_t literal = 0;
  if (vcore::parse_ipv4(this->host_, &literal)) {
    if (this->address_ != literal) {
      this->address_ = this->rules_.host[0] = literal;
      this->push_rules_();
    }
    return;
  }
  if (this->dns_fd_ < 0) {
    if (now >= this->dns_next_ && (this->rules_.dns[0] != 0 || this->rules_.dns[1] != 0))
      this->ask_(now, random);
    return;
  }
  uint8_t answer[vcore::kDnsMessageMax];
  const ssize_t got = ::recv(this->dns_fd_, answer, sizeof(answer), 0);
  if (got > 0) {
    uint32_t found[FOUND] = {};
    size_t count = 0;
    const vcore::Status s =
        vcore::dns_parse_answer(vcore::ByteView(answer, static_cast<size_t>(got)), this->dns_id_, this->host_, found,
                                FOUND, &count);
    if (s == vcore::Status::kBadArgument)
      return;  // not the answer to our question: keep waiting for it
    if (s == vcore::Status::kOk) {
      // An address in use stays in use while the name still has it, and stays in the rules
      // until the next lookup when it does not: a session on it is not cut off.
      const uint32_t before = this->address_;
      bool still = false;
      for (size_t i = 0; i < count; i++)
        still = still || found[i] == before;
      if (!still)
        this->address_ = found[0];
      std::memcpy(this->found_, found, sizeof(found));
      this->found_count_ = count;
      std::memcpy(this->rules_.host, found, sizeof(found));
      this->rules_.host[FOUND] = before;
      this->push_rules_();
      this->dns_next_ = now + (this->on_lte() ? DNS_REFRESH_IN_USE_MS : DNS_REFRESH_MS);
      ESP_LOGD(TAG, "the control centre's address is known over LTE (%u found)", (unsigned) count);
    } else {
      this->lookups_failed_++;
    }
    this->end_lookup_();
    return;
  }
  if (now >= this->dns_until_ || (got < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
    this->lookups_failed_++;
    this->end_lookup_();
  }
}

void LteLink::address_failed(uint32_t address) {
  if (address == 0 || address != this->address_ || this->found_count_ < 2)
    return;
  for (size_t i = 0; i < this->found_count_; i++)
    if (this->found_[i] == address) {
      this->address_ = this->found_[(i + 1) % this->found_count_];
      return;
    }
}

// ---------------------------------------------------------------------------- the probe

// A TCP connection to the control centre's HTTPS port over Wi-Fi, closed as soon as it is made.
// The address is the one LTE uses. A Wi-Fi network whose resolver alone is down passes the probe:
// that shows at the first dial after the return, and the policy then stays on LTE for longer.
bool LteLink::probe_start() {
  this->probe_done_ = false;
  if (this->probe_fd_ >= 0 || !this->up_[0] || this->address_ == 0)
    return false;
  this->probe_fd_ = open_nonblocking(SOCK_STREAM);
  if (this->probe_fd_ < 0)
    return false;
  const sockaddr_in to = to_address(this->address_, this->ports_[1]);
  if (!bind_to(this->probe_fd_, this->name_[0]) ||
      (::connect(this->probe_fd_, reinterpret_cast<const sockaddr *>(&to), sizeof(to)) != 0 && errno != EINPROGRESS)) {
    ::close(this->probe_fd_);
    this->probe_fd_ = -1;
    return false;
  }
  this->probe_until_ = this->now_ + PROBE_WAIT_MS;
  return true;
}

void LteLink::end_probe_(bool reached) {
  ::close(this->probe_fd_);
  this->probe_fd_ = -1;
  this->probe_done_ = true;
  this->probe_reached_ = reached;
}

void LteLink::poll_probe_(vcore::ms_t now) {
  if (this->probe_fd_ < 0)
    return;
  int error = 0;
  socklen_t size = sizeof(error);
  if (::getsockopt(this->probe_fd_, SOL_SOCKET, SO_ERROR, &error, &size) != 0 || error != 0) {
    this->end_probe_(false);
    return;
  }
  fd_set writable;
  FD_ZERO(&writable);
  FD_SET(this->probe_fd_, &writable);
  timeval no_wait{0, 0};
  if (::select(this->probe_fd_ + 1, nullptr, &writable, nullptr, &no_wait) > 0 && FD_ISSET(this->probe_fd_, &writable)) {
    // Writable also means failed: the error may have come in since the look above.
    size = sizeof(error);
    const bool sound = ::getsockopt(this->probe_fd_, SOL_SOCKET, SO_ERROR, &error, &size) == 0 && error == 0;
    this->end_probe_(sound);
  } else if (now >= this->probe_until_) {
    this->end_probe_(false);
  }
}

bool LteLink::probe_take(bool *reached) {
  if (!this->probe_done_)
    return false;
  this->probe_done_ = false;
  *reached = this->probe_reached_;
  return true;
}

void LteLink::poll(vcore::ms_t now, uint32_t random) {
  this->now_ = now;
  this->poll_links_();
  this->poll_lookup_(now, random);
  this->poll_probe_(now);
}

}  // namespace esphome::visonic

#endif  // USE_VISONIC_LTE
