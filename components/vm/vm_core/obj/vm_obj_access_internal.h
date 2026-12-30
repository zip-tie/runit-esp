/**
 * @file vm_obj_access_internal.h
 * @brief Shared internal object engines, indexing helpers and scalar conversion/store primitives (not consumer APIs).
 */

#pragma once
#include <string.h>

#include "vm_obj_access_core.h"

/**
 * @brief Checks that a user (block SET, CLONE, an override) may write `obj`: it exists, is mutable and is not
 * `usr_protected`.
 * @param[in] obj  Target object handle.
 * @return NULL when writable, or permission/null error.
 */
MUST_USE err_h vm_internal_obj_writable(vm_obj_h obj);

/**
 * @brief Validates the target tree and copies values between accessors without allocating. A failure leaves the
 * destination as it was. Requires single-writer execution; overlapping source leaves follow slot order.
 * @param[in] source Source accessor.
 * @param[in] target Destination accessor.
 * @return NULL on success, or validation/copy error.
 */
MUST_USE err_h vm_internal_obj_copy_content(const vm_accessor_t* source, const vm_accessor_t* target);

/**
 * @brief Copies `source` into the pointer cell `target` names, building the destination first if its schema (shape and
 * tags) differs. The new tree is filled before it replaces the old one; a failure leaves the old one in the cell.
 * @param[in] source Source object accessor.
 * @param[in] target Destination pointer-cell accessor.
 * @return NULL on success, or validation/allocation/ownership error.
 */
MUST_USE err_h vm_internal_obj_clone_into(const vm_accessor_t* source, const vm_accessor_t* target);

/**
 * @brief Checks ownership of `child` and stores it into pointer slot `cell` of `owner`, releasing the prior tree.
 * @param[in,out] owner Owning pointer-array object.
 * @param[in,out] cell  Pointer slot inside `owner->payload`.
 * @param[in]     child New child object (arena, unowned dynamic, or NULL).
 * @return NULL on success, or ownership error.
 */
MUST_USE err_h slot_store(vm_obj_h owner, vm_obj_h* cell, vm_obj_h child);

// --- Inlined indexing & child lookup helpers ---

/**
 * @brief Returns one element of `obj` at index `i` as a single-element payload, bounds-checked.
 * @param[in] obj Object handle.
 * @param[in] i   Element index.
 * @return Element payload (`ptr == NULL` when out of bounds).
 */
static __always_inline vm_obj_payload_t obj_elem(vm_obj_h obj, uint32_t i) {
  uint8_t* p = vm_obj_get_elem_ptr(obj, i);
  if (unlikely(!p)) return (vm_obj_payload_t){.ptr = NULL, .owner = NULL, .count = 0, .type = VM_OBJ_NONE, ._pad = 0};
  return (vm_obj_payload_t){.ptr = p, .owner = obj, .count = 1, .type = (uint8_t)obj->head.d.obj_t, ._pad = 0};
}

/**
 * @brief Linear search for `parent`'s child (a VM_OBJ_PTR array) tagged `name`.
 * @param[in] parent Parent pointer-array object.
 * @param[in] name   Child tag bytes.
 * @param[in] n      Length of `name` (1..VM_OBJ_NAME_MAX).
 * @return Matching child slot index, or -1 if not found.
 */
static __always_inline int32_t find_child_by_name(vm_obj_h parent, const char* name, uint8_t n) {
  if (unlikely(!name || n == 0 || n > VM_OBJ_NAME_MAX)) return -1;
  char first_char = name[0];

  uint16_t  cnt      = vm_obj_get_items_cnt(parent);
  vm_obj_h* children = (vm_obj_h*)parent->payload;
  for (uint16_t i = 0; i < cnt; i++) {
    vm_obj_h c = children[i];
    if (unlikely(!c)) continue;  // unwired slot
    uint8_t     tag_len = 0;
    const char* tag     = vm_obj_get_tag(c, &tag_len);
    if (tag == NULL || tag_len != n || tag[0] != first_char) continue;

    uint8_t k = 1;
    while (k < n && tag[k] == name[k]) k++;
    if (k == n) return (int32_t)i;
  }
  return -1;
}

// --- Internal Read & Conversion Helpers ---

/**
 * @brief Scalar read conversions from stored VM object type `type` at `src`.
 * Only stored scalar types have C entry points; unsupported C types fail `_Generic` selection at compile time.
 */
