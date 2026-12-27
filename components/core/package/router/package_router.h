/**
 * @file package_router.h
 * @brief The commands of packages: list, install (BEGIN, WRITE in order, END) and remove. Root key MODULE_ID_PACKAGE
 * (0x3C); contract_package.json describes them. Packed, little-endian; never renumber. The router registers itself.
 */

#pragma once

#include "package_id.h"
#include "package_store.h"
#include "router_table.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The slot a command is for. */
typedef struct __attribute__((packed)) {
  uint8_t slot;
} package_slot_args_t;

/** @brief The first slot LIST tells of. */
typedef struct __attribute__((packed)) {
  uint8_t from;
} package_list_args_t;

/** @brief The head of WRITE; the image's bytes follow. */
typedef struct __attribute__((packed)) {
  uint8_t slot;
  uint32_t offset; /**< Where in the image they belong: right after the ones before */
} package_write_args_t;

/**
 * @brief The table, once: X(P, OP_NAME, op code, key_t, value_t, flags) (cmd_table.h).
 * LIST    R  the first slot -> u8 slots, package_slot_t per slot from there on, as many as fit
 * BEGIN   W  the slot
 * WRITE   W  the slot, the offset and the bytes, a multiple of 4
 * END     W  the slot
 * REMOVE  W  the slot
 */
#define PACKAGE_OPERATIONS(X, P)                                  \
  X(P, OP_LIST,   0x01, package_list_args_t, package_slot_t, 0)   \
  X(P, OP_BEGIN,  0x02, cmd_none_t, package_slot_args_t,  0)      \
  X(P, OP_WRITE,  0x03, cmd_none_t, package_write_args_t, 0)      \
  X(P, OP_END,    0x04, cmd_none_t, package_slot_args_t,  0)      \
  X(P, OP_REMOVE, 0x05, cmd_none_t, package_slot_args_t,  0)

CMD_TABLE_DECLARE(PACKAGE)

/** @brief The commands of packages, under the root key MODULE_ID_PACKAGE. */
ROUTER_MODULE_DECLARE(package_router);

#ifdef __cplusplus
}
#endif
