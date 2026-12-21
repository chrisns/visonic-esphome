#pragma once
// Mirrors the reference tree's pl31 dc09 module.
//
// SIA DC-09 encryption of cloud frames (ANSI/SIA DC-09-2013, section 5.4):
//   * everything after '[' is encrypted: a pad, '|', the data, ']' and the 20 character GMT
//     stamp "_HH:MM:SS,MM-DD-YYYY";
//   * the pad is random bytes that are never '|', '[' or ']', sized so the region is whole
//     16 byte blocks (16 pad bytes when it already is);
//   * AES-CBC with a zero vector and a 128, 192 or 256 bit key (vc_aes.h);
//   * the cipher text goes on the wire as hex, upper case by default, read in either case.
//
// UNVERIFIED against the real cloud: whether it accepts encrypted frames at all.

#include <cstddef>
#include <cstdint>

#include "vc_aes.h"
#include "vc_bytes.h"
#include "vc_ports.h"
#include "vc_result.h"

namespace vcore {

inline constexpr size_t kDc09StampLen = 20;
// A receiver refuses a stamp more than 20 s ahead of its clock or 40 s behind it.
inline constexpr int64_t kDc09SkewAheadS = 20;
inline constexpr int64_t kDc09SkewBehindS = 40;

enum class Dc09KeyProblem : uint8_t { kNone, kMissing, kNotHex, kWrongLength };
// Why a typed hex key is unusable (white space is ignored). Never echoes the key.
Dc09KeyProblem dc09_key_problem(const char *text);
// The key's bytes (16, 24 or 32), or kBadArgument.
Result<size_t> dc09_parse_key(const char *text, uint8_t *out, size_t cap);

// "_HH:MM:SS,MM-DD-YYYY" for a moment in seconds since 1970, in GMT. Writes 20 characters
// and a NUL. kBadArgument outside the years 1 to 9999.
Status dc09_format_stamp(int64_t unix_s, char out[kDc09StampLen + 1]);
// The moment a stamp names, or kMalformed when it is not exactly a valid stamp.
Result<int64_t> dc09_parse_stamp(ByteView text);
bool dc09_skew_ok(int64_t stamp_s, int64_t now_s);

// Pad bytes needed in front of a region of `region_len` bytes ('|' onwards): 1 to 16.
size_t dc09_pad_length(int64_t region_len);
// `count` pad bytes: the next bytes of `random` (the low byte of each draw) that are not a
// bar or a square bracket.
void dc09_make_pad(size_t count, Random &random, uint8_t *out);

// The hex text that follows '[' in a sealed frame. kBadArgument when the stamp is not 20
// characters or the cipher holds no key.
Result<size_t> dc09_seal(AesCbc &cipher, ByteView data, ByteView stamp, Random &random, bool upper, uint8_t *out,
                         size_t cap);

// Opens hex text: `data` and `stamp` point into `work`. The data is found from the end, since
// a panel payload may itself hold ']' or '|': the stamp is the last 20 bytes, ']' is before
// it, and the pad ends at the first '|'. kNoDecrypt for anything that does not open.
Status dc09_unseal(AesCbc &cipher, ByteView text, uint8_t *work, size_t cap, ByteView *data, ByteView *stamp);

}  // namespace vcore
