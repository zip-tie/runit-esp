/**
 * @file package_errors.h
 * @brief The errors of packages (module MODULE_ID_PACKAGE).
 */

#pragma once

#include "errors.h"
#include "package_id.h"

/** @brief The packages' error table as an X-macro map: rows X(M, name, code, severity, fields). */
#define ERR_PACKAGE_MAP(X, M)                                                                                              \
  X(M, ERR_PACKAGE_BAD_IMAGE,  1,  ERR_SEV_MEDIUM, { uint8_t part; }) /* package_part_e */                                 \
  X(M, ERR_PACKAGE_CHIP,       2,  ERR_SEV_MEDIUM, { uint8_t chip; }) /* for another chip: package_chip_e */               \
  X(M, ERR_PACKAGE_OPTIONS,    3,  ERR_SEV_MEDIUM, { uint8_t options; uint8_t need; })                                     \
  X(M, ERR_PACKAGE_INTERFACE,  4,  ERR_SEV_MEDIUM, { uint8_t module; uint8_t version; uint16_t rows; uint8_t has_version; uint16_t has_rows; }) /* it needs `version` with `rows`; has_version 0: none */ \
  X(M, ERR_PACKAGE_TOO_BIG,    5,  ERR_SEV_MEDIUM, { uint32_t size; uint32_t room; })                                      \
  X(M, ERR_PACKAGE_BAD_SLOT,   6,  ERR_SEV_MEDIUM, { uint8_t slot; })                                                      \
  X(M, ERR_PACKAGE_STATE,      7,  ERR_SEV_MEDIUM, { uint8_t slot; uint8_t state; }) /* not in this state */               \
  X(M, ERR_PACKAGE_ORDER,      8,  ERR_SEV_MEDIUM, { uint32_t at; uint32_t need; }) /* a chunk that is not the next one */ \
  X(M, ERR_PACKAGE_BUSY,       9,  ERR_SEV_LOW,    {}) /* another command works on the packages */                         \
  X(M, ERR_PACKAGE_FLASH,      10, ERR_SEV_HIGH,   { uint32_t at; }) /* the flash does not show what was written */        \
  X(M, ERR_PACKAGE_SLOT,       11, ERR_SEV_NONE,   { uint8_t slot; }) /* context: the slot */

ERR_TAGS_DECLARE(MODULE_ID_PACKAGE, ERR_PACKAGE_MAP)
