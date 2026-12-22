/**
 * @file fake_rom_crc.c
 * @brief The chip ROM's CRC-32 and CRC-16 (esp_rom_crc.h) on the host: bit by bit, the algorithms the ROM's tables
 *        implement.
 */
#include "esp_rom_crc.h"

uint32_t esp_rom_crc32_le(uint32_t crc, uint8_t const* buf, uint32_t len) {
  crc = ~crc;
  for (uint32_t i = 0; i < len; i++) {
    crc ^= buf[i];
    for (int bit = 0; bit < 8; bit++) {
      crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
  }
  return ~crc;
}

uint16_t esp_rom_crc16_be(uint16_t crc, uint8_t const* buf, uint32_t len) {
  crc = (uint16_t)~crc;
  for (uint32_t i = 0; i < len; i++) {
    crc ^= (uint16_t)(buf[i] << 8);
    for (int bit = 0; bit < 8; bit++) {
      crc = (uint16_t)((crc << 1) ^ (0x1021u & (0u - (crc >> 15))));
    }
  }
  return (uint16_t)~crc;
}
