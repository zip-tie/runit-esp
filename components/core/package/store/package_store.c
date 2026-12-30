/**
 * @file package_store.c
 * @brief The packages on this board (package_store.h). A slot has two halves: the image as it came, and its code and
 * constants with this board's addresses, which is what runs.
 */
#include "package_store.h"

#include <stdatomic.h>
#include <string.h>

#include "kconfig/package.h"
#include "package_flash.h"
#include "package_image.h"

ERR_MODULE_DEFINE(MODULE_ID_PACKAGE, ERR_PACKAGE_MAP)

#define SLOT_SIZE ((uint32_t)CONFIG_PACKAGE_SLOT_KB * 1024u)
#define HALF      (SLOT_SIZE / 2u)
#define CHUNK     32u  // words on the stack at a time
_Static_assert(HALF % PACKAGE_FLASH_SECTOR == 0, "a half is whole sectors");

static struct {
  package_flash_t flash;
  uint8_t slots;
  atomic_bool busy;
  _Atomic package_state_e state[CONFIG_PACKAGE_SLOTS];
  uint32_t written;     // bytes of the image being written
  uint8_t writing;      // its slot
} s_store;

static uint32_t image_at(uint8_t slot) {
  return slot * SLOT_SIZE;
}

static uint32_t body_at(uint8_t slot) {
  return image_at(slot) + HALF;
}

/* ----------------------------------------------------------------------------
 * One image
 * ------------------------------------------------------------------------- */

/** @brief The start of going through an image for its place in `slot`. */
static package_place_t place_in(uint8_t slot, const package_image_t* image) {
  const uint32_t body = body_at(slot);
  return (package_place_t){.code = s_store.flash.code + body,
                           .consts = (uint32_t)(uintptr_t)(s_store.flash.data + body) + image->header->code_size};
}

/**
 * @brief Compares the second half of a slot with what it has to be.
 * @param[in]  slot  The slot
 * @param[in]  image Its image
 * @param[out] at    Where in the partition the first difference is
 * @return true when there is none
 */
static bool body_right(uint8_t slot, const package_image_t* image, uint32_t* at) {
  package_place_t place = place_in(slot, image);
  uint32_t words[CHUNK];
  *at = body_at(slot);
  for (uint32_t count; (count = package_image_next(image, &place, words, CHUNK)) != 0; *at += count * 4u) {
    if (!package_flash_shows(*at, words, count)) {
      return false;
    }
  }
  return true;
}

/**
 * @brief Makes the second half of a slot right. Writes nothing when it is: at a boot with the firmware of the last one.
 * @param[in] slot  The slot
 * @param[in] image Its image
 * @return NULL, ERR_PACKAGE_TOO_BIG, ERR_PACKAGE_FLASH, the flash's error
 */
static err_h make_body(uint8_t slot, const package_image_t* image) {
  const uint32_t size = image->header->code_size + image->header->const_size;  // no overflow: the image is under HALF
  uint32_t at;
  if (body_right(slot, image, &at)) {
    return NULL;
  }
  const uint32_t sectors = (size + PACKAGE_FLASH_SECTOR - 1u) & ~(PACKAGE_FLASH_SECTOR - 1u);
  ERR_TRY(package_flash_erase(body_at(slot), sectors));
  package_place_t place = place_in(slot, image);
  uint32_t words[CHUNK];
  at = body_at(slot);
  for (uint32_t count; (count = package_image_next(image, &place, words, CHUNK)) != 0; at += count * 4u) {
    ERR_TRY(package_flash_write(at, words, count));
  }
  ERR_TRY(package_flash_refresh(body_at(slot), sectors));
  ERR_CHECK(body_right(slot, image, &at), ERR_PACKAGE_FLASH, .at = at);
  return NULL;
}

/** @brief The entries an image has for the set of one of its modules, as they are in the slot's second half. */
static const void* entries_of(uint8_t slot, const package_image_t* image, const package_use_t* use) {
  return s_store.flash.data + body_at(slot) + image->header->code_size + use->entries;
}

