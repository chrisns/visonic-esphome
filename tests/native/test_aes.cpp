// The core's AES against the published examples: FIPS-197 appendix C (one block, each key
// size) and SP 800-38A F.2 (CBC, first block, each key size; its first block uses the IV,
// so the zero-IV CBC here is compared on the plain text XOR the IV). Checked against a local
// `openssl enc -nopad` when they were typed in. These need no file and run bare-metal.
#include <cstring>

#include "vc_aes.h"
#include "vt.h"

using namespace vcore;

namespace {
void unhex(const char *text, uint8_t *out) {
  for (size_t i = 0; text[2 * i] != '\0'; i++) {
    auto v = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    out[i] = static_cast<uint8_t>(v(text[2 * i]) << 4 | v(text[2 * i + 1]));
  }
}
}  // namespace

VT_TEST(aes_fips197_appendix_c) {
  struct Case {
    const char *key, *plain, *cipher;
  };
  static const Case kCases[] = {
      {"000102030405060708090a0b0c0d0e0f", "00112233445566778899aabbccddeeff", "69c4e0d86a7b0430d8cdb78070b4c55a"},
      {"000102030405060708090a0b0c0d0e0f1011121314151617", "00112233445566778899aabbccddeeff", "dda97ca4864cdfe06eaf70a0ec0d7191"},
      {"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", "00112233445566778899aabbccddeeff",
       "8ea2b7ca516745bfeafc49904b496089"},
  };
  for (const Case &c : kCases) {
    uint8_t key[32], plain[16], want[16], got[16], back[16];
    unhex(c.key, key);
    unhex(c.plain, plain);
    unhex(c.cipher, want);
    SoftAesCbc aes;
    VT_CHECK(aes.set_key(ByteView(key, std::strlen(c.key) / 2)) == Status::kOk);
    aes.encrypt_block(plain, got);
    VT_CHECK(std::memcmp(got, want, 16) == 0);
    aes.decrypt_block(got, back);
    VT_CHECK(std::memcmp(back, plain, 16) == 0);
  }
}

VT_TEST(aes_sp800_38a_cbc_two_blocks) {
  // F.2.1, F.2.3, F.2.5: IV 000102...0f, the first two blocks. With a zero IV, CBC of
  // (P1 xor IV, P2) gives the same cipher text.
  static const char *kKeys[] = {"2b7e151628aed2a6abf7158809cf4f3c", "8e73b0f7da0e6452c810f32b809079e562f8ead2522c6b7b",
                                "603deb1015ca71be2b73aef0857d77811f352c073b6108d72d9810a30914dff4"};
  static const char *kCipher[] = {"7649abac8119b246cee98e9b12e9197d5086cb9b507219ee95db113a917678b2",
                                  "4f021db243bc633d7178183a9fa071e8b4d9ada9ad7dedf4e5e738763f69145a",
                                  "f58c4c04d6e5f1ba779eabfb5f7bfbd69cfc4e967edb808d679f777bc6702c7d"};
  const char *plain_hex = "6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51";
  for (int k = 0; k < 3; k++) {
    uint8_t key[32], plain[32], want[32], got[32], back[32];
    unhex(kKeys[k], key);
    unhex(plain_hex, plain);
    unhex(kCipher[k], want);
    for (uint8_t i = 0; i < 16; i++)
      plain[i] = static_cast<uint8_t>(plain[i] ^ i);
    SoftAesCbc aes;
    VT_CHECK(aes.set_key(ByteView(key, std::strlen(kKeys[k]) / 2)) == Status::kOk);
    VT_CHECK(aes.encrypt(ByteView(plain, 32), got) == Status::kOk && std::memcmp(got, want, 32) == 0);
    VT_CHECK(aes.decrypt(ByteView(got, 32), back) == Status::kOk && std::memcmp(back, plain, 32) == 0);
  }
}

VT_TEST(aes_refuses_bad_keys_and_part_blocks) {
  SoftAesCbc aes;
  uint8_t key[33] = {}, buf[32] = {};
  VT_CHECK(aes.encrypt(ByteView(buf, 16), buf) == Status::kRefused);  // no key yet
  VT_CHECK(aes.set_key(ByteView(key, 15)) == Status::kBadArgument && aes.set_key(ByteView(key, 33)) == Status::kBadArgument);
  VT_CHECK(aes.encrypt(ByteView(buf, 16), buf) == Status::kRefused);  // a refused key leaves none
  VT_CHECK(aes.set_key(ByteView(key, 16)) == Status::kOk);
  VT_CHECK(aes.encrypt(ByteView(buf, 15), buf) == Status::kBadArgument && aes.decrypt(ByteView(buf, 17), buf) == Status::kBadArgument);
}
