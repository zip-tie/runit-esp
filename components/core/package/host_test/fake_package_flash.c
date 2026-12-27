/**
 * @file fake_package_flash.c
 * @brief The packages' flash in RAM (package_flash.h). As the chip's, a write only clears bits, so a write to a sector
 * that was not erased shows.
 */
#include <string.h>

#include "pkgtest.h"

struct pt_flash_s pt_flash = {.code = 0x42300000};

err_h package_flash_open(package_flash_t* flash) {
  memcpy(pt_flash.shown, pt_flash.bytes, PT_FLASH_SIZE);  // a start: the caches are empty
  *flash = (package_flash_t){.data = pt_flash.shown, .code = pt_flash.code, .size = PT_FLASH_SIZE, .chip = PACKAGE_CHIP_ESP32S3};
  return NULL;
}

err_h package_flash_erase(uint32_t at, uint32_t len) {
  ERR_CHECK(at % PACKAGE_FLASH_SECTOR == 0 && len % PACKAGE_FLASH_SECTOR == 0 && at + len <= PT_FLASH_SIZE, ERR_BAD_ARG);
  memset(pt_flash.bytes + at, 0xFF, len);
  pt_flash.writes++;
  return NULL;
}

err_h package_flash_write(uint32_t at, const uint32_t* words, uint32_t count) {
  ERR_CHECK(at % 4u == 0 && at + count * 4u <= PT_FLASH_SIZE, ERR_BAD_ARG);
  const uint8_t* from = (const uint8_t*)words;
  for (uint32_t i = 0; i < count * 4u; i++) {
    pt_flash.bytes[at + i] &= from[i];
  }
  pt_flash.writes++;
  return NULL;
}

err_h package_flash_refresh(uint32_t at, uint32_t len) {
  ERR_CHECK(at % PACKAGE_FLASH_SECTOR == 0 && len % PACKAGE_FLASH_SECTOR == 0 && at + len <= PT_FLASH_SIZE, ERR_BAD_ARG);
  if (!pt_flash.stale) {
    memcpy(pt_flash.shown + at, pt_flash.bytes + at, len);
  }
  return NULL;
}

bool package_flash_shows(uint32_t at, const uint32_t* words, uint32_t count) {
  return memcmp(pt_flash.shown + at, words, count * 4u) == 0;
}
