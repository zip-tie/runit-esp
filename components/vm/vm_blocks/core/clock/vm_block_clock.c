/**
 * @file vm_block_clock.c
 * @brief The CLOCK block (VM_BLK_CLOCK): the board's date and time, whole and in parts, and its uptime, on every enabled pass.
 */
#include <string.h>
#include "board_time.h"
#include "vm_blocks.h"
#include "vm_time_unit.h"

/*
 *           -------------
 *  ->EN     |   CLOCK   | ->ENO
 *           |           | ->TIME
 *           |           | ->UPTIME
 *           |           | ->HOUR, MINUTE, WEEKDAY
 *           -------------
 *
 *  VM_BLK_CLOCK -- the board's clocks on every enabled pass:
 *    TIME   the date and time in seconds since 1970 (UTC) plus the state's offset (a time zone), 0 while the board's
 *           clock was never set (board_time_unix_ms: the app sets it);
 *    UPTIME the time since the board started, in whole units of the state's unit (vm_timer_unit_e), real time
 *           (board_time_uptime_us), not the program's clock; held at the largest i32;
 *    HOUR (0..23), MINUTE (0..59) and WEEKDAY (1 Monday .. 7 Sunday) of TIME; all 0 while the clock was never set.
 *  ENO: the board's clock is set. Not enabled: the outputs keep their values, ENO off.
 */

/** @brief The outputs of the CLOCK block. */
typedef enum vm_out_clock_e {
  VM_OUT_CLOCK_TIME    = 0,
  VM_OUT_CLOCK_UPTIME  = 1,
  VM_OUT_CLOCK_HOUR    = 2,
  VM_OUT_CLOCK_MINUTE  = 3,
  VM_OUT_CLOCK_WEEKDAY = 4,
  VM_OUT_CLOCK_CNT,
} vm_out_clock_e;

/** @brief The state of a CLOCK block: the time-zone offset of TIME, and the unit of UPTIME. */
typedef struct __attribute__((aligned(4))) {
  int16_t offset_min;  /**< Added to TIME, minutes (a time zone): VM_CLOCK_OFFSET_MIN .. VM_CLOCK_OFFSET_MAX */
  uint8_t unit;        /**< The unit of UPTIME (vm_timer_unit_e) */
  uint8_t _pad;        /**< Padding to 4 bytes */
} vm_block_clock_data_t;

_Static_assert(sizeof(vm_block_clock_data_t) == 4, "vm_block_clock_data_t must be 4 bytes");
_Static_assert(offsetof(vm_block_clock_data_t, unit) == 2, "unit must be at offset 2");

/** @brief The least offset of TIME, in minutes: UTC-12:00. */
#define VM_CLOCK_OFFSET_MIN (-720)
/** @brief The greatest offset of TIME, in minutes: UTC+14:00. */
#define VM_CLOCK_OFFSET_MAX 840

/**
 * @brief Load-time check: the offset is within its range and the unit is a known one.
 * @param[in] b The block
 * @return true when the state is valid
 */
static bool vm_verify_clock(vm_block_h b) {
  vm_block_clock_data_t d;
  memcpy(&d, vm_block_get_custom_data(b), sizeof(d));
  return d.offset_min >= VM_CLOCK_OFFSET_MIN && d.offset_min <= VM_CLOCK_OFFSET_MAX && d.unit < VM_TIMER_UNIT_CNT;
}

/**
 * @brief TIME: seconds since 1970 (UTC) for the board's clock, plus the offset; 0 while the clock was never set.
 * @param[in] unix_ms    The board's UTC time in ms (0: never set)
 * @param[in] offset_min The time-zone offset, in minutes
 * @return The seconds, saturated at the largest i32
 */
static int32_t vm_clock_time(uint64_t unix_ms, int16_t offset_min) {
  if (unix_ms == 0u) {
    return 0;
  }
  const int64_t s = (int64_t)(unix_ms / 1000u) + (int64_t)offset_min * 60;
  return s > INT32_MAX ? INT32_MAX : (int32_t)s;
}

/**
 * @brief UPTIME: the board's uptime in whole units, held at the largest i32.
 * @param[in] uptime_us The uptime in microseconds
 * @param[in] unit      The unit, vm_timer_unit_e
 * @return The uptime in whole units of `unit`
 */
static int32_t vm_clock_uptime(uint64_t uptime_us, uint8_t unit) {
  const uint64_t n = uptime_us / 1000u / vm_timer_unit_scale_ms(unit);
  return n > (uint64_t)INT32_MAX ? INT32_MAX : (int32_t)n;
}

/**
 * @brief HOUR, MINUTE and WEEKDAY of a time.
 * @param[in]  time TIME (vm_clock_time), 0: not known
 * @param[out] v    The outputs' values, by vm_out_clock_e
 */
static void vm_clock_parts(int32_t time, int32_t v[VM_OUT_CLOCK_CNT]) {
  if (time <= 0) {
    return;
  }
  v[VM_OUT_CLOCK_HOUR] = time / 3600 % 24;
  v[VM_OUT_CLOCK_MINUTE] = time / 60 % 60;
  v[VM_OUT_CLOCK_WEEKDAY] = (time / 86400 + 3) % 7 + 1;  // 1 January 1970 was a Thursday
}

/**
 * @brief The CLOCK run function: on each enabled pass writes every output the block has; ENO is on while the
 * board's clock is set. Not enabled: the outputs keep their values and ENO is off.
 * @param[in] b The block
 */
static VM_HOT void vm_blk_clock(vm_block_h b) {
  IF_BLOCK_ENABLED(b) {
    vm_block_clock_data_t d;
    memcpy(&d, vm_block_get_custom_data(b), sizeof(d));
    const uint64_t unix_ms = board_time_unix_ms();
    int32_t v[VM_OUT_CLOCK_CNT] = {
        [VM_OUT_CLOCK_TIME] = vm_clock_time(unix_ms, d.offset_min),
        [VM_OUT_CLOCK_UPTIME] = vm_clock_uptime(board_time_uptime_us(), d.unit),
    };
    vm_clock_parts(v[VM_OUT_CLOCK_TIME], v);
    for (uint8_t i = 0; i < b->cfg.q_cnt; i++) {
      BLOCK_CALL(VM_OBJ_SET_SCALAR(v[i], vm_block_get_outputs(b)[i]), b);
    }
    vm_block_set_eno(b, unix_ms != 0u && !vm_block_failed(b));
    return;
  }
  vm_block_set_eno(b, false);
}

// Clock
VM_BLOCK_TYPE_DEFINE(VM_BLK_CLOCK, 18, .run = vm_blk_clock, .check = vm_verify_clock, .max_q = VM_OUT_CLOCK_CNT,
                     .state_len = sizeof(vm_block_clock_data_t));
