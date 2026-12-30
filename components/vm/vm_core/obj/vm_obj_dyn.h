/**
 * @file vm_obj_dyn.h
 * @brief Dynamic heap-allocated VM object trees (vm_obj_dyn.c): single-owner tree construction, cycle/depth checks
 * and recursive release.
 */

#pragma once
#include <sdkconfig.h>
#include "errors.h"
#include "kconfig/vm_core.h"
#include "vm_obj.h"

/*
 * Heap objects: the trees a block builds at run time (a CLONE's copy, a parsed message), as opposed to the program's
 * arena objects. A heap object is an ordinary vm_obj_t with a small header in front of it (its slot in the register and
 * its owner), allocated and freed together.
 *
 * Ownership is a tree: a heap object hangs in at most one PTR cell, and dropping it from that cell frees it with
 * everything below it. Arena objects are program-lifetime and may sit in any number of cells. Sharing a heap tree means
 * copying it (CLONE).
 *
 * Building a tree (a block parsing a message):
 *   vm_obj_dyn_new() each node (mutable), vm_obj_dyn_adopt() it into its parent, and
 *   publish the root by linking it into a cell (an output's cell: vm_obj_link_direct), which checks the whole tree once.
 *   On failure before publishing, vm_obj_dyn_release(root) frees what was built.
 */

/** @brief Reason codes reported in ERR_VM_OBJ_OWNERSHIP. */
typedef enum vm_ownership_e : uint8_t {
  VM_OWNERSHIP_CYCLE = 0u,  /**< The target cell lies inside the tree being linked */
  VM_OWNERSHIP_DEPTH = 1u,  /**< Tree nesting exceeds CONFIG_VM_DYN_MAX_DEPTH */
  VM_OWNERSHIP_OWNED = 2u,  /**< The child object already hangs in another cell */
} vm_ownership_e;

/**
 * @brief Live dynamic object table indexed by slot (`VM_OBJ_ID_DYN_BIT | slot`), NULL for free slots.
 * At most CONFIG_VM_DYN_MAX at once so malformed input fails before DRAM runs out.
 * Public for inline lookups; vm_obj_dyn.c owns every change.
 */
extern vm_obj_h g_vm_dyn[CONFIG_VM_DYN_MAX];

/** @brief Metadata header placed immediately before each heap-allocated dynamic object. */
typedef struct {
  vm_obj_h owner;  /**< Object whose PTR cell holds it (heap or arena); NULL until linked */
  uint16_t slot;   /**< Slot index in g_vm_dyn */
  uint16_t _pad;   /**< Padding to 4-byte alignment */
} vm_obj_dyn_hdr_t;

_Static_assert(sizeof(vm_obj_dyn_hdr_t) % 4 == 0, "the object behind the header stays 4-aligned");

/**
 * @brief Returns the dynamic header preceding heap object `o`.
 * @param[in] o Heap object handle (must be non-NULL and dynamic).
 * @return Pointer to its vm_obj_dyn_hdr_t header.
 */
static inline vm_obj_dyn_hdr_t* vm_obj_dyn_hdr(vm_obj_h o) {
  return (vm_obj_dyn_hdr_t*)((uint8_t*)o - sizeof(vm_obj_dyn_hdr_t));
}

/**
 * @brief Checks whether `o` is a heap-allocated dynamic object (arena objects always return false).
 * @param[in] o Object handle (may be NULL).
 * @return true if `o` is dynamic.
 */
static inline bool vm_obj_is_dynamic(vm_obj_h o) {
  return o != NULL && o->head.f.dynamic != 0;
}

/**
 * @brief Returns the dynamic registry slot index of `o`, or VM_ID_NONE for an arena object or NULL.
 * @param[in] o Object handle.
 * @return Slot index (0..CONFIG_VM_DYN_MAX - 1) or VM_ID_NONE.
 */
static inline uint16_t vm_obj_dyn_get_id(vm_obj_h o) {
  return vm_obj_is_dynamic(o) ? vm_obj_dyn_hdr(o)->slot : VM_ID_NONE;
}

