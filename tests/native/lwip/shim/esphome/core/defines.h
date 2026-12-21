#pragma once
// Stand-in for ESPHome's defines.h in the lwIP model build (tests/native/lwip): the adapter is
// compiled as an esp32 build compiles it, so that its lwIP code paths run on this machine
// against the model of lib/fake_lwip.cpp. Nothing here talks to a network.
#define USE_ESP32
