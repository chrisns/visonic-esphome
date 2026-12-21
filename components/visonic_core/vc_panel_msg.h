#pragma once
// Mirrors the reference tree's panel_config/frames.py.
//
// Panel messages as the settings side builds and reads them:
//
//     0D <type> <body...> [43] <checksum> 0A
//
//   * 43 is there when the type is A0 or above. The panel's normal acknowledgement
//     0D 02 43 BA 0A carries it as well, so a type up to 1F may have it too.
//   * The checksum is the end-around-carry form (panel_checksum_carry) over every byte after
//     0D up to and including the 43. With the 43 the panel also sends that value plus one.
//   * The body: none for a type up to 1F; f1 f2 len data[len] for 3B, 3D, 3F and B0;
//     ten bytes for every other type.
//
// 0D and 0A are ordinary values inside a body. Nothing here splits a stream on them.
//
// Builders write into the caller's buffer and refuse, with kBadArgument, every input the
// reference refuses with ValueError. Integer inputs are taken wide on purpose: a value that
// does not fit the field is a refusal, never a silent truncation. Parsers return views into
// the frame they were given.
//
// The download code `dc` is the two-byte build secret. It never appears in a Status or a log.

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"
#include "vc_codec.h"
#include "vc_result.h"

namespace vcore {

inline constexpr uint8_t kMsgAck = 0x02;
inline constexpr uint8_t kMsgB0 = 0xB0;
inline constexpr uint8_t kMsgTrailer = 0x43;
inline constexpr uint8_t kB0Request = 0x01;
inline constexpr uint8_t kB0Reply = 0x03;
inline constexpr uint8_t kB0Write = 0x00;
inline constexpr uint8_t kB0Delete = 0x04;
inline constexpr uint8_t kB0Busy = 0x06;
inline constexpr uint8_t kB0Device = 0x25;
inline constexpr uint8_t kB0Settings = 0x35;
inline constexpr uint8_t kB0Table = 0x42;
// The most memory bytes in one read or write.
inline constexpr size_t kMsgMaxBlock = 0xB0;
// The longest frame the type rules allow: 0D, type, f1 f2 len, 255 bytes, 43, checksum, 0A.
inline constexpr size_t kMsgMaxFrame = 2 + 3 + 0xFF + 3;

// ---------------------------------------------------------------------------- building

Result<size_t> msg_build(int64_t type, ByteView body, uint8_t *out, size_t cap);
Result<size_t> msg_build_b0(int64_t f1, int64_t cmd, ByteView data, uint8_t *out, size_t cap);
// Panel memory: read n bytes at addr (reply 3F), write data at addr (in a session only).
Result<size_t> msg_read_req(int64_t addr, int64_t count, uint8_t *out, size_t cap);
Result<size_t> msg_write_req(int64_t addr, ByteView data, uint8_t *out, size_t cap);
// Settings by index and by table, no session needed (reply B0 03 35 or B0 03 42).
Result<size_t> msg_index_read_req(int64_t index, uint8_t *out, size_t cap);
Result<size_t> msg_table_read_req(int64_t table, int64_t first, int64_t last, uint8_t *out, size_t cap);
// Writes. Each carries the download code.
Result<size_t> msg_index_write_req(ByteView dc, int64_t index, ByteView value, uint8_t *out, size_t cap);
Result<size_t> msg_table_write_req(ByteView dc, int64_t table, int64_t element, ByteView value, uint8_t *out, size_t cap);
// Devices: zone and number are 1-based; the wire carries them 0-based.
Result<size_t> msg_enrol_req(ByteView dc, const char *prefix3, const char *id4, int64_t zone, uint8_t *out, size_t cap);
Result<size_t> msg_delete_req(ByteView dc, int64_t devtype, int64_t number, uint8_t *out, size_t cap);
Result<size_t> msg_partition_req(ByteView dc, int64_t table, int64_t number, int64_t mask, uint8_t *out, size_t cap);

// ---------------------------------------------------------------------------- reading

// The settings side's frame test, at the 0D at buf[0]: the frame's length when a whole valid
// frame is there, 0 when more bytes are needed to say, -1 when this 0D starts no frame.
long msg_scan(ByteView buf);
// Exactly one whole frame with a correct checksum.
bool msg_is_valid(ByteView frame);

// The type byte. kMalformed when the frame is shorter than two bytes.
Result<uint8_t> msg_type(ByteView frame);
bool msg_is_ack(ByteView frame);          // any acknowledgement (type 02)
bool msg_is_session_ack(ByteView frame);  // exactly 0D 02 FD 0A, the panel's answer in a session
bool msg_is_normal_ack(ByteView frame);   // 0D 02 43 xx 0A, the answer outside a session
bool msg_is_busy(ByteView frame);         // B0 03 06: busy, try again later

struct MemBlock {  // a 3F (or 3D) frame: address and data
  uint16_t addr;
  ByteView data;
};
Result<MemBlock> msg_parse_3f(ByteView frame);

struct PanelInfo {  // a 3C frame
  uint8_t panel_type;
  uint8_t revision;
};
Result<PanelInfo> msg_parse_3c(ByteView frame);

struct B0Message {  // f1, the sub-command and what the length byte covers
  uint8_t f1;
  uint8_t cmd;
  ByteView data;
};
Result<B0Message> msg_parse_b0(ByteView frame);

// The records of B0 reply data: [r0][type][sub][len][payload]... then one counter byte.
// The walk stops at the first place that cannot hold a whole record. No recursion, no copy.
struct B0Record {
  uint8_t r0;
  uint8_t type;
  uint8_t sub;
  ByteView payload;
};
class B0RecordWalker {
 public:
  explicit B0RecordWalker(ByteView data) : data_(data) {}
  bool next(B0Record *out);

 private:
  ByteView data_;
  size_t pos_ = 0;
};

struct IndexReply {  // B0 03 35: one setting read by index
  uint16_t index;
  uint8_t dtype;
  ByteView values;
};
// kNotFound for any frame that is not such a reply, so it also works as a filter.
Result<IndexReply> msg_parse_index_reply(ByteView frame);

struct TableReply {  // B0 03 42: `count` elements of `bits` bits from `first`
  uint16_t table;
  uint16_t total;
  uint16_t bits;
  uint8_t dtype;
  uint16_t first;
  uint16_t count;
  ByteView values;
};
Result<TableReply> msg_parse_table_reply(ByteView frame);

// The frame has the length its type demands (the checksum is not looked at).
bool msg_structure_ok(ByteView frame);

}  // namespace vcore
