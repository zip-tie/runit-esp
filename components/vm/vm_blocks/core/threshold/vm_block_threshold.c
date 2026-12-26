/**
 * @file vm_block_threshold.c
 * @brief The THRESHOLD block (VM_BLK_THRESHOLD): a level that turns on at one value of SIGNAL and off at another.
 */
#include <math.h>
#include <string.h>

#include "vm_blocks.h"

/*
 *           -------------
 *  ->EN     |           | ->ENO
 *  ->SIGNAL | THRESHOLD |
 *  ->ON_AT  |           |
 *  ->OFF_AT |           |
 *           -------------
 *
 *  VM_BLK_THRESHOLD -- ENO is the held level, a switch with hysteresis: between the two values it stays as it was, so a
 *  noisy signal does not make it flicker. The order of the values gives the direction:
 *    ON_AT >= OFF_AT: on from ON_AT up, off below OFF_AT (a fan, an over-temperature)
 *    ON_AT <  OFF_AT: on from ON_AT down, off above OFF_AT (a heater, a low battery)
 *  It starts off. Not enabled it is off, and starts anew. A SIGNAL that is no number turns it off. A failed read keeps
 *  the level and drops ENO for the pass.
 */

/** @brief The inputs of the THRESHOLD block. */
typedef enum vm_in_threshold_e {
  VM_IN_THRESHOLD_SIGNAL = 0, /**< The value watched */
  VM_IN_THRESHOLD_ON_AT,      /**< Where it turns on. Unwired: the on_at constant */
  VM_IN_THRESHOLD_OFF_AT,     /**< Where it turns off. Unwired: the off_at constant */
} vm_in_threshold_e;

/** @brief The state of a THRESHOLD block: the constants of its inputs and the level. */
typedef struct __attribute__((aligned(4))) {
  float   on_at;   /**< ON_AT while it is unwired */
  float   off_at;  /**< OFF_AT while it is unwired */
  uint8_t held;    /**< Runtime: the level, 0 or 1 */
  uint8_t _pad[3]; /**< Padding to 12 bytes */
} vm_block_threshold_data_t;

_Static_assert(sizeof(vm_block_threshold_data_t) == 12, "vm_block_threshold_data_t must be 12 bytes");

/**
 * @brief Load-time check: the constants are finite.
 * @param[in] b The block
 * @return true when the state is valid
 */
static bool vm_verify_threshold(vm_block_h b) {
  vm_block_threshold_data_t d;
  memcpy(&d, vm_block_get_custom_data(b), sizeof(d));
  return isfinite(d.on_at) && isfinite(d.off_at);
}

/**
 * @brief The level after a pass.
 * @param[in] held   The level before it
 * @param[in] x      The signal
 * @param[in] on_at  Where it turns on
 * @param[in] off_at Where it turns off
 * @return The level
 */
static bool threshold_step(bool held, float x, float on_at, float off_at) {
  const float limit = held ? off_at : on_at;
  return on_at >= off_at ? x >= limit : x <= limit;
}

/**
 * @brief The THRESHOLD run function: ENO is the level.
 * @param[in] b The block
 */
static VM_HOT void vm_blk_threshold(vm_block_h b) {
  vm_block_threshold_data_t* d = (vm_block_threshold_data_t*)vm_block_get_custom_data(b);
  if (vm_block_first_run(b) || !vm_block_is_enabled(b)) d->held = 0u;
  if (!vm_block_is_enabled(b)) {
    vm_block_set_eno(b, false);
    return;
  }

  float x = 0, on_at = 0, off_at = 0;
  if (!vm_block_check(b, VM_OBJ_SCALAR_GET(x, vm_block_get_inputs(b)[VM_IN_THRESHOLD_SIGNAL])) ||
      !vm_block_check(b, VM_BLOCK_GET_PARAM(on_at, b, VM_IN_THRESHOLD_ON_AT, d->on_at)) ||
      !vm_block_check(b, VM_BLOCK_GET_PARAM(off_at, b, VM_IN_THRESHOLD_OFF_AT, d->off_at))) {
    vm_block_set_eno(b, false);
    return;
  }
  d->held = threshold_step(d->held != 0u, x, on_at, off_at) ? 1u : 0u;
  vm_block_set_eno(b, d->held != 0u);
}

// Threshold
VM_BLOCK_TYPE_DEFINE(VM_BLK_THRESHOLD, 28, .run = vm_blk_threshold, .check = vm_verify_threshold, .max_in = 3,
                     .required_in = 0x1u, .state_len = sizeof(vm_block_threshold_data_t));
