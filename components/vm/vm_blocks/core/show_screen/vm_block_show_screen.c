/**
 * @file vm_block_show_screen.c
 * @brief The SHOW_SCREEN block (VM_BLK_SHOW_SCREEN): shows a screen of the display on each rising edge of EN, or keeps an element of
 * a screen shown or hidden while EN is on.
 */
#include "vm_blocks.h"

#include <string.h>

#include "vm_screen_adapter.h"

/*
 *           ---------------
 *  ->EN     |             | ->ENO
 *           | SHOW_SCREEN |
 *           ---------------
 *
 *  VM_BLK_SHOW_SCREEN -- Shows a screen of this board's display (sys_screen.md), or shows or hides an element of a
 *  screen, by its ID, the one the app gave it (screens and elements share one ID space).
 *
 *  VM_SHOW_SCREEN:
 *  - Fires once per rising edge of its enable: a pulse from EDGE, PERIODIC or an event fires it once per pulse; a
 *    block with no enable sources fires once, when the program starts.
 *  - The SHOW is queued (vm_screen_adapter_show) and runs on the render task, never inside the pass. A screen the
 *    board has not is refused there and reported by the router.
 *  - ENO pulses on the pass the SHOW was queued.
 *
 *  VM_SHOW_WHILE_ON, VM_HIDE_WHILE_ON:
 *  - The element is shown (hidden) while EN is on, the other way while it is off: said on the first pass and on each
 *    change (vm_screen_adapter_set_visible). One that did not fit the router's queue goes on the next pass.
 *  - ENO pulses on the pass it was queued.
 */

/** @brief What the block does with its object (its state's `mode`). Wire format: never renumber. */
typedef enum vm_show_mode_e : uint8_t {
  VM_SHOW_SCREEN   = 0, /**< Shows the screen on each rising enable */
  VM_SHOW_WHILE_ON = 1, /**< The element is shown while enabled, else hidden */
  VM_HIDE_WHILE_ON = 2, /**< The element is hidden while enabled, else shown */
} vm_show_mode_e;

/** @brief What a SHOW_SCREEN block remembers between its passes, a bit each. */
typedef enum vm_show_screen_flag_e : uint8_t {
  /** @brief The enable of the previous pass (an element: the one last queued). */
  VM_SHOW_SCREEN_F_PREV_EN = 1u << 0,
  /** @brief An element: PREV_EN was queued since the program started. */
  VM_SHOW_SCREEN_F_SENT    = 1u << 1,
} vm_show_screen_flag_e;

/** @brief The state of a SHOW_SCREEN block: what it shows, how, and the enable last seen. */
typedef struct __attribute__((aligned(4))) {
  uint8_t id;       /**< The screen or the element: its ID on the board, never 0 */
  vm_show_screen_flag_e flags;
  vm_show_mode_e mode;
  uint8_t _pad;     /**< Padding to 4 bytes */
} vm_block_show_screen_data_t;

_Static_assert(sizeof(vm_block_show_screen_data_t) == 4, "vm_block_show_screen_data_t must be 4 bytes");

/**
 * @brief Load-time check: the ID is non-zero, the mode known.
 * @param[in] b The block.
 * @return true when the state is valid.
 */
static bool vm_verify_show_screen(vm_block_h b) {
  vm_block_show_screen_data_t d;
  memcpy(&d, vm_block_get_custom_data(b), sizeof(d));
  return d.id != 0u && d.mode <= VM_HIDE_WHILE_ON;
}

/**
 * @brief The pass of an element: queues whether it is shown when that is not what was queued last.
 * @param[in]     b     The block.
 * @param[in,out] state Its state.
 * @param[in]     en    Its enable now.
 */
static void show_element(vm_block_h b, vm_block_show_screen_data_t* state, bool en) {
  const vm_show_screen_flag_e now = VM_SHOW_SCREEN_F_SENT | (en ? VM_SHOW_SCREEN_F_PREV_EN : 0u);
  bool queued = false;
  if (vm_block_first_run(b)) state->flags = 0u;
  if (state->flags != now) {
    err_h e = vm_screen_adapter_set_visible(state->id, en == (state->mode == VM_SHOW_WHILE_ON));
    queued = e == NULL;
    err_free(e);  // the router's queue is full: the next pass sends it
    if (queued) state->flags = now;
  }
  vm_block_set_eno(b, queued);
}

/**
 * @brief The SHOW_SCREEN run function: a screen is queued on each rising edge of EN, an element on each change of it;
 * ENO pulses.
 * @param[in] b The block.
 */
static VM_HOT void vm_blk_show_screen(vm_block_h b) {
  vm_block_show_screen_data_t* state = (vm_block_show_screen_data_t*)vm_block_get_custom_data(b);

  const bool en = vm_block_is_enabled(b);
  if (state->mode != VM_SHOW_SCREEN) {
    show_element(b, state, en);
    return;
  }
  const bool rising = en && (vm_block_first_run(b) || !(state->flags & VM_SHOW_SCREEN_F_PREV_EN));
  state->flags = (uint8_t)(en ? (state->flags | VM_SHOW_SCREEN_F_PREV_EN) : (state->flags & ~VM_SHOW_SCREEN_F_PREV_EN));

  if (!rising) {
    vm_block_set_eno(b, false);
    return;
  }
  BLOCK_CALL(vm_screen_adapter_show(state->id), b);
  vm_block_set_eno(b, !vm_block_failed(b));
}

// Show
VM_BLOCK_TYPE_DEFINE(VM_BLK_SHOW_SCREEN, 19, .run = vm_blk_show_screen, .check = vm_verify_show_screen,
                     .state_len = sizeof(vm_block_show_screen_data_t));
