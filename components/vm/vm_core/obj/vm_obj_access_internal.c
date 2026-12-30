/**
 * @file vm_obj_access_internal.c
 * @brief Object access, resolution, conversion and deep tree copy/clone engine (vm_obj_access_internal.h).
 */

#include "vm_obj_access.h"
#include <limits.h>
#include <math.h>
#include <string.h>
#include "kconfig/vm_core.h"
#include "vm_errors.h"
#include "vm_obj_dyn.h"


/*
 * Object Access & Resolution Internal Engine
 *
 * Logic Flow:
 *   1. Permission validation (vm_internal_obj_writable)
 *   2. Read & index conversion (vm_get_as_*, payload_as_index)
 *   3. Accessor walk (vm_acc_walk): the accessors without a cached payload
 *   4. Dynamic slot management (slot_store)
 *   5. Tree comparison, copy and clone engines (copy_values, copy_tree, copy_checked, schema_matches, vm_internal_obj_copy_content,
 *      clone_shape, vm_internal_obj_clone_into)
 */

// ===========================================================================
// 1. Permission Validation
// ===========================================================================

VM_HOT err_h vm_internal_obj_writable(vm_obj_h obj) {
  if (!obj) return vm_obj_null_obj_err();
  if (!obj->head.f.mutable) return vm_obj_not_mutable_err(vm_obj_get_id(obj));
  if (obj->head.f.usr_protected) {
    return ERR_NEW(ERR_VM_OBJ_USR_PROTECTED, .obj_id = vm_obj_get_id(obj));
  }
  return NULL;
}

// ===========================================================================
// 2. Read & Index Conversions
// ===========================================================================

VM_HOT float vm_get_as_f32(vm_obj_t_e type, const void* src) {
  switch (type) {
    case VM_OBJ_U8: case VM_OBJ_B: case VM_OBJ_STR: return *(const uint8_t*)src;
    case VM_OBJ_U32: return (float)*(const uint32_t*)src;
    case VM_OBJ_I32: return (float)*(const int32_t*)src;
    case VM_OBJ_F: return *(const float*)src;
    default: return 0.0f;
  }
}

VM_HOT int32_t vm_get_as_i32(vm_obj_t_e type, const void* src) {
  switch (type) {
    case VM_OBJ_U8: case VM_OBJ_B: case VM_OBJ_STR: return *(const uint8_t*)src;
    case VM_OBJ_U32: {
      uint32_t v = *(const uint32_t*)src;
      return v > INT32_MAX ? INT32_MAX : (int32_t)v;
    }
    case VM_OBJ_I32: return *(const int32_t*)src;
    case VM_OBJ_F: {
      float v = roundf(*(const float*)src);
      if (isnan(v)) return 0;
      if (v >= 0x1p31f) return INT32_MAX;
      if (v <= -0x1p31f) return INT32_MIN;
      return (int32_t)v;
    }
    default: return 0;
  }
}

VM_HOT uint32_t vm_get_as_u32(vm_obj_t_e type, const void* src) {
  switch (type) {
    case VM_OBJ_U8: case VM_OBJ_B: case VM_OBJ_STR: return *(const uint8_t*)src;
    case VM_OBJ_U32: return *(const uint32_t*)src;
    case VM_OBJ_I32: {
      int32_t v = *(const int32_t*)src;
      return v < 0 ? 0 : (uint32_t)v;
    }
    case VM_OBJ_F: {
      float v = roundf(*(const float*)src);
      if (isnan(v) || v <= 0) return 0;
      if (v >= 0x1p32f) return UINT32_MAX;
      return (uint32_t)v;
    }
    default: return 0;
  }
}

VM_HOT uint8_t vm_get_as_u8(vm_obj_t_e type, const void* src) {
  switch (type) {
    case VM_OBJ_U8: case VM_OBJ_B: case VM_OBJ_STR: return *(const uint8_t*)src;
    case VM_OBJ_U32: {
      uint32_t v = *(const uint32_t*)src;
      return v > UINT8_MAX ? UINT8_MAX : (uint8_t)v;
    }
    case VM_OBJ_I32: {
      int32_t v = *(const int32_t*)src;
      return v < 0 ? 0 : v > UINT8_MAX ? UINT8_MAX : (uint8_t)v;
    }
    case VM_OBJ_F: {
      float v = roundf(*(const float*)src);
      if (isnan(v) || v <= 0.0f) return 0;
      if (v >= 255.0f) return UINT8_MAX;
      return (uint8_t)v;
    }
    default: return 0;
  }
}