/**
 * @brief Takes the entries of the first `count` modules out of their sets, the last one first; all or none.
 * @param[in] slot  The slot
 * @param[in] image Its image
 * @param[in] count How many of its modules
 * @return NULL, the error of the module that refused
 */
static err_h disconnect(uint8_t slot, const package_image_t* image, uint32_t count) {
  for (uint32_t i = count; i-- > 0;) {
    const package_use_t* use = &image->uses[i];
    if (use->entries_size == 0) {
      continue;
    }
    err_h err = package_interface_of(use->module)->set->remove(entries_of(slot, image, use));
    if (err != NULL) {
      for (uint32_t back = i + 1u; back < count; back++) {
        const package_use_t* again = &image->uses[back];
        if (again->entries_size != 0) {
          err_report(package_interface_of(again->module)->set->add(entries_of(slot, image, again), again->entries_size));
        }
      }
      return err;
    }
  }
  return NULL;
}

/** @brief Adds the entries of an image to the sets of their modules, all or none. */
static err_h connect(uint8_t slot, const package_image_t* image) {
  for (uint32_t i = 0; i < image->header->uses; i++) {
    const package_use_t* use = &image->uses[i];
    if (use->entries_size == 0) {
      continue;
    }
    err_h err = package_interface_of(use->module)->set->add(entries_of(slot, image, use), use->entries_size);
    if (err != NULL) {
      err_report(disconnect(slot, image, i));
      return err;
    }
  }
  return NULL;
}

/** @brief From an image in the first half of a slot to a package that works. */
static err_h load(uint8_t slot) {
  package_image_t image;
  ERR_TRY(package_image_open(s_store.flash.data + image_at(slot), HALF, s_store.flash.chip, &image));
  ERR_TRY(make_body(slot, &image));
  return connect(slot, &image);
}

/** @brief load(), its state and its context. */
static err_h load_slot(uint8_t slot) {
  err_h err = load(slot);
  s_store.state[slot] = err == NULL ? PACKAGE_STATE_LOADED : PACKAGE_STATE_REFUSED;
  return err == NULL ? NULL : ERR_WRAP(err, ERR_PACKAGE_SLOT, .slot = slot);
}

/* ----------------------------------------------------------------------------
 * The commands
 * ------------------------------------------------------------------------- */

err_h package_store_start(void) {
  ERR_TRY(package_flash_open(&s_store.flash));
  const uint32_t fit = s_store.flash.size / SLOT_SIZE;
  s_store.slots = (uint8_t)(fit < CONFIG_PACKAGE_SLOTS ? fit : CONFIG_PACKAGE_SLOTS);
  err_h err = NULL;
  for (uint8_t slot = 0; slot < s_store.slots; slot++) {
    uint32_t magic;
    memcpy(&magic, s_store.flash.data + image_at(slot), sizeof(magic));
    if (magic == PACKAGE_MAGIC) {
      ERR_KEEP_FIRST(err, load_slot(slot));
    }
  }
  return err;
}

uint8_t package_store_slots(void) {
  return s_store.slots;
}

package_slot_t package_store_slot(uint8_t slot) {
  package_slot_t row = {.slot = slot, .state = s_store.state[slot]};
  if (row.state == PACKAGE_STATE_LOADED || row.state == PACKAGE_STATE_REFUSED) {
    const package_header_t* header = (const package_header_t*)(const void*)(s_store.flash.data + image_at(slot));
    const uint64_t size = package_image_size(header);
    row.size = size > HALF ? 0 : (uint32_t)size;
    row.crc = header->crc;
    memcpy(row.name, header->name, sizeof(row.name) - 1u);
    memcpy(row.version, header->version, sizeof(row.version));
    row.role = header->role;
  }
  return row;
}

