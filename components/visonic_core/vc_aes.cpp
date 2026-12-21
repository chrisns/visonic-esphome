// AES (FIPS-197) and CBC with a zero vector. Written fresh for this repo. The tables are
// computed at compile time from the field arithmetic, so no table is typed in by hand.
#include "vc_aes.h"

#include <cstring>

namespace vcore {

namespace {

constexpr uint8_t xtime(uint8_t x) { return static_cast<uint8_t>((x << 1) ^ ((x & 0x80) != 0 ? 0x1B : 0x00)); }

constexpr uint8_t gmul(uint8_t a, uint8_t b) {
  uint8_t product = 0;
  while (b != 0) {
    if ((b & 1) != 0)
      product = static_cast<uint8_t>(product ^ a);
    a = xtime(a);
    b = static_cast<uint8_t>(b >> 1);
  }
  return product;
}

constexpr uint8_t rotl8(uint8_t x, int shift) { return static_cast<uint8_t>((x << shift) | (x >> (8 - shift))); }

struct Tables {
  uint8_t sbox[256];
  uint8_t inverse[256];
};

constexpr Tables make_tables() {
  // Powers of the generator 3 give the logarithm of every non-zero element, and from it the
  // multiplicative inverse. Then the affine map.
  uint8_t power[255] = {};
  uint8_t log[256] = {};
  uint8_t p = 1;
  for (int i = 0; i < 255; i++) {
    power[i] = p;
    log[p] = static_cast<uint8_t>(i);
    p = static_cast<uint8_t>(p ^ xtime(p));
  }
  Tables t{};
  for (int i = 0; i < 256; i++) {
    const uint8_t inv = i == 0 ? 0 : power[(255 - log[i]) % 255];
    const uint8_t s = static_cast<uint8_t>(inv ^ rotl8(inv, 1) ^ rotl8(inv, 2) ^ rotl8(inv, 3) ^ rotl8(inv, 4) ^ 0x63);
    t.sbox[i] = s;
    t.inverse[s] = static_cast<uint8_t>(i);
  }
  return t;
}

constexpr Tables kTables = make_tables();
static_assert(kTables.sbox[0x00] == 0x63 && kTables.sbox[0x53] == 0xED && kTables.sbox[0xFF] == 0x16);
static_assert(kTables.inverse[0x63] == 0x00);

void add_round_key(uint8_t s[16], const uint8_t *key) {
  for (int i = 0; i < 16; i++)
    s[i] = static_cast<uint8_t>(s[i] ^ key[i]);
}

void sub_shift(uint8_t s[16]) {
  // SubBytes and ShiftRows together. The state is column major: s[row + 4 * column].
  uint8_t t[16];
  for (int c = 0; c < 4; c++)
    for (int r = 0; r < 4; r++)
      t[r + 4 * c] = kTables.sbox[s[r + 4 * ((c + r) % 4)]];
  std::memcpy(s, t, 16);
}

void inv_sub_shift(uint8_t s[16]) {
  uint8_t t[16];
  for (int c = 0; c < 4; c++)
    for (int r = 0; r < 4; r++)
      t[r + 4 * ((c + r) % 4)] = kTables.inverse[s[r + 4 * c]];
  std::memcpy(s, t, 16);
}

void mix_columns(uint8_t s[16]) {
  for (int c = 0; c < 4; c++) {
    uint8_t *col = s + 4 * c;
    const uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
    col[0] = static_cast<uint8_t>(gmul(a0, 2) ^ gmul(a1, 3) ^ a2 ^ a3);
    col[1] = static_cast<uint8_t>(a0 ^ gmul(a1, 2) ^ gmul(a2, 3) ^ a3);
    col[2] = static_cast<uint8_t>(a0 ^ a1 ^ gmul(a2, 2) ^ gmul(a3, 3));
    col[3] = static_cast<uint8_t>(gmul(a0, 3) ^ a1 ^ a2 ^ gmul(a3, 2));
  }
}

void inv_mix_columns(uint8_t s[16]) {
  for (int c = 0; c < 4; c++) {
    uint8_t *col = s + 4 * c;
    const uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
    col[0] = static_cast<uint8_t>(gmul(a0, 14) ^ gmul(a1, 11) ^ gmul(a2, 13) ^ gmul(a3, 9));
    col[1] = static_cast<uint8_t>(gmul(a0, 9) ^ gmul(a1, 14) ^ gmul(a2, 11) ^ gmul(a3, 13));
    col[2] = static_cast<uint8_t>(gmul(a0, 13) ^ gmul(a1, 9) ^ gmul(a2, 14) ^ gmul(a3, 11));
    col[3] = static_cast<uint8_t>(gmul(a0, 11) ^ gmul(a1, 13) ^ gmul(a2, 9) ^ gmul(a3, 14));
  }
}

}  // namespace

void SoftAesCbc::wipe() {
  volatile uint8_t *p = round_keys_;
  for (size_t i = 0; i < sizeof(round_keys_); i++)
    p[i] = 0;
  rounds_ = 0;
}

Status SoftAesCbc::set_key(ByteView key) {
  wipe();
  if (key.size != 16 && key.size != 24 && key.size != 32)
    return Status::kBadArgument;
  const size_t nk = key.size / 4;
  const unsigned rounds = static_cast<unsigned>(nk + 6);
  const size_t words = 4 * (rounds + 1);
  std::memcpy(round_keys_, key.data, key.size);
  uint8_t rcon = 1;
  for (size_t i = nk; i < words; i++) {
    uint8_t t[4];
    std::memcpy(t, round_keys_ + 4 * (i - 1), 4);
    if (i % nk == 0) {
      const uint8_t first = t[0];
      t[0] = static_cast<uint8_t>(kTables.sbox[t[1]] ^ rcon);
      t[1] = kTables.sbox[t[2]];
      t[2] = kTables.sbox[t[3]];
      t[3] = kTables.sbox[first];
      rcon = xtime(rcon);
    } else if (nk > 6 && i % nk == 4) {
      for (uint8_t &b : t)
        b = kTables.sbox[b];
    }
    for (size_t j = 0; j < 4; j++)
      round_keys_[4 * i + j] = static_cast<uint8_t>(round_keys_[4 * (i - nk) + j] ^ t[j]);
  }
  rounds_ = rounds;
  return Status::kOk;
}

void SoftAesCbc::encrypt_block(const uint8_t in[16], uint8_t out[16]) const {
  uint8_t s[16];
  std::memcpy(s, in, 16);
  add_round_key(s, round_keys_);
  for (unsigned round = 1; round < rounds_; round++) {
    sub_shift(s);
    mix_columns(s);
    add_round_key(s, round_keys_ + 16 * round);
  }
  sub_shift(s);
  add_round_key(s, round_keys_ + 16 * rounds_);
  std::memcpy(out, s, 16);
}

void SoftAesCbc::decrypt_block(const uint8_t in[16], uint8_t out[16]) const {
  uint8_t s[16];
  std::memcpy(s, in, 16);
  add_round_key(s, round_keys_ + 16 * rounds_);
  for (unsigned round = rounds_ - 1; round >= 1; round--) {
    inv_sub_shift(s);
    add_round_key(s, round_keys_ + 16 * round);
    inv_mix_columns(s);
  }
  inv_sub_shift(s);
  add_round_key(s, round_keys_);
  std::memcpy(out, s, 16);
}

Status SoftAesCbc::encrypt(ByteView in, uint8_t *out) {
  if (rounds_ == 0)
    return Status::kRefused;
  if (in.size % kAesBlock != 0)
    return Status::kBadArgument;
  uint8_t chain[16] = {};
  for (size_t at = 0; at < in.size; at += kAesBlock) {
    uint8_t block[16];
    for (size_t i = 0; i < 16; i++)
      block[i] = static_cast<uint8_t>(in.data[at + i] ^ chain[i]);
    encrypt_block(block, chain);
    std::memcpy(out + at, chain, 16);
  }
  return Status::kOk;
}

Status SoftAesCbc::decrypt(ByteView in, uint8_t *out) {
  if (rounds_ == 0)
    return Status::kRefused;
  if (in.size % kAesBlock != 0)
    return Status::kBadArgument;
  uint8_t chain[16] = {};
  for (size_t at = 0; at < in.size; at += kAesBlock) {
    uint8_t cipher[16];
    uint8_t plain[16];
    std::memcpy(cipher, in.data + at, 16);  // in and out may be the same buffer
    decrypt_block(cipher, plain);
    for (size_t i = 0; i < 16; i++)
      out[at + i] = static_cast<uint8_t>(plain[i] ^ chain[i]);
    std::memcpy(chain, cipher, 16);
  }
  return Status::kOk;
}

}  // namespace vcore
