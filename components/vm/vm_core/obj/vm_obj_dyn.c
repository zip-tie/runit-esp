/**
 * @file vm_obj_dyn.c
 * @brief Dynamic heap-allocated VM object trees (vm_obj_dyn.h): allocation, ownership/depth/cycle checks and recursive
 * release.
 */

#include "vm_obj_dyn.h"
#include "board_mem.h"
#include "kconfig/vm_core.h"
#include "vm_errors.h"
#include "vm_obj_build.h"

/** @brief Live dynamic object registry indexed by slot (VM_OBJ_ID_DYN_BIT | slot). */
vm_obj_h g_vm_dyn[CONFIG_VM_DYN_MAX];

/**
 * @brief Builds an ERR_VM_OBJ_OWNERSHIP error node with `reason` and CONFIG_VM_DYN_MAX_DEPTH.
 * @param[in] reason VM_OWNERSHIP_* reason code.
 * @return Error handle.
 */
static err_h ownership_err(vm_ownership_e reason) {
  return ERR_NEW(ERR_VM_OBJ_OWNERSHIP, .reason = reason, .limit = CONFIG_VM_DYN_MAX_DEPTH);
}

/**
 * @brief Verifies that dynamic tree depth from `o` downward (starting at `level`) stays within
 * CONFIG_VM_DYN_MAX_DEPTH; also catches any cycle built via vm_obj_dyn_adopt().
 * @param[in] o     Dynamic subtree root.
 * @param[in] level Current heap nesting level (1-based including `o`).
 * @return NULL when within limit, or ERR_VM_OBJ_OWNERSHIP (VM_OWNERSHIP_DEPTH).
 */
static err_h check_height(vm_obj_h o, uint8_t level) {
  if (level > CONFIG_VM_DYN_MAX_DEPTH) return ownership_err(VM_OWNERSHIP_DEPTH);
  if ((vm_obj_t_e)o->head.d.obj_t != VM_OBJ_PTR) return NULL;
  vm_obj_h* kids = (vm_obj_h*)o->payload;
  const uint16_t n = vm_obj_get_items_cnt(o);
  for (uint16_t i = 0; i < n; i++) {
    if (vm_obj_is_dynamic(kids[i])) ERR_TRY(check_height(kids[i], (uint8_t)(level + 1)));
  }
  return NULL;
}

/**
 * @brief Recursively frees dynamic object `o` and any owned dynamic descendants (leaving arena children untouched).
 * @param[in] o     Dynamic object to free.
 * @param[in] depth Current recursion depth (bounded by CONFIG_VM_DYN_MAX_DEPTH for unlinked trees).
 */
static void dyn_free(vm_obj_h o, uint8_t depth) {
  if ((vm_obj_t_e)o->head.d.obj_t == VM_OBJ_PTR && depth < CONFIG_VM_DYN_MAX_DEPTH) {
    vm_obj_h* kids = (vm_obj_h*)o->payload;
    const uint16_t n = vm_obj_get_items_cnt(o);
    for (uint16_t i = 0; i < n; i++) {
      // children first: reading the payload after free() would be a use-after-free
      if (vm_obj_is_dynamic(kids[i]) && vm_obj_dyn_hdr(kids[i])->owner == o) dyn_free(kids[i], (uint8_t)(depth + 1));
    }
  }
  vm_obj_dyn_hdr_t* h = vm_obj_dyn_hdr(o);
  g_vm_dyn[h->slot] = NULL;
  board_mem_free(h);
}

err_h vm_obj_dyn_create(vm_obj_h* out, const vm_obj_head_t* head, const char* name) {
  ERR_CHECK(out != NULL, ERR_NULL_PTR);
  *out = NULL;

  // The shape is checked before a slot is taken or a byte allocated, as on the arena path
  uint32_t total = 0;
  ERR_TRY(vm_obj_shape(head, &total));

  uint16_t slot = 0;
  while (slot < CONFIG_VM_DYN_MAX && g_vm_dyn[slot] != NULL) slot++;
  if (slot == CONFIG_VM_DYN_MAX) return ERR_NEW(ERR_FULL, .max = CONFIG_VM_DYN_MAX);

  // Zeroed internal DRAM (matching the program pool so per-pass walks never hit PSRAM cache misses).
  vm_obj_dyn_hdr_t* h = (vm_obj_dyn_hdr_t*)board_mem_calloc((uint32_t)(sizeof(*h) + total), BOARD_MEM_INTERNAL);
  if (!h) return ERR_NEW(ERR_NO_MEM, .size = (uint32_t)(sizeof(*h) + total));
  h->slot = slot;

  vm_obj_h o = (vm_obj_h)(h + 1);
  vm_obj_init(o, head, name);
  o->head.f.dynamic = 1;  // the one field the shared init cannot set
  vm_obj_touch(o);        // new to every reader, also to one that knew another object at this address
  g_vm_dyn[slot] = o;
  *out = o;
  return NULL;
}

