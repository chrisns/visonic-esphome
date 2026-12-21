#pragma once
// Stand-in for ESP-IDF's esp_timer.h: the model's clock, in microseconds.
#include <cstdint>
int64_t esp_timer_get_time();
