#pragma once
// AES-CBC with a zero vector: the cipher DC-09 uses (docs/design: G-C12). Written fresh for
// this repo from FIPS-197; tested against the FIPS-197 and SP 800-38A examples and the
// dc09_aes vectors.
//
// The core sees only the interface. On esp32 the adapter gives it mbedTLS
// (components/visonic/va_aes.*). On host and in the native tests the core's own small
// implementation, SoftAesCbc, is used: it needs nothing installed.
//
// Neither ever logs, returns or prints the key. SoftAesCbc wipes its key schedule when it is
// given a new key and when it is destroyed.

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"
#include "vc_result.h"

namespace vcore {

inline constexpr size_t kAesBlock = 16;

class AesCbc {
 public:
  // A 16, 24 or 32 byte key: kOk. Any other length: kBadArgument, and no key is held.
  virtual Status set_key(ByteView key) = 0;
  // Whole blocks only (kBadArgument otherwise), out has room for in.size bytes. No key: kRefused.
  virtual Status encrypt(ByteView in, uint8_t *out) = 0;
  virtual Status decrypt(ByteView in, uint8_t *out) = 0;

 protected:
  ~AesCbc() = default;
};

class SoftAesCbc final : public AesCbc {
 public:
  SoftAesCbc() = default;
  ~SoftAesCbc() { wipe(); }
  SoftAesCbc(const SoftAesCbc &) = delete;
  SoftAesCbc &operator=(const SoftAesCbc &) = delete;

  Status set_key(ByteView key) override;
  Status encrypt(ByteView in, uint8_t *out) override;
  Status decrypt(ByteView in, uint8_t *out) override;

  // One block, no chaining (for the FIPS-197 examples).
  void encrypt_block(const uint8_t in[16], uint8_t out[16]) const;
  void decrypt_block(const uint8_t in[16], uint8_t out[16]) const;

 private:
  void wipe();
  uint8_t round_keys_[240] = {};
  unsigned rounds_ = 0;  // 0: no key
};

}  // namespace vcore
