/**
 * @file sys_board.h
 * @brief Board profile and boot replay (sys_board.md): manages the board JSON descriptor and queues boot records.
 */

#pragma once

#include "errors.h"
#include "sys_board_errors.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The board's profile (sys_board.md): what the board is, written by the app and run at every boot. Two stored things:
 * the record SYS_ACTIONS_ID_BOARD (sys_actions.h: the frames that create its buses, ports and devices) and a JSON the
 * app reads back (its board descriptor). The firmware runs the record and checks nothing in either: the app does.
 */

/**
 * @brief Opens the profile's JSON (namespace "board" in CONFIG_SYS_ACTIONS_PARTITION). Boot, after nvs_store_init.
 * @return The error of opening the file
 */
MUST_USE err_h sys_board_init(void);

/**
 * @brief Counts the crashes (a panic, a watchdog, a brownout) that follow each other, each within 30 s of its start, and
 * holds back what may cause them (sys_board.md "Boot loop"). Boot, once, before sys_board_boot; a start that lasts
 * clears the count.
 * @return ERR_BOARD_BOOT_LOOP when records are held back at this start, else NULL
 */
MUST_USE err_h sys_board_boot_guard(void);

/**
 * @brief Queues a RUN_ALL of the profile's record on the router: a failing frame is reported, the next ones run. No
 * record, or one held back (sys_board_boot_guard): nothing is queued. Boot, once the router runs and the board's own
 * devices (its GPIO) exist.
 * @return NULL when queued or there is nothing to queue; the error of queueing it
 */
MUST_USE err_h sys_board_boot(void);

/**
 * @brief Queues a RUN_ALL of each of the stored Wi-Fi, MQTT, links and project records on the router, in this order,
 * so the network, the project's settings (such as USB-PD voltage) and its devices/start commands replay automatically
 * at every boot, right after sys_board_boot(). No record, or one held back (sys_board_boot_guard): nothing is queued
 * for it. One that cannot be queued holds up none after it.
 * @return NULL when queued or there is nothing to queue; the first error of queueing one
 */
MUST_USE err_h sys_board_boot_project(void);

#ifdef __cplusplus
}
#endif
