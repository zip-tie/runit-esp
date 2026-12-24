/**
 * @file sys_device_remote_errors.h
 * @brief The remote devices module's error map (module MODULE_ID_REMOTE).
 */

#pragma once

#include "errors.h"
#include "sys_device_remote_id.h"

/** @brief The remote devices module's error map: one row per error of MODULE_ID_REMOTE. */
#define ERR_SYS_DEVICE_REMOTE_MAP(X, M)                                                                                                                                                                                  \
  X(M, ERR_REMOTE_NOT_WIRED,  1, ERR_SEV_MEDIUM, { uint8_t board; }) /* a wired remote device's board is reached by a way that is not wired: its calls do not wait (once until wired again) */                           \
  X(M, ERR_REMOTE_SUBS_FULL,  2, ERR_SEV_MEDIUM, { uint8_t id; uint8_t max; }) /* SUBSCRIBE with every CONFIG_SYS_DEVICE_REMOTE_SUBSCRIPTIONS slot taken */                                                              \
  X(M, ERR_REMOTE_RELAY,      3, ERR_SEV_HIGH,   { uint8_t id; uint8_t board; }) /* another board asked for device `id`, which is a remote device here, on `board`: a command goes to one board, never on to the next */ \
  X(M, ERR_REMOTE_QUEUE_FULL, 4, ERR_SEV_MEDIUM, { uint32_t dropped; }) /* events and errors on their way to or from other boards that the full queue lost since the last report */

ERR_TAGS_DECLARE(MODULE_ID_REMOTE, ERR_SYS_DEVICE_REMOTE_MAP)
