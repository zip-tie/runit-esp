/**
 * @file vm_block_ramp.c
 * @brief The RAMP block (VM_BLK_RAMP): VALUE follows TARGET at a limited rate, one for each direction.
 */
#include <math.h>
#include <string.h>

#include "vm_blocks.h"
#include "vm_clock.h"

/*
 *           -------------
 *  ->EN     |           | ->ENO
 *  ->TARGET |   RAMP    | ->VALUE
 *  ->UP     |           | ->REACHED
 *  ->DOWN   |           |
 *           -------------
 *
 *  VM_BLK_RAMP -- on every enabled pass VALUE moves towards TARGET by at most UP (when it rises) or DOWN (when it
 *  falls) per second of program time, and stops on it. A rate of 0, or below, holds VALUE in that direction.
 *  The ramp goes on from what the VALUE output holds, so a retained value, or one written there by the app, is where it
 *  starts. The state keeps the part an integer output cannot hold.
 *  Not enabled: VALUE keeps its value, no time counts, ENO is off. A TARGET that is no number is not followed.
 */

/** @brief The inputs of the RAMP block. */
typedef enum vm_in_ramp_e {
  VM_IN_RAMP_TARGET = 0, /**< Where VALUE goes. Unwired: the target constant */
  VM_IN_RAMP_UP,         /**< The most it rises in a second. Unwired: the up constant */
  VM_IN_RAMP_DOWN,       /**< The most it falls in a second. Unwired: the down constant */
} vm_in_ramp_e;

/** @brief The outputs of the RAMP block. */
typedef enum vm_out_ramp_e {
  VM_OUT_RAMP_VALUE = 0, /**< The value on its way */
  VM_OUT_RAMP_REACHED,   /**< VALUE is TARGET */
} vm_out_ramp_e;

/** @brief The state of a RAMP block: the constants of its inputs, and where the ramp is. */
typedef struct __attribute__((aligned(4))) {
  float    target;  /**< TARGET while it is unwired */
  float    up;      /**< UP while it is unwired, per second */
  float    down;    /**< DOWN while it is unwired, per second */
  float    value;   /**< Runtime: the exact value */
  float    shown;   /**< Runtime: what the VALUE output held after the last write */
  uint32_t last_ms; /**< Runtime: the program time (low bits) the value is of */
} vm_block_ramp_data_t;

_Static_assert(sizeof(vm_block_ramp_data_t) == 24, "vm_block_ramp_data_t must be 24 bytes");

/**
 * @brief Load-time check: the constants are finite.
 * @param[in] b The block
 * @return true when the state is valid
 */
static bool vm_verify_ramp(vm_block_h b) {
  vm_block_ramp_data_t d;
  memcpy(&d, vm_block_get_custom_data(b), sizeof(d));
  return isfinite(d.target) && isfinite(d.up) && isfinite(d.down);
}

static float ramp_output(vm_obj_h out) {
  const uint8_t t = out->head.d.obj_t;
  return (vm_type_is_scalar(t) && out->head.payload_size) ? vm_get_as_f32((vm_obj_t_e)t, out->payload) : 0.0f;
}

/**
 * @brief Moves the value of `d` towards `target` for the time since it was last moved.
 * A step too small for the value's precision is not lost: its time waits for the next pass.
 * @param[in,out] d      The block's state
 * @param[in]     target Where it goes, finite
 * @param[in]     rate   The most it moves in a second
 * @param[in]     now    The program time, ms
 */
static void ramp_move(vm_block_ramp_data_t* d, float target, float rate, uint32_t now) {
  const float step = fmaxf(rate, 0.0f) * ((float)(now - d->last_ms) / 1000.0f);  // fmaxf: a rate that is NaN is 0
  const float next = step >= fabsf(target - d->value) ? target : d->value + copysignf(step, target - d->value);
  if (next != d->value || step == 0.0f || next == target) d->last_ms = now;
  d->value = next;
}

/**
 * @brief The RAMP run function: moves VALUE while enabled. ENO is on when the write completed.
 * @param[in] b The block
 */
static VM_HOT void vm_blk_ramp(vm_block_h b) {
  vm_block_ramp_data_t* d = (vm_block_ramp_data_t*)vm_block_get_custom_data(b);
  vm_obj_h* q = vm_block_get_outputs(b);
  const uint32_t now = (uint32_t)vm_now_ms();
  const bool en = vm_block_is_enabled(b);
  if (!en || vm_block_first_run(b)) d->last_ms = now;

  float target = 0, up = 0, down = 0;
  if (!en || !vm_block_check(b, VM_BLOCK_GET_PARAM(target, b, VM_IN_RAMP_TARGET, d->target)) ||
      !vm_block_check(b, VM_BLOCK_GET_PARAM(up, b, VM_IN_RAMP_UP, d->up)) ||
      !vm_block_check(b, VM_BLOCK_GET_PARAM(down, b, VM_IN_RAMP_DOWN, d->down)) || !isfinite(target)) {
    d->last_ms = now;
    vm_block_set_eno(b, false);
    return;
  }

  const float held = ramp_output(q[VM_OUT_RAMP_VALUE]);
  if (vm_block_first_run(b) || held != d->shown) d->value = isfinite(held) ? held : 0.0f;
  ramp_move(d, target, target > d->value ? up : down, now);

  BLOCK_CALL(VM_OBJ_SET_SCALAR(d->value, q[VM_OUT_RAMP_VALUE]), b);
  d->shown = ramp_output(q[VM_OUT_RAMP_VALUE]);
  if (b->cfg.q_cnt > VM_OUT_RAMP_REACHED) BLOCK_CALL(VM_OBJ_SET_SCALAR((bool)(d->value == target), q[VM_OUT_RAMP_REACHED]), b);
  vm_block_set_eno(b, !vm_block_failed(b));
}

// Ramp
VM_BLOCK_TYPE_DEFINE(VM_BLK_RAMP, 27, .run = vm_blk_ramp, .check = vm_verify_ramp, .max_in = 3, .min_q = 1, .max_q = 2,
                     .state_len = sizeof(vm_block_ramp_data_t));
