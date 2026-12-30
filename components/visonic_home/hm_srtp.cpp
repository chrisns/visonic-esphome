#include "hm_srtp.h"

#include <cstring>

namespace vhome {

static uint32_t load32(const uint8_t *p) {
  return static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 | static_cast<uint32_t>(p[2]) << 8 | p[3];
}
static void store32(uint8_t *p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v >> 24);
  p[1] = static_cast<uint8_t>(v >> 16);
  p[2] = static_cast<uint8_t>(v >> 8);
  p[3] = static_cast<uint8_t>(v);
}
static uint32_t turn(uint32_t v, unsigned by) { return v << by | v >> (32 - by); }

Sha1::Sha1() : h_{0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0}, held_{} {}

void Sha1::block_(const uint8_t *data) {
  uint32_t w[16];
  for (size_t i = 0; i < 16; i++)
    w[i] = load32(data + 4 * i);
  uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3], e = h_[4];
  for (unsigned i = 0; i < 80; i++) {
    if (i >= 16)
      w[i % 16] = turn(w[(i + 13) % 16] ^ w[(i + 8) % 16] ^ w[(i + 2) % 16] ^ w[i % 16], 1);
    uint32_t f, k;
    if (i < 20) {
      f = (b & c) | (~b & d);
      k = 0x5A827999;
    } else if (i < 40) {
      f = b ^ c ^ d;
      k = 0x6ED9EBA1;
    } else if (i < 60) {
      f = (b & c) | (b & d) | (c & d);
      k = 0x8F1BBCDC;
    } else {
      f = b ^ c ^ d;
      k = 0xCA62C1D6;
    }
    const uint32_t next = turn(a, 5) + f + e + k + w[i % 16];
    e = d;
    d = c;
    c = turn(b, 30);
    b = a;
    a = next;
  }
  h_[0] += a;
  h_[1] += b;
  h_[2] += c;
  h_[3] += d;
  h_[4] += e;
}

void Sha1::add(const uint8_t *data, size_t length) {
  size_t have = length_ % 64;
  length_ += length;
  while (length > 0) {
    if (have == 0 && length >= 64) {
      this->block_(data);
      data += 64;
      length -= 64;
      continue;
    }
    const size_t part = length < 64 - have ? length : 64 - have;
    std::memcpy(held_ + have, data, part);
    have += part;
    data += part;
    length -= part;
    if (have == 64) {
      this->block_(held_);
      have = 0;
    }
  }
}

void Sha1::end(uint8_t out[20]) {
  const uint64_t bits = length_ * 8;
  static constexpr uint8_t END[64] = {0x80};
  this->add(END, 1 + (119 - length_ % 64) % 64);
  uint8_t size[8];
  store32(size, static_cast<uint32_t>(bits >> 32));
  store32(size + 4, static_cast<uint32_t>(bits));
  this->add(size, 8);
  for (size_t i = 0; i < 5; i++)
    store32(out + 4 * i, h_[i]);
}

// The key stream of AES in counter mode from `counter`, whose last two bytes count.
static void stream(const vcore::SoftAesCbc &cipher, uint8_t counter[16], uint8_t *data, size_t length) {
  uint8_t pad[16];
  for (size_t at = 0; at < length; at++) {
    if (at % 16 == 0) {
      cipher.encrypt_block(counter, pad);
      if (++counter[15] == 0)
        ++counter[14];
    }
    data[at] = static_cast<uint8_t>(data[at] ^ pad[at % 16]);
  }
}

void Srtp::derive_(const vcore::SoftAesCbc &master, const uint8_t salt[14], uint8_t label, Keys *out) {
  auto take = [&](uint8_t what, uint8_t *to, size_t length) {
    uint8_t counter[16] = {};
    std::memcpy(counter, salt, 14);
    counter[7] = static_cast<uint8_t>(counter[7] ^ what);
    std::memset(to, 0, length);
    stream(master, counter, to, length);
  };
  uint8_t key[16], auth[20];
  take(label, key, sizeof(key));
  take(static_cast<uint8_t>(label + 1), auth, sizeof(auth));
  take(static_cast<uint8_t>(label + 2), out->salt, sizeof(out->salt));
  (void) out->cipher.set_key(vcore::ByteView{key, sizeof(key)});
  uint8_t pad[64];
  for (size_t i = 0; i < 64; i++)
    pad[i] = static_cast<uint8_t>((i < 20 ? auth[i] : 0) ^ 0x36);
  out->inner = Sha1();
  out->inner.add(pad, 64);
  for (uint8_t &b : pad)
    b = static_cast<uint8_t>(b ^ 0x36 ^ 0x5C);
  out->outer = Sha1();
  out->outer.add(pad, 64);
}

void Srtp::set_key(const uint8_t key[16], const uint8_t salt[14]) {
  vcore::SoftAesCbc master;
  (void) master.set_key(vcore::ByteView{key, 16});
  derive_(master, salt, 0, &rtp_);
  derive_(master, salt, 3, &rtcp_);
  rolled_ = rtcp_index_ = 0;
  any_ = false;
}

void Srtp::crypt_(const Keys &keys, uint32_t ssrc, uint64_t index, uint8_t *data, size_t length) {
  uint8_t counter[16] = {};
  std::memcpy(counter, keys.salt, 14);
  for (size_t i = 0; i < 4; i++)
    counter[4 + i] = static_cast<uint8_t>(counter[4 + i] ^ ssrc >> (24 - 8 * i));
  for (size_t i = 0; i < 6; i++)
    counter[8 + i] = static_cast<uint8_t>(counter[8 + i] ^ index >> (40 - 8 * i));
  stream(keys.cipher, counter, data, length);
}

void Srtp::tag_(const Keys &keys, const uint8_t *data, size_t length, const uint8_t *more, uint8_t *out) {
  uint8_t digest[20];
  Sha1 inner = keys.inner;
  inner.add(data, length);
  if (more != nullptr)
    inner.add(more, 4);
  inner.end(digest);
  Sha1 outer = keys.outer;
  outer.add(digest, sizeof(digest));
  outer.end(digest);
  std::memcpy(out, digest, kTag);
}

size_t Srtp::protect(uint8_t *packet, size_t length) {
  const auto number = static_cast<uint16_t>(packet[2] << 8 | packet[3]);
  if (any_ && number < last_)
    rolled_++;
  any_ = true;
  last_ = number;
  crypt_(rtp_, load32(packet + 8), static_cast<uint64_t>(rolled_) << 16 | number, packet + 12, length - 12);
  uint8_t rolled[4];
  store32(rolled, rolled_);
  tag_(rtp_, packet, length, rolled, packet + length);
  return length + kTag;
}

size_t Srtp::protect_rtcp(uint8_t *packet, size_t length) {
  rtcp_index_ = (rtcp_index_ + 1) & 0x7FFFFFFF;
  crypt_(rtcp_, load32(packet + 4), rtcp_index_, packet + 8, length - 8);
  store32(packet + length, rtcp_index_ | 0x80000000);
  tag_(rtcp_, packet, length + 4, nullptr, packet + length + 4);
  return length + 4 + kTag;
}

}  // namespace vhome
