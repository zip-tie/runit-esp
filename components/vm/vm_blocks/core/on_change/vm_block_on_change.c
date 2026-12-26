/**
 * @file vm_block_on_change.c
 * @brief The ON_CHANGE block (VM_BLK_ON_CHANGE): a one-pass pulse when a value of any kind is not what it was.
 */
#include <string.h>

#include "vm_blocks.h"
#include "vm_value.h"

/*
 *           -------------
 *  ->EN     | ON_CHANGE | ->ENO
 *  ->VALUE  |           |
 *           -------------
 *
 *  VM_BLK_ON_CHANGE -- pulses ENO on each enabled pass that finds VALUE other than at the look before: a number, a text,
 *  an array, or a folder with everything under it. EDGE does it for a true / false signal.
 *  - The first look after a start of the program only takes the value.
 *  - Not enabled it does not look. The next look compares with the last one, so a change in between pulses then: the
 *    block may be enabled by the pulse of the block that makes the value.
 *  - It compares values, not writes: the same value again, or one there and back between two looks, is no change.
 */

#define VM_IN_ON_CHANGE_VALUE 0

/** @brief The state of an ON_CHANGE block, all its own. */
typedef struct __attribute__((aligned(4))) {
  uint32_t from;    /**< The window of the last look (vm_obj_changed_since) */
  uint32_t seen;    /**< Where the value was then: a wire with an index may pick another one */
  uint32_t sum;     /**< Its checksum then */
  uint8_t looked;   /**< 1: looked at since the program started */
  uint8_t _pad[3];  /**< Padding to 16 bytes */
} vm_block_on_change_data_t;

_Static_assert(sizeof(vm_block_on_change_data_t) == 16, "vm_block_on_change_data_t must be 16 bytes");

/** @brief One look. @return Whether the value is not what it was at the last one. */
static bool vm_on_change_look(vm_block_h b, vm_block_on_change_data_t* d) {
  const vm_accessor_t* acc = vm_block_get_inputs(b)[VM_IN_ON_CHANGE_VALUE];
  vm_obj_payload_t p;
  BLOCK_CALL(vm_acc_resolve(acc, &p), b);
  if (vm_block_failed(b) || p.count == 0u || p.ptr == NULL) {
    return false;
  }
  const uint32_t seen = (uint32_t)(uintptr_t)p.ptr;
  if (d->looked && seen == d->seen && !vm_value_changed(acc, &p, d->from)) {
    return false;
  }
  const uint32_t sum = vm_value_sum(acc, &p);
  const bool changed = d->looked && sum != d->sum;
  *d = (vm_block_on_change_data_t){.from = g_vm_pass, .seen = seen, .sum = sum, .looked = 1u};
  return changed;
}

/** @brief The ON_CHANGE run function. */
static VM_HOT void vm_blk_on_change(vm_block_h b) {
  vm_block_on_change_data_t d;
  memcpy(&d, vm_block_get_custom_data(b), sizeof(d));
  if (vm_block_first_run(b)) {
    d.looked = 0u;
  }
  const bool changed = vm_block_is_enabled(b) && vm_on_change_look(b, &d);
  memcpy(vm_block_get_custom_data(b), &d, sizeof(d));
  vm_block_set_eno(b, changed);
}

// On change
VM_BLOCK_TYPE_DEFINE(VM_BLK_ON_CHANGE, 29, .run = vm_blk_on_change, .max_in = 1, .required_in = 0x1u,
                     .state_len = sizeof(vm_block_on_change_data_t));
