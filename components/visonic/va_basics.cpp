#include "va_basics.h"

#include <cinttypes>
#include <ctime>

#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

namespace esphome::visonic {

static const char *const TAG = "visonic.core";

// 14 November 2023. A system clock that nothing has set reads 1970.
static constexpr int64_t WALL_CLOCK_SET_AFTER = 1700000000;

vcore::ms_t EspClock::now_ms() { return millis_64(); }

vcore::WallTime EspClock::wall() {
  vcore::WallTime out;
  const time_t now = ::time(nullptr);
  out.unix_s = static_cast<int64_t>(now);
  out.valid = out.unix_s > WALL_CLOCK_SET_AFTER;
  // fixm (review 2 F3): the offset of local time, from the time zone the `time:` component
  // set (TZ). The calendar fields of the local time, read as if they were UTC, less UTC.
  struct tm local {};
  if (out.valid && ::localtime_r(&now, &local) != nullptr) {
    const int y = local.tm_year + 1900 - (local.tm_mon < 2 ? 1 : 0);
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const int64_t yoe = y - era * 400;
    const int m = local.tm_mon + 1;
    const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + local.tm_mday - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const int64_t as_utc = (era * 146097 + doe - 719468) * 86400 + local.tm_hour * 3600 + local.tm_min * 60 + local.tm_sec;
    out.local_offset_s = static_cast<int32_t>(as_utc - out.unix_s);
  }
  return out;
}

uint32_t EspRandom::next_u32() { return random_uint32(); }

void EspLog::text(vcore::LogLevel level, const char *message) {
  switch (level) {
    case vcore::LogLevel::kError:
      ESP_LOGE(TAG, "%s", message);
      break;
    case vcore::LogLevel::kWarn:
      ESP_LOGW(TAG, "%s", message);
      break;
    case vcore::LogLevel::kInfo:
      ESP_LOGI(TAG, "%s", message);
      break;
    case vcore::LogLevel::kDebug:
      ESP_LOGD(TAG, "%s", message);
      break;
  }
}

void EspLog::number(vcore::LogLevel level, const char *what, int64_t value) {
  switch (level) {
    case vcore::LogLevel::kError:
      ESP_LOGE(TAG, "%s: %" PRId64, what, value);
      break;
    case vcore::LogLevel::kWarn:
      ESP_LOGW(TAG, "%s: %" PRId64, what, value);
      break;
    case vcore::LogLevel::kInfo:
      ESP_LOGI(TAG, "%s: %" PRId64, what, value);
      break;
    case vcore::LogLevel::kDebug:
      ESP_LOGD(TAG, "%s: %" PRId64, what, value);
      break;
  }
}

void EspLog::frame(vcore::LogLevel level, const char *what, const vcore::RedactedFrame &frame) {
  // Only the redactor's own text is printed. The buffer is static: the loop thread is the
  // only caller, and it is too large for that thread's stack.
  static char text[vcore::RedactedFrame::kMaxText];
  frame.render(text, sizeof(text));
  const unsigned size = static_cast<unsigned>(frame.frame_size());
  switch (level) {
    case vcore::LogLevel::kError:
      ESP_LOGE(TAG, "%s: frame of %u bytes [%s]", what, size, text);
      break;
    case vcore::LogLevel::kWarn:
      ESP_LOGW(TAG, "%s: frame of %u bytes [%s]", what, size, text);
      break;
    case vcore::LogLevel::kInfo:
      ESP_LOGI(TAG, "%s: frame of %u bytes [%s]", what, size, text);
      break;
    case vcore::LogLevel::kDebug:
      ESP_LOGD(TAG, "%s: frame of %u bytes [%s]", what, size, text);
      break;
  }
}

}  // namespace esphome::visonic
