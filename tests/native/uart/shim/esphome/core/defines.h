#pragma once
// Stand-in for ESPHome's defines.h in the UART model build (tests/native/uart): the adapter is
// compiled as an esp32 build compiles it, so that its UART code runs on this machine
// against the model of fake_uart.cpp.
#define USE_ESP32
