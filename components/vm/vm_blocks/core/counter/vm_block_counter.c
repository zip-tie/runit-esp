/**
 * @file vm_block_counter.c
 * @brief The COUNTER block (VM_BLK_COUNTER): an IEC 61131-3 up / down counter, kept in its CV output.
 */
#include <string.h>
#include "vm_blocks.h"

/*
 *           -------------
 *  ->EN     |           | ->ENO
 * (->UP)    |  COUNTER  | ->CV
 * (->DOWN)  |  (CTUD)   | ->QU
 * (->RESET) |           | ->QD
 * (->LOAD)  |           |
 * (->PV)    |           |
 *           -------------
 *
 *  VM_BLK_COUNTER -- IEC 61131-3 up / down counter (CTU, CTD, CTUD by what is wired).
 *  While enabled: RESET (a level) puts CV to `min`, else LOAD (a level) at PV, else a rising UP adds 1, a rising DOWN
 *  takes 1 (both on one pass: no change). CV stays in [min, max]: held at the ends, or with `wrap` carried round.
 *  QU = CV >= PV, QD = CV <= min. The count lives in the CV output itself, so a retained CV keeps it over a restart.
 *  UP and DOWN are sampled on every pass, enabled or not, so enabling the block is never an edge.
 */

/** @brief Bit of the block's flags: past an end, the count is carried round to the other end. */
#define VM_CTR_F_WRAP (1u << 0)

/** @brief The inputs on the last pass, a bit each. */
typedef enum vm_counter_rt_flag_e : uint8_t {
  /** @brief UP was true on the last pass. */
  VM_CTR_RT_UP   = 1u << 0,
  /** @brief DOWN was true on the last pass. */
  VM_CTR_RT_DOWN = 1u << 1,
} vm_counter_rt_flag_e;

/** @brief The state of a COUNTER block: the preset, the range of the count, its flags and the last inputs. */
typedef struct __attribute__((aligned(4))) {
  int32_t pv;               /**< Preset while PV is unwired */
  int32_t min;              /**< Lowest count, and where RESET puts it */
  int32_t max;              /**< Highest count */
  uint8_t flags;            /**< VM_CTR_F_* bits */
  vm_counter_rt_flag_e rt;  /**< The inputs on the last pass */
  uint8_t _pad[2];          /**< Padding to 16 bytes */
} vm_block_counter_data_t;

_Static_assert(sizeof(vm_block_counter_data_t) == 16, "vm_block_counter_data_t must be 16 bytes");

/** @brief The inputs of the COUNTER block. */
typedef enum vm_in_counter_e {
  VM_IN_CTR_UP = 0,  /**< Counts up on its rising edge */
  VM_IN_CTR_DOWN,  /**< Counts down on its rising edge */
  VM_IN_CTR_RESET,  /**< While true: CV = min */
  VM_IN_CTR_LOAD,  /**< While true: CV = PV */
  VM_IN_CTR_PV,  /**< The preset. Unwired: the pv constant */
} vm_in_counter_e;

/** @brief The outputs of the COUNTER block. */
typedef enum vm_out_counter_e {
  VM_OUT_CTR_CV = 0,  /**< The count */
  VM_OUT_CTR_QU,  /**< CV >= PV */
  VM_OUT_CTR_QD,  /**< CV <= min */
} vm_out_counter_e;

/**
 * @brief Load-time check: the lowest count is not above the highest.
 * @param[in] b The block
 * @return true when min <= max
 */
static bool vm_verify_counter(vm_block_h b) {
  vm_block_counter_data_t d;
  memcpy(&d, vm_block_get_custom_data(b), sizeof(d));
  return d.min <= d.max;
}

/**
 * @brief The count CV holds now, read from the CV output, so a value the app or a restart wrote there counts too.
 * @param[in] d  The block's state (min and max)
 * @param[in] cv The CV output
 * @return The count, kept in [min, max]; 0 (then kept in range) when the output holds no scalar
 */
