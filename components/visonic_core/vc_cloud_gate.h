#pragma once
// Mirrors the reference tree's pl31 arbiter and session modules:
// the pure functions the cloud gates stand on. Which gate uses what: docs/design/safety-gates.md.
//
//   cloud_classify       G-C01 to G-C04: one allowlisted class, its fixed length, a checksum
//                        form the reader takes, and exactly one frame (the uplink's test)
//   cloud_line_single    the other half of G-C04 (ruling R-33, option D): the line's own
//                        reader, PanelReader, sees exactly this one frame. The cloud role
//                        must ask both; neither alone is the gate
//   b0_request_items,    what a cloud B0 read asks for, and the records of a panel B0 reply
//   b0_reply_records
//   cloud_is_reply       which panel frame answers a cloud request (G-C13, with the
//                        sensitive-index filter of vc_map)
//   f4_image_acks        the master's two image acknowledgements
//   canonical_panel_ack  the form of the panel's acknowledgement relayed to the cloud
//   class sets           never forwarded (G-C15), download traffic, no host ACK, ...
//   synth_ack, is_disconnect, parse_update_reply, backoff   the session's pure parts

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"
#include "vc_codec.h"
#include "vc_result.h"

namespace vcore {

enum class CloudKind : uint8_t { kNone, kRead, kArm, kWrite, kDownload };
enum class CloudRefusal : uint8_t { kAllowed, kNotFrame, kClass, kKind, kLength, kChecksum, kNotSingle };

struct CloudVerdict {
  CloudKind kind = CloudKind::kNone;
  CloudRefusal why = CloudRefusal::kNotFrame;
  char label[24] = "";  // "a2", "b0 01 35", "3e (download)", ...
  bool allowed() const { return why == CloudRefusal::kAllowed; }
};

CloudVerdict cloud_classify(ByteView payload);
// The uplink's single-frame test alone (arbiter is_single_frame).
bool cloud_uplink_single(ByteView payload);
// The line reader's single-frame test: fed to a fresh PanelReader, the payload (checksum in
// the standard form) comes out as exactly one frame of its own length, valid or unknown-valid.
bool cloud_line_single(ByteView payload);

enum class B0Shape : uint8_t { kNone, kIndexes, kTables, kSubs, kRange };
struct B0Items {
  B0Shape shape = B0Shape::kNone;
  uint16_t count = 0;
  uint16_t items[256] = {};  // rising order without repeats; for a range: table, first, last
  bool contains(uint16_t value) const;
};
B0Items b0_request_items(ByteView request);

// The record payloads of a B0 reply. False when the data holds no whole record.
// `payloads` holds up to `cap` views into `frame`; `count` is how many there are in all.
bool b0_reply_records(ByteView frame, ByteView *payloads, size_t cap, size_t *count);

bool cloud_is_reply(ByteView request, ByteView frame);

// F4 07 (image received) and F4 10 (send the next one), 13 bytes each.
void f4_image_acks(uint8_t zone_bcd, uint8_t uid, uint8_t image_id, uint8_t first[13], uint8_t second[13]);

// The panel's acknowledgement as it is relayed to the cloud: 0D 02 43 BA 0A for any five
// byte form, else 0D 02 FD 0A. False for a frame too short to be one.
bool canonical_panel_ack(ByteView frame, ByteView *out);

bool never_forward_class(uint8_t cls);     // G-C15
bool download_class(uint8_t cls);          // download traffic from the panel
bool no_host_ack_class(uint8_t cls);       // the classes a master does not acknowledge
bool download_request_class(uint8_t cls);  // download requests the cloud may send
bool no_reply_request_class(uint8_t cls);  // requests the panel answers with an ACK only

// The acknowledgement payload for a panel-style frame from the cloud: the PowerLink form for
// a class of 0x40 or above, else the plain one.
ByteView synth_ack(ByteView payload);
// The cloud's disconnect (AD 0A). AD 0B is an image request.
bool is_disconnect(ByteView payload);

// The update reply "status =4&ka_time =5&...": key and value pairs, spaces trimmed, a later
// key replacing an earlier one in place. Views point into `text`.
struct UpdatePair {
  ByteView key;
  ByteView value;
};
size_t parse_update_reply(ByteView text, UpdatePair *pairs, size_t cap);

// The session's redial backoff: back to the start only after a stable link that ended for a
// reason other than "no ACK" or "NAK".
int64_t backoff_base_ms(int64_t initial_ms, int64_t backoff_ms, const char *reason, bool stable);
int64_t backoff_next_ms(int64_t initial_ms, int64_t max_ms, int64_t backoff_ms, const char *reason, bool stable);

}  // namespace vcore
