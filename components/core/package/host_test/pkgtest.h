/**
 * @file pkgtest.h
 * @brief What the tests of the image and of the store use: a small image made word by word, a module whose set tells
 * what it was given, and the flash in RAM (fake_package_flash.c).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "kconfig/package.h"
#include "package.h"
#include "package_flash.h"

/** @brief The module with a set, and one with rows only. */
#define PT_SET_MODULE  0x78u
#define PT_ROWS_MODULE 0x79u
/** @brief What the rows of PT_ROWS_MODULE are: a function and a variable. */
extern uint32_t pt_variable;
int pt_function(void);

/** @brief Words of code and of constants in the image. */
#define PT_CODE   3u
#define PT_CONSTS 3u

/**
 * @brief An image: its code points to constant 1, to 4 bytes past row 1 of PT_ROWS_MODULE, and holds a plain word; its
 * constants are an entry for PT_SET_MODULE (8 bytes: a number, the address of code word 2) and a plain word.
 */
typedef struct __attribute__((packed, aligned(4))) {
  package_header_t header;
  package_use_t uses[2];
  uint32_t code[PT_CODE];
  uint32_t consts[PT_CONSTS];
  uint32_t fixes[3];
} pt_image_t;

/** @brief The image, whole and right. */
pt_image_t pt_image(void);
/** @brief Makes the CRC right again after a change. */
void pt_seal(pt_image_t* image);
/** @brief A fix word. */
uint32_t pt_fix(uint32_t word, uint32_t kind, uint32_t use, uint32_t row);

/** @brief What the set of PT_SET_MODULE has now, and whether it refuses. */
extern struct pt_set_s {
  const void* entries;  /**< NULL: nothing was added */
  uint32_t size;
  bool refuse_add, refuse_remove;
} pt_set;

/** @brief Bytes of a slot, and of each of its halves. */
#define PT_SLOT_SIZE (CONFIG_PACKAGE_SLOT_KB * 1024u)
#define PT_HALF      (PT_SLOT_SIZE / 2u)
/** @brief The flash in RAM, and the slots it has room for. */
#define PT_SLOTS      3u
#define PT_FLASH_SIZE (PT_SLOTS * PT_SLOT_SIZE)
extern struct pt_flash_s {
  uint8_t bytes[PT_FLASH_SIZE] __attribute__((aligned(16)));  /**< What is in it */
  uint8_t shown[PT_FLASH_SIZE] __attribute__((aligned(16)));  /**< What the windows show: old until a refresh */
  uint32_t code;       /**< Where it says that code runs */
  uint32_t writes;     /**< Writes and erases so far */
  bool stale;          /**< A refresh does nothing */
} pt_flash;
