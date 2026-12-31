#include "hm_srp.h"

#include <cstring>

#include "monocypher-ed25519.h"

namespace vhome {

namespace {

constexpr size_t kL = kSrpBytes / 4;

// RFC 5054 appendix A, the 3072 bit group. Big endian.
constexpr uint8_t kN[kSrpBytes] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xC9, 0x0F, 0xDA, 0xA2, 0x21, 0x68, 0xC2, 0x34,
    0xC4, 0xC6, 0x62, 0x8B, 0x80, 0xDC, 0x1C, 0xD1, 0x29, 0x02, 0x4E, 0x08, 0x8A, 0x67, 0xCC, 0x74,
    0x02, 0x0B, 0xBE, 0xA6, 0x3B, 0x13, 0x9B, 0x22, 0x51, 0x4A, 0x08, 0x79, 0x8E, 0x34, 0x04, 0xDD,
    0xEF, 0x95, 0x19, 0xB3, 0xCD, 0x3A, 0x43, 0x1B, 0x30, 0x2B, 0x0A, 0x6D, 0xF2, 0x5F, 0x14, 0x37,
    0x4F, 0xE1, 0x35, 0x6D, 0x6D, 0x51, 0xC2, 0x45, 0xE4, 0x85, 0xB5, 0x76, 0x62, 0x5E, 0x7E, 0xC6,
    0xF4, 0x4C, 0x42, 0xE9, 0xA6, 0x37, 0xED, 0x6B, 0x0B, 0xFF, 0x5C, 0xB6, 0xF4, 0x06, 0xB7, 0xED,
    0xEE, 0x38, 0x6B, 0xFB, 0x5A, 0x89, 0x9F, 0xA5, 0xAE, 0x9F, 0x24, 0x11, 0x7C, 0x4B, 0x1F, 0xE6,
    0x49, 0x28, 0x66, 0x51, 0xEC, 0xE4, 0x5B, 0x3D, 0xC2, 0x00, 0x7C, 0xB8, 0xA1, 0x63, 0xBF, 0x05,
    0x98, 0xDA, 0x48, 0x36, 0x1C, 0x55, 0xD3, 0x9A, 0x69, 0x16, 0x3F, 0xA8, 0xFD, 0x24, 0xCF, 0x5F,
    0x83, 0x65, 0x5D, 0x23, 0xDC, 0xA3, 0xAD, 0x96, 0x1C, 0x62, 0xF3, 0x56, 0x20, 0x85, 0x52, 0xBB,
    0x9E, 0xD5, 0x29, 0x07, 0x70, 0x96, 0x96, 0x6D, 0x67, 0x0C, 0x35, 0x4E, 0x4A, 0xBC, 0x98, 0x04,
    0xF1, 0x74, 0x6C, 0x08, 0xCA, 0x18, 0x21, 0x7C, 0x32, 0x90, 0x5E, 0x46, 0x2E, 0x36, 0xCE, 0x3B,
    0xE3, 0x9E, 0x77, 0x2C, 0x18, 0x0E, 0x86, 0x03, 0x9B, 0x27, 0x83, 0xA2, 0xEC, 0x07, 0xA2, 0x8F,
    0xB5, 0xC5, 0x5D, 0xF0, 0x6F, 0x4C, 0x52, 0xC9, 0xDE, 0x2B, 0xCB, 0xF6, 0x95, 0x58, 0x17, 0x18,
    0x39, 0x95, 0x49, 0x7C, 0xEA, 0x95, 0x6A, 0xE5, 0x15, 0xD2, 0x26, 0x18, 0x98, 0xFA, 0x05, 0x10,
    0x15, 0x72, 0x8E, 0x5A, 0x8A, 0xAA, 0xC4, 0x2D, 0xAD, 0x33, 0x17, 0x0D, 0x04, 0x50, 0x7A, 0x33,
    0xA8, 0x55, 0x21, 0xAB, 0xDF, 0x1C, 0xBA, 0x64, 0xEC, 0xFB, 0x85, 0x04, 0x58, 0xDB, 0xEF, 0x0A,
    0x8A, 0xEA, 0x71, 0x57, 0x5D, 0x06, 0x0C, 0x7D, 0xB3, 0x97, 0x0F, 0x85, 0xA6, 0xE1, 0xE4, 0xC7,
    0xAB, 0xF5, 0xAE, 0x8C, 0xDB, 0x09, 0x33, 0xD7, 0x1E, 0x8C, 0x94, 0xE0, 0x4A, 0x25, 0x61, 0x9D,
    0xCE, 0xE3, 0xD2, 0x26, 0x1A, 0xD2, 0xEE, 0x6B, 0xF1, 0x2F, 0xFA, 0x06, 0xD9, 0x8A, 0x08, 0x64,
    0xD8, 0x76, 0x02, 0x73, 0x3E, 0xC8, 0x6A, 0x64, 0x52, 0x1F, 0x2B, 0x18, 0x17, 0x7B, 0x20, 0x0C,
    0xBB, 0xE1, 0x17, 0x57, 0x7A, 0x61, 0x5D, 0x6C, 0x77, 0x09, 0x88, 0xC0, 0xBA, 0xD9, 0x46, 0xE2,
    0x08, 0xE2, 0x4F, 0xA0, 0x74, 0xE5, 0xAB, 0x31, 0x43, 0xDB, 0x5B, 0xFC, 0xE0, 0xFD, 0x10, 0x8E,
    0x4B, 0x82, 0xD1, 0x20, 0xA9, 0x3A, 0xD2, 0xCA, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
};
constexpr uint8_t kG = 5;

struct Modulus {
  uint32_t n[kL];
  uint32_t r2[kL];  // R^2 mod N, R = 2^3072
  uint32_t inv;     // -N^-1 mod 2^32
};

void load(uint32_t *out, const uint8_t *in) {
  for (size_t i = 0; i < kL; i++) {
    const uint8_t *p = in + (kL - 1 - i) * 4;
    out[i] = static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 | static_cast<uint32_t>(p[2]) << 8 | p[3];
  }
}

void store(uint8_t *out, const uint32_t *in) {
  for (size_t i = 0; i < kL; i++) {
    uint8_t *p = out + (kL - 1 - i) * 4;
    p[0] = static_cast<uint8_t>(in[i] >> 24);
    p[1] = static_cast<uint8_t>(in[i] >> 16);
    p[2] = static_cast<uint8_t>(in[i] >> 8);
    p[3] = static_cast<uint8_t>(in[i]);
  }
}

bool at_least(const uint32_t *a, const uint32_t *b) {
  for (size_t i = kL; i-- > 0;) {
    if (a[i] != b[i])
      return a[i] > b[i];
  }
  return true;
}

uint32_t sub(uint32_t *a, const uint32_t *b) {
  uint64_t borrow = 0;
  for (size_t i = 0; i < kL; i++) {
    const uint64_t d = static_cast<uint64_t>(a[i]) - b[i] - borrow;
    a[i] = static_cast<uint32_t>(d);
    borrow = d >> 63;
  }
  return static_cast<uint32_t>(borrow);
}

void add_mod(uint32_t *a, const uint32_t *b, const uint32_t *n) {
  uint64_t carry = 0;
  for (size_t i = 0; i < kL; i++) {
    carry += static_cast<uint64_t>(a[i]) + b[i];
    a[i] = static_cast<uint32_t>(carry);
    carry >>= 32;
  }
  if (carry != 0 || at_least(a, n))
    sub(a, n);
}

const Modulus &modulus() {
  static const Modulus m = [] {
    Modulus out{};
    load(out.n, kN);
    uint32_t inv = 1;
    for (int i = 0; i < 5; i++)
      inv *= 2 - out.n[0] * inv;
    out.inv = 0U - inv;
    // R mod N by subtraction (N has its top bit set), then doubled 3072 times.
    uint32_t zero[kL] = {};
    std::memcpy(out.r2, zero, sizeof(zero));
    sub(out.r2, out.n);  // 0 - N mod 2^3072 = R - N
    for (size_t i = 0; i < kL * 32; i++) {
      uint32_t same[kL];
      std::memcpy(same, out.r2, sizeof(same));
      add_mod(out.r2, same, out.n);
    }
    return out;
  }();
  return m;
}

}  // namespace

