#pragma once
// The core's AES interface (vcore::AesCbc, vc_aes.h) on mbedTLS, for the ESP32 build. On host
// the core's own SoftAesCbc is used and this class does not exist. Written fresh for this repo.
//
// UNVERIFIED: compiled for esp32dev and never run on a board. The native tests prove the core's
// own AES against FIPS-197, SP 800-38A and the dc09_aes vectors; this one must be run against
// the same vectors on the bench before the cloud's encryption is turned on.

#include "esphome/core/defines.h"

#ifdef USE_ESP32

#include <mbedtls/aes.h>

#include "esphome/components/visonic_core/vc_aes.h"

namespace esphome::visonic {

class MbedAesCbc final : public vcore::AesCbc {
 public:
  MbedAesCbc();
  ~MbedAesCbc();
  MbedAesCbc(const MbedAesCbc &) = delete;
  MbedAesCbc &operator=(const MbedAesCbc &) = delete;

  vcore::Status set_key(vcore::ByteView key) override;
  vcore::Status encrypt(vcore::ByteView in, uint8_t *out) override;
  vcore::Status decrypt(vcore::ByteView in, uint8_t *out) override;

 private:
  vcore::Status run(int mode, vcore::ByteView in, uint8_t *out);

  mbedtls_aes_context encrypt_;
  mbedtls_aes_context decrypt_;
  bool keyed_ = false;
};

}  // namespace esphome::visonic

#endif  // USE_ESP32
