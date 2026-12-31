#pragma once
// SRTP for the camera: AES_CM_128_HMAC_SHA1_80, sending only (RFC 3711). HomeKit gives the keys
// over the encrypted connection. The block cipher is the core's.

#include <cstddef>
#include <cstdint>

#include "esphome/components/visonic_core/vc_aes.h"

namespace vhome {

class Sha1 {
 public:
  Sha1();
  void add(const uint8_t *data, size_t length);
  void end(uint8_t out[20]);

 private:
  void block_(const uint8_t *data);
  uint32_t h_[5];
  uint8_t held_[64];
  uint64_t length_ = 0;
};

class Srtp {
 public:
  static constexpr size_t kTag = 10;
  static constexpr size_t kExtra = 4 + kTag;  // the most a packet grows

  void set_key(const uint8_t key[16], const uint8_t salt[14]);
  // An RTP packet with a 12 byte header, and an RTCP packet. In place; the new length.
  size_t protect(uint8_t *packet, size_t length);
  size_t protect_rtcp(uint8_t *packet, size_t length);

 private:
  struct Keys {
    vcore::SoftAesCbc cipher;
    uint8_t salt[14];
    Sha1 inner, outer;
  };
  static void derive_(const vcore::SoftAesCbc &master, const uint8_t salt[14], uint8_t label, Keys *out);
  static void crypt_(const Keys &keys, uint32_t ssrc, uint64_t index, uint8_t *data, size_t length);
  static void tag_(const Keys &keys, const uint8_t *data, size_t length, const uint8_t *more, uint8_t *out);
  Keys rtp_, rtcp_;
  uint32_t rolled_ = 0;  // how often the sequence number has gone round
  uint16_t last_ = 0;
  bool any_ = false;
  uint32_t rtcp_index_ = 0;
};

}  // namespace vhome
