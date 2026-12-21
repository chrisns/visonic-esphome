// Derived from the visonic Home Assistant integration: the English event texts of
// custom_components/visonic/direct/language_decoder.py:96-150, and the PowerMaster device
// names of its lines 78-93. The texts are kept word for word: an automation tests them
// (ha-surface.md 8.1).
#include "vh_text.h"

#include <cstdio>

namespace esphome::visonic {

static const char *const EVENT_TEXT[152] = {
    "None", "Interior Alarm", "Perimeter Alarm", "Delay Alarm", "24h Silent Alarm",
    "24h Audible Alarm", "Tamper", "Control Panel Tamper", "Tamper Alarm", "Tamper Alarm",
    "Communication Loss", "Panic From Keyfob", "Panic From Control Panel", "Duress", "Confirm Alarm",
    "General Trouble", "General Trouble Restore", "Interior Restore", "Perimeter Restore", "Delay Restore",
    "24h Silent Restore", "24h Audible Restore", "Tamper Restore", "Control Panel Tamper Restore", "Tamper Restore",
    "Tamper Restore", "Communication Restore", "General Restore", "Cancel Alarm", "Trouble Restore",
    "Not used", "Recent Close", "Fire", "Fire Restore", "Not Active",
    "Emergency", "Remove User", "Disarm Latchkey", "Confirm Alarm Emergency", "Supervision (Inactive)",
    "Supervision Restore (Active)", "Low Battery", "Low Battery Restore", "AC Fail", "AC Restore",
    "Control Panel Low Battery", "Control Panel Low Battery Restore", "RF Jamming", "RF Jamming Restore", "Communications Failure",
    "Communications Restore", "Telephone Line Failure", "Telephone Line Restore", "Auto Test", "Fuse Failure",
    "Fuse Restore", "Keyfob Low Battery", "Keyfob Low Battery Restore", "Engineer Reset", "Battery Disconnect",
    "1-Way Keypad Low Battery", "1-Way Keypad Low Battery Restore", "1-Way Keypad Inactive", "1-Way Keypad Restore Active", "Low Battery Ack",
    "Clean Me", "Fire Trouble", "Low Battery", "Battery Restore", "AC Fail",
    "AC Restore", "Supervision (Inactive)", "Supervision Restore (Active)", "Gas Alert", "Gas Alert Restore",
    "Gas Trouble", "Gas Trouble Restore", "Flood Alert", "Flood Alert Restore", "X-10 Trouble",
    "X-10 Trouble Restore", "Armed Home", "Armed Away", "Quick Armed Home", "Quick Armed Away",
    "Disarmed", "Fail To Auto-Arm", "Enter To Test Mode", "Exit From Test Mode", "Force Arm",
    "Auto Arm", "Instant Arm", "Bypass", "Fail To Arm", "Door Open",
    "Communication Established By Control Panel", "System Reset", "Installer Programming", "Wrong Password", "Not Sys Event",
    "Not Sys Event", "Extreme Hot Alert", "Extreme Hot Alert Restore", "Freeze Alert", "Freeze Alert Restore",
    "Human Cold Alert", "Human Cold Alert Restore", "Human Hot Alert", "Human Hot Alert Restore", "Temperature Sensor Trouble",
    "Temperature Sensor Trouble Restore", "PIR Mask", "PIR Mask Restore", "Repeater low battery", "Repeater low battery restore",
    "Repeater inactive", "Repeater inactive restore", "Repeater tamper", "Repeater tamper restore", "Siren test end",
    "Devices test end", "One way comm. trouble", "One way comm. trouble restore", "Sensor outdoor alarm", "Sensor outdoor restore",
    "Guard sensor alarmed", "Guard sensor alarmed restore", "Date time change", "System shutdown", "System power up",
    "Missed Reminder", "Pendant test fail", "Basic KP inactive", "Basic KP inactive restore", "Basic KP tamper",
    "Basic KP tamper Restore", "Heat", "Heat restore", "LE Heat Trouble", "CO alarm",
    "CO alarm restore", "CO trouble", "CO trouble restore", "Exit Installer", "Enter Installer",
    "Self test trouble", "Self test restore", "Confirm panic event", "", "Soak test fail",
    "Fire Soak test fail", "Gas Soak test fail",
};

const char *event_text(unsigned code) {
  if (code >= 152 || EVENT_TEXT[code][0] == '\0')
    return "Unknown";
  return EVENT_TEXT[code];
}

// The class of each event, for the `category` and `restore` fields of
// esphome.visonic_panel_event and for the alarm cause. The alarm classes (alarm to
// temperature, not restore) are exactly the 29 event names a typical "alarm siren
// triggered" automation for the old integration treats as an alarm cause.
namespace {
struct ClassRun {
  EventClass cls;
  bool restore;
  uint8_t codes[20];  // 0 ends the list (code 0, "None", is never listed)
};
constexpr ClassRun CLASS_RUNS[] = {
    {EventClass::kAlarm, false, {1, 2, 3, 4, 5, 13, 14, 123, 125}},
    {EventClass::kAlarm, true, {17, 18, 19, 20, 21, 27, 124, 126}},
    {EventClass::kTamper, false, {6, 7, 8, 9, 111, 117, 134}},
    {EventClass::kTamper, true, {22, 23, 24, 25, 112, 118, 135}},
    {EventClass::kPanic, false, {11, 12, 147}},
    {EventClass::kFire, false, {32, 136}},
    {EventClass::kFire, true, {33, 137}},
    {EventClass::kEmergency, false, {35, 38}},
    {EventClass::kGas, false, {73, 139}},
    {EventClass::kGas, true, {74, 140}},
    {EventClass::kFlood, false, {77}},
    {EventClass::kFlood, true, {78}},
    {EventClass::kTemperature, false, {101, 103, 105, 107}},
    {EventClass::kTemperature, true, {102, 104, 106, 108}},
    {EventClass::kCancel, false, {28}},
    {EventClass::kArm, false, {81, 82, 83, 84, 89, 90, 91}},
    {EventClass::kDisarm, false, {37, 85}},
    {EventClass::kBattery, false, {41, 45, 56, 59, 60, 67, 113}},
    {EventClass::kBattery, true, {42, 46, 57, 61, 68, 114}},
    {EventClass::kPower, false, {43, 54, 69}},
    {EventClass::kPower, true, {44, 55, 70}},
    {EventClass::kJamming, false, {47}},
    {EventClass::kJamming, true, {48}},
    {EventClass::kComms, false, {10, 49, 51, 121}},
    {EventClass::kComms, true, {26, 50, 52, 122}},
    {EventClass::kTrouble, false, {15, 39, 62, 66, 71, 75, 79, 86, 93, 109, 115, 131, 132, 138, 141, 145, 149, 150, 151}},
    {EventClass::kTrouble, true, {16, 29, 40, 63, 72, 76, 80, 110, 116, 133, 142, 146}},
};
}  // namespace

EventClassOf event_class(unsigned code) {
  if (code != 0) {
    for (const ClassRun &run : CLASS_RUNS) {
      for (const uint8_t listed : run.codes) {
        if (listed == 0)
          break;
        if (listed == code)
          return EventClassOf{run.cls, run.restore};
      }
    }
  }
  return EventClassOf{EventClass::kSystem, false};
}

const char *event_class_text(EventClass cls) {
  switch (cls) {
    case EventClass::kAlarm:
      return "alarm";
    case EventClass::kTamper:
      return "tamper";
    case EventClass::kPanic:
      return "panic";
    case EventClass::kFire:
      return "fire";
    case EventClass::kEmergency:
      return "emergency";
    case EventClass::kGas:
      return "gas";
    case EventClass::kFlood:
      return "flood";
    case EventClass::kTemperature:
      return "temperature";
    case EventClass::kCancel:
      return "cancel";
    case EventClass::kArm:
      return "arm";
    case EventClass::kDisarm:
      return "disarm";
    case EventClass::kBattery:
      return "battery";
    case EventClass::kPower:
      return "power";
    case EventClass::kJamming:
      return "jamming";
    case EventClass::kComms:
      return "comms";
    case EventClass::kTrouble:
      return "trouble";
    case EventClass::kSystem:
      return "system";
  }
  return "system";
}

bool event_is_alarm_cause(unsigned code) {
  const EventClassOf c = event_class(code);
  if (c.restore)
    return false;
  switch (c.cls) {
    case EventClass::kAlarm:
    case EventClass::kTamper:
    case EventClass::kPanic:
    case EventClass::kFire:
    case EventClass::kEmergency:
    case EventClass::kGas:
    case EventClass::kFlood:
    case EventClass::kTemperature:
      return true;
    case EventClass::kSystem:
    case EventClass::kCancel:
    case EventClass::kArm:
    case EventClass::kDisarm:
    case EventClass::kBattery:
    case EventClass::kPower:
    case EventClass::kJamming:
    case EventClass::kComms:
    case EventClass::kTrouble:
      return false;
  }
  return false;
}

// PowerMaster device numbering of the event source: name, first number, count. Index 0
// is the system, then 64 zones, 32 keyfobs, 48 users and so on.
struct DeviceRun {
  const char *name;
  uint8_t count;  // 0: one device with no number
};
static const DeviceRun DEVICE_RUNS[] = {
    {"System", 0}, {"Zone", 64}, {"Fob", 32}, {"User", 48}, {"Pad", 32}, {"Sir", 8}, {"2Pad", 4},
    {"Switch", 15}, {"PGM", 0}, {"P-LINK", 0}, {"PTag", 32}, {"Rptr", 8}, {"Unknown", 0},
};

size_t device_name(unsigned code, char *out, size_t cap, unsigned *zone) {
  if (zone != nullptr)
    *zone = 0;
  unsigned first = 0;
  for (const DeviceRun &run : DEVICE_RUNS) {
    const unsigned span = run.count == 0 ? 1U : run.count;
    if (code < first + span) {
      int made = 0;
      if (run.count == 0) {
        made = std::snprintf(out, cap, "%s", run.name);
      } else {
        const unsigned number = code - first + 1;
        made = std::snprintf(out, cap, "%s %02u", run.name, number);
        if (zone != nullptr && first == 1)
          *zone = number;
      }
      return made > 0 ? static_cast<size_t>(made) : 0;
    }
    first += span;
  }
  const int made = std::snprintf(out, cap, "Unknown");
  return made > 0 ? static_cast<size_t>(made) : 0;
}

}  // namespace esphome::visonic
