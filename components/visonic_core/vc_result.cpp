#include "vc_result.h"

namespace vcore {

const char *status_name(Status status) {
  switch (status) {
    case Status::kOk:
      return "ok";
    case Status::kTimeout:
      return "timeout";
    case Status::kCancelled:
      return "cancelled";
    case Status::kNoMemory:
      return "no-memory";
    case Status::kQueueFull:
      return "queue-full";
    case Status::kOverflow:
      return "overflow";
    case Status::kBadArgument:
      return "bad-argument";
    case Status::kBusy:
      return "busy";
    case Status::kLinkDown:
      return "link-down";
    case Status::kRefused:
      return "refused";
    case Status::kBlank:
      return "blank";
    case Status::kCorrupt:
      return "corrupt";
    case Status::kOldVersion:
      return "old-version";
    case Status::kFailed:
      return "failed";
    case Status::kNoMap:
      return "no-map";
    case Status::kNotFound:
      return "not-found";
    case Status::kSecret:
      return "secret";
    case Status::kDeviceRecord:
      return "device-record";
    case Status::kBadValue:
      return "bad-value";
    case Status::kNotSupported:
      return "not-supported";
    case Status::kMalformed:
      return "malformed";
    case Status::kNoDecrypt:
      return "no-decrypt";
  }
  return "?";
}

}  // namespace vcore
