#include "hm_pairing.h"

#include <cstdio>
#include <cstring>
#include <new>

#include "hm_tlv.h"
#include "monocypher-ed25519.h"
#include "monocypher.h"

namespace vhome {

namespace {

enum : uint8_t {
  kMethod = 0x00, kIdentifier = 0x01, kSalt = 0x02, kPublicKey = 0x03, kProof = 0x04, kEncrypted = 0x05, kState = 0x06,
  kError = 0x07, kRetryDelay = 0x08, kSignature = 0x0A, kPermissions = 0x0B,
};
enum : uint8_t { kErrUnknown = 1, kErrAuth = 2, kErrBackoff = 3, kErrMaxPeers = 4, kErrMaxTries = 5, kErrUnavailable = 6, kErrBusy = 7 };
enum : uint8_t { kAdd = 3, kRemove = 4, kList = 5 };

constexpr uint64_t kSetupIdleMs = 120000;  // a controller that went quiet in pair setup
constexpr uint32_t kMaxTries = 100;

void sign(const Identity &identity, const uint8_t *data, size_t length, uint8_t out[64]) {
  uint8_t secret[64];
  std::memcpy(secret, identity.seed, 32);
  std::memcpy(secret + 32, identity.ltpk, 32);
  crypto_ed25519_sign(out, secret, data, length);
  wipe(secret, sizeof(secret));
}

// The encrypted part of a pairing message: opened into `out`. -1 when it is not good.
int open_part(const TlvReader &in, const uint8_t key[32], const char nonce_name[9], uint8_t *out, size_t cap) {
  const int n = in.get(kEncrypted, out, cap);
  if (n < static_cast<int>(kTagBytes))
    return -1;
  uint8_t nonce[12];
  nonce_text(nonce_name, nonce);
  const size_t body = static_cast<size_t>(n) - kTagBytes;
  return chacha_open(key, nonce, nullptr, 0, out, body, out + body) ? static_cast<int>(body) : -1;
}

// An id of a controller: 1 to 36 plain characters.
bool read_id(const TlvReader &in, char out[37]) {
  const int n = in.get(kIdentifier, reinterpret_cast<uint8_t *>(out), 36);
  if (n < 1)
    return false;
  out[n] = '\0';
  for (int i = 0; i < n; i++) {
    if (out[i] < 0x21 || out[i] > 0x7E)
      return false;
  }
  return true;
}

}  // namespace

void PairingManager::begin(const char *code, void (*pause)()) {
  std::snprintf(code_, sizeof(code_), "%s", code);
  pause_ = pause;
  if (!store_.load(&identity_) || identity_.version != Identity::kVersion) {
    identity_ = Identity{};
    identity_.version = Identity::kVersion;
    random_.fill(identity_.device, sizeof(identity_.device));
    random_.fill(identity_.seed, sizeof(identity_.seed));
    uint8_t seed[32], secret[64];
    std::memcpy(seed, identity_.seed, 32);  // the key pair call wipes what it is given
    crypto_ed25519_key_pair(secret, identity_.ltpk, seed);
    wipe(secret, sizeof(secret));
    identity_.config_number = 1;
    (void) store_.save(identity_);
  }
  for (Pairing &p : identity_.pairings)
    p.id[36] = '\0';
  const uint8_t *d = identity_.device;
  std::snprintf(device_text_, sizeof(device_text_), "%02X:%02X:%02X:%02X:%02X:%02X", d[0], d[1], d[2], d[3], d[4], d[5]);
}

size_t PairingManager::count() const {
  size_t n = 0;
  for (const Pairing &p : identity_.pairings)
    n += p.id[0] != '\0' ? 1U : 0U;
  return n;
}

bool PairingManager::paired() const { return this->count() != 0; }

void PairingManager::set_shape(uint32_t hash) {
  if (identity_.shape == hash)
    return;
  if (identity_.shape != 0)
    identity_.config_number = identity_.config_number >= 0x7FFFFFFF ? 1 : identity_.config_number + 1;
  identity_.shape = hash;
  (void) store_.save(identity_);
  changed_ = true;
}

void PairingManager::forget_all() {
  for (Pairing &p : identity_.pairings)
    p = Pairing{};
  (void) store_.save(identity_);
  changed_ = true;
}

const Pairing *PairingManager::find(const char *id) const {
  if (id[0] == '\0')
    return nullptr;
  for (const Pairing &p : identity_.pairings) {
    if (std::strcmp(p.id, id) == 0)
      return &p;
  }
  return nullptr;
}

bool PairingManager::add_(const char *id, const uint8_t ltpk[32], bool admin) {
  for (Pairing &p : identity_.pairings) {
    if (p.id[0] != '\0')
      continue;
    std::snprintf(p.id, sizeof(p.id), "%s", id);
    std::memcpy(p.ltpk, ltpk, 32);
    p.admin = admin ? 1 : 0;
    if (!store_.save(identity_)) {
      p = Pairing{};  // a controller that would be gone after a restart is not paired
      return false;
    }
    changed_ = true;
    return true;
  }
  return false;
}

void PairingManager::drop_setup() {
  delete srp_;
  srp_ = nullptr;
  setup_owner_ = nullptr;
  setup_step_ = 0;
}

size_t PairingManager::error_(uint8_t *out, size_t cap, uint8_t state, uint8_t error) {
  TlvWriter w(out, cap);
  w.u8(kState, state);
  w.u8(kError, error);
  return w.size();
}

size_t PairingManager::pair_setup(const uint8_t *in, size_t length, uint8_t *out, size_t cap, const void *owner,
                                  uint64_t now_ms) {
  const TlvReader tlv(in, length);
  const int state = tlv.u8(kState);
  if (!tlv.valid() || state < 1)
    return 0;
  if (state == 1) {
    if (this->paired())
      return this->error_(out, cap, 2, kErrUnavailable);
    if (wrong_ >= kMaxTries)
      return this->error_(out, cap, 2, kErrMaxTries);
    if (setup_owner_ != nullptr && setup_owner_ != owner && now_ms - setup_at_ < kSetupIdleMs)
      return this->error_(out, cap, 2, kErrBusy);
    if (wrong_ >= 3) {
      const uint64_t wait = 1000ULL << (wrong_ - 3 < 6 ? wrong_ - 3 : 6);  // 1 s, then double, 64 s at most
      if (now_ms - wrong_at_ < wait)
        return this->error_(out, cap, 2, kErrBackoff);
    }
    const int method = tlv.u8(kMethod);
    if (method != 0 && method != 1)
      return this->error_(out, cap, 2, kErrUnknown);
    this->drop_setup();
    srp_ = new (std::nothrow) Srp();
    if (srp_ == nullptr)
      return this->error_(out, cap, 2, kErrBusy);
    srp_->start(code_, random_, pause_);
    setup_owner_ = owner;
    setup_step_ = 1;
    setup_at_ = now_ms;
    TlvWriter w(out, cap);
    w.u8(kState, 2);
    w.bytes(kPublicKey, srp_->public_key(), kSrpBytes);
    w.bytes(kSalt, srp_->salt(), kSrpSaltBytes);
    return w.size();
  }
  if (srp_ == nullptr || setup_owner_ != owner)
    return this->error_(out, cap, static_cast<uint8_t>(state + 1), kErrUnknown);
  setup_at_ = now_ms;
  if (state == 3 && setup_step_ == 1) {
    uint8_t key[kSrpBytes], proof[64], answer[64];
    const int n = tlv.get(kPublicKey, key, sizeof(key));
    if (n < 1 || !tlv.exact(kProof, proof, sizeof(proof)) || !srp_->finish(key, static_cast<size_t>(n), proof, answer)) {
      wrong_++;
      wrong_at_ = now_ms;
      this->drop_setup();
      return this->error_(out, cap, 4, kErrAuth);
    }
    setup_step_ = 3;
    TlvWriter w(out, cap);
    w.u8(kState, 4);
    w.bytes(kProof, answer, sizeof(answer));
    return w.size();
  }
  if (state == 5 && setup_step_ == 3) {
    const size_t n = this->setup_exchange_(in, length, out, cap);
    this->drop_setup();
    return n;
  }
  this->drop_setup();
  return this->error_(out, cap, static_cast<uint8_t>(state + 1), kErrUnknown);
}

size_t PairingManager::setup_exchange_(const uint8_t *in, size_t length, uint8_t *out, size_t cap) {
  uint8_t key[32], part[256];
  hkdf_sha512(srp_->session_key(), 64, "Pair-Setup-Encrypt-Salt", "Pair-Setup-Encrypt-Info", key);
  const int n = open_part(TlvReader(in, length), key, "PS-Msg05", part, sizeof(part));
  if (n < 0)
    return this->error_(out, cap, 6, kErrAuth);
  const TlvReader inner(part, static_cast<size_t>(n));
  char id[37];
  uint8_t ltpk[32], signature[64];
  if (!inner.valid() || !read_id(inner, id) || !inner.exact(kPublicKey, ltpk, 32) || !inner.exact(kSignature, signature, 64))
    return this->error_(out, cap, 6, kErrAuth);
  uint8_t info[32 + 36 + 32];
  hkdf_sha512(srp_->session_key(), 64, "Pair-Setup-Controller-Sign-Salt", "Pair-Setup-Controller-Sign-Info", info);
  const size_t id_len = std::strlen(id);
  std::memcpy(info + 32, id, id_len);
  std::memcpy(info + 32 + id_len, ltpk, 32);
  if (crypto_ed25519_check(signature, ltpk, info, 64 + id_len) != 0)
    return this->error_(out, cap, 6, kErrAuth);
  if (!this->add_(id, ltpk, true))
    return this->error_(out, cap, 6, kErrMaxPeers);
  wrong_ = 0;
  // Our half.
  hkdf_sha512(srp_->session_key(), 64, "Pair-Setup-Accessory-Sign-Salt", "Pair-Setup-Accessory-Sign-Info", info);
  std::memcpy(info + 32, device_text_, 17);
  std::memcpy(info + 32 + 17, identity_.ltpk, 32);
  sign(identity_, info, 32 + 17 + 32, signature);
  TlvWriter mine(part, sizeof(part) - kTagBytes);
  mine.text(kIdentifier, device_text_);
  mine.bytes(kPublicKey, identity_.ltpk, 32);
  mine.bytes(kSignature, signature, 64);
  uint8_t nonce[12];
  nonce_text("PS-Msg06", nonce);
  chacha_seal(key, nonce, nullptr, 0, part, mine.size(), part + mine.size());
  TlvWriter w(out, cap);
  w.u8(kState, 6);
  w.bytes(kEncrypted, part, mine.size() + kTagBytes);
  wipe(key, sizeof(key));
  return w.size();
}

size_t PairingManager::pair_verify(const uint8_t *in, size_t length, uint8_t *out, size_t cap, Session &session) {
  const TlvReader tlv(in, length);
  const int state = tlv.u8(kState);
  if (!tlv.valid() || state < 1)
    return 0;
  uint8_t key[32], nonce[12], part[160], info[32 + 36 + 32], signature[64];
  if (state == 1) {
    session.verify_step = 0;
    if (!tlv.exact(kPublicKey, session.their_key, 32))
      return this->error_(out, cap, 2, kErrUnknown);
    uint8_t secret[32];
    random_.fill(secret, sizeof(secret));
    crypto_x25519_public_key(session.our_key, secret);
    crypto_x25519(session.shared, secret, session.their_key);
    wipe(secret, sizeof(secret));
    std::memcpy(info, session.our_key, 32);
    std::memcpy(info + 32, device_text_, 17);
    std::memcpy(info + 49, session.their_key, 32);
    sign(identity_, info, 81, signature);
    TlvWriter mine(part, sizeof(part) - kTagBytes);
    mine.text(kIdentifier, device_text_);
    mine.bytes(kSignature, signature, 64);
    hkdf_sha512(session.shared, 32, "Pair-Verify-Encrypt-Salt", "Pair-Verify-Encrypt-Info", key);
    nonce_text("PV-Msg02", nonce);
    chacha_seal(key, nonce, nullptr, 0, part, mine.size(), part + mine.size());
    wipe(key, sizeof(key));
    TlvWriter w(out, cap);
    w.u8(kState, 2);
    w.bytes(kPublicKey, session.our_key, 32);
    w.bytes(kEncrypted, part, mine.size() + kTagBytes);
    session.verify_step = 1;
    return w.size();
  }
  if (state != 3 || session.verify_step != 1)
    return this->error_(out, cap, static_cast<uint8_t>(state + 1), kErrUnknown);
  session.verify_step = 0;
  hkdf_sha512(session.shared, 32, "Pair-Verify-Encrypt-Salt", "Pair-Verify-Encrypt-Info", key);
  const int n = open_part(tlv, key, "PV-Msg03", part, sizeof(part));
  wipe(key, sizeof(key));
  char id[37];
  if (n < 0)
    return this->error_(out, cap, 4, kErrAuth);
  const TlvReader inner(part, static_cast<size_t>(n));
  if (!inner.valid() || !read_id(inner, id) || !inner.exact(kSignature, signature, 64))
    return this->error_(out, cap, 4, kErrAuth);
  const Pairing *who = this->find(id);
  if (who == nullptr)
    return this->error_(out, cap, 4, kErrAuth);
  const size_t id_len = std::strlen(id);
  std::memcpy(info, session.their_key, 32);
  std::memcpy(info + 32, id, id_len);
  std::memcpy(info + 32 + id_len, session.our_key, 32);
  if (crypto_ed25519_check(signature, who->ltpk, info, 64 + id_len) != 0)
    return this->error_(out, cap, 4, kErrAuth);
  hkdf_sha512(session.shared, 32, "Control-Salt", "Control-Read-Encryption-Key", session.read_key);
  hkdf_sha512(session.shared, 32, "Control-Salt", "Control-Write-Encryption-Key", session.write_key);
  std::memcpy(session.controller, id, sizeof(id));
  session.admin = who->admin != 0;
  session.sent = 0;
  session.received = 0;
  session.keys_ready = true;
  TlvWriter w(out, cap);
  w.u8(kState, 4);
  return w.size();
}

size_t PairingManager::pairings(const uint8_t *in, size_t length, uint8_t *out, size_t cap, const Session &session,
                                char removed[37]) {
  removed[0] = '\0';
  const TlvReader tlv(in, length);
  if (!tlv.valid() || tlv.u8(kState) != 1)
    return 0;
  // Read afresh: another connection may have changed it.
  const Pairing *self = this->find(session.controller);
  if (self == nullptr || self->admin == 0)
    return this->error_(out, cap, 2, kErrAuth);
  const int method = tlv.u8(kMethod);
  TlvWriter w(out, cap);
  w.u8(kState, 2);
  if (method == kList) {
    bool first = true;
    for (const Pairing &p : identity_.pairings) {
      if (p.id[0] == '\0')
        continue;
      if (!first)
        w.separator();
      first = false;
      w.text(kIdentifier, p.id);
      w.bytes(kPublicKey, p.ltpk, 32);
      w.u8(kPermissions, p.admin);
    }
    return w.size();
  }
  char id[37];
  if (!read_id(tlv, id))
    return this->error_(out, cap, 2, kErrUnknown);
  if (method == kAdd) {
    uint8_t ltpk[32];
    const int permissions = tlv.u8(kPermissions);
    if (!tlv.exact(kPublicKey, ltpk, 32) || permissions < 0 || permissions > 1)
      return this->error_(out, cap, 2, kErrUnknown);
    for (Pairing &p : identity_.pairings) {
      if (std::strcmp(p.id, id) != 0)
        continue;
      if (!equal_bytes(p.ltpk, ltpk, 32))
        return this->error_(out, cap, 2, kErrUnknown);
      p.admin = static_cast<uint8_t>(permissions);
      return store_.save(identity_) ? w.size() : this->error_(out, cap, 2, kErrUnknown);
    }
    return this->add_(id, ltpk, permissions == 1) ? w.size() : this->error_(out, cap, 2, kErrMaxPeers);
  }
  if (method == kRemove) {
    bool admin_left = false;
    for (Pairing &p : identity_.pairings) {
      if (std::strcmp(p.id, id) == 0) {
        p = Pairing{};
        std::memcpy(removed, id, sizeof(id));
      }
      admin_left = admin_left || (p.id[0] != '\0' && p.admin != 0);
    }
    if (!admin_left) {
      this->forget_all();
      std::snprintf(removed, 37, "*");
    } else {
      (void) store_.save(identity_);
    }
    changed_ = true;
    return w.size();
  }
  return this->error_(out, cap, 2, kErrUnknown);
}

bool setup_code_ok(const char *code) {
  if (std::strlen(code) != 10)
    return false;
  char digits[9] = {};
  int n = 0;
  for (int i = 0; i < 10; i++) {
    if (i == 3 || i == 6) {
      if (code[i] != '-')
        return false;
    } else if (code[i] < '0' || code[i] > '9') {
      return false;
    } else {
      digits[n++] = code[i];
    }
  }
  bool same = true;
  for (int i = 1; i < 8; i++)
    same = same && digits[i] == digits[0];
  return !same && std::strcmp(digits, "12345678") != 0 && std::strcmp(digits, "87654321") != 0;
}

void setup_uri(const char *code, uint8_t category, const char *setup_id, char out[21]) {
  uint64_t number = 0;
  for (const char *p = code; *p != '\0'; p++) {
    if (*p >= '0' && *p <= '9')
      number = number * 10 + static_cast<uint64_t>(*p - '0');
  }
  uint64_t payload = number | 2ULL << 27 | static_cast<uint64_t>(category) << 31;  // 2: over IP
  char text[10] = {};
  for (int i = 8; i >= 0; i--) {
    text[i] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"[payload % 36];
    payload /= 36;
  }
  std::snprintf(out, 21, "X-HM://%s%.4s", text, setup_id);
}

void setup_hash(const char *setup_id, const char *device, char out[9]) {
  uint8_t text[4 + 17], digest[64];
  std::memcpy(text, setup_id, 4);
  std::memcpy(text + 4, device, 17);
  sha512(text, sizeof(text), digest);
  (void) base64_encode(digest, 4, out, 9);
}

}  // namespace vhome
