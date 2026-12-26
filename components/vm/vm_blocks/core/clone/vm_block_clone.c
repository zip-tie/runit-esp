/**
 * @file vm_block_clone.c
 * @brief The CLONE block (VM_BLK_CLONE): copies a source tree into a destination cell, reshaping the cell's tree when the
 * source's shape changes.
 */
#include "vm_blocks.h"

/*
 *           -------------
 *  ->EN     |           | ->ENO
 *  ->SOURCE |   CLONE   |
 *  ->CELL   |           |
 *           -------------
 *
 *  VM_BLK_CLONE -- Dynamic tree clone (IN0: src -> IN1: pointer cell). Runs on every enabled pass; stateless.
 *  Like SET, but builds or reshapes the destination heap tree (vm_obj_dyn) dynamically to match
 *  source schema, then refills values without allocation on subsequent passes.
 */

/** @brief The inputs of the CLONE block: the source tree and the pointer cell that holds the copy. */
typedef enum vm_in_clone_e {
  VM_IN_CLONE_SOURCE = 0,
  VM_IN_CLONE_CELL,
} vm_in_clone_e;

/**
 * @brief The CLONE run function: on each enabled pass copies the source into the cell; ENO is on when the copy completes
 * without a failure.
 * @param[in] b The block
 */
static VM_HOT void vm_blk_clone(vm_block_h b) {
  const vm_accessor_t* src = vm_block_get_inputs(b)[VM_IN_CLONE_SOURCE];
  const vm_accessor_t* cell = vm_block_get_inputs(b)[VM_IN_CLONE_CELL];

  /* On every pass the block is enabled. Cheap when nothing changed shape: the copy already in the cell is refilled in
     place; a new tree is built only when the source's shape (or a name in it) changes. */
  IF_BLOCK_ENABLED(b) {
    BLOCK_CALL(vm_block_obj_clone_into(src, cell), b);
    vm_block_set_eno(b, !vm_block_failed(b));
    return;
  }
  vm_block_set_eno(b, false);
}

// Clone
VM_BLOCK_TYPE_DEFINE(VM_BLK_CLONE, 7, .run = vm_blk_clone, .max_in = 2, .required_in = 0x3u);
