#pragma once
// Mirrors the reference tree's pl31 codec.
//
// The cloud's frame on TCP 5001 (PowerLink 3.1):
//
//     0A | CRC (4 hex) | LEN (4 hex) | "TYPE" | ID (4 digits) | [R<receiver>]L<account>#<panel> | [ payload ] | 0D
//
// CRC is CRC-16/ARC and LEN the byte count, both over everything after the nine byte header
// up to and not including the closing 0D. An encrypted frame marks its type with '*' and
// carries hex text after '[' with no closing ']' (DC-09, vc_dc09.h).

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"
#include "vc_codec.h"
#include "vc_result.h"

namespace vcore {

class AesCbc;
class Random;

inline constexpr uint8_t kCloudStart = 0x0A;
inline constexpr uint8_t kCloudEnd = 0x0D;
inline constexpr size_t kCloudHeader = 9;
inline constexpr size_t kCloudMaxLen = 0x400;  // the longest span a reader takes
inline constexpr int64_t kCloudMaxMsgId = 9999;

uint16_t crc16_arc(ByteView data);
// The next message id: 1 after 9999.
int64_t cloud_next_msg_id(int64_t msg_id);
// Is id a after id b on the circle 1..9999 (less than half way round)?
bool cloud_msg_id_ahead(int64_t a, int64_t b);

// A clear VIS-* frame. `type` must start with "VIS-". `receiver` may be null. The id is
// written as four digits at least, as the reference prints it.
Result<size_t> cloud_build(const char *type, int64_t msg_id, const char *account, const char *panel_id,
                           ByteView payload, const char *receiver, uint8_t *out, size_t cap);

// An encrypted frame ("*TYPE", sealed hex after '['). `timestamp` is the 20 character DC-09
// stamp. The pad comes from `random`.
Result<size_t> cloud_build_sealed(const char *type, int64_t msg_id, const char *account, const char *panel_id,
                                  ByteView payload, AesCbc &cipher, ByteView timestamp, const char *receiver,
                                  Random &random, bool upper, uint8_t *out, size_t cap);

// Why a frame did not parse (the reference's Pl31Error messages).
enum class CloudWhy : uint8_t {
  kOk,
  kDelimiters,
  kHeader,
  kLen,
  kCrc,
  kNoType,
  kTypeUnterminated,
  kNoBracket,
  kMsgId,
  kVisUnclosed,
};

// One parsed frame. Every view points into the bytes that were parsed.
struct CloudFrame {
  CloudWhy why = CloudWhy::kOk;
  ByteView type;
  int64_t msg_id = 0;
  ByteView header;  // what is between the id and '['
  bool has_account = false;
  ByteView account;
  bool has_panel_id = false;
  ByteView panel_id;
  ByteView payload;
  ByteView trailer;
  bool ok() const { return why == CloudWhy::kOk; }
  bool type_is(const char *text) const;
  // The class byte of a panel payload (the byte after 0D), or -1.
  int panel_cmd() const { return payload.size >= 2 && payload[0] == 0x0D ? payload[1] : -1; }
};

CloudFrame cloud_parse(ByteView raw);

// The clear form of an encrypted frame: the type without '*', the data as payload, the stamp
// as trailer. kMalformed when the frame is not encrypted, kNoDecrypt when it does not
// decrypt to a well formed region. The views of `out` point into `work` (cap bytes).
Status cloud_unseal(const CloudFrame &frame, AesCbc &cipher, uint8_t *work, size_t cap, CloudFrame *out);

// Reassembles cloud frames from the TCP byte stream (the reference's Pl31Reassembler).
// Frames may be split, glued or carry binary payloads. A header that cannot be one is given
// up a byte at a time; an incomplete frame is given up for a later complete valid one.
// As with the panel reassembler a feed takes the whole chunk first, the buffer is the
// caller's, and a chunk that does not fit is refused with kOverflow.
class CloudReader {
 public:
  CloudReader(uint8_t *buffer, size_t cap, size_t max_buffer) : buf_(buffer), cap_(cap), max_(max_buffer) {}

  Result<size_t> feed(ByteView chunk, FrameSink &sink);
  void reset() { size_ = 0; }
  size_t pending() const { return size_; }
  uint64_t dropped() const { return dropped_; }

 private:
  size_t header_len(size_t at) const;
  long complete_frame_after(size_t start) const;
  void drop(size_t count);

  uint8_t *buf_;
  size_t cap_;
  size_t max_;
  size_t size_ = 0;
  uint64_t dropped_ = 0;
};

}  // namespace vcore
