/**
 * @file crc.h
 * @brief The board's CRCs (crc.md): the calls, with the chip's implementation behind them (esp/: the ROM's).
 */

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief CRC-32 (zlib / IEEE, reflected 0xEDB88320) of `len` bytes, going on from `crc`.
 * @param crc  0 to start one, else the CRC of the bytes before.
 * @param data The bytes.
 * @param len  How many.
 * @return The CRC of everything so far.
 */
uint32_t crc32_ieee(uint32_t crc, const void* data, uint32_t len);

/**
 * @brief CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, not reflected, no final xor) of `len` bytes.
 * @param data The bytes.
 * @param len  How many.
 * @return The CRC.
 */
uint16_t crc16_ccitt(const void* data, uint32_t len);

#ifdef __cplusplus
}
#endif
