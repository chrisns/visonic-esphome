#pragma once
// Stand-in for ESPHome's log.h in the lwIP model build: every line is kept, so that a test can
// ask whether the adapter said why a link ended (tests/native/lwip/fake_lwip.h, logged()).
namespace lwipfake {
void log_line(char level, const char *tag, const char *format, ...) __attribute__((format(printf, 3, 4)));
}
#define ESP_LOGE(tag, ...) ::lwipfake::log_line('E', tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) ::lwipfake::log_line('W', tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) ::lwipfake::log_line('I', tag, __VA_ARGS__)
#define ESP_LOGD(tag, ...) ::lwipfake::log_line('D', tag, __VA_ARGS__)
#define ESP_LOGV(tag, ...) ::lwipfake::log_line('V', tag, __VA_ARGS__)
#define ESP_LOGCONFIG(tag, ...) ::lwipfake::log_line('C', tag, __VA_ARGS__)