char vm_get_as_char(vm_obj_t_e type, const void* src) {
  switch (type) {
    case VM_OBJ_STR: case VM_OBJ_B: case VM_OBJ_U8: return *(const char*)src;
    case VM_OBJ_U32: {
      uint32_t v = *(const uint32_t*)src;
      return v > (uint32_t)CHAR_MAX ? CHAR_MAX : (char)v;
    }
    case VM_OBJ_I32: {
      int32_t v = *(const int32_t*)src;
      return v < CHAR_MIN ? CHAR_MIN : v > CHAR_MAX ? CHAR_MAX : (char)v;
    }
    case VM_OBJ_F: {
      float v = roundf(*(const float*)src);
      if (isnan(v)) return 0;
      if (v >= (float)CHAR_MAX) return CHAR_MAX;
      if (v <= (float)CHAR_MIN) return CHAR_MIN;
      return (char)v;
    }
    default: return 0;
  }
}

VM_HOT bool vm_get_as_bool(vm_obj_t_e type, const void* src) {
  switch (type) {
    case VM_OBJ_B: case VM_OBJ_U8: case VM_OBJ_STR: return *(const uint8_t*)src != 0;
    case VM_OBJ_U32: return *(const uint32_t*)src != 0;
    case VM_OBJ_I32: return *(const int32_t*)src != 0;
    case VM_OBJ_F: return *(const float*)src != 0.0f;
    default: return false;
  }
}

err_h vm_internal_scalar_payload_check(vm_obj_payload_t p, vm_obj_h owner, uint16_t id) {
  if (!p.ptr || !p.count) return ERR_NEW(ERR_VM_OBJ_EMPTY, .type = p.type);
  if (!vm_type_is_scalar(p.type)) return vm_obj_not_scalar_err(vm_obj_get_id(owner), (vm_obj_t_e)p.type, id);
  return NULL;
}

VM_HOT err_h vm_internal_store_as(vm_obj_h owner, void* ptr, vm_obj_t_e type, vm_val_t v, vm_obj_t_e src_type) {
  vm_val_t n;
  switch (type) {
    case VM_OBJ_F:
      n.f = vm_get_as_f32(src_type, &v);
      break;
    case VM_OBJ_U32:
      n.u32 = vm_get_as_u32(src_type, &v);
      break;
    case VM_OBJ_I32:
      n.i32 = vm_get_as_i32(src_type, &v);
      break;
    case VM_OBJ_U8:
    case VM_OBJ_STR:
      vm_internal_store_byte(owner, ptr, vm_get_as_u8(src_type, &v));
      return NULL;
    case VM_OBJ_B:
      vm_internal_store_byte(owner, ptr, vm_get_as_bool(src_type, &v));
      return NULL;
    default: return vm_obj_not_scalar_err(vm_obj_get_id(owner), (vm_obj_t_e)type, VM_ID_NONE);
  }
  vm_internal_store_word(owner, ptr, n.u32);
  return NULL;
}

VM_HOT err_h vm_acc_scalar_walk(const vm_accessor_t* acc, vm_obj_payload_t* out) {
  ERR_TRY(vm_acc_resolve(acc, out));
  if (acc->count > 0u && out->type == VM_OBJ_PTR && out->ptr != NULL && out->count == 1u) {
    vm_obj_h linked = *(vm_obj_h*)out->ptr;
    if (unlikely(!linked)) return vm_err_null_obj(acc->id, acc->count, vm_obj_get_id(out->owner));
    *out = vm_make_payload(linked);
  }
  if (unlikely(!out->count || !vm_type_is_scalar(out->type))) return vm_internal_scalar_payload_check(*out, out->owner, acc->id);
  return NULL;
}

/**
 * @brief Converts a scalar payload into a non-negative 32-bit array index (rejecting negative/non-finite numbers).
 * @param[out] out Resolved index value.
 * @param[in]  p   Resolved index payload.
 * @param[in]  acc Referencing accessor for error context.
 * @return NULL when valid, or scalar/out-of-bounds error.
 */
