/**
 * @file sys_update_errors.h
 * @brief The errors of the firmware update (module MODULE_ID_UPDATE).
 */

#pragma once

#include "errors.h"
#include "sys_update_id.h"

/** @brief The update's error table as an X-macro map: rows X(M, name, code, severity, fields). */
#define ERR_UPDATE_MAP(X, M)                                                                                         \
  X(M, ERR_UPDATE_NONE,      1, ERR_SEV_MEDIUM, {}) /* no update was begun, or it failed */                         \
  X(M, ERR_UPDATE_ORDER,     2, ERR_SEV_MEDIUM, { uint32_t at; uint32_t need; }) /* a part that is not the next one */ \
  X(M, ERR_UPDATE_NO_ROOM,   3, ERR_SEV_MEDIUM, { uint32_t size; uint32_t room; })                                  \
  X(M, ERR_UPDATE_BAD_IMAGE, 4, ERR_SEV_MEDIUM, {}) /* not whole, not packed as it has to be, or for another chip */ \
  X(M, ERR_UPDATE_BUSY,      5, ERR_SEV_LOW,    {}) /* another command works on the update */                       \
  X(M, ERR_UPDATE_UNSURE,    6, ERR_SEV_MEDIUM, {}) /* the running firmware is not confirmed yet */

ERR_TAGS_DECLARE(MODULE_ID_UPDATE, ERR_UPDATE_MAP)