void Srp::mul_(Num out, const Num a, const Num b) {
  const Modulus &m = modulus();
  uint32_t *t = work_;
  std::memset(t, 0, sizeof(work_));
  for (size_t i = 0; i < kL; i++) {
    uint64_t carry = 0;
    const uint64_t ai = a[i];
    for (size_t j = 0; j < kL; j++) {
      carry += ai * b[j] + t[j];
      t[j] = static_cast<uint32_t>(carry);
      carry >>= 32;
    }
    carry += t[kL];
    t[kL] = static_cast<uint32_t>(carry);
    t[kL + 1] = static_cast<uint32_t>(carry >> 32);
    const uint32_t low = t[0] * m.inv;  // mod 2^32 on purpose
    const uint64_t q = low;
    carry = q * m.n[0] + t[0];
    carry >>= 32;
    for (size_t j = 1; j < kL; j++) {
      carry += q * m.n[j] + t[j];
      t[j - 1] = static_cast<uint32_t>(carry);
      carry >>= 32;
    }
    carry += t[kL];
    t[kL - 1] = static_cast<uint32_t>(carry);
    t[kL] = t[kL + 1] + static_cast<uint32_t>(carry >> 32);
  }
  if (t[kL] != 0 || at_least(t, m.n))
    sub(t, m.n);
  std::memcpy(out, t, sizeof(Num));
}

