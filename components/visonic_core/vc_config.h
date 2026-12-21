#pragma once
// Build options and fixed caps of the core, in one place.
//
// The options are compiler flags (-DVCORE_...), never ESPHome defines: the core does not
// include esphome/core/defines.h. components/visonic/__init__.py sets them for firmware
// builds and the repo Makefile sets them for the native tests.

#include <cstddef>

// 1: observer firmware. SerialPort::transmit does not exist and nothing can send to the panel.
#ifndef VCORE_OBSERVER
#define VCORE_OBSERVER 0
#endif

// How many coroutine frames can exist at once. The cap for the full config engine is set
// from measurement in Phase 5 (spike E, "RAM on esp32dev").
#ifndef VCORE_FRAME_POOL_BLOCKS
#define VCORE_FRAME_POOL_BLOCKS 8
#endif

namespace vcore {

inline constexpr bool kObserver = VCORE_OBSERVER != 0;

inline constexpr size_t kFramePoolBlocks = VCORE_FRAME_POOL_BLOCKS;
// Every frame must fit in one block. Frame sizes are the compiler's choice: an unoptimised
// 64-bit host build needs about three times what the firmware needs.
inline constexpr size_t kFrameBlockBytes = sizeof(void *) > 4 ? 768 : 256;

// The work one entry point may do (docs/design/core-contracts.md, 1.5). What is left over
// stays queued and runs in the next tick.
inline constexpr unsigned kMaxTimersPerEntry = 16;
inline constexpr unsigned kMaxStepsPerEntry = 32;

// Operations that can be in hand at once: one running and one waiting.
inline constexpr size_t kOpSlots = 2;

}  // namespace vcore
