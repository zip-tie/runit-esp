/**
 * @file vm_block_random.c
 * @brief The RANDOM block (VM_BLK_RANDOM): produces a new random float or integer in [min, max] on each enabled pass, or once per rising enable.
 */
#include "vm_blocks.h"

/*
 *           -------------
 *  ->EN     |  RANDOM   | ->ENO
 *           |           | ->Y
 *           -------------
 *
 *  VM_BLK_RANDOM -- a new random Y on every enabled pass, or (`once`) on each rise of EN, one with no enable sources at the
 *  start of the program; from the hardware generator (board_random_u32):
 *    a number: Y in [min, max), evenly spread (max itself only when min == max);
 *    whole numbers (`whole`): Y one of the whole numbers in [min, max], ends included, each as likely.
 *  The ends are constants of the state (floats). ENO is on for a pass that wrote Y; else Y keeps its value.
 */

/** @brief The outputs of the RANDOM block. */
typedef enum vm_out_random_e {
  VM_OUT_RANDOM_Y = 0,  /**< Generated random number */
} vm_out_random_e;

/** @brief The state of a RANDOM block: range bounds and whole-number mode flag. */
typedef struct __attribute__((aligned(4))) {
  float min;       /**< Lowest value Y takes */
  float max;       /**< Highest value (exclusive for continuous mode unless min == max); not below min */
  uint8_t whole;   /**< 1: Y is a whole number in [min, max]; 0: continuous in [min, max) */
  uint8_t once;    /**< 1: a new Y on each rising enable; 0: on every enabled pass */
  uint8_t prev_en; /**< The enable of the last pass (the block's own) */
  uint8_t _pad;    /**< Padding to 12 bytes */
} vm_block_random_data_t;

_Static_assert(sizeof(vm_block_random_data_t) == 12, "vm_block_random_data_t must be 12 bytes");
_Static_assert(offsetof(vm_block_random_data_t, whole) == 8, "whole must be at offset 8");

#include <math.h>
#include <string.h>
#include "board_random.h"

/** @brief Widest span of whole numbers such that every integer in the range is exact in a float. */
#define VM_RANDOM_WHOLE_SPAN 16777215.0f

/**
 * @brief Load-time check: bounds are finite with min <= max, whole and once are 0/1 and whole-mode span has at least one integer
 * within VM_RANDOM_WHOLE_SPAN.
 * @param[in] b The block.
 * @return true when the state is valid.
 */
static bool vm_verify_random(vm_block_h b) {
  vm_block_random_data_t d;
  memcpy(&d, vm_block_get_custom_data(b), sizeof(d));
  if (!isfinite(d.min) || !isfinite(d.max) || d.min > d.max || d.whole > 1 || d.once > 1) {
    return false;
  }
  return !d.whole || (ceilf(d.min) <= floorf(d.max) && floorf(d.max) - ceilf(d.min) <= VM_RANDOM_WHOLE_SPAN);
}

/**
 * @brief Computes Y from a 32-bit random word `r` within the verified range.
 * @param[in] d Block state (bounds and whole flag).
 * @param[in] r 32-bit hardware random value.
 * @return Sampled random value.
 */
static float vm_random_value(const vm_block_random_data_t* d, uint32_t r) {
  if (d->whole) {
    const float lo = ceilf(d->min);
    const uint32_t count = (uint32_t)(floorf(d->max) - lo) + 1u;
    return lo + (float)(r % count);
  }
  return d->min + (d->max - d->min) * ((float)(r >> 8) * (1.0f / 16777216.0f));
}

/**
 * @brief The RANDOM run function: draws from board_random_u32() and writes Y on the passes its `once` says; Y stays on others.
 * @param[in] b The block.
 */
static VM_HOT void vm_blk_random(vm_block_h b) {
  vm_block_random_data_t d;
  memcpy(&d, vm_block_get_custom_data(b), sizeof(d));
  const bool en = vm_block_is_enabled(b);
  const bool draws = en && (!d.once || vm_block_first_run(b) || !d.prev_en);
  d.prev_en = en ? 1u : 0u;
  memcpy(vm_block_get_custom_data(b), &d, sizeof(d));
  if (draws) {
    const float y = vm_random_value(&d, board_random_u32());
    BLOCK_CALL(VM_OBJ_SET_SCALAR(y, vm_block_get_outputs(b)[VM_OUT_RANDOM_Y]), b);
  }
  vm_block_set_eno(b, draws && !vm_block_failed(b));
}

// Random
VM_BLOCK_TYPE_DEFINE(VM_BLK_RANDOM, 17, .run = vm_blk_random, .check = vm_verify_random, .min_q = 1, .max_q = 1,
                     .state_len = sizeof(vm_block_random_data_t));
