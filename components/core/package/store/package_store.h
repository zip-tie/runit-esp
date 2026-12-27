/**
 * @file package_store.h
 * @brief The packages on this board (package.md): written into a slot of the flash, checked, given their addresses and
 * connected to the modules whose entries they hold. Any task; one command at a time (ERR_PACKAGE_BUSY).
 */

#pragma once

#include <stdint.h>

#include "package.h"

#include "package_errors.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief What is in a slot. */
//#ref-enum @alias Package state
typedef enum {
  PACKAGE_STATE_EMPTY = 0,    //@alias Empty @description Nothing is there
  PACKAGE_STATE_WRITING = 1,  //@alias Being written @description Its image is coming in
  PACKAGE_STATE_LOADED = 2,   //@alias In use @description Its device types can be used
  PACKAGE_STATE_REFUSED = 3,  //@alias Refused @description An image is there that this firmware does not take
} package_state_e;
//#end-ref-enum

/** @brief A slot, as LIST tells it. */
typedef struct __attribute__((packed)) {
  uint8_t slot;
  uint8_t state;  /**< package_state_e */
  uint32_t size;  /**< Bytes of the image; 0 when EMPTY or WRITING */
  uint32_t crc;   /**< Its CRC-32, which tells one image from another; 0 when EMPTY or WRITING */
  char name[PACKAGE_NAME_SIZE];  /**< "author/name"; empty when EMPTY or WRITING */
  uint16_t version[3];           /**< Major, minor, patch */
  uint8_t role;                  /**< package_role_e */
} package_slot_t;

/**
 * @brief Maps the flash and connects every package that is there. Boot, once, before the first device is made. A
 * package made for other addresses, by another firmware, gets this one's first.
 * @return The first error; the other packages are connected all the same
 */
MUST_USE err_h package_store_start(void);

/** @brief Slots of this board; 0 when its flash has no partition for them. */
uint8_t package_store_slots(void);

/** @brief Slot `slot` (under package_store_slots()) now. */
package_slot_t package_store_slot(uint8_t slot);

/** @brief Starts writing an image into a slot that is not LOADED; what was there is gone. */
MUST_USE err_h package_store_begin(uint8_t slot);

/**
 * @brief The next bytes of the image.
 * @param slot The slot begun
 * @param at   Where they belong: right after the ones before
 * @param data The bytes
 * @param len  How many, a multiple of 4
 */
MUST_USE err_h package_store_write(uint8_t slot, uint32_t at, const void* data, uint32_t len);

/** @brief The image is whole: checks it, gives it its addresses and connects it. */
MUST_USE err_h package_store_end(uint8_t slot);

/** @brief Disconnects a package and forgets it. Its modules refuse while something uses it (ERR_DEV_TYPE_IN_USE). */
MUST_USE err_h package_store_remove(uint8_t slot);

#ifdef __cplusplus
}
#endif
