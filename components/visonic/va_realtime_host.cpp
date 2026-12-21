#include "va_realtime.h"

#if defined(USE_HOST)  // fixt: was USE_HOST && USE_VISONIC_SELF_TEST (va_realtime.h)

#if defined(__APPLE__)
#include <pthread.h>
#include <pthread/qos.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#elif defined(__linux__)
#include <sched.h>
#endif

namespace esphome::visonic {

bool make_this_thread_realtime(unsigned period_ms, unsigned work_ms) {
#if defined(__APPLE__)
  // The time-constraint class (the one audio threads use). It needs no privilege.
  mach_timebase_info_data_t base;
  if (mach_timebase_info(&base) != KERN_SUCCESS || base.numer == 0)
    return false;
  const double ticks_per_ms = 1e6 * static_cast<double>(base.denom) / static_cast<double>(base.numer);
  thread_time_constraint_policy_data_t policy;
  policy.period = static_cast<uint32_t>(period_ms * ticks_per_ms);
  policy.computation = static_cast<uint32_t>(work_ms * ticks_per_ms);
  policy.constraint = static_cast<uint32_t>(period_ms * ticks_per_ms);
  policy.preemptible = 1;
  const mach_port_t self = mach_thread_self();
  const kern_return_t done = thread_policy_set(self, THREAD_TIME_CONSTRAINT_POLICY,
                                               reinterpret_cast<thread_policy_t>(&policy),
                                               THREAD_TIME_CONSTRAINT_POLICY_COUNT);
  mach_port_deallocate(mach_task_self(), self);
  return done == KERN_SUCCESS;
#elif defined(__linux__)
  // SCHED_FIFO needs CAP_SYS_NICE or an rtprio limit. Without them this says no.
  (void) period_ms;
  (void) work_ms;
  sched_param param{};
  param.sched_priority = 10;
  return sched_setscheduler(0, SCHED_FIFO, &param) == 0;
#else
  (void) period_ms;
  (void) work_ms;
  return false;
#endif
}

bool make_this_thread_late_waking() {
#if defined(__APPLE__)
  return pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0) == 0;
#else
  return false;
#endif
}

}  // namespace esphome::visonic

#endif
