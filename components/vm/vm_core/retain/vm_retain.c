/**
 * @file vm_retain.c
 * @brief Retentive VM objects (vm_retain.h): snapshots changed retentive values in RAM, persists them asynchronously
 * on the retain task and restores them on program start.
 */

#include "vm_retain.h"
#include <string.h>
#include "vm_errors.h"

#include "kconfig/vm_core.h"
#include "nvs_store.h"
#include "utils.h"
#include "vm_obj_access.h"
#include "vm_store.h"

/** @brief NVS storage location, binary record framing and periodic capture interval. */
#define VM_RETAIN_PART   "nvs"        /**< Default partition (made ready by boot step "nvs") */
#define VM_RETAIN_NS     "vm"         /**< NVS namespace */
#define VM_RETAIN_KEY    "retain"     /**< NVS key holding the retentive record */
#define RETAIN_HDR_LEN   2u           /**< Header size: u16 count */
#define RETAIN_REC_FIXED 4u           /**< Per-entry header size: u8 name_len + u8 type + u16 size */
#define RETAIN_PERIOD_MS ((uint64_t)CONFIG_VM_RETAIN_PERIOD_S * 1000u)  /**< Periodic capture interval (ms) */

/** @brief Background task writing dirty retentive snapshots to NVS. */
U_TASK_DEFINE(vm_retain_task_h, CONFIG_VM_RETAIN_TASK_STACK);

/**
 * @brief Mutex guarding the RAM record (`rec`, `len`, `dirty`) and `active` during clear.
 * The VM task only try-locks it so an ongoing flash write never stalls a pass.
 */
U_MUTEX_DEFINE(vm_retain_mutex);

/** @brief Retentive snapshot state kept in PSRAM BSS. */
static struct {
  nvs_store_ns_t ns;                     /**< Open NVS namespace handle */

  /* The record as it is to be stored: read from NVS at boot, then updated by each capture. */
  uint8_t rec[CONFIG_VM_RETAIN_MAX_BYTES]; /**< Serialized retentive snapshot */
  uint32_t len;                            /**< Byte length of `rec` (0 = nothing kept) */
  bool dirty;                              /**< True while `rec` has changes not yet written to NVS */

  uint32_t budget;                         /**< Record bytes reserved by the loaded program */
  volatile bool restore_pending;           /**< Loaded, not yet restored/started */
  volatile bool active;                    /**< Started and not torn down or cleared: saving allowed */
  uint64_t next_ms;                        /**< Next periodic capture deadline (ms) */
  bool retry;                              /**< True if try-lock failed on the last period: retry next pass */
  vm_pass_t from;                          /**< Change-tracking watermark at last capture */
} s_retain U_PSRAM_BSS;

/**
 * @brief Copies `n` bytes from `src` into `s_retain.rec` at `*off` and reports whether any byte differed.
 * @param[in,out] off Current offset in `s_retain.rec`, advanced by `n`.
 * @param[in]     src Source bytes.
 * @param[in]     n   Byte count.
 * @return true if the written bytes differed from the previous record contents.
 */
static bool put(uint32_t* off, const void* src, uint32_t n) {
  uint8_t* dst = &s_retain.rec[*off];
  const bool diff = memcmp(dst, src, n) != 0;
  memcpy(dst, src, n);
  *off += n;
  return diff;
}

/**
 * @brief Checks whether any retentive object changed since the previous capture (`s_retain.from`).
 * @return true if at least one retentive object was modified.
 */
static bool retentive_changed(void) {
  const vm_registry_t* g = &g_vm_store.reg[VM_REG_OBJ];
  for (uint16_t i = 0; i < g->count; i++) {
    vm_obj_h o = (vm_obj_h)g->items[i];
    if (o && o->head.f.retentive && vm_obj_changed_since(o, s_retain.from)) return true;
  }
  return false;
}

/**
 * @brief Serializes all retentive objects into `s_retain.rec` under `vm_retain_mutex`; load-time budget guarantees fit.
 * @return true when the serialized record changed compared to its previous contents.
 */
