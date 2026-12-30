#pragma once
// HomeKit pairing: who this accessory is, which controllers may talk to it, and the three
// exchanges that decide it (pair setup, pair verify, and the list kept by an admin).
//
// Everything that must outlive a restart is one record, Identity, written through
// IdentityStore. It holds the accessory's own secret key, so it never leaves the board and
// nothing logs it. The setup code is not in it: that is a build secret.
//
// A wrong setup code costs time: after 3 wrong tries each next one must wait, and after 100
// pairing is off until the board restarts (the limit of the HomeKit specification).

#include <cstddef>
#include <cstdint>

#include "hm_crypto.h"
#include "hm_srp.h"

namespace vhome {

struct Pairing {
  char id[37];  // 36 characters, zero ended. Empty: the entry is free
  uint8_t ltpk[32];
  uint8_t admin;
};

inline constexpr size_t kPairings = 16;

struct Identity {
  uint8_t version;  // kVersion, anything else is no record
  uint8_t device[6];
  uint8_t seed[32];
  uint8_t ltpk[32];
  uint32_t config_number;  // HomeKit's c#
  uint32_t shape;          // a hash of the accessory list that config_number stands for
  Pairing pairings[kPairings];
  static constexpr uint8_t kVersion = 1;
};

class IdentityStore {
 public:
  virtual bool load(Identity *out) = 0;
  virtual bool save(const Identity &identity) = 0;

 protected:
  ~IdentityStore() = default;
};

// What a connection has proved.
struct Session {
  bool secure = false;  // the keys below are in use
  bool admin = false;
  char controller[37] = "";
  uint8_t read_key[32];   // what we send
  uint8_t write_key[32];  // what we receive
  uint64_t sent = 0;
  uint64_t received = 0;
  // Pair verify, between its two requests.
  uint8_t verify_step = 0;
  uint8_t shared[32];
  uint8_t their_key[32];
  uint8_t our_key[32];
  bool keys_ready = false;  // verified: switch to `secure` after this answer is out
};

class PairingManager {
 public:
  PairingManager(IdentityStore &store, Random &random) : store_(store), random_(random) {}
  ~PairingManager() { this->drop_setup(); }

  // Loads the identity, or makes a new one. `code` is "123-45-678".
  void begin(const char *code, void (*pause)() = nullptr);
  const Identity &identity() const { return identity_; }
  const char *device_text() const { return device_text_; }  // six pairs of hex digits with colons
  bool paired() const;
  size_t count() const;
  // The accessory list has this hash now: a new number when it differs from the last one.
  void set_shape(uint32_t hash);
  // Forget every controller.
  void forget_all();
  // Set when paired() changed: the mDNS record must follow.
  bool take_changed() {
    const bool was = changed_;
    changed_ = false;
    return was;
  }

  // The three endpoints. `out` takes the answer's TLV. `owner` names the connection: only one
  // may be in pair setup. The return is its length, 0 for a message that is not TLV.
  size_t pair_setup(const uint8_t *in, size_t length, uint8_t *out, size_t cap, const void *owner, uint64_t now_ms);
  size_t pair_verify(const uint8_t *in, size_t length, uint8_t *out, size_t cap, Session &session);
  // `removed` gets the id of a controller whose connections must close, "*" for all.
  size_t pairings(const uint8_t *in, size_t length, uint8_t *out, size_t cap, const Session &session, char removed[37]);
  // The connection has closed.
  void closed(const void *owner) {
    if (owner == setup_owner_)
      this->drop_setup();
  }
  void drop_setup();
  const Pairing *find(const char *id) const;

 private:
  bool add_(const char *id, const uint8_t ltpk[32], bool admin);
  size_t error_(uint8_t *out, size_t cap, uint8_t state, uint8_t error);
  size_t setup_exchange_(const uint8_t *in, size_t length, uint8_t *out, size_t cap);

  IdentityStore &store_;
  Random &random_;
  Identity identity_{};
  char device_text_[18] = "";
  char code_[11] = "";
  void (*pause_)() = nullptr;
  bool changed_ = false;

  Srp *srp_ = nullptr;
  const void *setup_owner_ = nullptr;
  uint8_t setup_step_ = 0;
  uint64_t setup_at_ = 0;
  uint32_t wrong_ = 0;
  uint64_t wrong_at_ = 0;
};

// "123-45-678", and not one of the codes HomeKit forbids.
bool setup_code_ok(const char *code);
// The text of the QR code: "X-HM://...". `category` is the accessory category, `setup_id` 4 characters.
void setup_uri(const char *code, uint8_t category, const char *setup_id, char out[21]);
// The mDNS record's `sh`: base64 of the first 4 bytes of SHA-512(setup id, device id).
void setup_hash(const char *setup_id, const char *device, char out[9]);

}  // namespace vhome
