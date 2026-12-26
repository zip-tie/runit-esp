/**
 * @file vm_block_switch.c
 * @brief The SWITCH block (VM_BLK_SWITCH): up to 16-way branch router, each case with the number or the text it stands for.
 */
#include <string.h>
#include "vm_blocks.h"

#include "kconfig/vm_core.h"
/*
 *           -------------
 *  ->EN     |  SWITCH   | ->ENO
 *  ->SEL    |           | ->CASE0..n
 *           -------------
 *
 *  VM_BLK_SWITCH -- up to 16-way flow router. Drives the first case whose value SEL has, none
 *  when no case has it. The values follow the head of the state, one per output: numbers
 *  (SEL rounded), or texts (SEL is a text, read up to its NUL).
 */

/** @brief What the cases of a SWITCH block are (its state's `kind`). */
typedef enum vm_switch_kind_e {
  VM_SWITCH_NUMBERS = 0,  /**< an i32 per case */
  VM_SWITCH_TEXTS,        /**< a NUL-terminated text per case */
} vm_switch_kind_e;

/** @brief The head of a SWITCH block's state; the values of its cases follow. */
typedef struct __attribute__((aligned(4))) {
  uint8_t kind;    /**< vm_switch_kind_e */
  uint8_t _pad[3]; /**< Padding to 4 bytes */
} vm_block_switch_data_t;

_Static_assert(sizeof(vm_block_switch_data_t) == 4, "vm_block_switch_data_t must be 4 bytes");

/** @brief The inputs of the SWITCH block. */
typedef enum vm_in_switch_e {
  VM_IN_SWITCH_SELECTOR = 0,  /**< The number or the text the cases are compared with */
} vm_in_switch_e;

/** @brief The outputs of the SWITCH block. */
typedef enum vm_out_switch_e {
  VM_OUT_SWITCH_BRANCH_ANY = 0,  /**< One boolean branch output per case, 0..15 */
} vm_out_switch_e;

#include "vm_branch_core.h"

static uint8_t switch_kind(vm_block_h b) {
  return ((const vm_block_switch_data_t*)vm_block_get_custom_data(b))->kind;
}

static const uint8_t* switch_values(vm_block_h b) {
  return (const uint8_t*)vm_block_get_custom_data(b) + sizeof(vm_block_switch_data_t);
}

/**
 * @brief Load-time check: a value for each case, the last text ended.
 * @param[in] b The block.
 * @return true when the state is valid.
 */
static bool vm_verify_switch(vm_block_h b) {
  const uint8_t* v    = switch_values(b);
  const size_t   size = b->cfg.custom_len - sizeof(vm_block_switch_data_t);
  if (switch_kind(b) == VM_SWITCH_NUMBERS) return size == b->cfg.q_cnt * sizeof(int32_t);
  if (switch_kind(b) != VM_SWITCH_TEXTS || size == 0u || v[size - 1u] != '\0') return false;
  size_t texts = 0;
  for (size_t i = 0; i < size; i++) texts += v[i] == '\0';
  return texts == b->cfg.q_cnt;
}

static uint8_t find_number(vm_block_h b, int32_t sel) {
  const uint8_t* v = switch_values(b);
  for (uint8_t i = 0; i < b->cfg.q_cnt; i++, v += sizeof(int32_t)) {
    if (memcmp(v, &sel, sizeof(sel)) == 0) return i;
  }
  return VM_BRANCH_NONE;
}

static uint8_t find_text(vm_block_h b, vm_obj_h sel) {
  const char*  v    = (const char*)switch_values(b);
  const char*  text = (const char*)sel->payload;
  const size_t len  = strnlen(text, sel->head.payload_size);
  for (uint8_t i = 0; i < b->cfg.q_cnt; i++, v += strlen(v) + 1u) {
    if (strlen(v) == len && memcmp(v, text, len) == 0) return i;
  }
  return VM_BRANCH_NONE;
}

/**
 * @brief Finds the case SEL has the value of.
 * @param[in]  b     The block.
 * @param[out] taken Its output, or VM_BRANCH_NONE.
 * @return NULL, or the error of the read; ERR_VM_ACC_TYPE_MISMATCH when the cases are texts and SEL is none.
 */
static MUST_USE err_h switch_select(vm_block_h b, uint8_t* taken) {
  const vm_accessor_t* in = vm_block_get_inputs(b)[VM_IN_SWITCH_SELECTOR];
  if (switch_kind(b) == VM_SWITCH_NUMBERS) {
    int32_t sel = 0;
    ERR_TRY(VM_OBJ_SCALAR_GET(sel, in));
    *taken = find_number(b, sel);
    return NULL;
  }
  vm_obj_h sel = NULL;
  ERR_TRY(vm_block_obj_text(&sel, in));
  *taken = find_text(b, sel);
  return NULL;
}

/**
 * @brief The SWITCH run function: activates the output of the case the selector has the value of when enabled, else none.
 * @param[in] b The block.
 */
static VM_HOT void vm_blk_switch(vm_block_h b) {
  uint8_t taken = VM_BRANCH_NONE;

  IF_BLOCK_ENABLED(b) {
    BLOCK_CALL(switch_select(b, &taken), b);
  }

  vm_branch_drive(b, taken);
  vm_block_set_eno(b, (taken != VM_BRANCH_NONE) && !vm_block_failed(b));
}

// Switch
VM_BLOCK_TYPE_DEFINE(VM_BLK_SWITCH, 4, .run = vm_blk_switch, .check = vm_verify_switch, .max_in = 1, .min_q = 1, .max_q = CONFIG_VM_BLOCK_MAX_OUT,
                     .required_in = 0x1u, .state_len = sizeof(vm_block_switch_data_t));