void Srp::to_mont_(Num a) { this->mul_(a, a, modulus().r2); }

void Srp::from_mont_(Num a) {
  Num one = {1};
  this->mul_(a, a, one);
}

void Srp::pow_(Num out, const Num base, const uint8_t *exponent, size_t length) {
  // The same work for a 0 and a 1 bit, so the time says nothing about the exponent.
  std::memset(t1_, 0, sizeof(t1_));
  t1_[0] = 1;
  this->to_mont_(t1_);
  std::memcpy(t2_, base, sizeof(t2_));
  for (size_t i = 0; i < length * 8; i++) {
    const uint32_t bit = (exponent[i / 8] >> (7 - i % 8)) & 1U;
    this->mul_(t1_, t1_, t1_);
    this->mul_(t3_, t1_, t2_);
    const uint32_t mask = 0U - bit;
    for (size_t j = 0; j < kL; j++)
      t1_[j] = (t3_[j] & mask) | (t1_[j] & ~mask);
    if (pause_ != nullptr && i % 32 == 31)
      pause_();
  }
  std::memcpy(out, t1_, sizeof(Num));
}

void Srp::start(const char *password, Random &random, void (*pause)()) {
  uint8_t salt[kSrpSaltBytes], secret[32];
  random.fill(salt, sizeof(salt));
  random.fill(secret, sizeof(secret));
  this->start(password, salt, secret, pause);
  wipe(secret, sizeof(secret));
}

