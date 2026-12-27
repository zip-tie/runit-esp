/**
 * @file sys_io_onewire.h
 * @brief A 1-Wire bus (Maxim / Dallas: DS18B20, iButton) on one pin of the ESP: reset, bytes, the search for the chips on it,
 * their check sum. Standard speed; the times are those of the DS18B20's datasheet ("AC electrical characteristics").
 *
 * The bus is a pin the driver took with sys_io_claim_timed (open drain; 4.7 k to the supply on the wire, the pin's own pull-up
 * is too weak for more than a short one). Everything runs in the caller's task and waits: a byte takes 0.6 ms, a reset 1 ms, a
 * search 14 ms a chip. So a step of a timer reads one chip, not all of them.
 *
 * @usage sys_io_claim_t bus;  // in the device's struct
 *        ERR_TRY(sys_io_claim_timed(id, &c->bus, cfg->pin, SYS_IO_MODE_OUTPUT_OPEN_DRAIN_PULLUP, true));
 *        bool present; ERR_TRY(sys_io_onewire_reset(&c->bus, &present));
 *        const uint8_t convert[] = {0xCC, 0x44}; ERR_TRY(sys_io_onewire_write(&c->bus, convert, sizeof(convert)));
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sys_io_driver.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The bytes of a chip's address: its family, 48 bits of its own, a check sum. */
#define SYS_IO_ONEWIRE_ROM 8u

/**
 * @brief Resets the bus: every transaction starts with it.
 * @param[in]  p       The bus
 * @param[out] present true: at least one chip answered
 * @return The error of the pin's device
 */
MUST_USE err_h sys_io_onewire_reset(const sys_io_claim_t* p, bool* present);

/**
 * @brief Writes bytes, the lowest bit first.
 * @param[in] p    The bus
 * @param[in] data The bytes
 * @param[in] len  How many
 * @return The error of the pin's device
 */
MUST_USE err_h sys_io_onewire_write(const sys_io_claim_t* p, const uint8_t* data, size_t len);

/**
 * @brief Reads bytes. A bus with nobody on it reads as 0xFF: the check sum tells.
 * @param[in]  p    The bus
 * @param[out] data The bytes
 * @param[in]  len  How many
 * @return The error of the pin's device
 */
MUST_USE err_h sys_io_onewire_read(const sys_io_claim_t* p, uint8_t* data, size_t len);

/**
 * @brief Finds the chips on the bus, in the order of their addresses, which is the same each time.
 * @param[in]  p     The bus
 * @param[out] rom   Their addresses
 * @param[in]  max   The most to find; the others are left out
 * @param[out] found How many there are in `rom`; 0 when nobody answers
 * @return ERR_IO_BAD_READING when an address does not fit its check sum twice (a wire too long, no pull-up), or the error of the
 *         pin's device
 */
MUST_USE err_h sys_io_onewire_search(const sys_io_claim_t* p, uint8_t rom[][SYS_IO_ONEWIRE_ROM], size_t max, size_t* found);

/**
 * @brief The check sum of the chips of this bus (CRC-8, x^8 + x^5 + x^4 + 1, from 0). Over data with its own check sum at the end it
 * is 0.
 * @param[in] data The bytes
 * @param[in] len  How many
 * @return The check sum
 */
uint8_t sys_io_onewire_crc8(const uint8_t* data, size_t len);

#ifdef __cplusplus
}
#endif
