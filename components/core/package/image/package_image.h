/**
 * @file package_image.h
 * @brief An image (package.h) read and checked, and its words with the addresses of this board put in. No flash here.
 */

#pragma once

#include <stdint.h>

#include "package.h"
#include "package_errors.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The part of an image that is wrong (ERR_PACKAGE_BAD_IMAGE). */
typedef enum {
  PACKAGE_PART_HEADER = 1,   /**< Not the start of an image, or its sizes */
  PACKAGE_PART_CRC = 2,      /**< Not whole */
  PACKAGE_PART_USES = 3,     /**< A module it works with: its entries */
  PACKAGE_PART_FIXES = 4,    /**< The list of addresses */
} package_part_e;

/** @brief An image that was checked: where its parts are. */
typedef struct {
  const package_header_t* header;
  const package_use_t* uses;  /**< header->uses of them */
  const uint32_t* words;      /**< The code, then the constants */
  const uint32_t* fixes;      /**< header->fixes of them, in the order of their words */
} package_image_t;

/** @brief Bytes of the whole image, as its header says. */
uint64_t package_image_size(const package_header_t* header);

/**
 * @brief Checks an image from the wire or the flash: whole, for this chip and these options, every module it works with
 * there in its version and with its rows, every address inside what it points into.
 * @param[in]  data  The image, at an address that is a multiple of 4
 * @param[in]  room  Bytes that may be read there
 * @param[in]  chip  package_chip_e of this board
 * @param[out] image Its parts, valid as long as `data`
 * @return ERR_PACKAGE_BAD_IMAGE, ERR_PACKAGE_TOO_BIG, ERR_PACKAGE_CHIP, ERR_PACKAGE_OPTIONS, ERR_PACKAGE_INTERFACE
 */
MUST_USE err_h package_image_open(const void* data, uint32_t room, package_chip_e chip, package_image_t* image);

/** @brief Going through the words of an image, from the first one on. */
typedef struct {
  uint32_t code;   /**< The address the code runs at */
  uint32_t consts; /**< The address the constants are read at */
  uint32_t word;   /**< The next word; 0 at the start */
  uint32_t fix;    /**< The next fix; 0 at the start */
} package_place_t;

/**
 * @brief The next words of the code and the constants, as they have to be at `place`'s addresses.
 * @param[in]     image An image that package_image_open() took
 * @param[in,out] place Where it goes and how far it is
 * @param[out]    words The words
 * @param[in]     max   How many there is room for
 * @return How many were written; 0 at the end
 */
uint32_t package_image_next(const package_image_t* image, package_place_t* place, uint32_t* words, uint32_t max);

#ifdef __cplusplus
}
#endif
