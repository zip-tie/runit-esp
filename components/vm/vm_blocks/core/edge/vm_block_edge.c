/**
 * @file vm_block_edge.c
 * @brief The EDGE block (VM_BLK_EDGE): a one-pass pulse when its enable rises, falls, or changes.
 */
#include <string.h>
#include "vm_blocks.h"

/*
 *           -------------
 *  ->EN     |   EDGE    | ->ENO
 *           -------------
 *
 * VM_BLK_EDGE -- one-pass pulse when the combined EN level rises, falls, or
 * changes in either direction. The block samples EN on every pass, including
 * passes when it is false. The first sample establishes the initial level.
 */

/** @brief The change of the enable that pulses the output (the block's edge type). */
typedef enum {
  VM_EDGE_RISING = 0,  /**< The enable changes from false to true */
  VM_EDGE_FALLING = 1,  /**< The enable changes from true to false */
  VM_EDGE_BOTH = 2,  /**< The enable changes in either direction */
  VM_EDGE_TYPE_CNT = 3,
} vm_edge_type_e;

/** @brief Bit of the block's flags: the enable has been sampled, so `previous` is valid. */
#define VM_EDGE_F_INITIALIZED (1u << 0)

/** @brief The state of an EDGE block: its edge type and the enable's last sampled level. */
typedef struct __attribute__((aligned(4))) {
  uint8_t edge_type;  /**< Which change of the enable makes the block pulse its output */
  uint8_t flags;  /**< VM_EDGE_F_* bits */
  uint8_t previous;  /**< The enable's level on the last sampled pass: 1 true, 0 false */
  uint8_t _pad;  /**< Padding to 4 bytes */
} vm_block_edge_data_t;

_Static_assert(sizeof(vm_block_edge_data_t) == 4, "vm_block_edge_data_t must be 4 bytes");

/**
 * @brief Writes the initial state of an EDGE block into its custom data: the edge type, nothing sampled yet.
 * @param[out] buffer The block's custom data (sizeof(vm_block_edge_data_t) bytes)
 * @param[in]  type   The edge type to pulse on
 */
static inline void vm_edge_init(void* buffer, vm_edge_type_e type) {
  const vm_block_edge_data_t data = {.edge_type = (uint8_t)type};
  memcpy(buffer, &data, sizeof(data));
}

#include <string.h>

/**
 * @brief Load-time check: the edge type is one of the known ones.
 * @param[in] b The block
 * @return true when edge_type is below VM_EDGE_TYPE_CNT
 */
static bool vm_verify_edge(vm_block_h b) {
  vm_block_edge_data_t state;
  memcpy(&state, vm_block_get_custom_data(b), sizeof(state));
  return state.edge_type < VM_EDGE_TYPE_CNT;
}

/**
 * @brief The EDGE run function: samples the enable on every pass, and pulses ENO on the pass of a matching change.
 * A false enable is sampled, not skipped. A failed enable read emits no pulse and keeps the previous sample.
 * @param[in] b The block
 */
static void vm_blk_edge(vm_block_h b) {
  const bool current = vm_block_is_enabled(b);
  if (vm_block_failed(b)) {
    vm_block_set_eno(b, false);
    return;
  }

  vm_block_edge_data_t state;
  memcpy(&state, vm_block_get_custom_data(b), sizeof(state));
  bool fired = false;
  if (state.flags & VM_EDGE_F_INITIALIZED) {
    const bool rising = !state.previous && current;
    const bool falling = state.previous && !current;
    fired = state.edge_type == VM_EDGE_RISING ? rising : state.edge_type == VM_EDGE_FALLING ? falling : rising || falling;
  }
  state.previous = current ? 1u : 0u;
  state.flags |= VM_EDGE_F_INITIALIZED;
  memcpy(vm_block_get_custom_data(b), &state, sizeof(state));
  vm_block_set_eno(b, fired);
}

// Edge
VM_BLOCK_TYPE_DEFINE(VM_BLK_EDGE, 8, .run = vm_blk_edge, .check = vm_verify_edge, .min_en = 1,
                     .state_len = sizeof(vm_block_edge_data_t));