/** @brief Runs `work` on a slot that exists, unless another task does so now. */
static err_h alone(uint8_t slot, err_h (*work)(uint8_t slot)) {
  ERR_CHECK(slot < s_store.slots, ERR_PACKAGE_BAD_SLOT, .slot = slot);
  ERR_CHECK(!atomic_exchange(&s_store.busy, true), ERR_PACKAGE_BUSY);
  err_h err = work(slot);
  atomic_store(&s_store.busy, false);
  return err;
}

static err_h begin(uint8_t slot) {
  ERR_CHECK(s_store.state[slot] != PACKAGE_STATE_LOADED, ERR_PACKAGE_STATE, .slot = slot, .state = s_store.state[slot]);
  if (s_store.state[s_store.writing] == PACKAGE_STATE_WRITING) {
    s_store.state[s_store.writing] = PACKAGE_STATE_EMPTY;  // one at a time: the last one that began
  }
  ERR_TRY(package_flash_erase(image_at(slot), PACKAGE_FLASH_SECTOR));  // the old start first: no half of two images
  s_store.writing = slot;
  s_store.written = 0;
  s_store.state[slot] = PACKAGE_STATE_WRITING;
  return NULL;
}

err_h package_store_begin(uint8_t slot) {
  return alone(slot, begin);
}

static err_h write_chunk(uint8_t slot, uint32_t at, const uint8_t* data, uint32_t len) {
  ERR_CHECK(s_store.state[slot] == PACKAGE_STATE_WRITING, ERR_PACKAGE_STATE, .slot = slot, .state = s_store.state[slot]);
  ERR_CHECK(at == s_store.written, ERR_PACKAGE_ORDER, .at = at, .need = s_store.written);
  ERR_CHECK(len % 4u == 0, ERR_BAD_ARG);
  ERR_CHECK(len <= HALF - at, ERR_PACKAGE_TOO_BIG, .size = at + len, .room = HALF);
  while (len != 0) {
    if (at % PACKAGE_FLASH_SECTOR == 0 && at != 0) {  // begin() erased the first one
      ERR_TRY(package_flash_erase(image_at(slot) + at, PACKAGE_FLASH_SECTOR));
    }
    uint32_t words[CHUNK];
    uint32_t part = PACKAGE_FLASH_SECTOR - at % PACKAGE_FLASH_SECTOR;
    part = part < sizeof(words) ? part : (uint32_t)sizeof(words);
    part = part < len ? part : len;
    memcpy(words, data, part);  // a frame's bytes are at any address
    ERR_TRY(package_flash_write(image_at(slot) + at, words, part / 4u));
    at += part, data += part, len -= part;
    s_store.written = at;
  }
  return NULL;
}

err_h package_store_write(uint8_t slot, uint32_t at, const void* data, uint32_t len) {
  ERR_CHECK(slot < s_store.slots, ERR_PACKAGE_BAD_SLOT, .slot = slot);
  ERR_CHECK(!atomic_exchange(&s_store.busy, true), ERR_PACKAGE_BUSY);
  err_h err = write_chunk(slot, at, data, len);
  atomic_store(&s_store.busy, false);
  return err;
}

static err_h end(uint8_t slot) {
  ERR_CHECK(s_store.state[slot] == PACKAGE_STATE_WRITING, ERR_PACKAGE_STATE, .slot = slot, .state = s_store.state[slot]);
  ERR_TRY(package_flash_refresh(image_at(slot), HALF));
  return load_slot(slot);
}

err_h package_store_end(uint8_t slot) {
  return alone(slot, end);
}

static err_h forget(uint8_t slot) {
  if (s_store.state[slot] == PACKAGE_STATE_LOADED) {
    package_image_t image;
    ERR_TRY(package_image_open(s_store.flash.data + image_at(slot), HALF, s_store.flash.chip, &image));
    ERR_TRY(disconnect(slot, &image, image.header->uses));
  }
  s_store.state[slot] = PACKAGE_STATE_EMPTY;
  // The second half stays until the next package: an error on its way may still name a file of this one.
  return package_flash_erase(image_at(slot), PACKAGE_FLASH_SECTOR);
}

err_h package_store_remove(uint8_t slot) {
  return alone(slot, forget);
}
