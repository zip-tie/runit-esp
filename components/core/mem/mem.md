# mem

The board's memory pools: a platform-neutral wrapper over capability-tagged heap allocations (`esp_heap_caps` on ESP-IDF).

## Logic
- `BOARD_MEM_INTERNAL`, `BOARD_MEM_SPIRAM` and `BOARD_MEM_DMA` select which pool a block must come from; impossible combinations (`INTERNAL | SPIRAM`, or `SPIRAM | DMA` on classic ESP32) return `NULL` / `0`.
- `board_mem_alloc()` / `board_mem_calloc()` allocate 8-byte aligned blocks (64-byte aligned and padded for `BOARD_MEM_DMA`), freed with `board_mem_free()`.
- `board_mem_largest_free()` and `board_mem_free_size()` report the pool's free space.
