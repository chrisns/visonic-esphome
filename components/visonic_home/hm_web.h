#pragma once
// The board's own page: arm, bypass, look at the cameras and change the panel's settings
// from a browser, with nothing else in the house.
//
// There is no TLS on a board like this, so the password is never sent. The page and the board
// each make a key from it (PBKDF2-HMAC-SHA-256), and every request is signed:
//
//   GET  /api/hello   the salt, the rounds and a nonce that works once
//   POST /api/login   {"nonce","cnonce","proof"}: proof = HMAC(key, "login" nonce cnonce)
//                     answer {"session","proof"}: the board's proof that it has the key too
//   any other /api/   X-Visonic-Auth: <session>:<counter>:<mac>
//                     mac = HMAC(session key, method path counter body), counter only rises
//
// So a listener on the network learns no password and can neither replay nor make up a
// request. It can read the answers (what is open, what is set): they are not encrypted, and
// that is why no code is ever in one. Someone who can change traffic on the way could change
// the page itself. docs/apple-home.md says all of this to the user.

#include <cstddef>
#include <cstdint>

#include "hm_crypto.h"
#include "hm_http.h"
#include "hm_net.h"

namespace vhome {

// What the page may ask of the board. Everything happens on the panel's side: `start` hands
// a request over, `take` gives the answer when there is one.
class WebHost {
 public:
  // `action` is what follows /api/. `body` is JSON or empty. False: it is busy.
  virtual bool start(const char *action, const char *body, size_t length) = 0;
  // 0: not yet. Else the HTTP status, and `answer` holds JSON.
  virtual int take(Buffer *answer) = 0;
  // The caller is gone: drop what it asked for, if it can still be dropped.
  virtual void cancel() = 0;
  // The newest picture of a camera zone, held until picture_done.
  virtual bool picture(uint8_t zone, const uint8_t **data, size_t *length) = 0;
  virtual void picture_done(uint8_t zone) = 0;

 protected:
  ~WebHost() = default;
};

void hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *data, size_t length, uint8_t out[32]);
void pbkdf2_sha256(const char *password, const char *salt, uint32_t rounds, uint8_t out[32]);

inline constexpr size_t kWebClients = 3;
inline constexpr size_t kWebSessions = 4;
inline constexpr uint32_t kWebRounds = 2000;
inline constexpr size_t kWebBody = 1024;  // the longest request body

class WebServer final : public ByteServer {
 public:
  WebServer(WebHost &host, Random &random) : host_(host), random_(random) {}
  // Takes about a quarter of a second on an ESP32. `salt` is the board's own id.
  void begin(const char *password, const char *salt);

  size_t max_clients() const override { return kWebClients; }
  void opened(size_t place, Wire &wire, uint64_t now) override;
  bool received(size_t place, const uint8_t *data, size_t length, uint64_t now) override;
  void closed(size_t place) override;
  bool finished(size_t place, uint64_t now) const override;
  void poll(uint64_t now) override;

 private:
  struct Client {
    Client() : in(4096) {}
    Wire *wire = nullptr;
    Buffer in;
    uint64_t heard = 0;
    bool waiting = false;  // for host_.take
    bool dead = false;
  };
  struct Session {
    char id[17] = "";
    uint8_t key[32] = {};
    uint64_t counter = 0;
    uint64_t used = 0;
  };
  struct Nonce {
    char text[33] = "";
    uint64_t until = 0;
  };
  bool handle_(Client &c, const Request &request, uint64_t now);
  bool login_(Client &c, const Request &request, uint64_t now);
  bool signed_(const Request &request, uint64_t now);
  bool reply_(Client &c, int status, const char *type, const char *body, size_t length);
  bool error_(Client &c, int status, const char *text);

  WebHost &host_;
  Random &random_;
  char salt_[24] = "";
  uint8_t key_[32] = {};
  Client clients_[kWebClients];
  Session sessions_[kWebSessions];
  Session *by_ = nullptr;  // who signed the request in hand
  Nonce nonces_[4];
  size_t next_nonce_ = 0;
  uint32_t wrong_ = 0;
  uint64_t wrong_at_ = 0;
};

}  // namespace vhome
