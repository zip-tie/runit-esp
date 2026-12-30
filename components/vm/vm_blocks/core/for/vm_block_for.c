/**
 * @file vm_block_for.c
 * @brief The FOR block (VM_BLK_FOR): a C-style float loop whose body is the span of blocks it encloses.
 */
#include "vm_blocks.h"
#include "vm_exec.h"

/*
 *           -------------
 *  ->EN     |           | ->ENO
 *  ->START  |    FOR    | ->IDX
 *  ->END    | (SPAN RUN)|
 *  ->STEP   |           |
 *           -------------
 *
 *  VM_BLK_FOR -- C-style float iterator loop with span claiming.
 *  Executes sub-blocks in span range for each turn within max_turns budget.
 */

/** @brief How the iterator advances on each turn. */
typedef enum vm_for_op_e : uint8_t {
  VM_FOR_OP_ADD = 0,
  VM_FOR_OP_SUB,
  VM_FOR_OP_MUL,
  VM_FOR_OP_DIV,
  VM_FOR_OP_CNT
} vm_for_op_e;

/** @brief The comparison that keeps the loop running: the iterator against End. */
typedef enum vm_for_cmp_e : uint8_t {
  VM_FOR_CMP_LT = 0,
  VM_FOR_CMP_LE,
  VM_FOR_CMP_GT,
  VM_FOR_CMP_GE,
  VM_FOR_CMP_CNT
} vm_for_cmp_e;

/** @brief The state of a FOR block: its span, the constants of its inputs, its turn budget and its operations. */
typedef struct vm_for_code_t {
  vm_span_t span;      /**< The span of blocks the loop runs; its end is at most the enclosing loop's end */
  float k_start;       /**< The start value, used while the START input is unwired */
  float k_end;         /**< The end value, used while the END input is unwired */
  float k_step;        /**< The step, used while the STEP input is unwired */
  uint16_t max_turns;  /**< Turn budget per pass */
  vm_for_op_e op;      /**< How the iterator advances on each turn */
  vm_for_cmp_e cmp;    /**< The loop runs while the iterator compares this way with End */
  uint8_t rt;          /**< Runtime flags: VM_FOR_RT_* */
  uint8_t _pad[3];     /**< Padding */
} vm_for_code_t;

/** @brief The inputs of the FOR block. */
typedef enum vm_in_for_e {
  VM_IN_FOR_START = 0,  /**< The iterator's first value */
  VM_IN_FOR_END,  /**< The value the iterator is compared with */
  VM_IN_FOR_STEP,  /**< What the iterator advances by */
} vm_in_for_e;

/** @brief The outputs of the FOR block. */
typedef enum vm_out_for_e {
  VM_OUT_FOR_INDEX = 0,  /**< The iterator, published before each turn */
} vm_out_for_e;

_Static_assert(offsetof(vm_for_code_t, span) == 0, "vm_block_span() reads the span off custom_data head");
_Static_assert(offsetof(vm_for_code_t, k_start) % 4 == 0, "literals must stay 4-aligned");
_Static_assert(sizeof(vm_for_code_t) == 24, "wire format header size");

/** @brief Bit of `rt`: a bad loop was reported; cleared when a loop runs to its end. */
#define VM_FOR_RT_BAD         0x01u
/** @brief Reason of a bad loop: the turn budget was used up. */
#define VM_FOR_BAD_CAPPED     0u
/** @brief Reason of a bad loop: the iterator is not a finite number. */
#define VM_FOR_BAD_NOT_FINITE 1u

#include <math.h>

/**
 * @brief Fails the block and reports a bad loop once, until a loop runs to its end again.
 * @param[in] b      The block
 * @param[in,out] c  The block's state (its RT_BAD flag)
 * @param[in] turns  The turns run so far
 * @param[in] reason VM_FOR_BAD_CAPPED or VM_FOR_BAD_NOT_FINITE
 */
static void vm_for_bad_loop(vm_block_h b, vm_for_code_t* c, uint32_t turns, uint8_t reason) {
  vm_block_mark_failed(b);
  if (c->rt & VM_FOR_RT_BAD) return;
  c->rt |= VM_FOR_RT_BAD;
  vm_block_report_error(ERR_NEW(ERR_VM_FOR_BAD_LOOP, .block_idx = b->cfg.block_idx, .turns = turns, .cap = c->max_turns,
                  .reason = reason), b);
}

