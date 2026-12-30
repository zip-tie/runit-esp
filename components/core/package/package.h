/**
 * @file package.h
 * @brief Packages (package.md): entries of the firmware's linker sets (a device type, a block type, ...) that are not in
 * the firmware but in an image of their own. Here is what both sides share: the image, and an interface, by which a
 * module says what a package may take from it.
 *
 * An image, as tools/package writes it for one chip. Little-endian, as the chips:
 *
 *   package_header_t | package_use_t[uses] | code | constants | uint32_t fixes[]
 *
 * An address in the code and the constants is not known when the image is built: each word that holds one has a fix,
 * which says what to add to it. No name of a function or a variable is in the image.
 */

#pragma once

#include <stdint.h>

#include "errors.h"
#include "linker_set.h"
#include "package_id.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ----------------------------------------------------------------------------
 * The image
 * ------------------------------------------------------------------------- */

/** @brief The first word of an image: "RPKG". */
#define PACKAGE_MAGIC 0x474B5052u
/** @brief The layout of an image described here. */
#define PACKAGE_FORMAT 1u

/** @brief The chip an image is for. */
typedef enum package_chip_e : uint8_t {
  PACKAGE_CHIP_ESP32 = 1,
  PACKAGE_CHIP_ESP32S3 = 2,
} package_chip_e;

/** @brief Bytes of a package's name, its end included. */
#define PACKAGE_NAME_SIZE 32u

/** @brief Which part of a package an image is. */
//#ref-enum @alias Part of a package
typedef enum package_role_e : uint8_t {
  PACKAGE_ROLE_DRIVER = 0,      //@alias Driver @description Its device types
  PACKAGE_ROLE_SIMULATION = 1,  //@alias Simulation @description The models of its chips, for a simulated board only
} package_role_e;
//#end-ref-enum

/** @brief The start of an image. */
typedef struct __attribute__((packed)) {
  uint32_t magic;       /**< PACKAGE_MAGIC */
  uint8_t format;       /**< PACKAGE_FORMAT */
  package_chip_e chip;
  uint8_t uses;         /**< Number of package_use_t after the header */
  uint8_t options;      /**< PACKAGE_OPTIONS of the firmware it was built for */
  uint32_t code_size;   /**< Bytes of code; a multiple of 4 */
  uint32_t const_size;  /**< Bytes of constants; a multiple of 4 */
  uint32_t fixes;       /**< Number of fixes */
  char name[PACKAGE_NAME_SIZE]; /**< "author/name", its rest zeros: what LIST tells */
  uint16_t version[3];  /**< Major, minor, patch */
  package_role_e role;
  uint8_t reserved;     /**< 0 */
  uint32_t crc;         /**< crc32_ieee of the whole image, with this field 0 */
} package_header_t;
_Static_assert(sizeof(package_header_t) == 64, "image header");

/** @brief A module the image works with: what it takes from its interface, and the entries it has for its linker set. */
typedef struct __attribute__((packed)) {
  uint8_t module;         /**< The module's number (MODULE_ID_*) */
  uint8_t version;        /**< The interface's version it was built with: a board takes no other */
  uint16_t rows;          /**< It uses rows under this number only: an interface with fewer is too old for it */
  uint32_t entries;       /**< Where in the constants its entries for the module's set are */
  uint32_t entries_size;  /**< Their bytes; 0: none */
} package_use_t;
_Static_assert(sizeof(package_use_t) == 12, "image use");

/** @brief What a fix adds to its word. */
typedef enum {
  PACKAGE_FIX_CODE = 0,   /**< Where the code is: the word is an offset in it */
  PACKAGE_FIX_CONST = 1,  /**< Where the constants are: the word is an offset in them */
  PACKAGE_FIX_ROW = 2,    /**< The address in a row: the word is an offset from it */
} package_fix_e;

/** @brief A fix: bits 0..17 the word (from the start of the code, on through the constants), 18..19 its package_fix_e,
 *  20..22 for a row the package_use_t its interface is in, 23..31 the row. */
#define PACKAGE_FIX_WORD(fix) ((fix) & 0x3FFFFu)
#define PACKAGE_FIX_KIND(fix) (((fix) >> 18) & 0x3u)
#define PACKAGE_FIX_USE(fix)  (((fix) >> 20) & 0x7u)
#define PACKAGE_FIX_ROW_OF(fix) ((fix) >> 23)
/** @brief The most uses and rows a fix can name. */
#define PACKAGE_USES_MAX 8u
#define PACKAGE_ROWS_MAX 512u

