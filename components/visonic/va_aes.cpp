// The core's AES interface on mbedTLS (ESP32 only). Written fresh for this repo.
#include "va_aes.h"

#ifdef USE_ESP32

#include <cstring>

namespace esphome::visonic {

MbedAesCbc::MbedAesCbc() {
  mbedtls_aes_init(&encrypt_);
  mbedtls_aes_init(&decrypt_);
}

MbedAesCbc::~MbedAesCbc() {
  // mbedtls_aes_free wipes the key schedules.
  mbedtls_aes_free(&encrypt_);
  mbedtls_aes_free(&decrypt_);
}

vcore::Status MbedAesCbc::set_key(vcore::ByteView key) {
  keyed_ = false;
  if (key.size != 16 && key.size != 24 && key.size != 32)
    return vcore::Status::kBadArgument;
  const unsigned bits = static_cast<unsigned>(key.size * 8);
  if (mbedtls_aes_setkey_enc(&encrypt_, key.data, bits) != 0 || mbedtls_aes_setkey_dec(&decrypt_, key.data, bits) != 0)
    return vcore::Status::kFailed;
  keyed_ = true;
  return vcore::Status::kOk;
}

vcore::Status MbedAesCbc::run(int mode, vcore::ByteView in, uint8_t *out) {
  if (!keyed_)
    return vcore::Status::kRefused;
  if (in.size % vcore::kAesBlock != 0)
    return vcore::Status::kBadArgument;
  if (in.size == 0)
    return vcore::Status::kOk;
  unsigned char iv[16] = {};  // DC-09: a zero vector, fresh for every call
  mbedtls_aes_context *ctx = mode == MBEDTLS_AES_ENCRYPT ? &encrypt_ : &decrypt_;
  return mbedtls_aes_crypt_cbc(ctx, mode, in.size, iv, in.data, out) == 0 ? vcore::Status::kOk : vcore::Status::kFailed;
}

vcore::Status MbedAesCbc::encrypt(vcore::ByteView in, uint8_t *out) { return run(MBEDTLS_AES_ENCRYPT, in, out); }
vcore::Status MbedAesCbc::decrypt(vcore::ByteView in, uint8_t *out) { return run(MBEDTLS_AES_DECRYPT, in, out); }

}  // namespace esphome::visonic

#endif  // USE_ESP32
