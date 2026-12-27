/**
 * @file sys_update_port.h
 * @brief What the chip does of an update, for sys_update.c only: esp/ fills it, a test with a fake.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "errors.h"

/** @brief The largest firmware the other slot takes; 0 with no other slot. */
uint32_t update_port_room(void);
/** @brief Whether the firmware that runs is kept already. */
bool update_port_confirmed(void);
/** @brief Whether the firmware of the last update was given up. */
bool update_port_taken_back(void);
/** @brief Makes the other slot ready; what it held is gone as the parts come. */
MUST_USE err_h update_port_begin(void);
/** @brief Unpacks `len` bytes and writes what comes out; `size` becomes all that came out so far. */
MUST_USE err_h update_port_write(const void* data, uint32_t len, uint32_t* size);
/** @brief Checks the slot's firmware and picks it for the next start. Ends the update, also when it fails. */
MUST_USE err_h update_port_end(void);
/** @brief Drops what begin() took. */
void update_port_abort(void);
/** @brief Keeps the firmware that runs. */
MUST_USE err_h update_port_confirm(void);
/** @brief Gives the firmware that runs up and restarts. */
void update_port_take_back(void);
