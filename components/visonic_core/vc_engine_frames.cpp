// Mirrors the reference tree's panel_config/engine.py.
#include "vc_engine_frames.h"

#include "vc_codec.h"
#include "vc_panel_msg.h"

namespace vcore {

namespace {
constexpr uint8_t kDenied = 0x08;
constexpr uint8_t kRetry = 0x25;
constexpr uint8_t kExit = 0x0F;
constexpr uint8_t kInfo = 0x3C;
constexpr uint32_t kIdMask = 0x1FFF;

bool type_in(ByteView frame, uint8_t a, uint8_t b, uint8_t c) {
  const Result<uint8_t> type = msg_type(frame);
  return type.ok() && (type.value == a || type.value == b || type.value == c);
}
}  // namespace

bool engine_login_answer(ByteView frame) { return type_in(frame, kInfo, kDenied, kRetry); }

bool engine_session_over(ByteView frame) {
  return type_in(frame, kDenied, kRetry, kExit) || msg_is_busy(frame) || msg_is_normal_ack(frame);
}

bool engine_session_over_shared(ByteView frame) { return type_in(frame, kDenied, kRetry, kExit); }

EngineWhy engine_why(ByteView frame) {
  if (msg_is_busy(frame))
    return EngineWhy::kBusy;
  if (msg_is_normal_ack(frame))
    return EngineWhy::kIgnored;
  const Result<uint8_t> type = msg_type(frame);
  if (type.ok() && type.value == kRetry)
    return EngineWhy::kBlocked;
  if (type.ok() && type.value == kExit)
    return EngineWhy::kEnded;
  return EngineWhy::kOther;
}

Result<DeviceRecord> engine_describe(const PanelMap &map, MapKind kind, ByteView record) {
  if (record.size != 10)
    return Status::kBadArgument;
  DeviceRecord out;
  for (size_t i = 0; i < record.size; i++)
    out.present = out.present || record[i] != 0;
  const unsigned state = record[9] & 0x03u;
  out.enrolled = state == 1;
  out.pre_enrolled = state == 2;
  out.rf_class = record[5];
  const visonic_map::RfClass *cls = map.rf_class(kind, record[5]);
  if (cls != nullptr && cls->prefix <= 999) {
    out.has_prefix = true;
    ByteWriter p(reinterpret_cast<uint8_t *>(out.prefix), 3);
    p.decimal(cls->prefix, 3);
    out.prefix[3] = '\0';
    if (out.present) {
      const uint32_t low13 = (static_cast<uint32_t>(record[0]) | static_cast<uint32_t>(record[1]) << 8 |
                              static_cast<uint32_t>(record[2]) << 16 | static_cast<uint32_t>(record[3]) << 24) & kIdMask;
      ByteWriter w(reinterpret_cast<uint8_t *>(out.enrol_id), sizeof(out.enrol_id) - 1);
      w.text(out.prefix);
      w.put('-');
      w.decimal(low13, 4);
      out.enrol_id[w.size()] = '\0';
      out.has_enrol_id = true;
    }
  }
  return out;
}

}  // namespace vcore