static int32_t vm_ctr_cv(const vm_block_counter_data_t* d, vm_obj_h cv) {
  const uint8_t t = cv->head.d.obj_t;
  const int32_t v = (vm_type_is_scalar(t) && cv->head.payload_size) ? vm_get_as_i32((vm_obj_t_e)t, cv->payload) : 0;
  return v < d->min ? d->min : v > d->max ? d->max : v;
}

/**
 * @brief The count moved by a step (+1 or -1), kept in [min, max]: held at the end, or carried round when VM_CTR_F_WRAP
 * is set.
 * @param[in] d    The block's state (min, max and flags)
 * @param[in] cv   The count now
 * @param[in] step The step, +1 or -1 (0 for no change)
 * @return The new count
 */
static int32_t vm_ctr_step(const vm_block_counter_data_t* d, int32_t cv, int32_t step) {
  const int64_t n = (int64_t)cv + step;
  if (n > d->max) return (d->flags & VM_CTR_F_WRAP) ? d->min : d->max;
  if (n < d->min) return (d->flags & VM_CTR_F_WRAP) ? d->max : d->min;
  return (int32_t)n;
}

/**
 * @brief The COUNTER run function: one pass of the counter, as described in the file header.
 * @param[in] b The block
 */
static VM_HOT void vm_blk_counter(vm_block_h b) {
  vm_block_counter_data_t* d = (vm_block_counter_data_t*)vm_block_get_custom_data(b);
  vm_obj_h* q = vm_block_get_outputs(b);

  bool up = false, down = false, reset = false, load = false;
  int32_t pv = 0;
  bool ok = vm_block_check(b, VM_BLOCK_GET_PARAM(up, b, VM_IN_CTR_UP, false));
  ok = ok && vm_block_check(b, VM_BLOCK_GET_PARAM(down, b, VM_IN_CTR_DOWN, false));
  const bool rise_up = up && !(d->rt & VM_CTR_RT_UP);
  const bool rise_down = down && !(d->rt & VM_CTR_RT_DOWN);
  if (ok) d->rt = (uint8_t)((up ? VM_CTR_RT_UP : 0u) | (down ? VM_CTR_RT_DOWN : 0u));

  if (!ok || !vm_block_is_enabled(b)) {
    vm_block_set_eno(b, false);
    return;
  }
  ok = vm_block_check(b, VM_BLOCK_GET_PARAM(reset, b, VM_IN_CTR_RESET, false));
  ok = ok && vm_block_check(b, VM_BLOCK_GET_PARAM(load, b, VM_IN_CTR_LOAD, false));
  ok = ok && vm_block_check(b, VM_BLOCK_GET_PARAM(pv, b, VM_IN_CTR_PV, d->pv));
  if (!ok) {
    vm_block_set_eno(b, false);
    return;
  }

  int32_t cv = vm_ctr_cv(d, q[VM_OUT_CTR_CV]);
  if (reset) {
    cv = d->min;
  } else if (load) {
    cv = pv < d->min ? d->min : pv > d->max ? d->max : pv;
  } else {
    cv = vm_ctr_step(d, cv, (int32_t)rise_up - (int32_t)rise_down);
  }

  BLOCK_CALL(VM_OBJ_SET_SCALAR(cv, q[VM_OUT_CTR_CV]), b);
  if (b->cfg.q_cnt > VM_OUT_CTR_QU) BLOCK_CALL(VM_OBJ_SET_SCALAR((bool)(cv >= pv), q[VM_OUT_CTR_QU]), b);
  if (b->cfg.q_cnt > VM_OUT_CTR_QD) BLOCK_CALL(VM_OBJ_SET_SCALAR((bool)(cv <= d->min), q[VM_OUT_CTR_QD]), b);
  vm_block_set_eno(b, !vm_block_failed(b));
}

// Counter
VM_BLOCK_TYPE_DEFINE(VM_BLK_COUNTER, 21, .run = vm_blk_counter, .check = vm_verify_counter, .max_in = 5, .min_q = 1,
                     .max_q = 3, .state_len = sizeof(vm_block_counter_data_t));
