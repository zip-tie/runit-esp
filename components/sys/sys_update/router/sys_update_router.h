/**
 * @file sys_update_router.h
 * @brief The commands of the firmware update. Root key MODULE_ID_UPDATE (0x3D); contract_update.json describes them.
 * Packed, little-endian; never renumber. The router registers itself.
 */

#pragma once

#include "router_table.h"
#include "sys_update.h"
#include "sys_update_id.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief What will come. */
typedef struct __attribute__((packed)) {
  uint32_t size;   /**< Bytes of the firmware */
  uint32_t packed; /**< Bytes of the zlib stream it comes as */
} update_begin_args_t;

/** @brief The head of WRITE; the stream's bytes follow. */
typedef struct __attribute__((packed)) {
  uint32_t offset; /**< Where in the stream they belong: right after the ones before */
} update_write_args_t;

/** @brief The table, once: X(P, OP_NAME, op code, key_t, value_t, flags) (cmd_table.h). */
#define UPDATE_OPERATIONS(X, P)                                   \
  X(P, OP_INFO,    0x01, cmd_none_t, sys_update_info_t,   0)      \
  X(P, OP_BEGIN,   0x02, cmd_none_t, update_begin_args_t, 0)      \
  X(P, OP_WRITE,   0x03, cmd_none_t, update_write_args_t, 0)      \
  X(P, OP_END,     0x04, cmd_none_t, cmd_none_t,          0)      \
  X(P, OP_ABORT,   0x05, cmd_none_t, cmd_none_t,          0)      \
  X(P, OP_CONFIRM, 0x06, cmd_none_t, cmd_none_t,          0)

CMD_TABLE_DECLARE(UPDATE)

/** @brief The commands of the update, under the root key MODULE_ID_UPDATE. */
ROUTER_MODULE_DECLARE(sys_update_router);

#ifdef __cplusplus
}
#endif
