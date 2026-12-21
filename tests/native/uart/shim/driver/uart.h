#pragma once
// Stand-in for ESP-IDF's driver/uart.h: the one call va_serial_esp32.cpp makes.
#include <cstdint>
typedef int esp_err_t;
typedef int uart_port_t;
typedef uint32_t TickType_t;
#define ESP_OK 0
#define ESP_ERR_TIMEOUT 0x107
esp_err_t uart_wait_tx_done(uart_port_t port, TickType_t ticks);
