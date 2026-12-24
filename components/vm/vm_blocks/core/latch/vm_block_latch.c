/**
 * @file vm_block_latch.c
 * @brief The LATCH block (VM_BLK_LATCH): a bistable (SR or RS) held level, set by its enable and cleared by RESET.
 */
#include "vm_blocks.h"

/*
 *           -------------
 *  ->EN     |           | ->ENO
 *  ->RESET  |   LATCH   |
 *           -------------
 *
 *  VM_BLK_LATCH -- Bistable (IEC 61131-3 SR / RS). Turns a one-pass pulse (EDGE,
 *  PERIODIC, an event) into a held level, so anything time-based below it can
 *  accumulate: event -> latch -> wait -> act.
 *
 *    set dominant   (SR): ENO = EN or (ENO and not RESET)
 *    reset dominant (RS): ENO = not RESET and (EN or ENO)
 *
 *  EN sets the held state; RESET clears it even when EN is false. RESET may be
 *  unwired (reads false), but EN must have at least one source. ENO reflects the
 *  held state, so it remains true after a one-pass EN pulse until RESET wins.
 */

/** @brief Which signal wins when the enable and RESET are both true. */
typedef enum {
  VM_LATCH_SET_DOMINANT = 0,  /**< When EN and RESET are both true the output is set */
  VM_LATCH_RESET_DOMINANT = 1,  /**< When EN and RESET are both true the output is reset */
  VM_LATCH_MODE_CNT = 2,
} vm_latch_mode_e;

/** @brief Bit of the block's flags: the held state (ENO) as of the last pass. */
#define VM_LATCH_F_HELD (1u << 0)

/** @brief The state of a LATCH block: its mode and its held state. */
typedef struct __attribute__((aligned(4))) {
  uint8_t mode;  /**< Which signal wins when EN and RESET are true (vm_latch_mode_e) */
  uint8_t flags;  /**< VM_LATCH_F_* bits */
  uint16_t _pad;  /**< Padding to 4 bytes */
} vm_block_latch_data_t;

_Static_assert(sizeof(vm_block_latch_data_t) == 4, "vm_block_latch_data_t must be 4 bytes");

/** @brief The inputs of the LATCH block. */
typedef enum vm_in_latch_e {
  VM_IN_LATCH_RESET = 0,  /**< Clears the held state; unwired reads false */
} vm_in_latch_e;

#include <string.h>

/**
 * @brief Load-time check: the mode is a known one.
 * @param[in] b The block
 * @return true when the mode is in range
 */
static bool vm_verify_latch(vm_block_h b) {
  vm_block_latch_data_t d;
  memcpy(&d, vm_block_get_custom_data(b), sizeof(d));
  return d.mode < VM_LATCH_MODE_CNT;
}

/**
 * @brief The held state after a pass: SR holds when set or held without reset; RS holds when not reset and set or held.
 * @param[in] mode  The mode, vm_latch_mode_e
 * @param[in] held  The held state before the pass
 * @param[in] set   The enable
 * @param[in] reset RESET
 * @return The held state after the pass
 */
static bool vm_latch_step(uint8_t mode, bool held, bool set, bool reset) {
  return (mode == VM_LATCH_RESET_DOMINANT) ? (!reset && (set || held)) : (set || (held && !reset));
}

/**
 * @brief The LATCH run function: the enable sets the held state, RESET clears it, and ENO shows the held state.
 * EN is Set, not an execution gate: RESET is always read, so the state holds after EN falls. A failed RESET read
 * keeps the state and drops ENO for this pass.
 * @param[in] b The block
 */
static void vm_blk_latch(vm_block_h b) {
  vm_block_latch_data_t state;
  memcpy(&state, vm_block_get_custom_data(b), sizeof(state));
  const bool held = (state.flags & VM_LATCH_F_HELD) != 0;

  const bool set = vm_block_is_enabled(b);
  bool reset = false;
  if (!vm_block_check(b, VM_BLOCK_GET_PARAM(reset, b, VM_IN_LATCH_RESET, false)) || vm_block_failed(b)) {
    vm_block_set_eno(b, false);
    return;
  }

  const bool next = vm_latch_step(state.mode, held, set, reset);
  state.flags = (uint8_t)((state.flags & ~VM_LATCH_F_HELD) | (next ? VM_LATCH_F_HELD : 0u));
  memcpy(vm_block_get_custom_data(b), &state, sizeof(state));
  vm_block_set_eno(b, next);
}

// Latch
VM_BLOCK_TYPE_DEFINE(VM_BLK_LATCH, 12, .run = vm_blk_latch, .check = vm_verify_latch, .max_in = 1, .min_en = 1,
                     .state_len = sizeof(vm_block_latch_data_t));
