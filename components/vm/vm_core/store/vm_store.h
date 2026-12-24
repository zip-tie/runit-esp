/**
 * @file vm_store.h
 * @brief The program store: one arena per loaded program, with the ID registries that map IDs to the items in it.
 */
#pragma once
#include <sdkconfig.h>
#include "vm_errors.h"
#include "errors.h"

/** @brief The registries of a program: objects, accessors and blocks, each indexed by its own ID space. */
//#ref-enum @alias VM registry
typedef enum vm_reg_e {
  VM_REG_OBJ = 0,  //@alias Objects @description The program's variables and their elements
  VM_REG_ACC = 1,  //@alias Accessors @description The paths blocks read and write through
  VM_REG_BLK = 2,  //@alias Blocks @description The program's blocks
  VM_REG_CNT = 3,
} vm_reg_e;

/** @brief The bump arena of a program: every item is carved from its backing buffer. */
typedef struct vm_alloc_t {
  uint8_t* base;      /**< Start of the backing buffer */
  uint32_t capacity;  /**< Buffer size in bytes */
  uint32_t offset;    /**< Bytes carved so far */
} vm_alloc_t;

/** @brief One registry: the table that maps an ID to the pointer of its item. */
typedef struct vm_registry_t {
  void**   items;  /**< ID to pointer table (NULL entries are unbound IDs) */
  uint16_t count;  /**< Number of IDs: valid IDs are in [0, count) */
} vm_registry_t;

/** @brief The whole store: the arena and the registries. */
typedef struct vm_store_t {
  vm_alloc_t    arena;           /**< The program arena */
  vm_registry_t reg[VM_REG_CNT]; /**< One registry per vm_reg_e */
} vm_store_t;

/** @brief The store of the loaded program (arena and registries). */
extern vm_store_t g_vm_store;

/**
 * @brief Looks up the pointer bound to an ID in a registry.
 * @param r  Registry.
 * @param id Registry ID.
 * @return The pointer bound to @p id, or NULL when @p id is out of range or nothing is bound to it.
 */
static inline void* vm_store_get(vm_reg_e r, uint16_t id) {
  const vm_registry_t* g = &g_vm_store.reg[r];
  return (id < g->count) ? g->items[id] : NULL;
}

/** @brief Frees dynamic objects, detaches the registries and releases the arena memory. */
void vm_store_reset(void);

/**
 * @brief Discard the loaded program, then allocate a new arena pool and initialize the registries.
 *
 * The previous program is released first (vm_store_reset), so a failure -- bad sizes or no
 * memory -- leaves the store empty. The caller (the loader) treats that as a failed load.
 * @param total_size Total arena bytes requested.
 * @param counts Item counts for each vm_reg_e registry.
 * @return NULL on success, or ERR_VM_LOAD_EMPTY, or ERR_VM_LOAD_TOO_BIG (too large for the configured maximum, no
 *         contiguous memory, or registries larger than the arena).
 */
MUST_USE err_h vm_store_open(uint32_t total_size, const uint16_t counts[VM_REG_CNT]);

/**
 * @brief Carve a zeroed chunk, aligned to a pointer (4 bytes on the board), from arena and bind to registry ID.
 * @param[out] out Receives allocated pointer (NULL on failure).
 * @param r Target registry (ignored if id == VM_ID_NONE).
 * @param id Registry ID or VM_ID_NONE.
 * @param size Allocation size in bytes.
 * @return NULL on success, or ERR_VM_REG_OOB (ID out of range, or no registry open),
 *         ERR_VM_REG_DUP (the ID is already bound), or ERR_VM_ALLOC_EXHAUSTED (the arena is full).
 */
MUST_USE err_h vm_store_alloc(void** out, vm_reg_e r, uint16_t id, uint32_t size);

/**
 * @brief Returns the current bytes allocated from the arena.
 * @return Bytes in use.
 */
uint32_t vm_store_used(void);
