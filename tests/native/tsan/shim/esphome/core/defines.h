#pragma once
// Stand-in for ESPHome's defines.h, for the ThreadSanitizer build of the HTTPS worker
// (tests/native/tsan). It selects what a host build with `self_test: true` selects.
#define USE_HOST
#define USE_VISONIC_SELF_TEST
