/**
 * @file vm_obj_access.c
 * @brief Object access and resolution public API implementation (vm_obj_access.h).
 */

#include "vm_obj_access.h"
#include "vm_errors.h"


/*
 * Object Access & Resolution Public APIs
 *
 * Logic Flow:
 *   1. Read APIs (vm_obj_get_obj)
 *   2. Raw data (vm_obj_data_range)
 *   3. Link API (vm_obj_link_direct)
 *   4. Object IDs (vm_obj_get_id)
 */

// ===========================================================================
// 1. Read APIs
// ===========================================================================

err_h vm_obj_get_obj(vm_obj_h* target, const vm_accessor_t* source) {
  ERR_CHECK(target != NULL, ERR_NULL_PTR);
  *target = NULL;
  vm_obj_payload_t p;
  ERR_TRY(vm_acc_resolve(source, &p));

  // A chain landing on a pointer element means "the object behind this
  // slot" (the point of a switch/demux cell), so follow it. `count > 0`
  // matters: a chainless accessor names the object itself, so a PTR
  // container must come back as-is rather than silently substituting child[0].
  if (source->count > 0 && p.type == VM_OBJ_PTR && p.ptr && p.count >= 1) {
    vm_obj_h linked = *(vm_obj_h*)p.ptr;
    if (!linked) {
      return ERR_NEW(ERR_VM_ACC_NULL_OBJ, .id = source->id, .chain_pos = source->count, .parent_id = vm_obj_get_id(p.owner));
    }
    *target = linked;
    return NULL;
  }

  *target = p.owner;
  return NULL;
}

// ===========================================================================
// 2. Raw data
// ===========================================================================

err_h vm_obj_data_range(vm_obj_h obj, uint16_t id, uint16_t start_idx, uint16_t len, uint8_t width) {
  const uint16_t items = vm_obj_get_items_cnt(obj);
  if (width == 0 || (len % width) != 0) {
    return ERR_NEW(ERR_VM_LOAD_DATA_RANGE, .id = id, .start_idx = start_idx, .len = len, .items = items);
  }
  const uint16_t n = (uint16_t)(len / width);
  if ((uint32_t)start_idx + n > items) {
    return ERR_NEW(ERR_VM_LOAD_DATA_RANGE, .id = id, .start_idx = start_idx, .len = n, .items = items);
  }
  return NULL;
}

// ===========================================================================
// 3. Link API
// ===========================================================================

err_h vm_obj_link_direct(vm_obj_h cell, uint16_t index, vm_obj_h child) {
  ERR_CHECK(cell != NULL, ERR_NULL_PTR);
  ERR_CHECK(child != NULL, ERR_NULL_PTR);
  if (!cell->head.f.mutable) return vm_obj_not_mutable_err(vm_obj_get_id(cell));
  vm_obj_payload_t slot = obj_elem(cell, index);
  if (!slot.ptr) return vm_obj_oob_err(vm_obj_get_id(cell), index);
  if (slot.type != VM_OBJ_PTR) return vm_obj_not_ptr_err(vm_obj_get_id(cell), slot.type);
  return slot_store(cell, (vm_obj_h*)slot.ptr, child);
}

// ===========================================================================
// 4. Object IDs
// ===========================================================================

/** @brief Monotonic pass counter used to detect object writes since a previous watermark. */
vm_pass_t g_vm_pass = 1u;

uint16_t vm_obj_get_id(vm_obj_h obj) {
  if (!obj) return VM_ID_NONE;
  if (vm_obj_is_dynamic(obj)) {
    uint16_t did = vm_obj_dyn_get_id(obj);
    return (did != VM_ID_NONE) ? (did | VM_OBJ_ID_DYN_BIT) : VM_ID_NONE;
  }
  const vm_registry_t* g = &g_vm_store.reg[VM_REG_OBJ];
  if (g && g->items) {
    for (uint16_t i = 0; i < g->count; ++i) {
      if (g->items[i] == (void*)obj) return i;
    }
  }
  return VM_ID_NONE;
}
