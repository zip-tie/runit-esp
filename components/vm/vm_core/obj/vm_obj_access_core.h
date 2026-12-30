/**
 * @file vm_obj_access_core.h
 * @brief Object access core types, registry lookups and fast-path resolution shared by vm_obj_access.h and
 * vm_obj_access_internal.h.
 */

#pragma once

#include "vm_errors.h"
#include "vm_obj.h"
#include "vm_obj_dyn.h"
#include "vm_store.h"

/*
 * Object Access: types and resolution fast path
 *
 * What both vm_obj_access.h (public API) and vm_obj_access_internal.h (engines) build on, so
 * neither has to include the other.
 *
 * Logic Flow:
 *   1. Types & Core Data Structures (vm_obj_payload_t, vm_val_t, vm_accessor_t)
 *   2. Helpers (Object/Store lookups, payload construction, fast resolution)
 */

// ===========================================================================
// 1. Types & Core Data Structures
// ===========================================================================

/** @brief What is known of an accessor since the load, a bit each (vm_accessor_t.flags). */
typedef enum vm_acc_flag_e : uint8_t {
  /** @brief A resolved payload is cached in c_payload. */
  VM_ACC_F_CACHED = 0x01u,
  /** @brief The cached payload is a scalar, so a read of its value has nothing left to check. */
  VM_ACC_F_SCALAR = 0x02u,
} vm_acc_flag_e;

/** @brief `reason` codes in ERR_VM_OBJ_COPY_SHAPE. */
typedef enum vm_copy_shape_e : uint8_t {
  VM_COPY_SHAPE_DEPTH     = 0u,  /**< Ran out of depth, or the tree loops */
  VM_COPY_SHAPE_SRC_EMPTY = 1u,  /**< Source slot unwired, target holds an object */
  VM_COPY_SHAPE_DST_EMPTY = 2u,  /**< Target slot unwired, source holds an object */
} vm_copy_shape_e;

/** @brief Where a value lives: address in arena, owning object, element count, type (12 bytes). */
typedef struct vm_obj_payload_t {
  void*    ptr;    /**< Data address, or NULL when unresolved */
  vm_obj_h owner;  /**< Object the payload's bytes belong to */
  uint16_t count;  /**< Number of `type` elements available at ptr */
  vm_obj_t_e type;
  uint8_t  _pad;   /**< Padding to 12 bytes */
} vm_obj_payload_t;

#if VM_PTR_32
_Static_assert(sizeof(vm_obj_payload_t) == 12, "vm_obj_payload_t must be 12 bytes");
#endif

/** @brief Scratch value wide enough for any scalar vm_obj_t_e. */
typedef union {
  uint8_t  u8;   /**< Unsigned 8-bit / bool / char scalar */
  uint32_t u32;  /**< Unsigned 32-bit scalar */
  int32_t  i32;  /**< Signed 32-bit scalar */
  float    f;    /**< Single-precision float scalar */
} vm_val_t;

typedef struct vm_accessor_t vm_accessor_t;

/** @brief Kind of index step inside an accessor path. */
//#ref-enum @alias VM Index Kind
typedef enum vm_index_kind_e : uint8_t {
  VM_IDX_LITERAL = 0,  //@alias Literal Index @description Literal index: a fixed array position
  VM_IDX_REF     = 1,  //@alias Accessor Reference @description Accessor reference: read another accessor to obtain the index
  VM_IDX_NAME    = 2,  //@alias Child Name @description Child name: find a child object by its tag
} vm_index_kind_e;

/**
 * @brief One resolved path step, in memory. Its wire form is vm_wire_idx_*_t
 * (vm_wire.h); this layout only feeds the arena size.
 */
typedef struct {
  vm_index_kind_e kind;
  uint8_t name_len;  /**< VM_IDX_NAME: length of name */
  union {            /**< Step operand selected by `kind` */
    uint32_t             value;  /**< VM_IDX_LITERAL: fixed index */
    const vm_accessor_t* ref;    /**< VM_IDX_REF: resolved at load */
    const char*          name;   /**< VM_IDX_NAME: NUL-terminated copy in the arena */
  };
} vm_index_t;

#if VM_PTR_32
_Static_assert(sizeof(vm_index_t) == 8, "index step size feeds the arena size (OPEN's total_size)");
#endif

