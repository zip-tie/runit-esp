/**
 * @file vm_block_helpers.c
 * @brief Out-of-line block plumbing: text writes and the user mutation boundary for block objects (vm_block_obj_*).
 */
#include "vm_block_helpers.h"
#include <string.h>
#include "vm_errors.h"
#include "vm_obj_access.h"


// --- Text ---

static bool text_differs(vm_obj_h out, const char* text, size_t copy) {
  if (memcmp(out->payload, text, copy) != 0) return true;
  for (size_t i = copy; i < out->head.payload_size; i++) {
    if (out->payload[i] != 0u) return true;
  }
  return false;
}

err_h vm_block_text_write(vm_obj_h out, const char* text, size_t len) {
  if (!out) return vm_obj_null_obj_err();
  if (!out->head.f.mutable) return vm_obj_not_mutable_err(vm_obj_get_id(out));
  const size_t cap  = out->head.payload_size;
  const size_t copy = len < cap ? len : cap;
  if (vm_obj_write_counts(out, text_differs(out, text, copy))) {
    memcpy(out->payload, text, copy);
    memset(out->payload + copy, 0, cap - copy);
    vm_obj_touch(out);
  }
  return NULL;
}

err_h vm_block_obj_text(vm_obj_h* text, const vm_accessor_t* acc) {
  *text = NULL;
  vm_obj_h obj = NULL;
  ERR_TRY(vm_obj_get_obj(&obj, acc));
  if (obj->head.d.obj_t != VM_OBJ_STR) {
    return ERR_NEW(ERR_VM_ACC_TYPE_MISMATCH, .id = acc->id, .chain_pos = acc->count, .expected = VM_OBJ_STR,
                   .actual = (uint8_t)obj->head.d.obj_t, .obj_id = vm_obj_get_id(obj));
  }
  *text = obj;
  return NULL;
}


// --- User Mutation Boundaries (vm_block_obj_*) ---

err_h vm_block_obj_copy_content(const vm_accessor_t* source, const vm_accessor_t* target) {
  return vm_internal_obj_copy_content(source, target);
}

err_h vm_block_obj_clone_into(const vm_accessor_t* source, const vm_accessor_t* target) {
  return vm_internal_obj_clone_into(source, target);
}

err_h vm_block_obj_set_text(const vm_accessor_t* target, const char* text, size_t len) {
  vm_obj_h obj = NULL;
  ERR_TRY(vm_block_obj_text(&obj, target));
  ERR_TRY(vm_internal_obj_writable(obj));
  return vm_block_text_write(obj, text, len);
}
