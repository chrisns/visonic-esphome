#pragma once
// The server half of SRP-6a as HomeKit uses it in pair setup: the 3072 bit group of
// RFC 5054, generator 5, SHA-512, the user "Pair-Setup" and the setup code as password.
//
// A Srp object is about 4 KB. It exists only while a pairing is in progress. start() and
// finish() each take around a second on an ESP32, so they run in the home task, never on
// the loop. `pause`, when set, is called now and then so that the task can give way.

#include <cstddef>
#include <cstdint>

#include "hm_crypto.h"

namespace vhome {

inline constexpr size_t kSrpBytes = 384;
inline constexpr size_t kSrpSaltBytes = 16;

class Srp {
 public:
  // A new salt and server key for `password`. salt() and public_key() are ready afterwards.
  void start(const char *password, Random &random, void (*pause)() = nullptr);
  // For the test vectors: the salt and the private key are given.
  void start(const char *password, const uint8_t salt[16], const uint8_t secret[32], void (*pause)() = nullptr);

  const uint8_t *salt() const { return salt_; }
  const uint8_t *public_key() const { return public_; }

  // The controller's public key and proof. False: the setup code was wrong (or the key is
  // a multiple of N). When true, `proof` is the answer and session_key() is ready.
  bool finish(const uint8_t *client_key, size_t client_key_len, const uint8_t client_proof[64], uint8_t proof[64]);
  const uint8_t *session_key() const { return key_; }  // 64 bytes

  ~Srp() { wipe(this, sizeof(*this)); }

 private:
  static constexpr size_t kLimbs = kSrpBytes / 4;
  using Num = uint32_t[kLimbs];

  void mul_(Num out, const Num a, const Num b);  // Montgomery product
  void to_mont_(Num a);
  void from_mont_(Num a);
  void pow_(Num out, const Num base, const uint8_t *exponent, size_t length);  // Montgomery form in and out

  uint8_t salt_[kSrpSaltBytes];
  uint8_t secret_[32];
  uint8_t public_[kSrpBytes];
  uint8_t key_[64];
  Num verifier_;  // Montgomery form
  Num t1_, t2_, t3_;
  uint32_t work_[kLimbs + 2];
  void (*pause_)() = nullptr;
};

}  // namespace vhome
