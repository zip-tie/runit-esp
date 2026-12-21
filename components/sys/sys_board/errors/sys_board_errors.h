/**
 * @file sys_board_errors.h
 * @brief Error definitions for the board profile and the boot (MODULE_ID_BOARD).
 */

#pragma once

#include "errors.h"
#include "sys_board_id.h"

/**
 * @brief The board profile's error map: one X-Macro row per error (tag, ID, severity, payload).
 * @param X Called once per row with (M, tag, ID, severity, payload).
 * @param M The map's first argument, passed through to X.
 */
#define ERR_SYS_BOARD_MAP(X, M) \
  X(M, ERR_BOARD_BOOT_LOOP, 1, ERR_SEV_HIGH, { uint8_t resets; }) /* stored records held back: the board kept crashing */

ERR_TAGS_DECLARE(MODULE_ID_BOARD, ERR_SYS_BOARD_MAP)
