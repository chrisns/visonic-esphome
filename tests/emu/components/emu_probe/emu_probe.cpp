#include "emu_probe.h"

#include <cinttypes>

#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <sys/time.h>

#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace esphome::emu_probe {

static const char *const TAG = "emu_probe";
static constexpr UBaseType_t MAX_TASKS = 32;

void EmuProbe::setup() {
  this->last_us_ = static_cast<uint32_t>(esp_timer_get_time());
  if (this->wall_clock_s_ != 0) {
    timeval now{};
    now.tv_sec = static_cast<time_t>(this->wall_clock_s_);
    settimeofday(&now, nullptr);
    ESP_LOGI(TAG, "wall clock set to %" PRIu32 " (the image has no time source)", this->wall_clock_s_);
  }
}

void EmuProbe::loop() {
  const uint32_t now_us = static_cast<uint32_t>(esp_timer_get_time());
  const uint32_t gap = now_us - this->last_us_;
  this->last_us_ = now_us;
  this->passes_++;
  if (this->passes_ > 1) {
    if (gap > this->max_gap_us_)
      this->max_gap_us_ = gap;
    if (now_us / 1000 >= this->settle_ms_ && gap > this->max_gap_settled_us_)
      this->max_gap_settled_us_ = gap;
  }
  const uint32_t now_ms = now_us / 1000;
  if (now_ms - this->last_report_ms_ >= this->report_every_ms_) {
    this->last_report_ms_ = now_ms;
    this->report_();
    // The report itself takes time on the loop task. It is not the firmware's: start again.
    this->last_us_ = static_cast<uint32_t>(esp_timer_get_time());
  }
}

void EmuProbe::report_() {
  this->reports_++;
  const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  ESP_LOGI(TAG, "EMU heap t_ms=%" PRIu32 " report=%" PRIu32 " free=%u min_free=%u largest=%u loop_max_gap_ms=%" PRIu32
                " loop_max_gap_settled_ms=%" PRIu32 " passes=%" PRIu32,
           static_cast<uint32_t>(esp_timer_get_time() / 1000), this->reports_, (unsigned) heap_caps_get_free_size(caps),
           (unsigned) heap_caps_get_minimum_free_size(caps), (unsigned) heap_caps_get_largest_free_block(caps),
           this->max_gap_us_ / 1000, this->max_gap_settled_us_ / 1000, this->passes_);
#if configUSE_TRACE_FACILITY
  static TaskStatus_t tasks[MAX_TASKS];
  const UBaseType_t count = uxTaskGetSystemState(tasks, MAX_TASKS, nullptr);
  for (UBaseType_t i = 0; i < count; i++) {
    // On ESP-IDF the high water mark is in bytes (the stack type is one byte wide).
    ESP_LOGI(TAG, "EMU task name=%s stack_free_min=%u prio=%u", tasks[i].pcTaskName,
             (unsigned) tasks[i].usStackHighWaterMark, (unsigned) tasks[i].uxCurrentPriority);
  }
  ESP_LOGI(TAG, "EMU tasks count=%u", (unsigned) count);
#else
  ESP_LOGW(TAG, "EMU tasks count=0 (no trace facility in this build)");
#endif
}

}  // namespace esphome::emu_probe