static VM_HOT MUST_USE err_h payload_as_index(uint32_t* out, const vm_obj_payload_t* p, const vm_accessor_t* acc) {
  if (unlikely(!p->count || !vm_type_is_scalar(p->type))) return vm_internal_scalar_payload_check(*p, p->owner, acc->id);
  /* Negative indices are invalid, not scalar values to clamp to element zero. */
  if (unlikely((p->type == VM_OBJ_I32 && *(const int32_t*)p->ptr < 0) ||
               (p->type == VM_OBJ_F && (!isfinite(*(const float*)p->ptr) || *(const float*)p->ptr < 0))))
    return vm_err_chain_oob(acc->id, acc->count, UINT32_MAX, vm_obj_get_id(p->owner));
  *out = vm_get_as_u32((vm_obj_t_e)p->type, p->ptr);
  return NULL;
}

// ===========================================================================
// 3. Accessor Resolution Walk
// ===========================================================================

/* The accessors vm_acc_resolve() cannot take from their cache: a walk of the index chain, returning the payload and its
   owner object (only the walk has both in hand at once). Permissions are checked by the operations that write. */
VM_HOT err_h vm_acc_walk(const vm_accessor_t* acc, uint8_t depth, vm_obj_payload_t* out) {
  ERR_CHECK(acc != NULL, ERR_NULL_PTR);
  if (unlikely(depth >= CONFIG_VM_ACCESSOR_MAX_DEPTH)) return vm_err_depth(acc->id);

  vm_obj_h obj = vm_obj_get_by_id(acc->id);
  if (unlikely(!obj)) return vm_err_unknown_id(acc->id);

  uint8_t* at = NULL;  // the element the last step ended on; a path has a step, or its payload is cached
  for (uint8_t i = 0; i < acc->count; i++) {
    const vm_index_t* idx = &acc->indices[i];
    uint32_t index = UINT32_MAX;
    switch (idx->kind) {
      case VM_IDX_REF: {
        // The position, read through another accessor: usually a cached one (a variable), else one more level.
        vm_obj_payload_t walked;
        const vm_obj_payload_t* sub = &idx->ref->c_payload;
        err_h e = NULL;
        if (unlikely(!(idx->ref->flags & VM_ACC_F_CACHED))) {
          sub = &walked;
          e = vm_acc_walk(idx->ref, (uint8_t)(depth + 1), &walked);
        }
        if (!e) e = payload_as_index(&index, sub, idx->ref);
        if (unlikely(e)) return vm_err_index_failed(e, acc->id, i);
        break;
      }
      case VM_IDX_NAME: {
        ERR_CHECK(idx->name != NULL, ERR_NULL_PTR);
        // only a PTR array has tagged children
        if (unlikely((vm_obj_t_e)obj->head.d.obj_t != VM_OBJ_PTR)) {
          return vm_err_expected_ptr(acc->id, i, obj->head.d.obj_t, vm_obj_get_id(obj));
        }
        int32_t found = find_child_by_name(obj, idx->name, idx->name_len);
        if (unlikely(found < 0)) {
          return vm_err_name_not_found(acc->id, i);
        }
        index = (uint32_t)found;
        break;
      }
      case VM_IDX_LITERAL:
        index = idx->value;
        break;
      default:
        return ERR_NEW(ERR_VM_ACC_BAD_KIND, .acc_id = acc->id, .pos = i, .kind = idx->kind);
    }

    at = vm_obj_get_elem_ptr(obj, index);
    if (unlikely(!at)) return vm_err_chain_oob(acc->id, i, index, vm_obj_get_id(obj));

    if (i + 1 < acc->count) {
      if (unlikely(obj->head.d.obj_t != VM_OBJ_PTR)) return vm_err_expected_ptr(acc->id, i, obj->head.d.obj_t, vm_obj_get_id(obj));
      vm_obj_h child = *(vm_obj_h*)at;
      if (unlikely(!child)) {
        return vm_err_null_obj(acc->id, i, vm_obj_get_id(obj));  // untrusted-input counterpart to TYPE_MISMATCH: a packet-sourced tree isn't guaranteed fully wired
      }
      obj = child;
    }
  }

  *out = at != NULL ? (vm_obj_payload_t){.ptr = at, .owner = obj, .count = 1, .type = obj->head.d.obj_t}
                    : vm_make_payload(obj);
  return NULL;
}

// ===========================================================================
// 4. Dynamic Slot Management
// ===========================================================================

