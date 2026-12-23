/**
 * @file board_id.h
 * @brief The board's identity (board_id.md): its id (its place in the project, the header's src: CMD_SRC_*) and its name,
 * kept together in the store, taken together by board_id_apply once saved; its boot id (random per boot); its firmware's
 * build. What depends on the chip (the random number, the firmware's description) is in esp/.
 * @usage ERR_TRY(board_id_init());
 *        hdr.src = board_id();
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "errors.h"

/** @brief The board's name with its NUL: the longest name is one less (the BLE advertising name's, 15 characters). */
#define BOARD_NAME_SIZE 16u

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Reads the board's id and name from the store (CONFIG_BOARD_ID_DEFAULT and CONFIG_BOARD_NAME_DEFAULT when none is
 * kept) and draws the boot id. Called at boot, after nvs_store_init of the default partition and before anything reads
 * them.
 * @return NULL; the store's error (the id is the default then)
 */
MUST_USE err_h board_id_init(void);

/** @brief The board's id: CMD_SRC_NONE (none given) or CMD_SRC_BOARD_FIRST..CMD_SRC_BOARD_LAST. */
uint8_t board_id(void);

/**
 * @brief The board's name, copied (it may change under a reader): 1..15 printable ASCII characters, the one the BLE
 * advertises and the MQTT client names itself by.
 * @param[out] out BOARD_NAME_SIZE bytes, NUL-terminated
 */
void board_name(char out[BOARD_NAME_SIZE]);

/**
 * @brief Keeps the board's id and its name in the store: they are the board's from board_id_apply (or the next start).
 * @param[in] id CMD_SRC_NONE, or CMD_SRC_BOARD_FIRST..CMD_SRC_BOARD_LAST
 * @param[in] name 1..15 printable ASCII characters, NUL-terminated within BOARD_NAME_SIZE bytes; empty: CONFIG_BOARD_NAME_DEFAULT
 * @return NULL; ERR_BAD_ARG (an id or a name that is not allowed), the store's error
 */
MUST_USE err_h board_id_save(uint8_t id, const char* name);

/** @brief Whether a saved id or name waits to be taken (board_id_apply). */
bool board_id_pending(void);

/**
 * @brief Takes the saved id and name: board_id() and board_name() are them from here. The sessions call it (sys_session.md
 * "A new id"), so who has the id hears it changed.
 */
void board_id_apply(void);

/** @brief Random per boot, never 0: a peer that sees a new one knows the board restarted. */
uint32_t board_boot_id(void);

/** @brief The firmware's build: the first 4 bytes of its ELF's SHA-256 (whether two boards run the same build). */
uint32_t board_build_id(void);

#ifdef __cplusplus
}
#endif
