#include "hm_web.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "esphome/components/visonic_core/vc_sha256.h"
#include "hm_json.h"
#include "hm_web_page.h"

namespace vhome {

namespace {

constexpr uint64_t kNonceMs = 60000;
constexpr uint64_t kSessionMs = 30ULL * 60 * 1000;  // without a request
constexpr uint64_t kIdleMs = 20000;
constexpr uint32_t kFreeTries = 5;       // wrong passwords before the board slows down
constexpr uint64_t kWrongWaitMs = 10000;  // then one try in this time

void hex(const uint8_t *in, size_t length, char *out) {
  for (size_t i = 0; i < length; i++) {
    out[i * 2] = "0123456789abcdef"[in[i] >> 4];
    out[i * 2 + 1] = "0123456789abcdef"[in[i] & 15];
  }
  out[length * 2] = '\0';
}

class Hmac {
 public:
  Hmac(const uint8_t *key, size_t length) {
    uint8_t block[64] = {};
    if (length > 64) {
      vcore::Sha256 h;
      h.update(vcore::ByteView(key, length));
      h.finish(block);
    } else {
      std::memcpy(block, key, length);
    }
    for (uint8_t &b : block)
      b ^= 0x36;
    inner_.update(vcore::ByteView(block, 64));
    for (uint8_t &b : block)
      b ^= 0x36 ^ 0x5C;
    outer_.update(vcore::ByteView(block, 64));
    wipe(block, sizeof(block));
  }
  void update(const void *data, size_t length) { inner_.update(vcore::ByteView(static_cast<const uint8_t *>(data), length)); }
  void text(const char *t) { this->update(t, std::strlen(t)); }
  void finish(uint8_t out[32]) {
    inner_.finish(out);
    outer_.update(vcore::ByteView(out, 32));
    outer_.finish(out);
  }

 private:
  vcore::Sha256 inner_, outer_;
};

// Compares a hex text with bytes, in constant time.
bool same_hex(const char *text, const uint8_t want[32]) {
  char expected[65];
  hex(want, 32, expected);
  return std::strlen(text) == 64 &&
         equal_bytes(reinterpret_cast<const uint8_t *>(text), reinterpret_cast<const uint8_t *>(expected), 64);
}

bool is_hex(const char *text, size_t length) {
  if (std::strlen(text) != length)
    return false;
  for (size_t i = 0; i < length; i++) {
    if (std::strchr("0123456789abcdef", text[i]) == nullptr)
      return false;
  }
  return true;
}

}  // namespace

void hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *data, size_t length, uint8_t out[32]) {
  Hmac h(key, key_len);
  h.update(data, length);
  h.finish(out);
}

void pbkdf2_sha256(const char *password, const char *salt, uint32_t rounds, uint8_t out[32]) {
  const Hmac keyed(reinterpret_cast<const uint8_t *>(password), std::strlen(password));
  static constexpr uint8_t ONE[4] = {0, 0, 0, 1};
  uint8_t u[32];
  Hmac first = keyed;
  first.text(salt);
  first.update(ONE, 4);
  first.finish(u);
  std::memcpy(out, u, 32);
  for (uint32_t i = 1; i < rounds; i++) {
    Hmac next = keyed;
    next.update(u, 32);
    next.finish(u);
    for (int k = 0; k < 32; k++)
      out[k] = static_cast<uint8_t>(out[k] ^ u[k]);
  }
}

void WebServer::begin(const char *password, const char *salt) {
  std::snprintf(salt_, sizeof(salt_), "%s", salt);
  pbkdf2_sha256(password, salt_, kWebRounds, key_);
}

void WebServer::opened(size_t place, Wire &wire, uint64_t now) {
  Client &c = clients_[place];
  c.wire = &wire;
  c.heard = now;
  c.waiting = false;
  c.dead = false;
}

void WebServer::closed(size_t place) {
  Client &c = clients_[place];
  if (c.waiting)
    host_.cancel();
  c.waiting = false;
  c.wire = nullptr;
  c.in.release();
}

bool WebServer::finished(size_t place, uint64_t now) const {
  const Client &c = clients_[place];
  return c.dead || (!c.waiting && now - c.heard > kIdleMs);
}

