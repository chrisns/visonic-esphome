#include "hm_accessory.h"

#include <cstdio>
#include <cstring>

namespace vhome {

namespace {

constexpr uint8_t PR = kRead, PE = kRead | kNotify, PWE = kRead | kWrite | kNotify;

#define INFO_CHARS \
  {2, "14", Format::kBool, kWrite, Field::kIdentify, nullptr}, {3, "20", Format::kString, PR, Field::kMaker, nullptr}, \
      {4, "21", Format::kString, PR, Field::kModel, nullptr}, {5, "23", Format::kString, PR, Field::kName, nullptr}, \
      {6, "30", Format::kString, PR, Field::kSerial, nullptr}, {7, "52", Format::kString, PR, Field::kFirmware, nullptr}

const CharDef kInfoChars[] = {INFO_CHARS};
const ServiceDef kInfo = {1, "3E", kInfoChars, 6, false, false};

const CharDef kProtocolChars[] = {{9, "37", Format::kString, PR, Field::kVersion, nullptr}};
const ServiceDef kProtocol = {8, "A2", kProtocolChars, 1, false, false};

// No night mode: the panel has none. "Off" is always a valid target, or Home could not show it.
const CharDef kSystemChars[] = {
    {11, "66", Format::kUint8, PE, Field::kSystemCurrent, "\"minValue\":0,\"maxValue\":4,\"minStep\":1,\"valid-values\":[0,1,3,4]"},
    {12, "67", Format::kUint8, PWE, Field::kSystemTarget, "\"minValue\":0,\"maxValue\":3,\"minStep\":1,\"valid-values\":[0,1,3]"},
    {13, "77", Format::kUint8, PE, Field::kFault, "\"minValue\":0,\"maxValue\":1,\"minStep\":1"},
    {14, "23", Format::kString, PR, Field::kName, nullptr},
};
const ServiceDef kSystem = {10, "7E", kSystemChars, 4, true, false};

#define RANGE01 "\"minValue\":0,\"maxValue\":1,\"minStep\":1"
#define SENSOR_CHARS \
  {12, "75", Format::kBool, PE, Field::kActive, nullptr}, {13, "77", Format::kUint8, PE, Field::kFault, RANGE01}, \
      {14, "7A", Format::kUint8, PE, Field::kTamper, RANGE01}, {15, "79", Format::kUint8, PE, Field::kBattery, RANGE01}, \
      {16, "23", Format::kString, PR, Field::kName, nullptr}

const CharDef kContactChars[] = {{11, "6A", Format::kUint8, PE, Field::kState, RANGE01}, SENSOR_CHARS};
const CharDef kMotionChars[] = {{11, "22", Format::kBool, PE, Field::kState, nullptr}, SENSOR_CHARS};
const CharDef kSmokeChars[] = {{11, "76", Format::kUint8, PE, Field::kState, RANGE01}, SENSOR_CHARS};
const CharDef kLeakChars[] = {{11, "70", Format::kUint8, PE, Field::kState, RANGE01}, SENSOR_CHARS};
const CharDef kGasChars[] = {{11, "69", Format::kUint8, PE, Field::kState, RANGE01}, SENSOR_CHARS};
// One service iid for each type: a slot whose sensor is replaced by another type is new to Home.
const ServiceDef kContact = {10, "80", kContactChars, 6, true, false};
const ServiceDef kMotion = {10, "85", kMotionChars, 6, true, false};
const ServiceDef kSmoke = {10, "87", kSmokeChars, 6, true, false};
const ServiceDef kLeak = {10, "83", kLeakChars, 6, true, false};
const ServiceDef kGas = {10, "7F", kGasChars, 6, true, false};

const CharDef kBypassChars[] = {{21, "25", Format::kBool, PWE, Field::kBypass, nullptr},
                                {22, "23", Format::kString, PR, Field::kBypassName, nullptr}};
const ServiceDef kBypass = {20, "49", kBypassChars, 2, false, false};
const CharDef kCaptureChars[] = {{31, "25", Format::kBool, PWE, Field::kCapture, nullptr},
                                 {32, "23", Format::kString, PR, Field::kCaptureName, nullptr}};
const ServiceDef kCapture = {30, "49", kCaptureChars, 2, false, false};

const CharDef kCameraChars[] = {
    {41, "114", Format::kTlv, PR, Field::kVideoConfig, nullptr},
    {42, "115", Format::kTlv, PR, Field::kAudioConfig, nullptr},
    {43, "116", Format::kTlv, PR, Field::kRtpConfig, nullptr},
    {44, "117", Format::kTlv, kRead | kWrite, Field::kSelected, nullptr},
    {45, "118", Format::kTlv, kRead | kWrite, Field::kEndpoints, nullptr},
    {46, "120", Format::kTlv, PE, Field::kStreaming, nullptr},
    {47, "B0", Format::kUint8, PWE, Field::kCameraOn, RANGE01},
};
const ServiceDef kCamera = {40, "110", kCameraChars, 7, false, false};

// Apple Home asked for no picture until this, more sizes and an answer read on its own came in
// together (docs/apple-home.md). Which one it needs is not known. No sound is ever sent.
const CharDef kMicChars[] = {{51, "11A", Format::kBool, PWE, Field::kMute, nullptr}};
const ServiceDef kMic = {50, "112", kMicChars, 1, false, false};

const ServiceDef *sensor_service(HomeSensor sensor) {
  switch (sensor) {
    case HomeSensor::kContact: return &kContact;
    case HomeSensor::kMotion: return &kMotion;
    case HomeSensor::kSmoke: return &kSmoke;
    case HomeSensor::kLeak: return &kLeak;
    case HomeSensor::kCarbonMonoxide: return &kGas;
    case HomeSensor::kNone: break;
  }
  return nullptr;
}

const HomeZone &zone_of(const HomeState &state, size_t index) { return state.zones[index - 2]; }

}  // namespace

bool accessory_exists(const HomeState &state, size_t index) {
  return index < 2 || (index < kAccessories && zone_of(state, index).sensor != HomeSensor::kNone);
}

uint16_t accessory_aid(size_t index) { return static_cast<uint16_t>(index < 2 ? index + 1 : index - 1 + kZoneAid); }

int accessory_index(const HomeState &state, uint32_t aid) {
  size_t index = kAccessories;
  if (aid == kBridgeAid || aid == kAlarmAid)
    index = aid - 1;
  else if (aid > kZoneAid && aid <= kZoneAid + kHomeZones)
    index = aid - kZoneAid + 1;
  return accessory_exists(state, index) ? static_cast<int>(index) : -1;
}

size_t accessory_services(const HomeState &state, size_t index, const ServiceDef *out[kServices]) {
  size_t n = 0;
  if (!accessory_exists(state, index))
    return 0;
  out[n++] = &kInfo;
  if (index == 0) {
    out[n++] = &kProtocol;
  } else if (index == 1) {
    out[n++] = &kSystem;
  } else {
    const HomeZone &zone = zone_of(state, index);
    out[n++] = sensor_service(zone.sensor);
    if (state.can_bypass)
      out[n++] = &kBypass;
    if (zone.camera) {
      if (state.can_capture)
        out[n++] = &kCapture;
      out[n++] = &kCamera;
      out[n++] = &kMic;
    }
  }
  return n;
}

template<typename Match> static const CharDef *search(const HomeState &state, size_t index, Match match) {
  const ServiceDef *services[kServices];
  const size_t n = accessory_services(state, index, services);
  for (size_t s = 0; s < n; s++) {
    for (size_t c = 0; c < services[s]->count; c++) {
      if (match(services[s]->chars[c]))
        return &services[s]->chars[c];
    }
  }
  return nullptr;
}

const CharDef *find_char(const HomeState &state, size_t index, uint32_t iid) {
  return search(state, index, [iid](const CharDef &def) { return def.iid == iid; });
}

const CharDef *find_field(const HomeState &state, size_t index, Field field) {
  return search(state, index, [field](const CharDef &def) { return def.field == field; });
}

static int mode_number(HomeMode mode) {
  switch (mode) {
    case HomeMode::kStay: return 0;
    case HomeMode::kAway: return 1;
    case HomeMode::kTriggered: return 4;
    case HomeMode::kDisarmed:
    case HomeMode::kUnknown: break;
  }
  return 3;
}

int field_value(const HomeState &state, size_t index, Field field) {
  if (field == Field::kSystemCurrent)
    return mode_number(state.mode);
  if (field == Field::kSystemTarget)
    return mode_number(state.target) == 4 ? 3 : mode_number(state.target);
  if (index < 2)
    return field == Field::kFault ? (state.fault || !state.link ? 1 : 0) : 0;
  const HomeZone &zone = zone_of(state, index);
  switch (field) {
    case Field::kState: return zone.on ? 1 : 0;
    case Field::kActive: return zone.active && state.link ? 1 : 0;
    case Field::kFault: return zone.fault || !state.link ? 1 : 0;
    case Field::kTamper: return zone.tamper ? 1 : 0;
    case Field::kBattery: return zone.battery_low ? 1 : 0;
    case Field::kBypass: return zone.bypassed ? 1 : 0;
    case Field::kCameraOn:
    case Field::kMute: return 1;
    default: return 0;
  }
}

bool field_readable(const HomeState &state, size_t index, Field field) {
  switch (field) {
    case Field::kSystemCurrent:
    case Field::kSystemTarget: return state.link && state.mode != HomeMode::kUnknown;
    case Field::kState:
    case Field::kBypass: return state.link && (index < 2 || zone_of(state, index).known);
    default: return true;
  }
}

void write_value(JsonWriter &json, const HomeState &state, const AccessoryInfo &info, size_t index, const CharDef &def) {
  char text[56];
  switch (def.field) {
    case Field::kMaker: json.str(index == 0 ? "visonic-esphome" : "Visonic"); return;
    case Field::kModel: {
      static const char *const KINDS[] = {"Zone", "Contact", "Motion", "Smoke", "Leak", "Gas"};
      json.str(index < 2 ? info.model : (zone_of(state, index).camera ? "Camera motion" : KINDS[static_cast<size_t>(zone_of(state, index).sensor)]));
      return;
    }
    case Field::kName: json.str(index == 0 ? info.name : (index == 1 ? "Alarm" : zone_of(state, index).name)); return;
    case Field::kSerial:
      if (index == 0) {
        json.str(info.serial);
      } else {
        std::snprintf(text, sizeof(text), index == 1 ? "%s-alarm" : "%s-%02u", info.serial, static_cast<unsigned>(index - 1));
        json.str(text);
      }
      return;
    case Field::kFirmware: json.str(info.firmware); return;
    case Field::kVersion: json.str("1.1.0"); return;
    case Field::kBypassName: json.str("Bypass"); return;
    case Field::kCaptureName: json.str("Take picture"); return;
    default: break;
  }
  if (def.format == Format::kBool) {
    json.boolean(field_value(state, index, def.field) != 0);
  } else if (def.format == Format::kUint8) {
    json.num(field_value(state, index, def.field));
  } else {
    json.str("");  // TLV values come from the camera, through the server
  }
}

void write_meta(JsonWriter &json, const CharDef &def, bool type, bool perms, bool meta) {
  static const char *const FORMATS[] = {"bool", "uint8", "string", "tlv8"};
  if (type)
    json.kv("type", def.type);
  if (perms) {
    json.key("perms");
    json.begin_array();
    if ((def.perms & kRead) != 0)
      json.str("pr");
    if ((def.perms & kWrite) != 0)
      json.str("pw");
    if ((def.perms & kNotify) != 0)
      json.str("ev");
    if ((def.perms & kWriteResponse) != 0)
      json.str("wr");
    json.end_array();
  }
  if (meta) {
    json.kv("format", FORMATS[static_cast<size_t>(def.format)]);
    if (def.extra != nullptr) {
      json.raw(",");
      json.raw(def.extra);
    }
  }
}

void write_accessories(JsonWriter &json, const HomeState &state, const AccessoryInfo &info, TlvValues &tlvs) {
  json.begin_object();
  json.key("accessories");
  json.begin_array();
  for (size_t index = 0; index < kAccessories; index++) {
    const ServiceDef *services[kServices];
    const size_t n = accessory_services(state, index, services);
    if (n == 0)
      continue;
    json.begin_object();
    json.kn("aid", accessory_aid(index));
    json.key("services");
    json.begin_array();
    for (size_t s = 0; s < n; s++) {
      json.begin_object();
      json.kn("iid", services[s]->iid);
      json.kv("type", services[s]->type);
      if (services[s]->primary)
        json.kb("primary", true);
      if (services[s]->hidden)
        json.kb("hidden", true);
      json.key("characteristics");
      json.begin_array();
      for (size_t c = 0; c < services[s]->count; c++) {
        const CharDef &def = services[s]->chars[c];
        json.begin_object();
        json.kn("iid", def.iid);
        write_meta(json, def, true, true, true);
        if ((def.perms & kRead) != 0) {
          json.key("value");
          if (def.format == Format::kTlv) {
            json.str(tlvs.tlv_value(index, def.field));
          } else {
            write_value(json, state, info, index, def);
          }
        }
        json.end_object();
      }
      json.end_array();
      json.end_object();
    }
    json.end_array();
    json.end_object();
  }
  json.end_array();
  json.end_object();
}

uint32_t accessories_shape(const HomeState &state) {
  uint32_t hash = 2166136261U;
  auto mix = [&hash](uint32_t v) { hash = (hash ^ v) * 16777619U; };
  mix(2);  // the version of the tables above: raise it when they change
  mix(state.can_bypass ? 1 : 0);
  mix(state.can_capture ? 1 : 0);
  for (const HomeZone &zone : state.zones) {
    mix(static_cast<uint32_t>(zone.sensor));
    mix(zone.camera ? 1 : 0);
  }
  return hash == 0 ? 1 : hash;
}

}  // namespace vhome
