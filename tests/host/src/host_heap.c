/**
 * @file host_heap.c
 * @brief ESP-IDF's heap with capabilities on the host (esp_heap_caps.h): pools that count, and every block tracked.
 */
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "sdkconfig.h"

#include "host_internal.h"
#include "host_test.h"

#ifndef HOST_HEAP_INTERNAL_BYTES
#define HOST_HEAP_INTERNAL_BYTES ((size_t)320 * 1024)
#endif
#ifndef HOST_HEAP_SPIRAM_BYTES
#define HOST_HEAP_SPIRAM_BYTES   ((size_t)8 * 1024 * 1024)
#endif

#define HEAP_BUCKETS             4096 /**< buckets of the block table */

/** @brief A pool of memory with capabilities. */
typedef struct {
  uint32_t caps;     /**< what its memory can do */
  size_t total;      /**< its size */
  size_t used;       /**< bytes in use */
  size_t min_free;   /**< the least free bytes, ever */
  size_t cap;        /**< bytes in use it can reach (host_heap_limit), SIZE_MAX without a limit */
} pool_t;

/** @brief A block in use. */
typedef struct block {
  struct block* next;   /**< the next in its bucket */
  void* ptr;            /**< what the caller got */
  void* raw;            /**< what malloc gave */
  size_t size;          /**< bytes counted against its pool */
  pool_t* pool;         /**< its pool */
} block_t;

#define INTERNAL_CAPS                                                                                     \
  (MALLOC_CAP_8BIT | MALLOC_CAP_32BIT | MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_DEFAULT)
#define SPIRAM_CAPS              (MALLOC_CAP_8BIT | MALLOC_CAP_32BIT | MALLOC_CAP_SPIRAM | MALLOC_CAP_DEFAULT)

static pool_t s_pools[] = {
    {.caps = INTERNAL_CAPS, .total = HOST_HEAP_INTERNAL_BYTES, .min_free = HOST_HEAP_INTERNAL_BYTES, .cap = SIZE_MAX},
#if CONFIG_SPIRAM
    {.caps = SPIRAM_CAPS, .total = HOST_HEAP_SPIRAM_BYTES, .min_free = HOST_HEAP_SPIRAM_BYTES, .cap = SIZE_MAX},
#endif
};
#define POOLS (sizeof(s_pools) / sizeof(s_pools[0]))

static block_t* s_buckets[HEAP_BUCKETS];
static size_t s_blocks;
static int s_fail_after = -1;

static size_t bucket_of(const void* p) {
  return (size_t)(((uintptr_t)p >> 4) % HEAP_BUCKETS);
}

/** @brief The free bytes of a pool, within its limit. */
static size_t pool_free(const pool_t* pool) {
  const size_t end = pool->cap < pool->total ? pool->cap : pool->total;
  return end > pool->used ? end - pool->used : 0;
}

/** @brief The first pool, internal first, with every capability of `caps`, or NULL. */
static pool_t* pool_for(uint32_t caps) {
  for (size_t i = 0; i < POOLS; i++) {
    if ((s_pools[i].caps & caps) == caps) {
      return &s_pools[i];
    }
  }
  return NULL;
}

/** @brief The table entry of a block, or NULL. */
static block_t** entry_of(const void* ptr) {
  block_t** e = &s_buckets[bucket_of(ptr)];
  while (*e != NULL && (*e)->ptr != ptr) {
    e = &(*e)->next;
  }
  return *e != NULL ? e : NULL;
}

/** @brief Allocates `size` bytes aligned to `alignment` in a pool with `caps`; fault injection applies. */
static void* allocate(size_t alignment, size_t size, uint32_t caps) {
  pool_t* pool = pool_for(caps);
  if (pool == NULL || size == 0) {
    return NULL;
  }
  if (s_fail_after == 0) {
    return NULL;
  }
  const size_t counted = (size + 3u) & ~(size_t)3u; /* the board's heap hands out whole words */
  if (counted < size || counted > pool_free(pool)) {
    return NULL;
  }
  void* raw = malloc(size + alignment);
  block_t* b = malloc(sizeof(*b));
  if (raw == NULL || b == NULL) {
    free(raw);
    free(b);
    return NULL;
  }
  if (s_fail_after > 0) {
    s_fail_after--;
  }
  uintptr_t p = (uintptr_t)raw;
  if (alignment > 1) {
    p = (p + alignment - 1) & ~(uintptr_t)(alignment - 1);
  }
  *b = (block_t){.ptr = (void*)p, .raw = raw, .size = counted, .pool = pool};
  b->next = s_buckets[bucket_of(b->ptr)];
  s_buckets[bucket_of(b->ptr)] = b;
  s_blocks++;
  pool->used += counted;
  if (pool->total - pool->used < pool->min_free) {
    pool->min_free = pool->total - pool->used;
  }
  return b->ptr;
}