bool WebServer::reply_(Client &c, int status, const char *type, const char *body, size_t length) {
  char head[420];
  const int n = std::snprintf(
      head, sizeof(head),
      "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %u\r\nCache-Control: no-store\r\n"
      "X-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\nReferrer-Policy: no-referrer\r\n"
      "Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; "
      "connect-src 'self'; img-src blob:\r\n\r\n",
      status_text(status), type, static_cast<unsigned>(length));
  return c.wire->send(reinterpret_cast<const uint8_t *>(head), static_cast<size_t>(n)) &&
         (length == 0 || c.wire->send(reinterpret_cast<const uint8_t *>(body), length));
}

bool WebServer::error_(Client &c, int status, const char *text) {
  char body[96];
  const int n = std::snprintf(body, sizeof(body), "{\"error\":\"%s\"}", text);
  return this->reply_(c, status, "application/json", body, static_cast<size_t>(n));
}

bool WebServer::received(size_t place, const uint8_t *data, size_t length, uint64_t now) {
  Client &c = clients_[place];
  c.heard = now;
  if (!c.in.append(data, length))
    return false;
  // One request at a time: what comes while an answer is owed waits in the buffer.
  while (!c.waiting && c.in.size() > 0) {
    Request request;
    const Parse parsed = parse_request(c.in.data(), c.in.size(), &request);
    if (parsed == Parse::kMore)
      return true;
    if (parsed == Parse::kBad || !this->handle_(c, request, now))
      return false;
    c.in.drop_front(request.total);
  }
  return true;
}

bool WebServer::login_(Client &c, const Request &request, uint64_t now) {
  if (wrong_ >= kFreeTries && now - wrong_at_ < kWrongWaitMs)
    return this->error_(c, 429, "too many wrong passwords, wait 10 seconds");
  char nonce[33] = "", cnonce[33] = "", proof[65] = "", text[80];
  JsonReader json(reinterpret_cast<const char *>(request.body), request.body_len, text, sizeof(text));
  if (json.next() != JsonReader::Token::kObject)
    return this->error_(c, 400, "bad request");
  for (JsonReader::Token t = json.next(); t == JsonReader::Token::kKey; t = json.next()) {
    char *into = std::strcmp(text, "nonce") == 0    ? nonce
                 : std::strcmp(text, "cnonce") == 0 ? cnonce
                 : std::strcmp(text, "proof") == 0  ? proof
                                                    : nullptr;
    const size_t cap = into == proof ? sizeof(proof) : sizeof(nonce);
    if (json.next() != JsonReader::Token::kString || into == nullptr || std::strlen(text) >= cap)
      return this->error_(c, 400, "bad request");
    std::snprintf(into, cap, "%s", text);
  }
  bool known = false;
  for (Nonce &n : nonces_) {
    if (n.text[0] != '\0' && std::strcmp(n.text, nonce) == 0) {
      known = now < n.until;
      n.text[0] = '\0';  // it works once
    }
  }
  if (!known || !is_hex(cnonce, 32))
    return this->error_(c, 401, "start again");
  uint8_t want[32];
  Hmac mine(key_, 32);
  mine.text("login");
  mine.text(nonce);
  mine.text(cnonce);
  mine.finish(want);
  if (!same_hex(proof, want)) {
    wrong_++;
    wrong_at_ = now;
    return this->error_(c, 401, "wrong password");
  }
  wrong_ = 0;
  Session *place = &sessions_[0];
  for (Session &s : sessions_) {
    if (s.id[0] == '\0') {
      place = &s;
      break;
    }
    if (s.used < place->used)
      place = &s;
  }
  uint8_t id[8];
  random_.fill(id, sizeof(id));
  hex(id, sizeof(id), place->id);
  place->counter = 0;
  place->used = now;
  Hmac key(key_, 32);
  key.text("session");
  key.text(nonce);
  key.text(cnonce);
  key.finish(place->key);
  Hmac answer(place->key, 32);
  answer.text("board");
  answer.finish(want);
  char hex_proof[65], body[128];
  hex(want, 32, hex_proof);
  const int n = std::snprintf(body, sizeof(body), "{\"session\":\"%s\",\"proof\":\"%s\"}", place->id, hex_proof);
  return this->reply_(c, 200, "application/json", body, static_cast<size_t>(n));
}

