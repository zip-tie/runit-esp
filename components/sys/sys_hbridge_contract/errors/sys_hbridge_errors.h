/**
 * @file sys_hbridge_errors.h
 * @brief The H-bridge contract's error map (ERR_SYS_HBRIDGE_MAP, module MODULE_ID_HBRIDGE).
 */
#pragma once

#include "errors.h"
#include "sys_hbridge_id.h"

/* ----------------------------------------------------------------------------
 * Errors (module MODULE_ID_HBRIDGE): what a motor driver reports besides the
 * shared ones (ERR_RANGE, ERR_DEV_BAD_PIN, ERR_DEV_SUSPENDED).
 * ------------------------------------------------------------------------- */

#define ERR_SYS_HBRIDGE_MAP(X, M) \
  X(M, ERR_HBRIDGE_FAULTED, 1, ERR_SEV_MEDIUM, { uint8_t id; uint8_t channel; uint8_t reason; }) /* DRIVE of a channel that its latched fault turned off (reason: sys_hbridge_fault_reason_e) */

ERR_TAGS_DECLARE(MODULE_ID_HBRIDGE, ERR_SYS_HBRIDGE_MAP)
