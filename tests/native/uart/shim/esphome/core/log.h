#pragma once
// Stand-in for ESPHome's log.h in the UART model build: every line is kept (fake_uart.h).
namespace uartfake {
void log_line(char level, const char *tag, const char *format, ...) __attribute__((format(printf, 3, 4)));
}
#define ESP_LOGE(tag, ...) ::uartfake::log_line('E', tag, __VA_ARGS__)
#define ESP_LOGW(tag, ...) ::uartfake::log_line('W', tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) ::uartfake::log_line('I', tag, __VA_ARGS__)
#define ESP_LOGD(tag, ...) ::uartfake::log_line('D', tag, __VA_ARGS__)
#define ESP_LOGV(tag, ...) ::uartfake::log_line('V', tag, __VA_ARGS__)
#define ESP_LOGCONFIG(tag, ...) ::uartfake::log_line('C', tag, __VA_ARGS__)
