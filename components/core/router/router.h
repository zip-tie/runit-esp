/**
 * @file router.h
 * @brief Module routing and root dispatch (router.md), with no queue and no tasks: the op tables, the tree of
 * module routers and the root table. Builds on cmd.h; a module router compiles without the queue (router_queue.h).
 * @usage ROUTER_MODULE(my_router, k_ops);
 */

#pragma once

#include "cmd.h"
#include "linker_set.h"  // ROUTER_MODULE_REGISTER: the set router_modules
#include "router_errors.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * Module routing (per-module op tables)
 * ========================================================================= */

/** @brief One command of a module: its code and its two sides (NULL = the command has no such side). The rows come
 * from the module's op table (ROUTER_ENTRY*, router_table.h). */
typedef struct {
  uint8_t code;
  cmd_f read;
  cmd_f write;
} router_op_t;

/**
 * @brief Runs one command of a module: `in` is [dir][code][args]. The side `dir` asks for gets the args only (the
 * payload: the handlers of router_table.h parse it). A failure is wrapped in ERR_ROUTER_OP{code}.
 * @param[in]  table The module's op table
 * @param[in]  count Rows in `table`
 * @param[in]  ctx   Passed to the op
 * @param[in]  in    [dir][code][args]
 * @param[out] out   The answer
 * @return ERR_ROUTER_NO_KEY without [dir][code], ERR_ROUTER_UNKNOWN_OP for an unknown code, ERR_CMD_DIRECTION for a
 * side the command doesn't have.
 */
MUST_USE err_h router_call_op(const router_op_t* table, uint32_t count, void* ctx, cmd_in_t in, cmd_out_t* out);

/** @brief Declares a module router `fn` in its header (the definition is ROUTER_MODULE in its .c). */
#define ROUTER_MODULE_DECLARE(fn) MUST_USE err_h fn(CMD_F_PARAMS)

/**
 * @brief Defines the module router `fn`: it consumes its own key and runs the command of `table` (router_call_op).
 * Prefix `static` for a file-local one.
 */
#define ROUTER_MODULE(fn, table)                                                                                     \
  err_h fn(CMD_F_PARAMS) {                                                                                             \
    return router_call_op(table, sizeof(table) / sizeof((table)[0]), ctx, (cmd_in_t){in.data + 1, in.len - 1}, out);   \
  }

/* ============================================================================
 * Root table and dispatch
 * ========================================================================= */

/** @brief A root key and its module router. */
typedef struct {
  uint8_t key;  /**< The root key: the module's number */
  cmd_f fn;     /**< The module's router */
} router_entry_t;

/**
 * @brief Calls the entry of `table` whose key is in.data[0], with the same `ctx`, and wraps a failure in
 * ERR_ROUTER_KEY{key}.
 * @param[in]  table The module's command table
 * @param[in]  count Rows in `table`
 * @param[in]  ctx   Passed to the entry
 * @param[in]  in    The command, starting at the key
 * @param[out] out   The answer
 * @return ERR_ROUTER_NO_KEY, ERR_ROUTER_UNKNOWN_KEY, or the entry's error wrapped in ERR_ROUTER_KEY
 */
MUST_USE err_h router_call(const router_entry_t* table, uint32_t count, void* ctx, cmd_in_t in, cmd_out_t* out);

/**
 * @brief Puts the module router `router` at the root under the module's number `id` (its MODULE_ID_<NAME>): an entry of
 * the linker set `router_modules` (linker_set.h), the root table, const, in flash; nothing runs before app_main and no
 * other component names the module. The entry is the global symbol router__module_<id>, so a module that registers
 * twice fails to link; two modules with one number fail where MODULE_ID_DECLARE says. The module's component is linked
 * as WHOLE_ARCHIVE (nothing references the entry).
 * @usage ROUTER_MODULE_REGISTER(MODULE_ID_SYS_DEVICE, sys_device_router)
 */
#define ROUTER_MODULE_REGISTER(id, router) \
  LINKER_SET_ITEM(router_modules) const router_entry_t router__module_##id = {.key = (uint8_t)(id), .fn = (router)};

/**
 * @brief Routes one command (`in` starts at the root key) on the calling task: the router tasks, a lane's, and the
 * replay of stored frames (actions, project). Urgent and normal commands run at the same time, so module routers must
 * be thread-safe.
 * @param[in]  in  The command, starting at the root key
 * @param[out] out The answer
 * @return ERR_ROUTER_NO_KEY, ERR_ROUTER_UNKNOWN_KEY, or the module's error
 */
MUST_USE err_h router_route(cmd_in_t in, cmd_out_t* out);

#ifdef __cplusplus
}
#endif
