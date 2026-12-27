/**
 * @file sys_update_esp.c
 * @brief The update on the chips (sys_update_port.h): the two OTA slots of the partition table, and the ROM's inflate.
 */
#include <string.h>

#include "board_mem.h"
#include "errors_esp.h"
#include "esp_ota_ops.h"
#include "miniz.h"
#include "sys_update_errors.h"
#include "sys_update_port.h"

/** @brief What an update needs while it runs. */
typedef struct {
  tinfl_decompressor inflate;
  uint8_t window[TINFL_LZ_DICT_SIZE];  /**< What was unpacked last; the stream points back into it */
} work_t;

static struct {
  const esp_partition_t* slot;
  esp_ota_handle_t handle;
  work_t* work;
  uint32_t at;    /**< Where in the window the next byte goes */
  uint32_t size;  /**< Bytes unpacked */
  bool done;      /**< The stream has ended */
} s_port;

uint32_t update_port_room(void) {
  const esp_partition_t* slot = esp_ota_get_next_update_partition(NULL);
  return slot != NULL && slot != esp_ota_get_running_partition() ? slot->size : 0;
}

bool update_port_confirmed(void) {
  esp_ota_img_states_t state;
  return esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) != ESP_OK || state != ESP_OTA_IMG_PENDING_VERIFY;
}

bool update_port_taken_back(void) {
  return esp_ota_get_last_invalid_partition() != NULL;
}

static void give_back(void) {
  board_mem_free(s_port.work);
  s_port.work = NULL;
}

err_h update_port_begin(void) {
  s_port.work = board_mem_alloc(sizeof(work_t), BOARD_MEM_SPIRAM);
  if (s_port.work == NULL) {
    s_port.work = board_mem_alloc(sizeof(work_t), BOARD_MEM_INTERNAL);
  }
  ERR_CHECK(s_port.work != NULL, ERR_NO_MEM, .size = sizeof(work_t));
  tinfl_init(&s_port.work->inflate);
  s_port.at = s_port.size = 0;
  s_port.done = false;
  s_port.slot = esp_ota_get_next_update_partition(NULL);
  // Erased as the parts come: all at once would hold the board up for many seconds.
  err_h err = ERR_ESP(esp_ota_begin(s_port.slot, OTA_WITH_SEQUENTIAL_WRITES, &s_port.handle));
  if (err != NULL) {
    give_back();
  }
  return err;
}

err_h update_port_write(const void* data, uint32_t len, uint32_t* size) {
  const uint8_t* in = data;
  while (len != 0 && !s_port.done) {
    size_t taken = len;
    size_t made = TINFL_LZ_DICT_SIZE - s_port.at;
    const tinfl_status status =
        tinfl_decompress(&s_port.work->inflate, in, &taken, s_port.work->window, s_port.work->window + s_port.at, &made,
                         TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_HAS_MORE_INPUT);
    ERR_CHECK(status >= TINFL_STATUS_DONE, ERR_UPDATE_BAD_IMAGE);
    if (made != 0) {
      ERR_TRY_ESP(esp_ota_write(s_port.handle, s_port.work->window + s_port.at, made));
    }
    in += taken, len -= (uint32_t)taken;
    s_port.at = (s_port.at + (uint32_t)made) % TINFL_LZ_DICT_SIZE;
    s_port.size += (uint32_t)made;
    s_port.done = status == TINFL_STATUS_DONE;
  }
  ERR_CHECK(len == 0, ERR_UPDATE_BAD_IMAGE);  // bytes after the end of the stream
  *size = s_port.size;
  return NULL;
}

err_h update_port_end(void) {
  const bool done = s_port.done;
  give_back();
  if (!done) {
    (void)esp_ota_abort(s_port.handle);  // nothing depends on it: the slot is not one that starts
    return ERR_NEW(ERR_UPDATE_BAD_IMAGE);
  }
  const esp_err_t rc = esp_ota_end(s_port.handle);  // the whole image: its chip, its segments, its SHA-256
  ERR_CHECK(rc != ESP_ERR_OTA_VALIDATE_FAILED, ERR_UPDATE_BAD_IMAGE);
  ERR_TRY_ESP(rc);
  return ERR_ESP(esp_ota_set_boot_partition(s_port.slot));
}

void update_port_abort(void) {
  give_back();
  (void)esp_ota_abort(s_port.handle);  // nothing depends on it: the slot is not one that starts
}

err_h update_port_confirm(void) {
  return ERR_ESP(esp_ota_mark_app_valid_cancel_rollback());
}

void update_port_take_back(void) {
  err_report(ERR_ESP(esp_ota_mark_app_invalid_rollback_and_reboot()));
}