/*
A pointer cell is the only place a heap object is owned (vm_obj_dyn.h: a tree), so every link writes through here.
The child is checked and taken first (a heap child must have no owner, so it cannot be inside the tree being replaced),
then the tree that held the cell is freed. Arena children pass the check on one bit, so a program's load-time wiring
pays nothing for it.
*/
err_h slot_store(vm_obj_h owner, vm_obj_h* cell, vm_obj_h child) {
  vm_obj_h prev = *cell;
  if (prev == child) return NULL;  // already there: nothing to check or free
  ERR_TRY(vm_obj_dyn_take(owner, child));

  *cell = child;
  vm_obj_touch(owner);  // a PTR's value is its children
  vm_obj_dyn_release(prev);
  return NULL;
}

// ===========================================================================
// 5. Tree Copy, Clone & Comparison Engine
// ===========================================================================

/**
 * @brief Copies plain scalar/byte payload values when `commit` is true (skipping identical self-copies).
 * @param[in]     s      Source payload.
 * @param[in,out] d      Destination payload; its owner is touched when a value changes.
 * @param[in]     commit false to validate types/sizes only; true to copy bytes and touch the owner.
 * @return NULL on success, or ERR_VM_OBJ_COPY_MISMATCH.
 */
static VM_HOT MUST_USE err_h copy_values(const vm_obj_payload_t* s, const vm_obj_payload_t* d, bool commit) {
  if (s->type == VM_OBJ_STR && d->type == VM_OBJ_STR) {
    /* Strings of different buffer capacities copy cleanly (e.g. dynamic JSON string -> fixed display text variable),
     * truncating to destination capacity and NUL-padding trailing bytes. */
    const uint8_t* sp = (const uint8_t*)s->ptr;
    uint8_t* dp = (uint8_t*)d->ptr;
    size_t slen = 0u;
    while (slen < s->count && sp[slen] != '\0') slen++;
    const size_t copy = slen < d->count ? slen : (size_t)d->count;
    if (commit && likely(sp != dp)) {
      bool differs = (copy > 0u && memcmp(dp, sp, copy) != 0);
      if (!differs) {
        for (size_t i = copy; i < d->count; i++) {
          if (dp[i] != 0u) {
            differs = true;
            break;
          }
        }
      }
      if (vm_obj_write_counts(d->owner, differs)) {
        if (copy > 0u) memmove(dp, sp, copy);
        if (copy < d->count) memset(dp + copy, 0, d->count - copy);
        vm_obj_touch(d->owner);
      }
    }
    return NULL;
  }
  uint8_t w = vm_type_width((vm_obj_t_e)s->type);
  if (unlikely(s->type != d->type || s->count != d->count || w == 0)) {
    return ERR_NEW(ERR_VM_OBJ_COPY_MISMATCH, .src_type = s->type, .dst_type = d->type, .src_size = s->count, .dst_size = d->count);
  }
  if (!commit || unlikely(s->ptr == d->ptr)) return NULL;
  // The same values again change nothing, but in an every_write object.
  if (s->count == 1u && w == sizeof(vm_word_t)) {
    vm_internal_store_word(d->owner, d->ptr, *(const vm_word_t*)s->ptr);
    return NULL;
  }
  const size_t n = (size_t)w * s->count;
  if (vm_obj_write_counts(d->owner, memcmp(d->ptr, s->ptr, n) != 0)) {
    memmove(d->ptr, s->ptr, n);
    vm_obj_touch(d->owner);
  }
  return NULL;
}

/**
 * @brief Recursively validates or copies values across matching pointer-array trees without modifying pointer slots.
 * @param[in]     s      Source payload.
 * @param[in,out] d      Destination payload; its owner is touched when a value changes.
 * @param[in]     depth  Current tree recursion depth.
 * @param[in]     commit false to preflight permissions/shapes; true to write values.
 * @return NULL on success, or permission/shape/mismatch error.
 */
