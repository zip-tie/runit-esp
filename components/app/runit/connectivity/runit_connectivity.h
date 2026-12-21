/**
 * @file runit_connectivity.h
 * @brief The board's data connectivity setup (runit.md "The board's data").
 */

#pragma once

#include <stdbool.h>

#include "errors.h"

/** @brief The parts of the connectivity: each starts whatever happened to the others. */
typedef enum {
  RUNIT_WAY_CONSOLE,
  RUNIT_WAY_BLE,
  RUNIT_WAY_BOARDS, /**< What sessions with other boards carry */
  RUNIT_WAY_WIFI,
  RUNIT_WAY_MQTT,
  RUNIT_WAY_COUNT,
} runit_way_e;

/**
 * @brief The board's data (the tables of data_matrix_setup.c): the console and BLE first, the two ways a board is
 * always reached by, then the rest. Each has its providers, its session with sub-ports and links, and LOGS and WATCH to
 * its raw outputs. After the modules whose ports it links: sys_log_init (the other modules register theirs before
 * app_main).
 * @param[out] errors Each part's first error or NULL, the caller's to report and free
 * @return Whether an app can reach the board: the console or BLE is up with its session
 */
MUST_USE bool runit_data_matrix_setup(err_h errors[RUNIT_WAY_COUNT]);