static bool capture(void) {
  s_retain.from = g_vm_pass;
  const vm_registry_t* g = &g_vm_store.reg[VM_REG_OBJ];
  uint32_t off = RETAIN_HDR_LEN;
  uint16_t count = 0;
  bool changed = false;
  for (uint16_t i = 0; i < g->count; i++) {
    vm_obj_h o = (vm_obj_h)g->items[i];
    if (!o || !o->head.f.retentive) continue;
    uint8_t name_len = 0;
    const char* name = vm_obj_get_tag(o, &name_len);
    const uint8_t type = o->head.d.obj_t;
    const uint16_t size = o->head.payload_size;
    changed |= put(&off, &name_len, 1);
    changed |= put(&off, name, name_len);
    changed |= put(&off, &type, 1);
    changed |= put(&off, &size, sizeof(size));
    changed |= put(&off, o->payload, size);
    count++;
  }
  uint32_t hdr = 0;
  changed |= put(&hdr, &count, sizeof(count));
  changed |= off != s_retain.len;
  s_retain.len = off;
  return changed;
}

/**
 * @brief Captures retentive objects if any changed and notifies the retain task when the record differs.
 * @param[in] wait true to block on `vm_retain_mutex` (stopped/barrier saves); false to try-lock on the VM pass.
 * @return true when completed or nothing changed; false when `wait` is false and the mutex was busy.
 */
static bool hand_over(bool wait) {
  if (!s_retain.active || !retentive_changed()) return true;  // nothing new to keep: no lock, no copy
  if (!xSemaphoreTake(vm_retain_mutex, wait ? portMAX_DELAY : 0)) return false;
  const bool changed = s_retain.active && capture();
  s_retain.dirty |= changed;
  xSemaphoreGive(vm_retain_mutex);
  if (changed) xTaskNotifyGive(vm_retain_task_h);
  return true;
}

/**
 * @brief Finds a retentive object in the loaded program by exact tag name.
 * @param[in]  name     Name bytes (not NUL-terminated).
 * @param[in]  name_len Name length in bytes.
 * @param[out] out_id   Matched object ID.
 * @return Matching object handle, or NULL if absent.
 */
static vm_obj_h find_retentive(const char* name, uint8_t name_len, uint16_t* out_id) {
  const vm_registry_t* g = &g_vm_store.reg[VM_REG_OBJ];
  for (uint16_t i = 0; i < g->count; i++) {
    vm_obj_h o = (vm_obj_h)g->items[i];
    if (!o || !o->head.f.retentive) continue;
    uint8_t len = 0;
    const char* tag = vm_obj_get_tag(o, &len);
    if (len == name_len && memcmp(tag, name, len) == 0) {
      *out_id = i;
      return o;
    }
  }
  return NULL;
}

/**
 * @brief Applies a serialized retentive record to matching retentive objects, validating every length against `len`.
 * @param[in] buf Serialized record buffer (may come from flash).
 * @param[in] len Buffer length in bytes.
 * @return NULL on success, or ERR_VM_RETAIN_CORRUPT at the first malformed offset.
 */
static MUST_USE err_h apply(const uint8_t* buf, uint32_t len) {
  if (len == 0) return NULL;  // nothing kept
  if (len < RETAIN_HDR_LEN) return ERR_NEW(ERR_VM_RETAIN_CORRUPT, .offset = 0);
  uint16_t count;
  memcpy(&count, buf, sizeof(count));
  uint32_t off = RETAIN_HDR_LEN;
  for (uint16_t i = 0; i < count; i++) {
    if (off + 1 > len) return ERR_NEW(ERR_VM_RETAIN_CORRUPT, .offset = off);
    const uint8_t name_len = buf[off++];
    if (name_len == 0 || name_len > VM_OBJ_NAME_MAX || off + name_len + 3u > len) {
      return ERR_NEW(ERR_VM_RETAIN_CORRUPT, .offset = off);
    }
    const char* name = (const char*)&buf[off];
    off += name_len;
    const uint8_t type = buf[off++];
    uint16_t size;
    memcpy(&size, &buf[off], sizeof(size));
    off += sizeof(size);
    if (off + size > len) return ERR_NEW(ERR_VM_RETAIN_CORRUPT, .offset = off);

    uint16_t id = 0;
    vm_obj_h o = find_retentive(name, name_len, &id);
    if (o) {
      if (o->head.d.obj_t != type || o->head.payload_size != size) {
        /* Renamed-in-place or retyped: keep the uploaded value. */
        err_report(ERR_NEW(ERR_VM_RETAIN_MISMATCH, .obj_id = id, .type = type, .size = size));
      } else {
        memcpy(o->payload, &buf[off], size);
        vm_obj_touch(o);
      }
    }
    off += size;
  }
  return NULL;
}