static VM_HOT MUST_USE err_h copy_tree(const vm_obj_payload_t* s, const vm_obj_payload_t* d, uint8_t depth, bool commit) {
  ERR_TRY(vm_internal_obj_writable(d->owner));
  if (likely(s->type != VM_OBJ_PTR && d->type != VM_OBJ_PTR)) return copy_values(s, d, commit);

  if (unlikely(s->type != d->type || s->count != d->count)) {
    return ERR_NEW(ERR_VM_OBJ_COPY_MISMATCH, .src_type = s->type, .dst_type = d->type, .src_size = s->count, .dst_size = d->count);
  }
  if (unlikely(depth >= CONFIG_VM_OBJ_COPY_MAX_DEPTH)) {
    return ERR_NEW(ERR_VM_OBJ_COPY_SHAPE, .index = 0, .depth = depth, .reason = VM_COPY_SHAPE_DEPTH);
  }

  vm_obj_h* sc = (vm_obj_h*)s->ptr;
  vm_obj_h* dc = (vm_obj_h*)d->ptr;
  for (uint16_t i = 0; i < s->count; i++) {
    if (sc[i] == dc[i]) continue;  // both unwired, or literally the same child
    if (unlikely(!sc[i] || !dc[i])) {
      return ERR_NEW(ERR_VM_OBJ_COPY_SHAPE, .index = i, .depth = depth, .reason = sc[i] ? VM_COPY_SHAPE_DST_EMPTY : VM_COPY_SHAPE_SRC_EMPTY);
    }
    // checked per child: the walk writes into each of them, and mutability is
    // a property of the object, not of the accessor that reached its root
    const vm_obj_payload_t from = vm_make_payload(sc[i]), to = vm_make_payload(dc[i]);
    ERR_TRY(copy_tree(&from, &to, (uint8_t)(depth + 1), commit));
  }
  return NULL;
}

/* Same walk as copy_tree, asking only whether the two structures agree, their
   name tags included: a by-name accessor onto a copy has to keep working. A
   list matches a list only: a copy goes out as JSON the way its source does.
   payload_size carries the element count for a known type, so one compare
   covers both. Unwired slots must line up too: a source child with no
   destination child to receive it is a different shape, not a copy. */
static bool schema_matches(vm_obj_h a, vm_obj_h b, uint8_t depth) {
  if (!a || !b) return a == b;
  if (a->head.d.obj_t != b->head.d.obj_t || a->head.payload_size != b->head.payload_size) return false;
  if (a->head.f.list != b->head.f.list) return false;
  if (a->head.f.tagged != b->head.f.tagged || a->head.d.name_size != b->head.d.name_size) return false;
  if (a->head.d.name_size && memcmp(a->payload + a->head.payload_size,
                                   b->payload + b->head.payload_size, a->head.d.name_size)) return false;
  if ((vm_obj_t_e)a->head.d.obj_t != VM_OBJ_PTR) return true;
  if (unlikely(depth >= CONFIG_VM_OBJ_COPY_MAX_DEPTH)) return false;

  vm_obj_h* ka = (vm_obj_h*)a->payload;
  vm_obj_h* kb = (vm_obj_h*)b->payload;
  uint16_t n = vm_obj_get_items_cnt(a);
  for (uint16_t i = 0; i < n; i++) {
    if (!schema_matches(ka[i], kb[i], (uint8_t)(depth + 1))) return false;
  }
  return true;
}

/**
 * @brief Checked copy: the entire destination tree is preflighted before a single byte is written. Plain values need no
 * preflight of their own: their one object is checked before its write.
 * @param[in]     s Source payload.
 * @param[in,out] d Destination payload.
 * @return NULL on success, leaving destination untouched on failure.
 */
static VM_HOT MUST_USE err_h copy_checked(const vm_obj_payload_t* s, const vm_obj_payload_t* d) {
  if (s->type == VM_OBJ_PTR || d->type == VM_OBJ_PTR) ERR_TRY(copy_tree(s, d, 0, false));
  return copy_tree(s, d, 0, true);
}

static VM_HOT MUST_USE err_h deref_ptr_slot(const vm_accessor_t* acc, vm_obj_payload_t* p) {
  if (acc->count > 0u && p->type == VM_OBJ_PTR && p->ptr != NULL && p->count == 1u) {
    vm_obj_h linked = *(vm_obj_h*)p->ptr;
    if (unlikely(!linked)) {
      return vm_err_null_obj(acc->id, acc->count, vm_obj_get_id(p->owner));
    }
    *p = vm_make_payload(linked);
  }
  return NULL;
}