/**
 * @brief Whether the loop runs another turn: the iterator compared with End as `cmp` says.
 * @param[in] cmp The comparison, vm_for_cmp_e
 * @param[in] i   The iterator
 * @param[in] end The end value
 * @return true to run another turn
 */
static bool vm_for_keep_going(vm_for_cmp_e cmp, float i, float end) {
  switch (cmp) {
    case VM_FOR_CMP_LT: return i < end;
    case VM_FOR_CMP_LE: return i <= end;
    case VM_FOR_CMP_GT: return i > end;
    default: return i >= end;
  }
}

/**
 * @brief Load-time check: the operation and the comparison are known ones.
 * @param[in] b The block
 * @return true when op and cmp are in range
 */
static bool vm_verify_for(vm_block_h b) {
  const vm_for_code_t* c = (const vm_for_code_t*)vm_block_get_custom_data(b);
  return c->op < VM_FOR_OP_CNT && c->cmp < VM_FOR_CMP_CNT;
}

/**
 * @brief The FOR run function: claims the span, then runs it once per turn while the iterator keeps going, within the
 * turn budget. ENO is on while the loop runs.
 * @param[in] b The block
 */
static VM_HOT void vm_blk_for(vm_block_h b) {
  const vm_span_t* sp = vm_block_get_span(b);
  const vm_span_t range = sp ? *sp : (vm_span_t){0, 0};
  vm_block_claim_span(b, range.start, range.end);

  const bool owned = (b->cfg.rt & VM_BLK_RT_SPAN) != 0;

  vm_for_code_t* c = (vm_for_code_t*)vm_block_get_custom_data(b);

  float i = 0.0f, end = 0.0f, step = 0.0f;
  bool go = owned;
  IF_BLOCK_ENABLED(b) {
    go = go && vm_block_check(b, VM_BLOCK_GET_PARAM(i, b, VM_IN_FOR_START, c->k_start));
    go = go && vm_block_check(b, VM_BLOCK_GET_PARAM(end, b, VM_IN_FOR_END, c->k_end));
    go = go && vm_block_check(b, VM_BLOCK_GET_PARAM(step, b, VM_IN_FOR_STEP, c->k_step));
    if (go && !(isfinite(i) && isfinite(end) && isfinite(step))) {
      vm_for_bad_loop(b, c, 0, VM_FOR_BAD_NOT_FINITE);  // reported once, until a loop has run to its end again
      go = false;
    }
  } else {
    go = false;
  }

  if (!go || !vm_for_keep_going(c->cmp, i, end)) {
    vm_block_set_eno(b, false);
    return;
  }

  vm_block_set_eno(b, true);

  vm_obj_h idx = (b->cfg.q_cnt >= 1) ? vm_block_get_outputs(b)[0] : NULL;
  const uint32_t budget = c->max_turns;
  uint32_t turns = 0;

  while (vm_for_keep_going(c->cmp, i, end)) {
    if (unlikely(turns >= budget)) {
      vm_for_bad_loop(b, c, turns, VM_FOR_BAD_CAPPED);
      return;
    }

    if (idx) {
      err_h e = VM_OBJ_SET_SCALAR(i, idx);
      if (unlikely(e)) {
        vm_block_report_error(e, b);
        return;
      }
    }

    vm_exec_run_range(range.start, range.end);
    if (vm_exec_cancelled()) return;
    turns++;

    switch (c->op) {
      case VM_FOR_OP_ADD: i += step; break;
      case VM_FOR_OP_SUB: i -= step; break;
      case VM_FOR_OP_MUL: i *= step; break;
      default:            i /= step; break;
    }
    if (unlikely(!isfinite(i))) {
      vm_for_bad_loop(b, c, turns, VM_FOR_BAD_NOT_FINITE);
      return;
    }
  }

  c->rt &= (uint8_t)~VM_FOR_RT_BAD;
}

// For
VM_BLOCK_TYPE_DEFINE(VM_BLK_FOR, 5, .run = vm_blk_for, .check = vm_verify_for, .max_in = 3, .max_q = 1,
                     .state_len = sizeof(vm_for_code_t));