float    vm_get_as_f32(vm_obj_t_e type, const void* src);
int32_t  vm_get_as_i32(vm_obj_t_e type, const void* src);
uint32_t vm_get_as_u32(vm_obj_t_e type, const void* src);
uint8_t  vm_get_as_u8(vm_obj_t_e type, const void* src);
char     vm_get_as_char(vm_obj_t_e type, const void* src);
bool     vm_get_as_bool(vm_obj_t_e type, const void* src);

/**
 * @brief Validates that payload `p` is non-empty and has a scalar element type (returns error without emitting it).
 * @param[in] p     Payload to check.
 * @param[in] owner Owning object handle for error context.
 * @param[in] id    Accessor ID for error context.
 * @return NULL when scalar and non-empty, ERR_VM_OBJ_EMPTY, or not-scalar error.
 */
MUST_USE err_h vm_internal_scalar_payload_check(vm_obj_payload_t p, vm_obj_h owner, uint16_t id);

/**
 * @brief The accessors vm_acc_scalar() cannot take from their cache: resolves `acc`, follows a PTR element it ends in and
 * checks the payload. Out of line: a read of a value is inlined in every block.
 * @param[in]  acc Accessor to resolve.
 * @param[out] out Resolved scalar payload.
 * @return NULL on success, or resolution/scalar check error.
 */
MUST_USE err_h vm_acc_scalar_walk(const vm_accessor_t* acc, vm_obj_payload_t* out);

/**
 * @brief Resolves `acc` and verifies it points to a non-empty scalar payload (its first element).
 * @param[in]  acc Accessor to resolve.
 * @param[out] out Resolved scalar payload.
 * @return NULL on success, or resolution/scalar check error.
 */
static __always_inline err_h vm_acc_scalar(const vm_accessor_t* acc, vm_obj_payload_t* out) {
  if (likely(acc != NULL && (acc->flags & VM_ACC_F_SCALAR))) {
    *out = acc->c_payload;
    return NULL;
  }
  vm_obj_payload_t walked;  // `out` itself stays in registers: only this one has its address given away
  err_h e = vm_acc_scalar_walk(acc, &walked);
  if (likely(!e)) *out = walked;
  return e;
}

/**
 * @brief Loads a scalar of type `type` from `src` into `*dst` with clamping and nearest-integer rounding.
 * NaN converts to integer 0; matching types take a direct load without a function call.
 */
#define VM_INTERNAL_LOAD_SCALAR(dst, type, src)                                                             \
  do {                                                                                                      \
    __auto_type __ls_d = (dst);                                                                             \
    const void* __ls_s = (src);                                                                             \
    vm_obj_t_e  __ls_t = (type);                                                                            \
    *__ls_d            = _Generic(*__ls_d,                                                                  \
        float: likely(__ls_t == VM_OBJ_F) ? *(const float*)__ls_s : vm_get_as_f32(__ls_t, __ls_s),          \
        uint32_t: likely(__ls_t == VM_OBJ_U32) ? *(const uint32_t*)__ls_s : vm_get_as_u32(__ls_t, __ls_s),  \
        int32_t: likely(__ls_t == VM_OBJ_I32) ? *(const int32_t*)__ls_s : vm_get_as_i32(__ls_t, __ls_s),    \
        uint8_t: likely(__ls_t == VM_OBJ_U8) ? *(const uint8_t*)__ls_s : vm_get_as_u8(__ls_t, __ls_s),      \
        bool: likely(__ls_t == VM_OBJ_B) ? (*(const uint8_t*)__ls_s != 0) : vm_get_as_bool(__ls_t, __ls_s), \
        char: likely(__ls_t == VM_OBJ_STR) ? *(const char*)__ls_s : vm_get_as_char(__ls_t, __ls_s));        \
  } while (0)

// --- Type & Value Boxing Helpers ---

/** @brief Maps a C scalar expression's type to its vm_obj_t_e tag. */
#define VM_TYPE_OF(x) _Generic((x), uint8_t: VM_OBJ_U8, char: VM_OBJ_STR, uint32_t: VM_OBJ_U32, int32_t: VM_OBJ_I32, float: VM_OBJ_F, bool: VM_OBJ_B)

/** @brief Boxes a C scalar expression into a vm_val_t union. */
#define VM_VAL_OF(x) \
  _Generic((x), \
      float:    (vm_val_t){.f = (float)(x)}, \
      uint32_t: (vm_val_t){.u32 = (uint32_t)(x)}, \
      int32_t:  (vm_val_t){.i32 = (int32_t)(x)}, \
      uint8_t:  (vm_val_t){.u8 = (uint8_t)(x)}, \
      bool:     (vm_val_t){.u8 = (uint8_t)(x)}, \
      char:     (vm_val_t){.u8 = (uint8_t)(x)})

// --- Scalar store ---

