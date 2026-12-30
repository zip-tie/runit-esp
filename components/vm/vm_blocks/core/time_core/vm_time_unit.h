/**
 * @file vm_time_unit.h
 * @brief The time units of the blocks that count time (TIMER, PERIODIC, CLOCK): the unit of a preset or an uptime,
 * and its length in ms.
 */
#pragma once
#include <stdint.h>

/** @brief The unit of a preset or an uptime (vm_timer_unit_e). */
//#ref-enum @alias Time Unit
typedef enum vm_timer_unit_e : uint8_t {
  VM_TIMER_UNIT_MS  = 0,  //@alias Milliseconds @short ms @description 1 ms
  VM_TIMER_UNIT_SEC = 1,  //@alias Seconds @short s @description 1,000 ms
  VM_TIMER_UNIT_MIN = 2,  //@alias Minutes @short min @description 60,000 ms
  VM_TIMER_UNIT_HR  = 3,  //@alias Hours @short h @description 3,600,000 ms
  VM_TIMER_UNIT_CNT = 4,
} vm_timer_unit_e;

/**
 * @brief The length of a time unit in ms: 1000 for SEC, 60000 for MIN, 3600000 for HR, else 1 (MS and any other value).
 * @param[in] unit The unit, vm_timer_unit_e
 * @return The unit's length in ms
 */
static inline uint64_t vm_timer_unit_scale_ms(vm_timer_unit_e unit) {
  switch (unit) {
    case VM_TIMER_UNIT_SEC: return 1000ULL;
    case VM_TIMER_UNIT_MIN: return 60000ULL;
    case VM_TIMER_UNIT_HR:  return 3600000ULL;
    case VM_TIMER_UNIT_MS:
    default:                return 1ULL;
  }
}