err_h vm_obj_dyn_new(vm_obj_h* out, vm_obj_t_e type, uint16_t count, const char* name, uint8_t name_len) {
  ERR_CHECK(out != NULL, ERR_NULL_PTR);
  *out = NULL;
  if (name_len > VM_OBJ_NAME_MAX) return ERR_NEW(ERR_VM_OBJ_NAME_TOO_LONG, .len = name_len);
  ERR_CHECK(name_len == 0 || name != NULL, ERR_NULL_PTR);
  const uint32_t size = (uint32_t)count << vm_type_shift(type);
  if (size > UINT16_MAX) return ERR_NEW(ERR_RANGE, .value = count, .min = 1, .max = UINT16_MAX >> vm_type_shift(type));

  const vm_obj_head_t head = {
      .payload_size = (uint16_t)size,
      .d            = {.obj_t = type, .name_size = name_len},
      .f            = {.mutable = 1},
  };
  return vm_obj_dyn_create(out, &head, name_len ? name : NULL);
}

err_h vm_obj_dyn_adopt(vm_obj_h parent, uint16_t index, vm_obj_h child) {
  ERR_CHECK(vm_obj_is_dynamic(parent) && vm_obj_is_dynamic(child), ERR_BAD_ARG);
  const uint16_t parent_id = VM_OBJ_ID_DYN_BIT | vm_obj_dyn_get_id(parent);
  if ((vm_obj_t_e)parent->head.d.obj_t != VM_OBJ_PTR) return vm_obj_not_ptr_err(parent_id, parent->head.d.obj_t);
  if (index >= vm_obj_get_items_cnt(parent)) return vm_obj_oob_err(parent_id, index);
  if (vm_obj_dyn_hdr(child)->owner != NULL) return ownership_err(VM_OWNERSHIP_OWNED);

  vm_obj_h* cell = &((vm_obj_h*)parent->payload)[index];
  vm_obj_h prev = *cell;
  *cell = child;
  vm_obj_touch(parent);  // a PTR's value is its children
  vm_obj_dyn_hdr(child)->owner = parent;
  if (vm_obj_is_dynamic(prev)) dyn_free(prev, 0);
  return NULL;
}

err_h vm_obj_dyn_take(vm_obj_h owner, vm_obj_h child) {
  if (!vm_obj_is_dynamic(child)) return NULL;  // arena: program lifetime, any number of cells
  vm_obj_dyn_hdr_t* h = vm_obj_dyn_hdr(child);
  if (h->owner != NULL) return ownership_err(VM_OWNERSHIP_OWNED);

  // The heap levels above the cell: the owner and its heap owners. Meeting the child means the cell is inside it.
  uint8_t above = 0;
  for (vm_obj_h o = owner; vm_obj_is_dynamic(o); o = vm_obj_dyn_hdr(o)->owner) {
    if (o == child) return ownership_err(VM_OWNERSHIP_CYCLE);
    if (++above >= CONFIG_VM_DYN_MAX_DEPTH) return ownership_err(VM_OWNERSHIP_DEPTH);
  }
  ERR_TRY(check_height(child, (uint8_t)(above + 1)));
  h->owner = owner;
  return NULL;
}

void vm_obj_dyn_release(vm_obj_h o) {
  if (vm_obj_is_dynamic(o)) dyn_free(o, 0);
}

void vm_obj_dyn_reset(void) {
  /* Every live object is in the register exactly once, so freeing each entry frees the lot, without following any
     link: a tree never linked, or one a failed build left, cannot outlive a reload. */
  for (uint16_t i = 0; i < CONFIG_VM_DYN_MAX; i++) {
    if (g_vm_dyn[i] != NULL) board_mem_free(vm_obj_dyn_hdr(g_vm_dyn[i]));
    g_vm_dyn[i] = NULL;
  }
}