/**
 * @brief Background task that flushes dirty RAM retentive records to NVS on notification.
 * @param[in] arg Unused.
 */
static void vm_retain_task(void* arg) {
  (void)arg;
  while (ulTaskNotifyTake(pdTRUE, portMAX_DELAY) > 0) {
    err_h err = NULL;
    {
      U_MUTEX_GUARD(vm_retain_mutex);
      if (s_retain.dirty) {
        err = nvs_store_set(s_retain.ns, VM_RETAIN_KEY, s_retain.rec, s_retain.len);
        if (!err) s_retain.dirty = false;  // on failure it stays dirty and goes out with the next change
      }
    }
    err_report(err);
  }
}

err_h vm_retain_init(void) {
  U_TASK_START(vm_retain_task_h, vm_retain_task, NULL, CONFIG_VM_RETAIN_TASK_PRIO);
  ERR_TRY(nvs_store_open(VM_RETAIN_PART, VM_RETAIN_NS, &s_retain.ns));
  uint32_t len = sizeof(s_retain.rec);
  err_h err = nvs_store_get(s_retain.ns, VM_RETAIN_KEY, s_retain.rec, &len);
  s_retain.len = err ? 0 : len;
  if (err_find(err, ERR_NVS_NOT_FOUND)) {  // nothing kept yet
    err_free(err);
    return NULL;
  }
  return err;
}

void vm_retain_on_open(void) {
  s_retain.budget = RETAIN_HDR_LEN;
  s_retain.active = false;
  s_retain.restore_pending = true;
}

void vm_retain_on_reset(void) {
  s_retain.budget = RETAIN_HDR_LEN;
  s_retain.active = false;
  s_retain.restore_pending = false;
}

err_h vm_retain_reserve(uint16_t obj_id, const vm_obj_head_t* head) {
  ERR_CHECK(head != NULL, ERR_NULL_PTR);
  if (!head->f.retentive) return NULL;
  if (head->d.name_size == 0) return ERR_NEW(ERR_VM_RETAIN_UNNAMED, .obj_id = obj_id);
  const uint32_t need = s_retain.budget + RETAIN_REC_FIXED + head->d.name_size + head->payload_size;
  if (need > CONFIG_VM_RETAIN_MAX_BYTES) {
    return ERR_NEW(ERR_VM_RETAIN_TOO_BIG, .obj_id = obj_id, .need = need, .max = CONFIG_VM_RETAIN_MAX_BYTES);
  }
  s_retain.budget = need;
  return NULL;
}

err_h vm_retain_restore(void) {
  if (!s_retain.restore_pending) return NULL;
  s_retain.restore_pending = false;

  /* The kept values go in, then the record becomes this program's: stored only if that changed it (another set of
     retentive objects), so a reload of the same program writes nothing. Saving starts even if the restore failed, so
     the program's values are kept from here on. */
  err_h err;
  bool changed;
  {
    U_MUTEX_GUARD(vm_retain_mutex);
    err = apply(s_retain.rec, s_retain.len);
    s_retain.active = true;
    changed = capture();
    s_retain.dirty |= changed;
  }
  if (changed) xTaskNotifyGive(vm_retain_task_h);
  s_retain.next_ms = 0;
  s_retain.retry = false;
  return err;
}

void vm_retain_on_pass(uint64_t now_ms) {
  if (!s_retain.active) return;
  if (s_retain.next_ms == 0) s_retain.next_ms = now_ms + RETAIN_PERIOD_MS;
  if (!s_retain.retry && now_ms < s_retain.next_ms) return;
  s_retain.next_ms = now_ms + RETAIN_PERIOD_MS;
  s_retain.retry = !hand_over(false);
}

void vm_retain_save_stopped(void) {
  (void)hand_over(true);
}

err_h vm_retain_clear(void) {
  err_h err;
  {
    U_MUTEX_GUARD(vm_retain_mutex);
    s_retain.active = false;  // until the next start: the next start begins from uploaded values
    s_retain.dirty = false;
    s_retain.len = 0;
    err = nvs_store_erase(s_retain.ns, VM_RETAIN_KEY);
  }
  if (err_find(err, ERR_NVS_NOT_FOUND)) {  // nothing was kept
    err_free(err);
    return NULL;
  }
  return err;
}
