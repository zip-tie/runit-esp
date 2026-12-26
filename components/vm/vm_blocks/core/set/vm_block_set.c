/**
 * @file vm_block_set.c
 * @brief The SET block (VM_BLK_SET): copies SOURCE into DST (or writes a constant when SOURCE is unwired) on each
 * enabled pass.
 */
#include <math.h>
#include <string.h>
#include "vm_blocks.h"

/*
 *           -------------
 *  ->EN     |           | ->ENO
 * (->SOURCE)|    SET    |
 *  ->DST    |           |
 *           -------------
 *
 *  VM_BLK_SET -- EN -> DST = SOURCE, on every pass the block is enabled.
 *  Copies whole trees into an existing matching shape without allocation. Types and
 *  element counts must match exactly (no conversion). Both pins are inputs; ENO
 *  signals a write completed this pass.
 *
 *  Constant mode: with SOURCE unwired the block writes its `value` constant to the first
 *  scalar of DST (converted to DST's type: rounded, saturated) instead of copying.
 *  A state longer than its struct holds a text constant instead: NUL-terminated bytes, written to
 *  the text DST names (cut to its size, the rest zeroed).
 */

/** @brief The state of a SET block: the constant written while SOURCE is unwired. The bytes after it, if any, are a text
 * constant with its NUL, written in place of `value`. */
typedef struct __attribute__((aligned(4))) {
  float   value;   /**< Constant scalar value used in constant mode */
  uint8_t _pad[4]; /**< Padding to 8 bytes */
} vm_block_set_data_t;

_Static_assert(sizeof(vm_block_set_data_t) == 8, "vm_block_set_data_t must be 8 bytes");

/** @brief The inputs of the SET block. */
typedef enum vm_in_set_e {
  VM_IN_SET_SOURCE = 0,   /**< The object to copy; leave unwired to write the Value constant instead */
  VM_IN_SET_DESTINATION,  /**< The destination object to write */
} vm_in_set_e;

static const char* set_text(vm_block_h b) {
  return (const char*)vm_block_get_custom_data(b) + sizeof(vm_block_set_data_t);
}

static size_t set_text_size(vm_block_h b) {
  return b->cfg.custom_len - sizeof(vm_block_set_data_t);
}

/**
 * @brief Load-time check: the constant value is finite, the text constant ends with its NUL.
 * @param[in] b The block.
 * @return true when the state is valid.
 */
static bool vm_verify_set(vm_block_h b) {
  vm_block_set_data_t data;
  memcpy(&data, vm_block_get_custom_data(b), sizeof(data));
  const size_t size = set_text_size(b);
  return isfinite(data.value) && (size == 0u || set_text(b)[size - 1u] == '\0');
}

/**
 * @brief The SET run function: copies SOURCE to DST (or writes the constant if SOURCE is unwired) when enabled; sets ENO on
 * completion.
 * @param[in] b The block.
 */
static VM_HOT void vm_blk_set(vm_block_h b) {
  const vm_block_set_data_t* d = (const vm_block_set_data_t*)vm_block_get_custom_data(b);
  const vm_accessor_t* src = vm_block_get_inputs(b)[VM_IN_SET_SOURCE];
  const vm_accessor_t* dst = vm_block_get_inputs(b)[VM_IN_SET_DESTINATION];

  IF_BLOCK_ENABLED(b) {
    if (src) {
      BLOCK_CALL(vm_block_obj_copy_content(src, dst), b);
    } else if (set_text_size(b) > 0u) {
      BLOCK_CALL(vm_block_obj_set_text(dst, set_text(b), strlen(set_text(b))), b);
    } else {
      BLOCK_CALL(VM_OBJ_SET_SCALAR_USR(d->value, dst), b);
    }
    vm_block_set_eno(b, !vm_block_failed(b));
    return;
  }
  vm_block_set_eno(b, false);
}

// Set
VM_BLOCK_TYPE_DEFINE(VM_BLK_SET, 6, .run = vm_blk_set, .check = vm_verify_set, .max_in = 2, .required_in = 0x2u,
                     .state_len = sizeof(vm_block_set_data_t));
