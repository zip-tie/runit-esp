/**
 * @file vm_value.c
 * @brief Whether the value an input names changed, and its checksum (vm_value.h).
 */
#include "vm_value.h"

#include "crc.h"

/** @brief The folder of a pointer value: what the slot an accessor with steps ends in points at, else the object itself. */
static vm_obj_h tree_of(const vm_accessor_t* acc, const vm_obj_payload_t* p) {
  return acc->count > 0u ? *(vm_obj_h*)p->ptr : p->owner;
}

/** @brief Whether `o` or anything under it changed since `from`; a tree too deep to walk counts as changed. */
static bool tree_changed(vm_obj_h o, vm_pass_t from, uint32_t depth) {
  if (o == NULL) {
    return false;
  }
  if (vm_obj_changed_since(o, from) || depth >= CONFIG_VM_DYN_MAX_DEPTH) {
    return true;
  }
  if (o->head.d.obj_t != VM_OBJ_PTR) {
    return false;
  }
  const uint16_t n = vm_obj_get_items_cnt(o);
  for (uint16_t i = 0; i < n; i++) {
    if (tree_changed(((vm_obj_h*)o->payload)[i], from, depth + 1u)) {
      return true;
    }
  }
  return false;
}

bool vm_value_changed(const vm_accessor_t* acc, const vm_obj_payload_t* p, vm_pass_t from) {
  // The owner of a slot holds its link; its other slots are not in the value.
  return vm_obj_changed_since(p->owner, from) || (p->type == VM_OBJ_PTR && tree_changed(tree_of(acc, p), from, 0u));
}

static uint32_t tree_sum(vm_obj_h o, uint32_t sum, uint32_t depth) {
  if (o == NULL || depth >= CONFIG_VM_DYN_MAX_DEPTH) {
    const uint8_t none = VM_OBJ_NONE;
    return crc32_ieee(sum, &none, sizeof none);
  }
  const uint8_t kind[2] = {o->head.d.obj_t, o->head.d.name_size};
  const uint16_t n = vm_obj_get_items_cnt(o);
  sum = crc32_ieee(sum, kind, sizeof kind);
  sum = crc32_ieee(sum, &n, sizeof n);
  sum = crc32_ieee(sum, o->payload + o->head.payload_size, o->head.d.name_size);
  if (o->head.d.obj_t != VM_OBJ_PTR) {
    return crc32_ieee(sum, o->payload, o->head.payload_size);
  }
  for (uint16_t i = 0; i < n; i++) {
    sum = tree_sum(((vm_obj_h*)o->payload)[i], sum, depth + 1u);
  }
  return sum;
}

uint32_t vm_value_sum(const vm_accessor_t* acc, const vm_obj_payload_t* p) {
  if (p->type == VM_OBJ_PTR) {
    return tree_sum(tree_of(acc, p), 0u, 0u);
  }
  return crc32_ieee(0u, p->ptr, (uint32_t)p->count << vm_type_shift(p->type));
}
