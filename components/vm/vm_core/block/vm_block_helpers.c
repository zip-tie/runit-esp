/**
 * @file vm_block_helpers.c
 * @brief Out-of-line block plumbing: the user mutation boundary for block objects (vm_block_obj_*).
 */
#include "vm_block_helpers.h"
#include "vm_obj_access.h"


// --- User Mutation Boundaries (vm_block_obj_*) ---

err_h vm_block_obj_copy_content(const vm_accessor_t* source, const vm_accessor_t* target) {
  return vm_internal_obj_copy_content(source, target);
}

err_h vm_block_obj_clone_into(const vm_accessor_t* source, const vm_accessor_t* target) {
  return vm_internal_obj_clone_into(source, target);
}
