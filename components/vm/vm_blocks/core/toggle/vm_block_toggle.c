/**
 * @file vm_block_toggle.c
 * @brief The TOGGLE block (VM_BLK_TOGGLE): each rise of its enable turns the held output the other way.
 */

#include "vm_blocks.h"

/*
 *           -------------
 *  ->EN     |  TOGGLE   | ->ENO
 *  ->RESET  |           |
 *           -------------
 *
 *  VM_BLK_TOGGLE -- one button for on and off: ENO is a held level, off at the start of the program, that each rise of EN
 *  turns the other way. LATCH does it with two signals.
 *  - EN is the button, not a gate: the level holds after it falls. One that is on from the start is no press.
 *  - RESET keeps the level off while it is on, and wins over a press. Unwired it reads false.
 *  - A pass that cannot read EN or RESET keeps the level and drops ENO.
 */

#define VM_IN_TOGGLE_RESET 0

/** @brief What a TOGGLE block remembers between its passes, a bit each. */
typedef enum vm_toggle_flag_e : uint8_t {
  VM_TOGGLE_F_SAMPLED = 1u << 0,  /**< EN was sampled since the program started: PREV_EN is valid */
  VM_TOGGLE_F_PREV_EN = 1u << 1,  /**< EN on the pass before */
  VM_TOGGLE_F_ON      = 1u << 2,  /**< The held level */
} vm_toggle_flag_e;

/** @brief The state of a TOGGLE block, all its own. */
typedef struct __attribute__((aligned(4))) {
  vm_toggle_flag_e flags;
  uint8_t _pad[3];  /**< Padding to 4 bytes */
} vm_block_toggle_data_t;

_Static_assert(sizeof(vm_block_toggle_data_t) == 4, "vm_block_toggle_data_t must be 4 bytes");

/** @brief The flags after a pass with these signals. */
static vm_toggle_flag_e vm_toggle_step(vm_toggle_flag_e flags, bool en, bool reset) {
  const bool pressed = (flags & VM_TOGGLE_F_SAMPLED) && en && !(flags & VM_TOGGLE_F_PREV_EN);
  const bool on = !reset && ((flags & VM_TOGGLE_F_ON) != 0u) != pressed;
  return (uint8_t)(VM_TOGGLE_F_SAMPLED | (en ? VM_TOGGLE_F_PREV_EN : 0u) | (on ? VM_TOGGLE_F_ON : 0u));
}

/** @brief The TOGGLE run function: samples EN and RESET on every pass, ENO is the held level. */
static VM_HOT void vm_blk_toggle(vm_block_h b) {
  vm_block_toggle_data_t* state = (vm_block_toggle_data_t*)vm_block_get_custom_data(b);
  if (vm_block_first_run(b)) {
    state->flags = 0u;
  }
  const bool en = vm_block_is_enabled(b);
  bool reset = false;
  if (vm_block_check(b, VM_BLOCK_GET_PARAM(reset, b, VM_IN_TOGGLE_RESET, false)) && !vm_block_failed(b)) {
    state->flags = vm_toggle_step(state->flags, en, reset);
  }
  vm_block_set_eno(b, !vm_block_failed(b) && (state->flags & VM_TOGGLE_F_ON));
}

// Toggle
VM_BLOCK_TYPE_DEFINE(VM_BLK_TOGGLE, 30, .run = vm_blk_toggle, .max_in = 1, .min_en = 1,
                     .state_len = sizeof(vm_block_toggle_data_t));
