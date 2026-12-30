/**
 * @file sys_update.h
 * @brief A new firmware over any link (sys_update.md): taken in parts into the slot that does not run, checked, started
 * by the next restart, and kept only when it works.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "sys_update_errors.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Where an update is. */
//#ref-enum @alias Firmware update
typedef enum sys_update_state_e : uint8_t {
  SYS_UPDATE_IDLE = 0,     //@alias None @description No update is under way
  SYS_UPDATE_WRITING = 1,  //@alias Coming in @description The new firmware is being taken
  SYS_UPDATE_READY = 2,    //@alias Ready @description The new firmware is whole: the next restart starts it
  SYS_UPDATE_TAKEN_BACK = 3,  //@alias Taken back @description The last new firmware did not work: the one before it runs
} sys_update_state_e;
//#end-ref-enum

/** @brief The answer of INFO. */
typedef struct __attribute__((packed)) {
  sys_update_state_e state;
  uint8_t confirmed;   /**< 1: the firmware that runs is kept; 0: it is new, and a restart now brings the one before back */
  uint32_t room;       /**< The largest firmware this board takes; 0: its flash has one slot only, so USB alone updates it */
  uint32_t taken;      /**< Bytes taken of the packed firmware that comes in */
  uint32_t build;      /**< Which firmware runs: the first 4 bytes of its SHA-256 */
} sys_update_info_t;

/** @brief Where the update is and what runs. */
MUST_USE err_h sys_update_info(sys_update_info_t* info);

/**
 * @brief Starts an update; one that was under way is dropped.
 * @param size   Bytes of the firmware
 * @param packed Bytes that will come: the firmware as a zlib stream (RFC 1950)
 * @return ERR_UPDATE_NO_ROOM, ERR_UPDATE_UNSURE, ERR_NO_MEM, ERR_UPDATE_BUSY, the flash's error
 */
MUST_USE err_h sys_update_begin(uint32_t size, uint32_t packed);

/**
 * @brief The next bytes. A failure ends the update.
 * @param at   Where they belong: right after the ones before
 * @param data The bytes
 * @param len  How many
 * @return ERR_UPDATE_NONE, ERR_UPDATE_ORDER, ERR_UPDATE_BAD_IMAGE, ERR_UPDATE_BUSY, the flash's error
 */
MUST_USE err_h sys_update_write(uint32_t at, const void* data, uint32_t len);

/** @brief All of it came: checks the firmware and makes it the one the next restart starts. */
MUST_USE err_h sys_update_end(void);

/** @brief Drops the update that comes in. With none: nothing. */
MUST_USE err_h sys_update_abort(void);

/** @brief Keeps the firmware that runs: a client reached it after the update. */
MUST_USE err_h sys_update_confirm(void);

/**
 * @brief The end of the boot: a new firmware that has run for a while is kept, one that cannot be reached goes back at once
 * (the chip restarts). Blocks for as long as it waits: the boot's task, last.
 * @param reachable A client can reach the board
 */
void sys_update_settle(bool reachable);

#ifdef __cplusplus
}
#endif