/** @brief Four payload bytes as bits, whatever 4-byte type the element has (an element is aligned to its width). */
typedef uint32_t __attribute__((may_alias)) vm_word_t;

/**
 * @brief Writes the bits of a 4-byte element if they differ (`-0` and NaN too) or `every_write` is set, touching `owner`.
 * One load and one store: ESP-IDF builds without the built-in memcmp and memcpy, so those would be calls.
 * @param[in,out] owner Owning object handle.
 * @param[out]    ptr   Element address.
 * @param[in]     bits  The new bits.
 */
static __always_inline void vm_internal_store_word(vm_obj_h owner, void* ptr, uint32_t bits) {
  vm_word_t* at = (vm_word_t*)ptr;
  if (vm_obj_write_counts(owner, *at != bits)) {
    *at = bits;
    vm_obj_touch(owner);
  }
}

/** @brief As vm_internal_store_word, for a 1-byte element. */
static __always_inline void vm_internal_store_byte(vm_obj_h owner, void* ptr, uint8_t bits) {
  uint8_t* at = (uint8_t*)ptr;
  if (vm_obj_write_counts(owner, *at != bits)) {
    *at = bits;
    vm_obj_touch(owner);
  }
}

/**
 * @brief The stores of vm_internal_store() that convert: `v` to the type of the element. Out of line, one for all blocks.
 * @return NULL on success, or not-scalar error.
 */
MUST_USE err_h vm_internal_store_as(vm_obj_h owner, void* ptr, vm_obj_t_e type, vm_val_t v, vm_obj_t_e src_type);

/**
 * @brief Stores `v` (of type `src_type`) into the scalar of type `type` at `ptr` in `owner`, converted; unchanged
 * values skip the write unless `every_write` is set.
 * @param[in,out] owner    Owning object handle.
 * @param[out]    ptr      Destination element address.
 * @param[in]     type     Destination vm_obj_t_e.
 * @param[in]     v        Boxed source value.
 * @param[in]     src_type Source vm_obj_t_e, a constant where this is inlined.
 * @return NULL on success, or not-scalar error.
 */
static __always_inline err_h vm_internal_store(vm_obj_h owner, void* ptr, vm_obj_t_e type, vm_val_t v,
                                               vm_obj_t_e src_type) {
  if (unlikely(type != src_type)) return vm_internal_store_as(owner, ptr, type, v, src_type);
  if (vm_type_shift(src_type) != 0u) {
    vm_internal_store_word(owner, ptr, v.u32);
  } else {
    vm_internal_store_byte(owner, ptr, v.u8);
  }
  return NULL;
}

/**
 * @brief Block output write: stores `v` into the first element of `obj` (`usr_protected` does not apply).
 * @param[in,out] obj      Destination output object.
 * @param[in]     v        Boxed source value.
 * @param[in]     src_type Source vm_obj_t_e.
 * @return NULL on success, or permission/type error.
 */
static __always_inline err_h vm_internal_set_scalar(vm_obj_h obj, vm_val_t v, vm_obj_t_e src_type) {
  if (unlikely(obj == NULL || !obj->head.f.mutable)) return vm_internal_obj_writable(obj);  // the error of either
  return vm_internal_store(obj, obj->payload, obj->head.d.obj_t, v, src_type);  // never empty (vm_obj_shape)
}

/**
 * @brief User write (SET) through `acc`: enforces both `mutable` and `!usr_protected`.
 * @param[in] acc      Destination accessor.
 * @param[in] v        Boxed source value.
 * @param[in] src_type Source vm_obj_t_e.
 * @return NULL on success, or resolution/permission/bounds/type error.
 */
static __always_inline err_h vm_internal_set_scalar_usr(const vm_accessor_t* acc, vm_val_t v, vm_obj_t_e src_type) {
  vm_obj_payload_t p;
  err_h e = vm_acc_resolve(acc, &p);
  if (unlikely(e)) return e;
  if (unlikely(acc->count > 0u && p.type == VM_OBJ_PTR && p.ptr != NULL && p.count == 1u)) {
    vm_obj_h linked = *(vm_obj_h*)p.ptr;
    if (unlikely(!linked)) return vm_err_null_obj(acc->id, acc->count, vm_obj_get_id(p.owner));
    p = vm_make_payload(linked);
  }
  if (unlikely(!p.owner->head.f.mutable || p.owner->head.f.usr_protected)) return vm_internal_obj_writable(p.owner);
  if (unlikely(!p.count)) return vm_obj_oob_err(vm_obj_get_id(p.owner), 0);
  return vm_internal_store(p.owner, p.ptr, p.type, v, src_type);
}