void Srp::start(const char *password, const uint8_t salt[16], const uint8_t secret[32], void (*pause)()) {
  pause_ = pause;
  std::memcpy(salt_, salt, sizeof(salt_));
  std::memcpy(secret_, secret, sizeof(secret_));
  uint8_t digest[64];
  crypto_sha512_ctx ctx;
  // x = H(s | H(user ":" password)), v = g^x
  crypto_sha512_init(&ctx);
  crypto_sha512_update(&ctx, reinterpret_cast<const uint8_t *>("Pair-Setup:"), 11);
  crypto_sha512_update(&ctx, reinterpret_cast<const uint8_t *>(password), std::strlen(password));
  crypto_sha512_final(&ctx, digest);
  crypto_sha512_init(&ctx);
  crypto_sha512_update(&ctx, salt_, sizeof(salt_));
  crypto_sha512_update(&ctx, digest, sizeof(digest));
  crypto_sha512_final(&ctx, digest);
  Num g = {kG};
  this->to_mont_(g);
  this->pow_(verifier_, g, digest, sizeof(digest));
  // B = k v + g^b, k = H(N | PAD(g))
  uint8_t pad[kSrpBytes] = {};
  pad[kSrpBytes - 1] = kG;
  crypto_sha512_init(&ctx);
  crypto_sha512_update(&ctx, kN, sizeof(kN));
  crypto_sha512_update(&ctx, pad, sizeof(pad));
  crypto_sha512_final(&ctx, digest);
  std::memset(pad, 0, sizeof(pad));
  std::memcpy(pad + kSrpBytes - 64, digest, 64);
  Num k, b;
  load(k, pad);
  this->to_mont_(k);
  this->mul_(k, k, verifier_);
  this->pow_(b, g, secret_, sizeof(secret_));
  add_mod(b, k, modulus().n);
  this->from_mont_(b);
  store(public_, b);
  wipe(digest, sizeof(digest));
}

bool Srp::finish(const uint8_t *client_key, size_t client_key_len, const uint8_t client_proof[64], uint8_t proof[64]) {
  if (client_key_len == 0 || client_key_len > kSrpBytes)
    return false;
  uint8_t a_bytes[kSrpBytes] = {};
  std::memcpy(a_bytes + kSrpBytes - client_key_len, client_key, client_key_len);
  Num a;
  load(a, a_bytes);
  if (at_least(a, modulus().n))
    return false;  // 0 < A < N is all a real controller sends
  uint32_t any = 0;
  for (const uint32_t limb : a)
    any |= limb;
  if (any == 0)
    return false;
  uint8_t digest[64], hash_n[64], hash_g[64], hash_user[64];
  crypto_sha512_ctx ctx;
  crypto_sha512_init(&ctx);
  crypto_sha512_update(&ctx, a_bytes, sizeof(a_bytes));
  crypto_sha512_update(&ctx, public_, sizeof(public_));
  crypto_sha512_final(&ctx, digest);  // u
  // S = (A v^u)^b
  Num s;
  this->pow_(s, verifier_, digest, sizeof(digest));
  this->to_mont_(a);
  this->mul_(a, a, s);
  this->pow_(s, a, secret_, sizeof(secret_));
  this->from_mont_(s);
  uint8_t s_bytes[kSrpBytes];
  store(s_bytes, s);
  sha512(s_bytes, sizeof(s_bytes), key_);
  wipe(s_bytes, sizeof(s_bytes));
  wipe(s, sizeof(s));
  // M1 = H(H(N) xor H(g) | H(user) | s | A | B | K)
  sha512(kN, sizeof(kN), hash_n);
  sha512(&kG, 1, hash_g);
  for (int i = 0; i < 64; i++)
    hash_n[i] = static_cast<uint8_t>(hash_n[i] ^ hash_g[i]);
  sha512(reinterpret_cast<const uint8_t *>("Pair-Setup"), 10, hash_user);
  crypto_sha512_init(&ctx);
  crypto_sha512_update(&ctx, hash_n, 64);
  crypto_sha512_update(&ctx, hash_user, 64);
  crypto_sha512_update(&ctx, salt_, sizeof(salt_));
  crypto_sha512_update(&ctx, a_bytes, sizeof(a_bytes));
  crypto_sha512_update(&ctx, public_, sizeof(public_));
  crypto_sha512_update(&ctx, key_, 64);
  crypto_sha512_final(&ctx, digest);
  if (!equal_bytes(digest, client_proof, 64))
    return false;
  crypto_sha512_init(&ctx);
  crypto_sha512_update(&ctx, a_bytes, sizeof(a_bytes));
  crypto_sha512_update(&ctx, digest, 64);
  crypto_sha512_update(&ctx, key_, 64);
  crypto_sha512_final(&ctx, proof);
  return true;
}

}  // namespace vhome