/** @brief An accessor, in memory. Its wire form is vm_wire_acc_t (vm_wire.h). */
struct vm_accessor_t {
  uint16_t          id;         /**< Root object ID */
  uint8_t           count;      /**< Number of index steps */
  vm_acc_flag_e     flags;
  const vm_index_t* indices;    /**< `count` steps, right after the accessor in the arena */
  vm_obj_payload_t  c_payload;  /**< VM_ACC_F_CACHED: fixed path resolved at load (arena objects never move) */
};

#if VM_PTR_32
_Static_assert(sizeof(struct vm_accessor_t) == 20, "accessor header size feeds the RAM budget");
#endif

// ===========================================================================
// 2. Helpers (Lookups, Resolution, Conversions, Store Engine)
// ===========================================================================

// --- Registry Lookups & Payload Construction ---

/**
 * @brief Looks up a static arena object by its registry ID.
 * @param[in] id Object registry ID.
 * @return Object handle, or NULL if invalid.
 */
static __always_inline vm_obj_h vm_obj_get_by_id(uint16_t id) {
  return (vm_obj_h)vm_store_get(VM_REG_OBJ, id);
}

/**
 * @brief Looks up an accessor by its registry ID.
 * @param[in] id Accessor registry ID.
 * @return Accessor pointer, or NULL if invalid.
 */
static __always_inline vm_accessor_t* vm_accessor_get_by_id(uint16_t id) {
  return (vm_accessor_t*)vm_store_get(VM_REG_ACC, id);
}

/**
 * @brief Reverse lookup: maps object handle to registry ID or VM_ID_NONE.
 * Dynamic objects return (slot | VM_OBJ_ID_DYN_BIT).
 * @param[in] obj Object handle.
 * @return Registry/dynamic ID, or VM_ID_NONE.
 */
uint16_t vm_obj_get_id(vm_obj_h obj);

/**
 * @brief Universal object lookup by ID, handling both arena and dynamic objects.
 * @param[in] id Object ID (with VM_OBJ_ID_DYN_BIT set for dynamic objects).
 * @return Object handle, or NULL.
 */
static inline vm_obj_h vm_obj_lookup_by_id(uint16_t id) {
  if (id == VM_ID_NONE) return NULL;
  if (id & VM_OBJ_ID_DYN_BIT) return vm_obj_dyn_get_by_id(id & (uint16_t)~VM_OBJ_ID_DYN_BIT);
  return vm_obj_get_by_id(id);
}

/**
 * @brief Constructs a payload descriptor covering the entire object `obj`.
 * @param[in] obj Object handle (NULL yields zeroed payload).
 * @return Payload descriptor.
 */
static __always_inline vm_obj_payload_t vm_make_payload(vm_obj_h obj) {
  if (unlikely(!obj)) return (vm_obj_payload_t){0};
  uint8_t t = (uint8_t)obj->head.d.obj_t;
  return (vm_obj_payload_t){
      .ptr   = obj->payload,
      .owner = obj,
      .count = (uint16_t)(obj->head.payload_size >> vm_type_shift(t)),
      .type  = t,
  };
}

// --- Resolution (the hot path) ---

/**
 * @brief Walks an accessor's steps (vm_obj_access_internal.c) when not cached.
 * @param[in]  acc   Accessor to resolve.
 * @param[in]  depth Current VM_IDX_REF recursion depth (bounded by CONFIG_VM_ACCESSOR_MAX_DEPTH).
 * @param[out] out   Resolved payload descriptor.
 * @return NULL on success, or resolution error.
 */
MUST_USE err_h vm_acc_walk(const vm_accessor_t* acc, uint8_t depth, vm_obj_payload_t* out);

/**
 * @brief Resolves where an accessor points. Fixed paths (no steps, or one literal step on root) were cached at load
 * (VM_ACC_F_CACHED, vm_accessor_bind) and copy in one step; all others are walked.
 * @param[in]  acc Accessor to resolve.
 * @param[out] out Resolved payload descriptor.
 * @return NULL on success, or resolution error.
 */
static __always_inline MUST_USE err_h vm_acc_resolve(const vm_accessor_t* acc, vm_obj_payload_t* out) {
  if (likely(acc != NULL && (acc->flags & VM_ACC_F_CACHED))) {
    *out = acc->c_payload;
    return NULL;
  }
  return vm_acc_walk(acc, 0, out);
}
