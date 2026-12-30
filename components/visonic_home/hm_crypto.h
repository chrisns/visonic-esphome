#pragma once
// The ciphers of the HomeKit Accessory Protocol, on Monocypher (vendored beside this file):
// ChaCha20-Poly1305 as RFC 8439 has it, HKDF-SHA-512, and the names used here for the rest.
// Portable: no ESPHome include, no heap.

#include <cstddef>
#include <cstdint>

namespace vhome {

inline constexpr size_t kKeyBytes = 32;
inline constexpr size_t kTagBytes = 16;
inline constexpr size_t kSha512Bytes = 64;

class Random {
 public:
  virtual void fill(uint8_t *out, size_t length) = 0;

 protected:
  ~Random() = default;
};

// In place. `nonce` is the 12 byte IETF nonce.
void chacha_seal(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t aad_len, uint8_t *data,
                 size_t length, uint8_t tag[16]);
// False: the tag is wrong, and `data` is left as it was.
bool chacha_open(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t aad_len, uint8_t *data,
                 size_t length, const uint8_t tag[16]);

// A nonce of the pairing messages ("PS-Msg05": 8 characters) or of a session (a counter).
void nonce_text(const char text[9], uint8_t out[12]);
void nonce_counter(uint64_t counter, uint8_t out[12]);

void sha512(const uint8_t *data, size_t length, uint8_t out[64]);
void hmac_sha512(const uint8_t *key, size_t key_len, const uint8_t *data, size_t length, uint8_t out[64]);
// 32 bytes out.
void hkdf_sha512(const uint8_t *ikm, size_t ikm_len, const char *salt, const char *info, uint8_t out[32]);
void hkdf_sha512(const uint8_t *ikm, size_t ikm_len, const uint8_t *salt, size_t salt_len, const char *info,
                 uint8_t out[32]);

bool equal_bytes(const uint8_t *a, const uint8_t *b, size_t length);  // constant time
void wipe(void *data, size_t length);

}  // namespace vhome
