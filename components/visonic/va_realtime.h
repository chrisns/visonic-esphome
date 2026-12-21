#pragma once

#include "esphome/core/defines.h"

// The host build's loop thread under a real-time scheduling class, for the stall gate only.
// fixt (test review F6): on every host build, so that the stall gate can run the integrated
// firmware (run_master, which cannot have self_test); the hub asks for it on
// VCORE_LOOP_REPORT_MS (visonic_hub.cpp).
//
// Why: the gate judges a 50 ms limit on the gap between loop passes. On the ESP32 the loop
// task has a fixed FreeRTOS priority and nothing outside the firmware competes with it. On
// a shared Mac the same thread is an ordinary time-shared thread: a busy machine, or timer
// coalescing on an idle one, can wake it tens of milliseconds late, and the gap then
// measures the machine. Under a real-time class the kernel wakes it on time whatever else
// runs, so the gap measures the firmware again. A real stall of the firmware is not hidden:
// a thread that blocks or spins stands still whatever its class, and the gap shows it.
//
// Docs: the Phase 7 report section 1.

#if defined(USE_HOST)  // fixt: was USE_HOST && USE_VISONIC_SELF_TEST

namespace esphome::visonic {

// Puts the calling thread in the real-time class. True when the kernel accepted it.
// `period_ms` is how often the thread expects to run, `work_ms` the time it needs in each
// period. A thread that runs over is moved back to time sharing by the kernel; a stall
// still shows as a gap.
bool make_this_thread_realtime(unsigned period_ms, unsigned work_ms);

// A test knob, for the gate's reliability runs only (VCORE_GATE_QOS=utility): the calling
// thread gets the utility QoS class, whose timers macOS lets wake 30 to 50 ms late. That is
// what a time-shared loop thread suffered on a busy machine, made to happen every time, in
// this program alone and not in the mocks. True when it was applied.
bool make_this_thread_late_waking();

}  // namespace esphome::visonic

#endif
