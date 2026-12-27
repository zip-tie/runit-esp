/**
 * @file pkgtest.c
 * @brief The image, the modules and the set of the tests (pkgtest.h).
 */
#include "pkgtest.h"

#include "crc.h"

uint32_t pt_variable = 5;

int pt_function(void) {
  return 7;
}

struct pt_set_s pt_set;

static err_h add(const void* entries, uint32_t size) {
  ERR_CHECK(!pt_set.refuse_add, ERR_BAD_ARG);
  pt_set.entries = entries;
  pt_set.size = size;
  return NULL;
}

static err_h take_out(const void* entries) {
  ERR_CHECK(!pt_set.refuse_remove && entries == pt_set.entries, ERR_BAD_ARG);
  pt_set.entries = NULL;
  return NULL;
}

static const package_set_t k_set = {.add = add, .remove = take_out};

#define PT_SET_VERSION 2u
#define PT_SET_ROWS(X) X(pt_function)
PACKAGE_INTERFACE_DEFINE(PT_SET, PT_SET_MODULE, &k_set)

#define PT_ROWS_VERSION 1u
#define PT_ROWS_ROWS(X) X(pt_function) X(pt_variable)
PACKAGE_INTERFACE_DEFINE(PT_ROWS, PT_ROWS_MODULE, NULL)

uint32_t pt_fix(uint32_t word, uint32_t kind, uint32_t use, uint32_t row) {
  return word | kind << 18 | use << 20 | row << 23;
}

void pt_seal(pt_image_t* image) {
  image->header.crc = 0;
  image->header.crc = crc32_ieee(0, image, sizeof(*image));
}

pt_image_t pt_image(void) {
  pt_image_t image = {
      .header = {.magic = PACKAGE_MAGIC, .format = PACKAGE_FORMAT, .chip = PACKAGE_CHIP_ESP32S3, .uses = 2,
                 .options = PACKAGE_OPTIONS, .code_size = PT_CODE * 4u, .const_size = PT_CONSTS * 4u, .fixes = 3,
                 .name = "anna/probe", .version = {1, 20, 300}, .role = PACKAGE_ROLE_DRIVER},
      .uses = {{.module = PT_SET_MODULE, .version = 2, .rows = 0, .entries = 0, .entries_size = 8},
               {.module = PT_ROWS_MODULE, .version = 1, .rows = 2}},
      .code = {4, 4, 0xE7000036},
      .consts = {0x44, 8, 7},
      .fixes = {pt_fix(0, PACKAGE_FIX_CONST, 0, 0), pt_fix(1, PACKAGE_FIX_ROW, 1, 1), pt_fix(4, PACKAGE_FIX_CODE, 0, 0)},
  };
  pt_seal(&image);
  return image;
}
