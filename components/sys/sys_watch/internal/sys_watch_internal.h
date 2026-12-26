/**
 * @file sys_watch_internal.h
 * @brief Seam between sys_watch.c, sys_watch_client.c and router/. Not on the component's public include path.
 */

#pragma once

#include "data_matrix.h"
#include "kconfig/sys_watch.h"
#include "sys_watch.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief An entry's head after the packet's header: [owner][id][status], then the read's answer or error record. */
#define SYS_WATCH_ENTRY_HEAD 3u

/**
 * @brief A callback's ctx of a slot (a watch, a cached read): its index and its `gen`, so a callback from before the
 * slot was taken again is dropped.
 */
#define SYS_WATCH_CTX(slot, gen) ((void*)((uintptr_t)(slot) | ((uintptr_t)(gen) << 8)))
#define SYS_WATCH_CTX_SLOT(ctx)  ((uint8_t)(uintptr_t)(ctx))  /**< Extracts slot index from callback ctx */
#define SYS_WATCH_CTX_GEN(ctx)   ((uint8_t)((uintptr_t)(ctx) >> 8))  /**< Extracts generation from callback ctx */

/**
 * @brief Adds the watch `(owner, head->id)`, or replaces it: what the one before had under way is dropped.
 * @param[in] head  id 1..255, a trigger, period >= 1.
 * @param[in] read  The command it runs: [key][CMD_DIR_READ][...], 2..SYS_WATCH_READ_MAX bytes.
 * @param[in] owner The peer its entries go to: a board or a client.
 * @return NULL; ERR_BAD_ARG, ERR_WATCH_NOT_READ, ERR_FULL, or what the check of ADD answers (sys_watch_set_check).
 */
MUST_USE err_h sys_watch_add(const sys_watch_head_t* head, cmd_in_t read, uint8_t owner);

/**
 * @brief Removes the watch `(owner, id)`.
 * @param[in] owner Peer that owns the watch.
 * @param[in] id    Owner's watch ID.
 * @return NULL, or ERR_WATCH_NOT_FOUND.
 */
MUST_USE err_h sys_watch_remove(uint8_t owner, uint8_t id);

/**
 * @brief Copies every watch out as LIST sends it.
 * @param[out] out Destination array of `max` entries.
 * @param[in]  max Its room; the watches past it are not written.
 * @return How many watches there are.
 */
uint8_t sys_watch_list(sys_watch_info_t* out, uint32_t max);

/** @brief WATCH, DATA_MATRIX_PORT(MODULE, MODULE_ID_WATCH): the entries out to its links (sys_watch.c), and in from
 * the boards (sys_watch_client.c). */
extern data_matrix_port_t sys_watch_port;

#ifdef __cplusplus
}
#endif