/**
 * @brief Looks up a live dynamic object by slot index `id`.
 * @param[in] id Slot index without VM_OBJ_ID_DYN_BIT.
 * @return Object handle, or NULL for an empty or out-of-range slot.
 */
static inline vm_obj_h vm_obj_dyn_get_by_id(uint16_t id) {
  return id < CONFIG_VM_DYN_MAX ? g_vm_dyn[id] : NULL;
}

/**
 * @brief Allocates a heap object from a head (the shape, flags as given) and registers it, with no owner.
 * @param[out] out  Receives the allocated heap object handle (NULL on error).
 * @param[in]  head Shape and flags descriptor.
 * @param[in]  name Optional tag name bytes (length `head->d.name_size`).
 * @return NULL on success, ERR_NULL_PTR, ERR_VM_OBJ_* for a bad shape (vm_obj_shape), ERR_FULL when
 *         CONFIG_VM_DYN_MAX are live, or ERR_NO_MEM.
 */
MUST_USE err_h vm_obj_dyn_create(vm_obj_h* out, const vm_obj_head_t* head, const char* name);

/**
 * @brief A new node of a tree a block builds: `count` elements of `type` (a PTR for a folder, whose cells start empty),
 * named `name` (`name_len` up to VM_OBJ_NAME_MAX, 0 for none), mutable, values zero. No owner until it is adopted or
 * linked.
 * @param[out] out      Receives the allocated heap object handle (NULL on error).
 * @param[in]  type     Element type (vm_obj_t_e).
 * @param[in]  count    Number of elements.
 * @param[in]  name     Optional tag name bytes.
 * @param[in]  name_len Length of `name` (0..VM_OBJ_NAME_MAX).
 * @return As vm_obj_dyn_create(), ERR_VM_OBJ_NAME_TOO_LONG, or ERR_RANGE.
 */
MUST_USE err_h vm_obj_dyn_new(vm_obj_h* out, vm_obj_t_e type, uint16_t count, const char* name, uint8_t name_len);

/**
 * @brief Puts `child` (a heap object with no owner) into cell `index` of `parent` (a PTR heap object), while a tree is
 * being built. No depth or loop check here: linking the finished root into its cell checks the whole tree once.
 * @param[in,out] parent Dynamic PTR container object.
 * @param[in]     index  Slot index inside `parent`.
 * @param[in,out] child  Unowned dynamic child object.
 * @return NULL on success, ERR_BAD_ARG, ERR_VM_OBJ_OOB / ERR_VM_OBJ_NOT_PTR for a bad cell, or
 *         ERR_VM_OBJ_OWNERSHIP (OWNED) for a child that has an owner.
 */
MUST_USE err_h vm_obj_dyn_adopt(vm_obj_h parent, uint16_t index, vm_obj_h child);

/**
 * @brief Checks that `child` may go into a cell of `owner`, and makes `owner` its owner. Arena children pass as they
 * are. A heap child must have no owner, must not contain `owner` (a loop), and the tree with it must stay within
 * CONFIG_VM_DYN_MAX_DEPTH heap levels. Called by every link (slot_store); nothing is changed when it fails.
 * @param[in]     owner Destination PTR container object (arena or dynamic).
 * @param[in,out] child Candidate child object (arena, unowned dynamic, or NULL).
 * @return NULL when allowed, or ERR_VM_OBJ_OWNERSHIP (OWNED / CYCLE / DEPTH).
 */
MUST_USE err_h vm_obj_dyn_take(vm_obj_h owner, vm_obj_h child);

/**
 * @brief Frees a heap object and everything below it (the arena children stay). No-op on an arena object or NULL.
 * For a tree that lost its cell, or one never linked.
 * @param[in] o Object handle to release.
 */
void vm_obj_dyn_release(vm_obj_h o);

/** @brief Frees every heap object, whatever links them. Called by vm_store_reset() before the arena goes. */
void vm_obj_dyn_reset(void);
