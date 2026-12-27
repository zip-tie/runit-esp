/**
 * @file package_flash.h
 * @brief The flash the packages are in, seen by package_store.c only: esp/ fills it for the chips, a test with RAM.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "errors.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Bytes that are erased together. */
#define PACKAGE_FLASH_SECTOR 4096u

/** @brief The partition as the CPU sees it, for good: at two addresses, because code and data are read by two buses. */
typedef struct {
  const uint8_t* data; /**< Where its bytes are read */
  uint32_t code;       /**< The address its code runs at */
  uint32_t size;       /**< Its bytes */
  uint8_t chip;        /**< package_chip_e */
} package_flash_t;

/**
 * @brief Finds and maps the partition. Boot only, once.
 * @param[out] flash The partition
 * @return The ESP-IDF error: the board has no such partition, or no addresses are left
 */
MUST_USE err_h package_flash_open(package_flash_t* flash);

/** @brief Erases sectors; `at` and `len` are multiples of PACKAGE_FLASH_SECTOR. */
MUST_USE err_h package_flash_erase(uint32_t at, uint32_t len);

/** @brief Writes words to erased flash. */
MUST_USE err_h package_flash_write(uint32_t at, const uint32_t* words, uint32_t count);

/** @brief Makes both windows show what was erased and written there: before it is read or run. Whole sectors. */
MUST_USE err_h package_flash_refresh(uint32_t at, uint32_t len);

/** @brief Whether both windows show `words` at `at`. */
bool package_flash_shows(uint32_t at, const uint32_t* words, uint32_t count);

#ifdef __cplusplus
}
#endif