/** @brief Options of the firmware that change what a package is compiled to: bit 0 is CONFIG_ERRORS_INFO (an error holds
 *  where it was made, and err__new takes that). An image runs only on a firmware with the same ones. */
#if CONFIG_ERRORS_INFO
#define PACKAGE_OPTIONS 0x01u
#else
#define PACKAGE_OPTIONS 0x00u
#endif

/* ----------------------------------------------------------------------------
 * An interface
 *
 * A module that packages may work with has one, in a component of its own next to it: <name>.h includes the headers it
 * opens to them and lists what they may use, <name>.c is one line:
 *
 *   #define DEVICE_PACKAGE_VERSION 1u
 *   #define DEVICE_PACKAGE_SET     sys_device_types      // the set packages add entries to; left out: none
 *   #define DEVICE_PACKAGE_ROWS(X) X(sys_device_write) X(sys_device_read)
 *
 *   PACKAGE_INTERFACE_DEFINE(DEVICE_PACKAGE, MODULE_ID_SYS_DEVICE, &k_set)  // package_set_t; NULL with no set
 *
 * tools/package reads these headers, so nothing is told twice. Rows are a contract with the packages that are out: a
 * new one goes at the end, none is moved, removed or given another meaning without a new version, and so are the types
 * in the headers it opens. The versions are apart, so a change of one module leaves the packages of the others alone.
 * ------------------------------------------------------------------------- */

/** @brief The module's side of its set: how the entries of an installed package get in beside the firmware's own, and out
 *  again. `entries` are in flash and stay where they are in between. Never part of what a package is built with. */
typedef struct {
  err_h (*add)(const void* entries, uint32_t size); /**< Takes all of them or none; `size` in bytes, untrusted */
  err_h (*remove)(const void* entries);             /**< Refuses while something uses one of them */
} package_set_t;

/** @brief An interface: an entry of the linker set `package_interfaces`. Its alignment is for the 8-byte pointers of the host's
 *  builds, where a compiler puts a struct of this size on 32 bytes: the set is an array only when its size is one too. */
typedef struct __attribute__((aligned(sizeof(void*) == 8 ? 32 : 4))) {
  uint8_t module;           /**< The module's number (MODULE_ID_*) */
  uint8_t version;          /**< Its <NAME>_VERSION */
  uint16_t count;           /**< Rows in `rows` */
  const void* const* rows;  /**< The addresses of the functions and variables a package may use */
  const package_set_t* set; /**< Its set; NULL: packages add no entries to this module */
} package_interface_t;

/* A row is taken by its name in the object file, whatever its C declaration is: some are the compiler's own. */
/** @brief Declares row `symbol` as an address. */
#define PACKAGE__ROW_DECLARE(symbol) extern const uint8_t package__row_##symbol[] __asm__(#symbol);
/** @brief The entry of row `symbol`. */
#define PACKAGE__ROW_ADDRESS(symbol) package__row_##symbol,

/** @brief Defines the interface NAME (its NAME_VERSION, NAME_ROWS) of module `id` with the set `set_ptr` (or NULL), in a
 *  source linked WHOLE_ARCHIVE. */
#define PACKAGE_INTERFACE_DEFINE(NAME, id, set_ptr)                                                   \
  NAME##_ROWS(PACKAGE__ROW_DECLARE)                                                                   \
  static const void* const package__rows_##NAME[] = {NAME##_ROWS(PACKAGE__ROW_ADDRESS)};              \
  _Static_assert(sizeof(package__rows_##NAME) / sizeof(package__rows_##NAME[0]) <= PACKAGE_ROWS_MAX,  \
                 #NAME ": more rows than a fix can name");                                            \
  LINKER_SET_ITEM(package_interfaces) static const package_interface_t package__interface_##NAME = {  \
      .module = (id),                                                                                 \
      .version = NAME##_VERSION,                                                                      \
      .count = sizeof(package__rows_##NAME) / sizeof(package__rows_##NAME[0]),                        \
      .rows = package__rows_##NAME,                                                                   \
      .set = (set_ptr),                                                                               \
  };

/**
 * @brief The interface of a module.
 * @param module Its number (MODULE_ID_*)
 * @return The interface, NULL when this firmware has none of that module
 */
const package_interface_t* package_interface_of(uint8_t module);

#ifdef __cplusplus
}
#endif
