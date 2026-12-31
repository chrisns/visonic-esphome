#include "hm_crypto.h"

#include <cstring>

#include "monocypher-ed25519.h"
#include "monocypher.h"

namespace vhome {

static void put_le64(uint8_t out[8], uint64_t v) {
  for (int i = 0; i < 8; i++)
    out[i] = static_cast<uint8_t>(v >> (8 * i));
}

static void aead_tag(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t aad_len,
                     const uint8_t *cipher, size_t length, uint8_t tag[16]) {
  static const uint8_t ZERO[16] = {};
  uint8_t block[64];
  crypto_chacha20_ietf(block, nullptr, sizeof(block), key, nonce, 0);
  crypto_poly1305_ctx ctx;
  crypto_poly1305_init(&ctx, block);
  crypto_poly1305_update(&ctx, aad, aad_len);
  crypto_poly1305_update(&ctx, ZERO, (16 - aad_len % 16) % 16);
  crypto_poly1305_update(&ctx, cipher, length);
  crypto_poly1305_update(&ctx, ZERO, (16 - length % 16) % 16);
  uint8_t sizes[16];
  put_le64(sizes, aad_len);
  put_le64(sizes + 8, length);
  crypto_poly1305_update(&ctx, sizes, sizeof(sizes));
  crypto_poly1305_final(&ctx, tag);
  crypto_wipe(block, sizeof(block));
}

void chacha_seal(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t aad_len, uint8_t *data,
                 size_t length, uint8_t tag[16]) {
  crypto_chacha20_ietf(data, data, length, key, nonce, 1);
  aead_tag(key, nonce, aad, aad_len, data, length, tag);
}

bool chacha_open(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t aad_len, uint8_t *data,
                 size_t length, const uint8_t tag[16]) {
  uint8_t want[16];
  aead_tag(key, nonce, aad, aad_len, data, length, want);
  if (crypto_verify16(want, tag) != 0)
    return false;
  crypto_chacha20_ietf(data, data, length, key, nonce, 1);
  return true;
}

void nonce_text(const char text[9], uint8_t out[12]) {
  std::memset(out, 0, 4);
  std::memcpy(out + 4, text, 8);
}

void nonce_counter(uint64_t counter, uint8_t out[12]) {
  std::memset(out, 0, 4);
  put_le64(out + 4, counter);
}

void sha512(const uint8_t *data, size_t length, uint8_t out[64]) { crypto_sha512(out, data, length); }

void hmac_sha512(const uint8_t *key, size_t key_len, const uint8_t *data, size_t length, uint8_t out[64]) {
  crypto_sha512_hmac(out, key, key_len, data, length);
}

void hkdf_sha512(const uint8_t *ikm, size_t ikm_len, const uint8_t *salt, size_t salt_len, const char *info,
                 uint8_t out[32]) {
  crypto_sha512_hkdf(out, 32, ikm, ikm_len, salt, salt_len, reinterpret_cast<const uint8_t *>(info), std::strlen(info));
}

void hkdf_sha512(const uint8_t *ikm, size_t ikm_len, const char *salt, const char *info, uint8_t out[32]) {
  hkdf_sha512(ikm, ikm_len, reinterpret_cast<const uint8_t *>(salt), std::strlen(salt), info, out);
}

bool equal_bytes(const uint8_t *a, const uint8_t *b, size_t length) {
  uint8_t diff = 0;
  for (size_t i = 0; i < length; i++)
    diff = static_cast<uint8_t>(diff | (a[i] ^ b[i]));
  return diff == 0;
}

void wipe(void *data, size_t length) { crypto_wipe(data, length); }

}  // namespace vhome
