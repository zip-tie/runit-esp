/**
 * @file crc_esp.c
 * @brief The board's CRCs on ESP-IDF (crc.h): the chip ROM's little-endian CRC-32 (esp_rom_crc32_le) and big-endian
 * CRC-16 (esp_rom_crc16_be).
 */

#include "crc.h"

#include "esp_rom_crc.h"

uint32_t crc32_ieee(uint32_t crc, const void* data, uint32_t len) {
  return esp_rom_crc32_le(crc, (const uint8_t*)data, len);
}

// The ROM inverts on the way in and out: this CRC has neither, so both are undone here.
uint16_t crc16_ccitt(const void* data, uint32_t len) {
  return (uint16_t)~esp_rom_crc16_be((uint16_t)~0xFFFFu, (const uint8_t*)data, len);
}
