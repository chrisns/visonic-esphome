#pragma once
// The accessory list: a bridge, the alarm as a security system, and one accessory for each
// zone. Ids come from the zone number, never from the order, so that a zone which comes or
// goes leaves every other accessory (its name, room and automations in Home) alone.
//
//   aid 1        the bridge
//   aid 2        the alarm
//   aid 100 + n  zone n
//
// The iids are fixed for each kind of accessory and are never used again for another thing.

#include <cstddef>
#include <cstdint>

#include "hm_home.h"
#include "hm_json.h"

namespace vhome {

// A value that may change, one bit each in a connection's list of what it wants to hear.
enum class Field : uint8_t {
  kSystemCurrent = 0, kSystemTarget, kState, kActive, kFault, kTamper, kBattery, kBypass, kCapture, kStreaming, kCameraOn, kMute,
  kCount,
  // Fixed values, and those that need more than a number.
  kIdentify, kMaker, kModel, kName, kSerial, kFirmware, kVersion, kVideoConfig, kAudioConfig, kRtpConfig, kSelected,
  kEndpoints, kBypassName, kCaptureName, kNone,
};
inline constexpr size_t kFields = static_cast<size_t>(Field::kCount);
inline constexpr size_t kAccessories = kHomeZones + 2;
inline constexpr uint16_t kBridgeAid = 1, kAlarmAid = 2, kZoneAid = 100;

struct AccessoryInfo {
  const char *name;      // the bridge and the alarm
  const char *model;
  const char *serial;
  const char *firmware;  // "1.2.3"
};

enum Perm : uint8_t { kRead = 1, kWrite = 2, kNotify = 4, kWriteResponse = 8 };
enum class Format : uint8_t { kBool = 0, kUint8, kString, kTlv };

struct CharDef {
  uint16_t iid;
  const char *type;
  Format format;
  uint8_t perms;
  Field field;
  const char *extra;  // more JSON members, or null
};
struct ServiceDef {
  uint16_t iid;
  const char *type;
  const CharDef *chars;
  uint8_t count;
  bool primary;
  bool hidden;
};

// 0 for the bridge, 1 for the alarm, then the zones. -1: no such accessory now.
int accessory_index(const HomeState &state, uint32_t aid);
uint16_t accessory_aid(size_t index);
bool accessory_exists(const HomeState &state, size_t index);
// The services of an accessory. Returns how many (at most kServices).
inline constexpr size_t kServices = 7;
size_t accessory_services(const HomeState &state, size_t index, const ServiceDef *out[kServices]);
const CharDef *find_char(const HomeState &state, size_t index, uint32_t iid);
const CharDef *find_field(const HomeState &state, size_t index, Field field);

// The number of a field that may change.
int field_value(const HomeState &state, size_t index, Field field);
// False: the panel is not heard, so there is no answer to give (Home shows "No Response").
bool field_readable(const HomeState &state, size_t index, Field field);
void write_value(JsonWriter &json, const HomeState &state, const AccessoryInfo &info, size_t index, const CharDef &def);
void write_meta(JsonWriter &json, const CharDef &def, bool type, bool perms, bool meta);
// The whole of GET /accessories.
// The base64 values of the camera's formats. An iPhone takes them from the accessory list and
// never asks again: left blank there, it neither shows a picture nor opens the stream.
class TlvValues {
 public:
  virtual const char *tlv_value(size_t index, Field field) = 0;

 protected:
  ~TlvValues() = default;
};
void write_accessories(JsonWriter &json, const HomeState &state, const AccessoryInfo &info, TlvValues &tlvs);
// A number that changes when the list does, other than by the names. Never 0.
uint32_t accessories_shape(const HomeState &state);

}  // namespace vhome
