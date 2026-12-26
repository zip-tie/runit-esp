/**
 * @file vm_block_if.c
 * @brief The IF block (VM_BLK_IF): a two-way flow router, driven by the enable and a condition formula.
 */
#include "kconfig/vm_core.h"
#include "vm_blocks.h"
#include "vm_expr_core.h"

/*
 *           -------------
 *  ->EN     |    IF     | ->ENO
 *  ->IN0..n |           | ->TRUE
 *           |           | ->FALSE
 *           -------------
 *
 *  VM_BLK_IF -- two-way flow router, enable-driven. The condition is a formula over its inputs (the bytecode of EXPR in
 *  its state, vm_expr_core.h; a plain condition is `in0`), non-zero is yes. The formula is checked at load as EXPR's.
 */

/** @brief The inputs of the IF block. */
typedef enum vm_in_if_e {
  VM_IN_IF_PIN_ANY = 0,  /**< Read by the formula by index, as EXPR's */
} vm_in_if_e;

/** @brief The outputs of the IF block. */
typedef enum vm_out_if_e {
  VM_OUT_IF_YES = 0,  /**< Taken when the condition is non-zero */
  VM_OUT_IF_NO,  /**< Taken when the condition is zero */
} vm_out_if_e;

#include "vm_branch_core.h"

/**
 * @brief Load-time check: the condition's bytecode is valid for the expression core.
 * @param[in] b The block
 * @return true when vm_expr_check accepts the bytecode
 */
static bool vm_verify_if(vm_block_h b) {
  return vm_expr_check(b, vm_expr_ops, VM_EXPR_OP_CNT);
}

/**
 * @brief The IF run function: evaluates the condition on each enabled pass and takes YES or NO. Neither output is taken
 * while disabled or when the formula fails. ENO is on when one is taken.
 * @param[in] b The block
 */
static VM_HOT void vm_blk_if(vm_block_h b) {
  vm_expr_code_t* c = (vm_expr_code_t*)vm_block_get_custom_data(b);
  uint8_t taken = VM_BRANCH_NONE;

  IF_BLOCK_ENABLED(b) {
    float r = 0.0f;
    if (vm_expr_eval_f(b, c, &r)) {
      c->rt &= (uint8_t)~VM_EXPR_RT_FAULTED;
      taken = (r != 0.0f) ? 0u : 1u;
    }
  }

  vm_branch_drive(b, taken);
  vm_block_set_eno(b, (taken != VM_BRANCH_NONE) && !vm_block_failed(b));
}

// If
VM_BLOCK_TYPE_DEFINE(VM_BLK_IF, 3, .run = vm_blk_if, .check = vm_verify_if, .max_in = CONFIG_VM_BLOCK_MAX_IN,
                     .min_q = 2, .max_q = 2, .state_len = sizeof(vm_expr_code_t));
