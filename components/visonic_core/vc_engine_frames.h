#pragma once
// Mirrors the reference tree's panel_config/engine.py: the frame
// tests the config engine uses inside a session, and what a device record says.
//
// The config engine itself is Phase 5. These parts are pure and are ported with the codecs.

#include <cstddef>
#include <cstdint>

#include "vc_bytes.h"
#include "vc_map.h"

namespace vcore {

// The panel's answer to a login: panel info (3C), access denied (08) or download blocked (25).
bool engine_login_answer(ByteView frame);
// A frame that ends an attempt inside a session without being its reply: denied, blocked,
// session over (0F), busy (B0 03 06), or the normal-mode ACK (the panel was not in a session).
bool engine_session_over(ByteView frame);
// The same on a line shared with other masters: only denied, blocked and session over.
bool engine_session_over_shared(ByteView frame);

enum class EngineWhy : uint8_t { kBusy, kIgnored, kBlocked, kEnded, kOther };
EngineWhy engine_why(ByteView frame);

// A 10 byte device record. `enrol_id` is "ppp-nnnn": the class's prefix and the low 13 bits
// of the radio id in four digits. Only when the record is present and the class has a prefix.
struct DeviceRecord {
  bool present = false;
  bool enrolled = false;
  bool pre_enrolled = false;
  uint8_t rf_class = 0;
  bool has_prefix = false;
  char prefix[4] = "";
  bool has_enrol_id = false;
  char enrol_id[12] = "";
};
// kBadArgument when the record is not 10 bytes.
Result<DeviceRecord> engine_describe(const PanelMap &map, MapKind kind, ByteView record);

}  // namespace vcore
