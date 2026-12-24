/**
 * @file vm_override.c
 * @brief Runtime variable override queue implementation (vm_override.h): validates, queues and applies live edits.
 */

#include "vm_override.h"
#include <string.h>
#include "esp_log.h"
#include "kconfig/vm_core.h"
#include "vm_errors.h"
#include "utils.h"
#include "vm_obj_access.h"
#include "vm_obj_build.h"
#include "vm_store.h"


/** @brief Log tag for runtime overrides. */
static const char* TAG = "vm_override";

/** @brief Static ringbuffer initialized at startup via constructor macro. */
U_RINGBUFFER_PSRAM_DEFINE(s_override_rb, CONFIG_VM_OVERRIDE_BUF_SIZE, RINGBUF_TYPE_NOSPLIT);

/**
 * @brief Validates that object `id` exists, is not a pointer, is user-writable and covers `[start_idx, len]`.
 * @param[in]  id        Target object ID.
 * @param[in]  start_idx Starting element index.
 * @param[in]  len       Byte length to write.
 * @param[out] out_obj   Optional resolved object handle.
 * @param[out] out_width Optional element width in bytes.
 * @return NULL when valid, or validation error.
 */
static MUST_USE err_h validate_override_target(uint16_t id, uint16_t start_idx, uint16_t len,
                                      vm_obj_h* out_obj, uint8_t* out_width) {
  vm_obj_h obj = vm_obj_get_by_id(id);
  if (!obj) {
    return ERR_NEW(ERR_VM_ACC_UNKNOWN_ID, .id = id);
  }
  if ((vm_obj_t_e)obj->head.d.obj_t == VM_OBJ_PTR) {
    return ERR_NEW(ERR_VM_OVERRIDE_PTR_UNSUPPORTED, .obj_id = id);
  }
  ERR_TRY(vm_internal_obj_writable(obj));

  const uint8_t w = vm_obj_get_type_size(obj);
  ERR_TRY(vm_obj_data_range(obj, id, start_idx, len, w));

  if (out_obj) *out_obj = obj;
  if (out_width) *out_width = w;
  return NULL;
}

err_h vm_override_post(uint16_t id, uint16_t start_idx, const uint8_t* data, uint16_t len) {
  if (!data && len > 0) {
    return ERR_NEW(ERR_NULL_PTR);
  }
  ERR_TRY(validate_override_target(id, start_idx, len, NULL, NULL));

  if (unlikely(!s_override_rb)) {
    return ERR_NEW(ERR_VM_ALLOC_EXHAUSTED, .requested = len, .remaining = 0);
  }

  size_t rec_size = sizeof(vm_override_record_t) + len;
  void* item_mem = NULL;
  // Non-blocking acquire from caller context (decoder task)
  if (xRingbufferSendAcquire(s_override_rb, &item_mem, rec_size, 0) != pdTRUE || !item_mem) {
    return ERR_NEW(ERR_VM_ALLOC_EXHAUSTED, .requested = rec_size, .remaining = 0);
  }

  vm_override_record_t* rec = (vm_override_record_t*)item_mem;
  rec->id = id;
  rec->start_idx = start_idx;
  rec->len = len;
  if (len > 0) {
    memcpy(rec->data, data, len);
  }

  if (xRingbufferSendComplete(s_override_rb, item_mem) != pdTRUE) {
    return ERR_NEW(ERR_VM_ALLOC_EXHAUSTED, .requested = rec_size, .remaining = 0);
  }

  return NULL;
}

void vm_override_drain(void) {
  if (unlikely(!s_override_rb)) return;

  size_t item_size = 0;
  void* item = NULL;
  uint16_t applied_cnt = 0;

  while ((item = xRingbufferReceive(s_override_rb, &item_size, 0)) != NULL) {
    const vm_override_record_t* rec = (const vm_override_record_t*)item;  // whole: vm_override_post() wrote it
    vm_obj_h obj = NULL;
    uint8_t w = 0;
    err_h validation = validate_override_target(rec->id, rec->start_idx, rec->len, &obj, &w);
    if (validation) {
      err_report(validation);
    } else if (rec->len > 0) {
      memcpy(obj->payload + (size_t)rec->start_idx * w, rec->data, rec->len);
      vm_obj_touch(obj);
      applied_cnt++;
    }
    vRingbufferReturnItem(s_override_rb, item);
  }

  if (applied_cnt > 0) ESP_LOGD(TAG, "overrides applied: %u records", applied_cnt);
}

void vm_override_reset(void) {
  if (unlikely(!s_override_rb)) return;

  // Drain and return all items in the ring buffer
  size_t item_size = 0;
  void* item = NULL;
  while ((item = xRingbufferReceive(s_override_rb, &item_size, 0)) != NULL) {
    vRingbufferReturnItem(s_override_rb, item);
  }
}