bool WebServer::signed_(const Request &request, uint64_t now) {
  char value[120];
  if (!request.header("X-Visonic-Auth", value, sizeof(value)))
    return false;
  char *first = std::strchr(value, ':');
  char *second = first != nullptr ? std::strchr(first + 1, ':') : nullptr;
  if (second == nullptr || second - first > 16)
    return false;
  *first = '\0';
  *second = '\0';
  const char *count = first + 1;
  uint64_t counter = 0;
  for (const char *p = count; *p != '\0'; p++) {
    if (*p < '0' || *p > '9')
      return false;
    counter = counter * 10 + static_cast<uint64_t>(*p - '0');
  }
  for (Session &s : sessions_) {
    if (s.id[0] == '\0' || std::strcmp(s.id, value) != 0)
      continue;
    if (now - s.used > kSessionMs) {
      wipe(&s, sizeof(s));
      return false;
    }
    Hmac mac(s.key, 32);
    mac.text(request.method);
    mac.text(" ");
    mac.text(request.path);
    mac.text("?");
    mac.text(request.query);
    mac.text("\n");
    mac.text(count);
    mac.text("\n");
    mac.update(request.body, request.body_len);
    uint8_t want[32];
    mac.finish(want);
    if (!same_hex(second + 1, want) || counter <= s.counter)
      return false;
    s.counter = counter;
    s.used = now;
    by_ = &s;
    return true;
  }
  return false;
}

bool WebServer::handle_(Client &c, const Request &request, uint64_t now) {
  const bool get = std::strcmp(request.method, "GET") == 0;
  if (get && std::strcmp(request.path, "/") == 0)
    return this->reply_(c, 200, "text/html; charset=utf-8", kWebPage, sizeof(kWebPage) - 1);
  if (std::strncmp(request.path, "/api/", 5) != 0)
    return this->error_(c, 404, "not found");
  const char *action = request.path + 5;
  if (request.body_len > kWebBody)
    return this->error_(c, 413, "too long");
  if (get && std::strcmp(action, "hello") == 0) {
    Nonce &n = nonces_[next_nonce_++ % 4];
    uint8_t raw[16];
    random_.fill(raw, sizeof(raw));
    hex(raw, sizeof(raw), n.text);
    n.until = now + kNonceMs;
    char body[128];
    const int length = std::snprintf(body, sizeof(body), "{\"salt\":\"%s\",\"rounds\":%u,\"nonce\":\"%s\"}", salt_,
                                     static_cast<unsigned>(kWebRounds), n.text);
    return this->reply_(c, 200, "application/json", body, static_cast<size_t>(length));
  }
  const bool post = std::strcmp(request.method, "POST") == 0;
  if (post && std::strcmp(action, "login") == 0)
    return this->login_(c, request, now);
  if (!this->signed_(request, now))
    return this->error_(c, 401, "sign in");
  if (get && std::strcmp(action, "picture") == 0) {
    size_t length = 0;
    const char *zone = query_value(request.query, "zone", &length);
    const long number = zone != nullptr ? std::strtol(zone, nullptr, 10) : 0;
    const uint8_t *data = nullptr;
    if (number < 1 || number > 64 || !host_.picture(static_cast<uint8_t>(number), &data, &length))
      return this->error_(c, 404, "no picture yet");
    const bool sent = this->reply_(c, 200, "image/jpeg", reinterpret_cast<const char *>(data), length);
    host_.picture_done(static_cast<uint8_t>(number));
    return sent;
  }
  if (!post)
    return this->error_(c, 405, "not that way");
  if (std::strcmp(action, "sign_out") == 0) {
    for (Session &s : sessions_) {
      if (&s == by_) {
        wipe(&s, sizeof(s));
      }
    }
    return this->reply_(c, 200, "application/json", "{}", 2);
  }
  if (!host_.start(action, reinterpret_cast<const char *>(request.body), request.body_len))
    return this->error_(c, 503, "busy, try again");
  c.waiting = true;
  return true;
}

void WebServer::poll(uint64_t now) {
  for (size_t place = 0; place < kWebClients; place++) {
    Client &c = clients_[place];
    if (!c.waiting)
      continue;
    Buffer answer(32768);
    const int status = host_.take(&answer);
    if (status == 0)
      return;
    c.waiting = false;
    c.heard = now;
    if (answer.failed() || !this->reply_(c, status, "application/json", answer.data(), answer.size()) ||
        !this->received(place, nullptr, 0, now))
      c.dead = true;
    return;
  }
}

}  // namespace vhome
