/**
 * @file package_image.c
 * @brief Checks an image and puts the addresses into its words (package_image.h).
 */
#include "package_image.h"

#include "crc.h"

#define BAD(part_) ERR_PACKAGE_BAD_IMAGE, .part = (part_)

uint64_t package_image_size(const package_header_t* header) {
  return sizeof(*header) + (uint64_t)header->uses * sizeof(package_use_t) + header->code_size + header->const_size +
         (uint64_t)header->fixes * sizeof(uint32_t);
}

/**
 * @brief Whether the CRC of an image is right.
 * @param[in] header The image's start
 * @param[in] size   Its bytes
 * @return true when it is
 */
static bool crc_right(const package_header_t* header, uint32_t size) {
  package_header_t head = *header;
  head.crc = 0;
  const uint32_t crc = crc32_ieee(0, &head, sizeof(head));
  return crc32_ieee(crc, header + 1, size - (uint32_t)sizeof(head)) == header->crc;
}

/**
 * @brief Checks a module the image works with against the interface this firmware has of it.
 * @param[in] use        The module
 * @param[in] const_size Bytes of the image's constants
 * @return NULL, ERR_PACKAGE_INTERFACE, ERR_PACKAGE_BAD_IMAGE
 */
static err_h check_use(const package_use_t* use, uint32_t const_size) {
  const package_interface_t* face = package_interface_of(use->module);
  const uint8_t version = face != NULL ? face->version : 0;
  const uint16_t count = face != NULL ? face->count : 0;
  ERR_CHECK(face != NULL && version == use->version && count >= use->rows, ERR_PACKAGE_INTERFACE, .module = use->module,
            .version = use->version, .rows = use->rows, .has_version = version, .has_rows = count);
  if (use->entries_size != 0) {
    ERR_CHECK(face->set != NULL && use->entries % 4u == 0 && use->entries <= const_size &&
                  use->entries_size <= const_size - use->entries,
              BAD(PACKAGE_PART_USES));
  }
  return NULL;
}

/**
 * @brief Whether every fix is in order and its word's offset is inside what it is an offset in.
 * @param[in] image The image, its header and uses checked
 * @return true when they are
 */
static bool fixes_right(const package_image_t* image) {
  const package_header_t* header = image->header;
  const uint32_t words = (header->code_size + header->const_size) / 4u;
  uint32_t from = 0;  // the first word the next fix may name
  for (uint32_t i = 0; i < header->fixes; i++) {
    const uint32_t fix = image->fixes[i];
    const uint32_t word = PACKAGE_FIX_WORD(fix);
    if (word < from || word >= words) {
      return false;
    }
    from = word + 1u;
    const uint32_t offset = image->words[word];
    switch (PACKAGE_FIX_KIND(fix)) {
      case PACKAGE_FIX_CODE:
        if (offset >= header->code_size) return false;
        break;
      case PACKAGE_FIX_CONST:
        if (offset > header->const_size) return false;  // the end of an array is an address too
        break;
      case PACKAGE_FIX_ROW:
        if (PACKAGE_FIX_USE(fix) >= header->uses || PACKAGE_FIX_ROW_OF(fix) >= image->uses[PACKAGE_FIX_USE(fix)].rows) {
          return false;
        }
        break;
      default:
        return false;
    }
  }
  return true;
}

err_h package_image_open(const void* data, uint32_t room, package_chip_e chip, package_image_t* image) {
  const package_header_t* header = data;
  ERR_CHECK(room >= sizeof(*header) && header->magic == PACKAGE_MAGIC && header->format == PACKAGE_FORMAT &&
                header->uses <= PACKAGE_USES_MAX && header->code_size % 4u == 0 && header->const_size % 4u == 0,
            BAD(PACKAGE_PART_HEADER));
  const uint64_t size = package_image_size(header);
  ERR_CHECK(size <= room, ERR_PACKAGE_TOO_BIG, .size = size > UINT32_MAX ? UINT32_MAX : (uint32_t)size, .room = room);
  ERR_CHECK(crc_right(header, (uint32_t)size), BAD(PACKAGE_PART_CRC));
  ERR_CHECK(header->chip == chip, ERR_PACKAGE_CHIP, .chip = header->chip);
  ERR_CHECK(header->options == PACKAGE_OPTIONS, ERR_PACKAGE_OPTIONS, .options = header->options, .need = PACKAGE_OPTIONS);

  image->header = header;
  image->uses = (const package_use_t*)(header + 1);
  image->words = (const uint32_t*)(const void*)(image->uses + header->uses);
  image->fixes = image->words + (header->code_size + header->const_size) / 4u;
  for (uint32_t i = 0; i < header->uses; i++) {
    ERR_TRY(check_use(&image->uses[i], header->const_size));
  }
  ERR_CHECK(fixes_right(image), BAD(PACKAGE_PART_FIXES));
  return NULL;
}

/**
 * @brief What a fix adds to its word.
 * @param[in] image The image
 * @param[in] place Where it goes
 * @param[in] fix   The fix
 * @return The address
 */
static uint32_t base_of(const package_image_t* image, const package_place_t* place, uint32_t fix) {
  switch (PACKAGE_FIX_KIND(fix)) {
    case PACKAGE_FIX_CODE:
      return place->code;
    case PACKAGE_FIX_CONST:
      return place->consts;
    default:
      return (uint32_t)(uintptr_t)package_interface_of(image->uses[PACKAGE_FIX_USE(fix)].module)->rows[PACKAGE_FIX_ROW_OF(fix)];
  }
}

uint32_t package_image_next(const package_image_t* image, package_place_t* place, uint32_t* words, uint32_t max) {
  const uint32_t total = (image->header->code_size + image->header->const_size) / 4u;
  uint32_t count = 0;
  for (; count < max && place->word < total; count++, place->word++) {
    words[count] = image->words[place->word];
    if (place->fix < image->header->fixes && PACKAGE_FIX_WORD(image->fixes[place->fix]) == place->word) {
      words[count] += base_of(image, place, image->fixes[place->fix]);
      place->fix++;
    }
  }
  return count;
}