VM_HOT err_h vm_internal_obj_copy_content(const vm_accessor_t* source, const vm_accessor_t* target) {
  vm_obj_payload_t src, dst;
  ERR_TRY(vm_acc_resolve(source, &src));
  ERR_TRY(vm_acc_resolve(target, &dst));
  ERR_TRY(deref_ptr_slot(source, &src));
  ERR_TRY(deref_ptr_slot(target, &dst));
  return copy_checked(&src, &dst);
}

/*
Build a tree shaped like `src` with its values left zero.

Every object it makes is dynamic, because the arena cannot free and this one
has to be replaceable -- a Clone whose source changes shape drops the previous
tree, and a bump allocator has no way to take it back.

Three flags are the clone's own rather than the source's. `mutable`, because a
destination that cannot be written is useless. `retentive` cleared, because
this lives on the heap and is gone at the next load, so NVS has no business
with it. `usr_protected` cleared: the snapshot belongs to its caller.
*/
static MUST_USE err_h clone_shape(vm_obj_h* out, vm_obj_h src, uint8_t depth) {
  *out = NULL;
  if (unlikely(src->head.d.obj_t == VM_OBJ_PTR && depth >= CONFIG_VM_OBJ_COPY_MAX_DEPTH)) {
    return ERR_NEW(ERR_VM_OBJ_COPY_SHAPE, .index = 0, .depth = depth, .reason = VM_COPY_SHAPE_DEPTH);
  }

  vm_obj_head_t h = src->head;
  h.f.mutable = 1;
  h.f.usr_protected = 0;
  h.f.retentive = 0;

  uint8_t name_len = 0;
  const char* name = vm_obj_get_tag(src, &name_len);

  vm_obj_h o = NULL;
  ERR_TRY(vm_obj_dyn_create(&o, &h, name));

  if ((vm_obj_t_e)h.d.obj_t == VM_OBJ_PTR) {
    vm_obj_h* sk = (vm_obj_h*)src->payload;
    uint16_t n = vm_obj_get_items_cnt(src);
    for (uint16_t i = 0; i < n; i++) {
      if (!sk[i]) continue;  // unwired in the source, unwired in the copy
      vm_obj_h kid = NULL;
      err_h e = clone_shape(&kid, sk[i], (uint8_t)(depth + 1));
      if (!e) e = vm_obj_dyn_adopt(o, i, kid);
      if (unlikely(e)) {
        /* Half-built, and owned by nothing: releasing the root takes every
           child with it, so a rejected clone leaks neither a slot nor a byte
           -- the same rule vm_obj_create() follows for a rejected shape. */
        vm_obj_dyn_release(kid);
        vm_obj_dyn_release(o);
        return e;
      }
    }
  }

  *out = o;
  return NULL;
}

err_h vm_internal_obj_clone_into(const vm_accessor_t* source, const vm_accessor_t* target) {
  /* vm_obj_get_obj(), not a payload resolve: a Clone wants the object behind the
     source, header and all, because the header is the shape it has to match. */
  vm_obj_h src = NULL;
  ERR_TRY(vm_obj_get_obj(&src, source));

  vm_obj_payload_t slot;
  ERR_TRY(vm_acc_resolve(target, &slot));
  ERR_TRY(vm_internal_obj_writable(slot.owner));
  if (unlikely(slot.type != VM_OBJ_PTR || !slot.ptr)) {
    return vm_err_expected_ptr(target->id, target->count, (uint8_t)slot.type, vm_obj_get_id(slot.owner));
  }
  vm_obj_h* cell = (vm_obj_h*)slot.ptr;

  /* The allocation-free case, and the one a running program is normally in:
     the destination already has the right shape, so nothing is built and this
     is exactly what a Set does. Allocation happens on the first pass, and
     afterwards only when the source's shape actually changes. */
  if (unlikely(!schema_matches(src, *cell, 0))) {
    vm_obj_h fresh = NULL;
    ERR_TRY(clone_shape(&fresh, src, 0));
    // Fill before publication: src may live inside the tree being replaced.
    const vm_obj_payload_t from = vm_make_payload(src), to = vm_make_payload(fresh);
    err_h e = copy_tree(&from, &to, 0, true);
    if (!e) e = slot_store(slot.owner, cell, fresh);
    if (e) vm_obj_dyn_release(fresh);
    return e;
  }

  const vm_obj_payload_t from = vm_make_payload(src), to = vm_make_payload(*cell);
  return copy_checked(&from, &to);
}
