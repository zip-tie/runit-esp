/**
 * @file vm_store.c
 * @brief The program store: the arena that backs a loaded program and the registries that bind IDs to its items.
 */
#include "vm_store.h"
#include <string.h>
#include "board_mem.h"
#include "kconfig/vm_core.h"
#include "vm_errors.h"
#include "vm_obj_dyn.h"


/** @brief Backing buffer of the current program; NULL when nothing is loaded. */
static uint8_t* s_pool = NULL;

/** @brief The store of the loaded program: arena and registries. Zeroed until vm_store_open. */
vm_store_t g_vm_store = {0};

/**
 * @brief Points an arena at a buffer and empties it.
 * @param a        Arena to initialize.
 * @param mem      Backing buffer (NULL for an empty arena).
 * @param capacity Buffer size in bytes.
 */
static void arena_init(vm_alloc_t* a, void* mem, uint32_t capacity) {
  a->base = (uint8_t*)mem;
  a->capacity = capacity;
  a->offset = 0;
}

/**
 * @brief Bump-carves @p size bytes at the arena's next pointer-aligned offset.
 *
 * The bound is written as `aligned > capacity - size` (not `aligned + size > capacity`) so it cannot overflow for a
 * size that came off the wire.
 * @param a    Arena to carve from.
 * @param size Bytes wanted.
 * @return The carved chunk, or NULL when it does not fit.
 */
static void* arena_carve(vm_alloc_t* a, uint32_t size) {
  uint32_t aligned = (a->offset + (uint32_t)(sizeof(void*) - 1u)) & ~(uint32_t)(sizeof(void*) - 1u);
  if (size > a->capacity || aligned > a->capacity - size) {
    return NULL;
  }
  a->offset = aligned + size;
  return a->base + aligned;
}

void vm_store_reset(void) {
  // The store owns both allocation domains. Never leave heap objects from an
  // old program behind when arena handles and accessor caches are discarded.
  vm_obj_dyn_reset();
  for (int r = 0; r < VM_REG_CNT; r++) {
    g_vm_store.reg[r].items = NULL;
    g_vm_store.reg[r].count = 0;
  }
  arena_init(&g_vm_store.arena, NULL, 0);

  board_mem_free(s_pool);  // no-op on NULL
  s_pool = NULL;
}

err_h vm_store_open(uint32_t total_size, const uint16_t counts[VM_REG_CNT]) {
  ERR_CHECK(counts != NULL, ERR_NULL_PTR);

  /* The previous program goes first, whatever happens next: a failed open does not leave it
     behind (the load fails closed, see vm_loader_abort), so there is no reason to hold its pool
     while the new one is allocated -- doing so needed old + new at once and capped the program
     size at about half the free DRAM. */
  vm_store_reset();

  if (total_size == 0) return ERR_NEW(ERR_VM_LOAD_EMPTY);
  if (total_size > CONFIG_VM_STORE_MAX_POOL) {
    return ERR_NEW(ERR_VM_LOAD_TOO_BIG, .requested = total_size, .available = CONFIG_VM_STORE_MAX_POOL);
  }

  uint32_t registry_bytes = 0;
  for (int r = 0; r < VM_REG_CNT; r++) registry_bytes += (uint32_t)counts[r] * sizeof(void*);
  if (registry_bytes > total_size) {
    return ERR_NEW(ERR_VM_LOAD_TOO_BIG, .requested = registry_bytes, .available = total_size);
  }

  // Internal DRAM only: touched every scan cycle, so avoid PSRAM cache misses.
  uint8_t* pool = (uint8_t*)board_mem_alloc(total_size, BOARD_MEM_INTERNAL);
  if (!pool) {
    // Largest *contiguous* block, not free total -- a fragmented heap can
    // have plenty free and still fail this.
    return ERR_NEW(ERR_VM_LOAD_TOO_BIG, .requested = total_size, .available = board_mem_largest_free(BOARD_MEM_INTERNAL));
  }

  s_pool = pool;
  arena_init(&g_vm_store.arena, pool, total_size);

  for (int r = 0; r < VM_REG_CNT; r++) {
    uint16_t n = counts[r];
    if (n == 0) continue;  // a program with none of this kind is legal, just inert

    uint32_t reg_size = (uint32_t)n * sizeof(void*);
    void** items = (void**)arena_carve(&g_vm_store.arena, reg_size);
    if (!items) {
      return ERR_NEW(ERR_VM_ALLOC_EXHAUSTED, .requested = reg_size, .remaining = g_vm_store.arena.capacity - g_vm_store.arena.offset);
    }
    memset(items, 0, (size_t)n * sizeof(void*));
    g_vm_store.reg[r].items = items;
    g_vm_store.reg[r].count = n;
  }
  return NULL;
}

err_h vm_store_alloc(void** out, vm_reg_e r, uint16_t id, uint32_t size) {
  ERR_CHECK(out != NULL, ERR_NULL_PTR);
  *out = NULL;

  // id is untrusted (off the wire), so it's validated before any arena is
  // spent: a rejected id uses no arena, and a retry still has all of it.
  vm_registry_t* g = NULL;
  if (id != VM_ID_NONE) {
    if ((unsigned)r >= VM_REG_CNT) {
      return ERR_NEW(ERR_VM_REG_OOB, .kind = (uint8_t)r, .id = id, .count = 0);
    }
    g = &g_vm_store.reg[r];
    if (id >= g->count || g->items == NULL) {
      return ERR_NEW(ERR_VM_REG_OOB, .kind = (uint8_t)r, .id = id, .count = g->count);
    }
    if (g->items[id] != NULL) {  // each id is written exactly once per load
      return ERR_NEW(ERR_VM_REG_DUP, .kind = (uint8_t)r, .id = id);
    }
  }

  void* p = arena_carve(&g_vm_store.arena, size);
  if (!p) {
    return ERR_NEW(ERR_VM_ALLOC_EXHAUSTED, .requested = size, .remaining = g_vm_store.arena.capacity - g_vm_store.arena.offset);
  }
  memset(p, 0, size);

  if (g) g->items[id] = p;
  *out = p;
  return NULL;
}

uint32_t vm_store_used(void) {
  return g_vm_store.arena.offset;
}

uint32_t vm_store_capacity(void) {
  return g_vm_store.arena.capacity;
}
