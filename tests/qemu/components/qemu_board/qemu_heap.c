/**
 * @file qemu_heap.c
 * @brief The heap's numbers for the tests in QEMU (tests/qemu/README.md): a router module of this image only, read by
 * board.py (`Board.heap`). The firmware has no such command.
 */
#include "cmd.h"
#include "esp_heap_caps.h"
#include "module_id.h"
#include "router.h"

/** @brief The router key: a number that no module of the firmware has (board.py HEAP). */
MODULE_ID_DECLARE(MODULE_ID_QEMU_HEAP, 0xE0)

/** @brief The answer, little-endian. */
typedef struct __attribute__((packed)) {
  uint32_t internal_free;  /**< Free bytes of the internal RAM */
  uint32_t psram_free;     /**< Free bytes of the PSRAM; 0 with none */
  uint8_t intact;          /**< 1: every block's head and tail are whole (heap_caps_check_integrity_all) */
} qemu_heap_t;

static err_h heap_router(CMD_F_PARAMS) {
  (void)ctx, (void)in;
  const qemu_heap_t now = {
      .internal_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
      .psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
      .intact = heap_caps_check_integrity_all(true) ? 1 : 0,
  };
  return cmd_reply(out, &now, sizeof(now));
}

ROUTER_MODULE_REGISTER(MODULE_ID_QEMU_HEAP, heap_router)