void* heap_caps_malloc(size_t size, uint32_t caps) {
  return allocate(1, size, caps);
}

void* heap_caps_calloc(size_t n, size_t size, uint32_t caps) {
  if (size != 0 && n > SIZE_MAX / size) {
    return NULL;
  }
  void* p = allocate(1, n * size, caps);
  if (p != NULL) {
    memset(p, 0, n * size);
  }
  return p;
}

void* heap_caps_aligned_alloc(size_t alignment, size_t size, uint32_t caps) {
  if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
    return NULL;
  }
  return allocate(alignment, size, caps);
}

void* heap_caps_aligned_calloc(size_t alignment, size_t n, size_t size, uint32_t caps) {
  if (size != 0 && n > SIZE_MAX / size) {
    return NULL;
  }
  void* p = heap_caps_aligned_alloc(alignment, n * size, caps);
  if (p != NULL) {
    memset(p, 0, n * size);
  }
  return p;
}

void heap_caps_free(void* ptr) {
  if (ptr == NULL) {
    return;
  }
  block_t** e = entry_of(ptr);
  if (e == NULL) {
    host_fail("heap_caps_free(%p): not a block in use (freed twice, or not from heap_caps)", ptr);
  }
  block_t* b = *e;
  *e = b->next;
  b->pool->used -= b->size;
  s_blocks--;
  free(b->raw);
  free(b);
}

void heap_caps_aligned_free(void* ptr) {
  heap_caps_free(ptr);
}

void* heap_caps_realloc(void* ptr, size_t size, uint32_t caps) {
  if (ptr == NULL) {
    return heap_caps_malloc(size, caps);
  }
  if (size == 0) {
    heap_caps_free(ptr);
    return NULL;
  }
  block_t** e = entry_of(ptr);
  if (e == NULL) {
    host_fail("heap_caps_realloc(%p): not a block in use", ptr);
  }
  const size_t old = (*e)->size;
  void* p = heap_caps_malloc(size, caps);
  if (p != NULL) {
    memcpy(p, ptr, old < size ? old : size);
    heap_caps_free(ptr);
  }
  return p;
}

size_t heap_caps_get_free_size(uint32_t caps) {
  size_t sum = 0;
  for (size_t i = 0; i < POOLS; i++) {
    if ((s_pools[i].caps & caps) == caps) {
      sum += pool_free(&s_pools[i]);
    }
  }
  return sum;
}

size_t heap_caps_get_minimum_free_size(uint32_t caps) {
  size_t sum = 0;
  for (size_t i = 0; i < POOLS; i++) {
    if ((s_pools[i].caps & caps) == caps) {
      sum += s_pools[i].min_free;
    }
  }
  return sum;
}

size_t heap_caps_get_total_size(uint32_t caps) {
  size_t sum = 0;
  for (size_t i = 0; i < POOLS; i++) {
    if ((s_pools[i].caps & caps) == caps) {
      sum += s_pools[i].total;
    }
  }
  return sum;
}

size_t heap_caps_get_largest_free_block(uint32_t caps) {
  size_t largest = 0;
  for (size_t i = 0; i < POOLS; i++) {
    if ((s_pools[i].caps & caps) == caps && pool_free(&s_pools[i]) > largest) {
      largest = pool_free(&s_pools[i]);
    }
  }
  return largest;
}

/* ---- test controls (host_platform.h) ---------------------------------------------------------------------------- */

void host_heap_limit(size_t bytes) {
  for (size_t i = 0; i < POOLS; i++) {
    s_pools[i].cap = bytes == SIZE_MAX || bytes > SIZE_MAX - s_pools[i].used ? SIZE_MAX : s_pools[i].used + bytes;
  }
}

void host_heap_fail_after(int count) {
  s_fail_after = count;
}

bool host_heap_fails(void) {
  return s_fail_after == 0;
}

size_t host_heap_in_use(uint32_t caps) {
  size_t sum = 0;
  for (size_t i = 0; i < POOLS; i++) {
    if ((s_pools[i].caps & caps) == caps) {
      sum += s_pools[i].used;
    }
  }
  return sum;
}

size_t host_heap_blocks(void) {
  return s_blocks;
}

void host_heap_reset(void) {
  host_heap_limit(SIZE_MAX);
  s_fail_after = -1;
}
