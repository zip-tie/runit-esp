/**
 * @file sys_actions.c
 * @brief Stored command records (sys_actions.h): NVS-backed command images, draft upload state, framing validation,
 * replay and onboard actions.
 */

#include "sys_actions.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "crc.h"
#include "kconfig/sys_actions.h"
#include "nvs_store.h"
#include "router_queue.h"
#include "sys_actions_router.h"
#include "sys_device.h"
#include "sys_system_router.h"
#include "utils.h"

/** @brief NVS namespace and binary image framing sizes. */
#define NAMESPACE "actions"
#define KEY_LEN   10u  /**< "a" + 8 hex digits + NUL */
#define LEN_BYTES 2u   /**< [u16 len] in front of every frame */
#define VER_BYTES 2u   /**< [u16 SYS_ACTIONS_FIRMWARE_VERSION] in front of every stored image */

ERR_MODULE_DEFINE(MODULE_ID_ACTIONS, ERR_SYS_ACTIONS_MAP)

/**
 * @brief The one record being written, on the heap while it is; NULL `image` means none.
 *
 * Its owner is the peer that began it (`cmd_req_t.src`): only it writes, commits or aborts it, and a BEGIN from anyone
 * replaces it, so a draft whose link ended (BLE, UART, Wi-Fi) never blocks the next write.
 */
typedef struct {
  uint8_t* image;  /**< Heap buffer for the draft image, or NULL when closed */
  uint32_t id;     /**< Target record ID */
  uint16_t len;    /**< Bytes received so far */
  uint16_t want;   /**< Announced total image length */
  uint8_t owner;   /**< cmd_req_t.src of its BEGIN */
} draft_t;

/** @brief Mutex protecting s_draft across both router tasks. */
U_MUTEX_DEFINE(sys_actions_mutex);

/** @brief Active upload draft (guarded by sys_actions_mutex). */
static draft_t s_draft;
/** @brief Open NVS namespace handle for stored records. */
static nvs_store_ns_t s_nvs;
/** @brief Current RUN nesting depth, per router task. */
static __thread uint8_t s_depth;

/* ----------------------------------------------------------------------------
 * IDs, images, NVS
 * ------------------------------------------------------------------------- */

/**
 * @brief Validates that a record ID is not SYS_ACTIONS_ID_NONE.
 * @param[in] id Record ID to check.
 * @return NULL when valid, or ERR_ACTION_BAD_ID.
 */
static err_h check_id(uint32_t id) {
  ERR_CHECK(id != SYS_ACTIONS_ID_NONE, ERR_ACTION_BAD_ID);
  return NULL;
}

/**
 * @brief Formats the NVS key for a record ID (`"a" + 8 hex digits + NUL`).
 * @param[in]  id  Record ID.
 * @param[out] key Output buffer of KEY_LEN bytes.
 */
static void key_of(uint32_t id, char key[KEY_LEN]) {
  snprintf(key, KEY_LEN, "a%08lx", (unsigned long)id);
}

/**
 * @brief Parses a record ID from an NVS key written by key_of().
 * @param[in] key NVS key string.
 * @return The parsed record ID, or SYS_ACTIONS_ID_NONE for any other key.
 */
static uint32_t id_of(const char* key) {
  if (key[0] != 'a' || strlen(key) != KEY_LEN - 1) {
    return SYS_ACTIONS_ID_NONE;
  }
  uint32_t id = 0;
  for (uint32_t i = 1; i < KEY_LEN - 1; i++) {
    const char c = key[i];
    const uint32_t digit = (c >= '0' && c <= '9') ? (uint32_t)(c - '0') : (c >= 'a' && c <= 'f') ? (uint32_t)(c - 'a' + 10) : 16u;
    if (digit > 15) {
      return SYS_ACTIONS_ID_NONE;
    }
    id = (id << 4) | digit;
  }
  return id;
}

/**
 * @brief Walks an image's framing and counts its frames.
 * @param[in]  img   Image bytes.
 * @param[in]  len   Image length in bytes.
 * @param[out] count Number of frames found.
 * @return NULL when framing is valid, or ERR_ACTION_BAD_FRAME at the first malformed frame.
 */
static err_h frames_check(const uint8_t* img, uint32_t len, uint16_t* count) {
  uint32_t pos = 0;
  uint16_t n = 0;
  while (pos < len) {
    uint16_t flen = 0;
    if (len - pos >= LEN_BYTES) {
      memcpy(&flen, img + pos, LEN_BYTES);
    }
    ERR_CHECK(flen >= 1 && flen <= CMD_DATA_MAX && flen <= len - pos - LEN_BYTES, ERR_ACTION_BAD_FRAME,
              .offset = (uint16_t)pos);
    pos += LEN_BYTES + flen;
    n++;
  }
  *count = n;
  return NULL;
}

/**
 * @brief Stores an image in NVS prefixed by SYS_ACTIONS_FIRMWARE_VERSION.
 * @param[in] id    Record ID.
 * @param[in] image Image bytes.
 * @param[in] len   Image length in bytes.
 * @return NULL on success, ERR_NO_MEM, or NVS store error.
 */
static err_h store(uint32_t id, const uint8_t* image, uint32_t len) {
  uint8_t* blob = malloc(VER_BYTES + len);
  ERR_CHECK(blob != NULL, ERR_NO_MEM, .size = VER_BYTES + len);
  const uint16_t version = SYS_ACTIONS_FIRMWARE_VERSION;
  memcpy(blob, &version, VER_BYTES);
  memcpy(blob + VER_BYTES, image, len);
  char key[KEY_LEN];
  key_of(id, key);
  err_h err = nvs_store_set(s_nvs, key, blob, VER_BYTES + len);
  free(blob);
  return err;
}

/**
 * @brief Translates ERR_NVS_NOT_FOUND into ERR_ACTION_NOT_FOUND for record `id`.
 * @param[in] err Error returned by NVS (may be NULL).
 * @param[in] id  Record ID for error context.
 * @return NULL, ERR_ACTION_NOT_FOUND, or the original error.
 */
static err_h not_found_is(err_h err, uint32_t id) {
  if (err_drop(&err, ERR_NVS_NOT_FOUND)) {
    return ERR_NEW(ERR_ACTION_NOT_FOUND, .id = id);
  }
  return err;
}

/**
 * @brief Reads a stored image into a heap buffer with `extra` trailing scratch bytes (caller frees `*out`).
 * @param[in]  id       Record ID.
 * @param[in]  extra    Extra bytes allocated past the image (e.g., CMD_DATA_MAX for replay scratch).
 * @param[out] version  The version it was stored with; NULL when the image will be run or copied, which takes this
 *                      firmware's only (SYS_ACTIONS_FIRMWARE_VERSION).
 * @param[out] out      Allocated image buffer (version header stripped).
 * @param[out] len      Image length in bytes.
 * @return NULL on success, ERR_ACTION_NOT_FOUND, ERR_ACTION_FIRMWARE, ERR_ACTION_BAD_FRAME, or ERR_NO_MEM.
 */
static err_h load(uint32_t id, uint32_t extra, uint16_t* version, uint8_t** out, uint32_t* len) {
  ERR_TRY(check_id(id));
  char key[KEY_LEN];
  key_of(id, key);
  *len = 0;
  ERR_TRY(not_found_is(nvs_store_get(s_nvs, key, NULL, len), id));
  ERR_CHECK(*len > VER_BYTES, ERR_ACTION_BAD_FRAME, .offset = 0);
  uint8_t* blob = malloc(*len + extra);
  ERR_CHECK(blob != NULL, ERR_NO_MEM, .size = (uint32_t)(*len + extra));
  err_h err = nvs_store_get(s_nvs, key, blob, len);
  uint16_t stored = 0;
  memcpy(&stored, blob, VER_BYTES);
  if (version != NULL) {
    *version = stored;
  } else if (err == NULL && stored != SYS_ACTIONS_FIRMWARE_VERSION) {
    err = ERR_NEW(ERR_ACTION_FIRMWARE, .id = id, .got = stored, .want = SYS_ACTIONS_FIRMWARE_VERSION);
  }
  if (err != NULL) {
    free(blob);
    return err;
  }
  *len -= VER_BYTES;
  memmove(blob, blob + VER_BYTES, *len);
  *out = blob;
  return NULL;
}

/**
 * @brief Calls load() and validates frame boundaries, freeing `*blob` on failure.
 * @param[in]  id       Record ID.
 * @param[in]  extra    Extra trailing bytes to allocate.
 * @param[out] version  As load() takes it: NULL to require SYS_ACTIONS_FIRMWARE_VERSION.
 * @param[out] blob     Allocated image buffer.
 * @param[out] len      Image length in bytes.
 * @param[out] count    Number of frames in the image.
 * @return NULL on success, or load/framing error.
 */
static err_h load_checked(uint32_t id, uint32_t extra, uint16_t* version, uint8_t** blob, uint32_t* len,
                          uint16_t* count) {
  ERR_TRY(load(id, extra, version, blob, len));
  err_h err = frames_check(*blob, *len, count);
  if (err != NULL) {
    free(*blob);
  }
  return err;
}

/**
 * @brief Onboard action image builders: `[u16 len LE][keys + payload]` per frame.
 *
 * A device-router write `[MODULE_ID_SYS_DEVICE][dir][SYS_DEVICE_ID_NONE][op u16]` sweeps all devices
 * (sys_device_router.h); a sys write `[MODULE_ID_SYS][dir][code]` restarts the board.
 */
#define U16(v)          (uint8_t)(v), (uint8_t)((v) >> 8)
#define SWEEP_FRAME(op) 5, 0, MODULE_ID_SYS_DEVICE, CMD_DIR_WRITE, SYS_DEVICE_ID_NONE, U16(op)
#define SYS_FRAME(op)   3, 0, MODULE_ID_SYS, CMD_DIR_WRITE, (uint8_t)(op)

/** @brief Prebuilt onboard action frames written into NVS at boot. */
static const uint8_t k_resume_all[] = {SWEEP_FRAME(CONTRACT_SYS_DEVICE_OP_RESUME)};
static const uint8_t k_suspend_all[] = {SWEEP_FRAME(CONTRACT_SYS_DEVICE_OP_SUSPEND)};
static const uint8_t k_reset_all[] = {SWEEP_FRAME(CONTRACT_SYS_DEVICE_OP_RESET)};
static const uint8_t k_hard_reset[] = {SYS_FRAME(SYS_OP_RESTART)};

/** @brief Table of built-in onboard actions installed by sys_actions_init(). */
static const struct {
  uint32_t id;          /**< SYS_ACTIONS_ONBOARD_* ID */
  const uint8_t* image; /**< Prebuilt command image */
  uint16_t len;         /**< Image size in bytes */
} k_onboard[] = {
    {SYS_ACTIONS_ONBOARD_RESUME, k_resume_all, sizeof(k_resume_all)},
    {SYS_ACTIONS_ONBOARD_SUSPEND, k_suspend_all, sizeof(k_suspend_all)},
    {SYS_ACTIONS_ONBOARD_RESET, k_reset_all, sizeof(k_reset_all)},
    {SYS_ACTIONS_ONBOARD_HARD_RESET, k_hard_reset, sizeof(k_hard_reset)},
};

err_h sys_actions_init(void) {
  ERR_TRY(nvs_store_open(CONFIG_SYS_ACTIONS_PARTITION, NAMESPACE, &s_nvs));
  for (uint32_t i = 0; i < ARRAY_LEN(k_onboard); i++) {
    ERR_TRY(sys_actions_set(k_onboard[i].id, k_onboard[i].image, k_onboard[i].len));
  }
  return NULL;
}

/* ----------------------------------------------------------------------------
 * Run
 * ------------------------------------------------------------------------- */

/**
 * @brief Routes every frame of a checked image; answers go to `scratch` (CMD_DATA_MAX) and are dropped.
 * @param[in]  id         Record ID for error wrapping.
 * @param[in]  img        Image bytes.
 * @param[in]  count      Frame count.
 * @param[out] scratch    Reply scratch buffer of CMD_DATA_MAX bytes.
 * @param[in]  keep_going false: stop at the first failure; true: run all frames, report later ones, return first.
 *
 * A replay the board's safe state comes into ends there, also with `keep_going`: a STOP during the start of a project
 * must not let the rest of it run. One started in the safe state runs (an action of the device policy): what it may not
 * do there, the registry refuses.
 * @return NULL when all frames succeed, or the first failing frame wrapped in ERR_ACTION_STEP.
 */
static err_h replay(uint32_t id, const uint8_t* img, uint16_t count, uint8_t* scratch, bool keep_going) {
  err_h first = NULL;
  uint32_t pos = 0;
  const bool was_safe = sys_device_safe();
  for (uint16_t step = 0; step < count; step++) {
    if (!was_safe && sys_device_safe()) {
      const err_h stop = ERR_NEW(ERR_DEV_SAFE_STATE, .id = SYS_DEVICE_ID_NONE);
      ERR_KEEP_FIRST(first, ERR_WRAP(stop, ERR_ACTION_STEP, .id = id, .step = step));
      return first;
    }
    uint16_t flen;
    memcpy(&flen, img + pos, LEN_BYTES);
    cmd_out_t out = {.data = scratch, .cap = CMD_DATA_MAX};
    router_turn_resume();  // the step before may have waited for another board
    err_h err = router_route((cmd_in_t){img + pos + LEN_BYTES, flen}, &out);
    pos += LEN_BYTES + flen;
    if (err == NULL) {
      continue;
    }
    err = ERR_WRAP(err, ERR_ACTION_STEP, .id = id, .step = step);
    if (!keep_going) {
      return err;
    }
    if (first == NULL) {
      first = err;
    } else {
      err_report(err);
    }
  }
  return first;
}

err_h sys_actions_run(uint32_t id, bool keep_going) {
  ERR_CHECK(router_origin() != NULL, ERR_ACTION_WRONG_TASK);
  ERR_CHECK(s_depth < CONFIG_SYS_ACTIONS_MAX_DEPTH, ERR_ACTION_DEPTH, .depth = s_depth);

  uint8_t* blob;
  uint32_t len;
  uint16_t count;
  ERR_TRY(load_checked(id, CMD_DATA_MAX, NULL, &blob, &len, &count));
  s_depth++;
  err_h err = replay(id, blob, count, blob + len, keep_going);
  s_depth--;
  free(blob);
  return err;
}

err_h sys_actions_request(uint32_t id, bool urgent) {
  ERR_TRY(check_id(id));
  return router_inject(CMD_REQUEST_WRITE(ACTIONS, OP_RUN, .id = id), urgent ? ROUTER_FLAG_URGENT : 0, NULL, NULL);
}

/* ----------------------------------------------------------------------------
 * Writing a record
 * ------------------------------------------------------------------------- */

/** @brief Frees and zeroes the active draft (caller holds sys_actions_mutex). */
static void draft_close(void) {
  free(s_draft.image);
  s_draft = (draft_t){0};
}

/**
 * @brief Checks whether the active draft belongs to the current caller (caller holds sys_actions_mutex).
 * @return true if an open draft is the caller's: the command's sender, the board itself outside the router tasks.
 */
static bool draft_mine(void) {
  return s_draft.image != NULL && s_draft.owner == router_origin_or(CMD_SRC_SELF);
}

/**
 * @brief Replaces any open draft with a new heap buffer that is the caller's (draft_mine). Under sys_actions_mutex.
 * @param[in] id  Target record ID.
 * @param[in] len Expected image length in bytes.
 * @return NULL on success, or ERR_NO_MEM.
 */
static err_h draft_open(uint32_t id, uint16_t len) {
  draft_close();
  uint8_t* image = malloc(len);
  ERR_CHECK(image != NULL, ERR_NO_MEM, .size = len);
  s_draft = (draft_t){.image = image, .id = id, .want = len, .owner = router_origin_or(CMD_SRC_SELF)};
  return NULL;
}

err_h sys_actions_record_begin(uint32_t id, uint16_t len) {
  ERR_TRY(check_id(id));
  ERR_CHECK(len > 0, ERR_ACTION_EMPTY);
  ERR_CHECK(len <= CONFIG_SYS_ACTIONS_MAX_BYTES, ERR_ACTION_TOO_BIG, .len = len, .max = CONFIG_SYS_ACTIONS_MAX_BYTES);
  U_MUTEX_GUARD(sys_actions_mutex);
  return draft_open(id, len);
}

/**
 * @brief Appends bytes to the caller's open draft at sequential `offset` (caller holds sys_actions_mutex).
 * @param[in] offset Must equal s_draft.len.
 * @param[in] data   Chunk bytes.
 * @param[in] len    Chunk length in bytes.
 * @return NULL on success, ERR_ACTION_NO_DRAFT, ERR_BAD_OFFSET, or ERR_ACTION_TOO_BIG.
 */
static err_h draft_write(uint16_t offset, const uint8_t* data, uint16_t len) {
  ERR_CHECK(draft_mine(), ERR_ACTION_NO_DRAFT);
  ERR_CHECK(offset == s_draft.len, ERR_BAD_OFFSET, .got = offset, .want = s_draft.len);
  ERR_CHECK((uint32_t)offset + len <= s_draft.want, ERR_ACTION_TOO_BIG, .len = (uint16_t)(offset + len),
            .max = s_draft.want);
  memcpy(s_draft.image + offset, data, len);
  s_draft.len = (uint16_t)(offset + len);
  return NULL;
}

err_h sys_actions_record_write(uint16_t offset, const uint8_t* data, uint16_t len) {
  ERR_CHECK(data != NULL || len == 0, ERR_BAD_ARG);
  U_MUTEX_GUARD(sys_actions_mutex);
  return draft_write(offset, data, len);
}

/**
 * @brief Verifies completeness, CRC-32 and framing of the open draft, then stores it (caller holds sys_actions_mutex).
 * @param[in] crc32 Expected CRC-32 of the complete image.
 * @return NULL on success, or validation/store error.
 */
static err_h draft_store(uint32_t crc32) {
  ERR_CHECK(s_draft.len == s_draft.want, ERR_ACTION_INCOMPLETE, .got = s_draft.len, .want = s_draft.want);
  uint32_t crc = crc32_ieee(0, s_draft.image, s_draft.len);
  ERR_CHECK(crc == crc32, ERR_ACTION_CRC, .got = crc32, .want = crc);
  uint16_t count;
  ERR_TRY(frames_check(s_draft.image, s_draft.len, &count));
  return store(s_draft.id, s_draft.image, s_draft.len);
}

err_h sys_actions_record_commit(uint32_t crc32) {
  U_MUTEX_GUARD(sys_actions_mutex);
  ERR_CHECK(draft_mine(), ERR_ACTION_NO_DRAFT);
  err_h err = draft_store(crc32);
  draft_close();
  return err;
}

void sys_actions_abort(void) {
  U_MUTEX_GUARD(sys_actions_mutex);
  if (draft_mine()) {
    draft_close();
  }
}

/* ----------------------------------------------------------------------------
 * Stored records
 * ------------------------------------------------------------------------- */

/**
 * @brief Checks whether `id` is already stored with the exact same bytes for the current firmware version.
 * @param[in] id    Record ID.
 * @param[in] image Image bytes to compare.
 * @param[in] size  Length of `image` in bytes.
 * @return true if identical bytes are already stored.
 */
static bool stored_equal(uint32_t id, const uint8_t* image, size_t size) {
  uint8_t* old;
  uint32_t have;
  err_h err = load(id, 0, NULL, &old, &have);
  if (err != NULL) {
    err_free(err);
    return false;
  }
  const bool same = have == size && memcmp(old, image, size) == 0;
  free(old);
  return same;
}

err_h sys_actions_set(uint32_t id, const uint8_t* image, uint16_t len) {
  ERR_TRY(check_id(id));
  ERR_CHECK(image != NULL, ERR_BAD_ARG);
  ERR_CHECK(len > 0, ERR_ACTION_EMPTY);
  ERR_CHECK(len <= CONFIG_SYS_ACTIONS_MAX_BYTES, ERR_ACTION_TOO_BIG, .len = len, .max = CONFIG_SYS_ACTIONS_MAX_BYTES);
  uint16_t count;
  ERR_TRY(frames_check(image, len, &count));
  return stored_equal(id, image, len) ? NULL : store(id, image, len);  // no flash write when it is already there
}

err_h sys_actions_copy(uint32_t from, uint32_t to) {
  uint8_t* blob;
  uint32_t len;
  ERR_TRY(load(from, 0, NULL, &blob, &len));
  err_h err = sys_actions_set(to, blob, (uint16_t)len);
  free(blob);
  return err;
}

err_h sys_actions_info(uint32_t id, sys_actions_info_t* out) {
  ERR_CHECK(out != NULL, ERR_BAD_ARG);
  uint8_t* blob;
  uint32_t len;
  uint16_t count, version;
  ERR_TRY(load_checked(id, 0, &version, &blob, &len, &count));
  out->bytes = (uint16_t)len;
  out->count = count;
  out->crc32 = crc32_ieee(0, blob, len);
  out->runs = version == SYS_ACTIONS_FIRMWARE_VERSION ? 1 : 0;
  free(blob);
  return NULL;
}

err_h sys_actions_read(uint32_t id, uint16_t offset, uint8_t* buf, uint32_t cap, uint32_t* len) {
  ERR_CHECK(buf != NULL && len != NULL, ERR_BAD_ARG);
  uint8_t* blob;
  uint32_t size;
  uint16_t version;
  ERR_TRY(load(id, 0, &version, &blob, &size));
  err_h err = NULL;
  if (offset > size) {
    err = ERR_NEW(ERR_BAD_OFFSET, .got = offset, .want = size);
  } else {
    *len = size - offset < cap ? (uint32_t)(size - offset) : cap;
    memcpy(buf, blob + offset, *len);
  }
  free(blob);
  return err;
}

err_h sys_actions_dump(uint32_t id, sys_actions_frame_f fn, void* ctx) {
  ERR_CHECK(fn != NULL, ERR_BAD_ARG);
  uint8_t* blob;
  uint32_t len;
  uint16_t count, version;
  ERR_TRY(load_checked(id, 0, &version, &blob, &len, &count));
  err_h err = NULL;
  const uint8_t* img = blob;
  for (uint16_t i = 0; i < count && err == NULL; i++) {
    uint16_t flen;
    memcpy(&flen, img, LEN_BYTES);
    err = fn(img + LEN_BYTES, flen, i + 1 == count, ctx);
    img += LEN_BYTES + flen;
  }
  free(blob);
  return err;
}

err_h sys_actions_remove(uint32_t id) {
  ERR_TRY(check_id(id));
  char key[KEY_LEN];
  key_of(id, key);
  return not_found_is(nvs_store_erase(s_nvs, key), id);
}

err_h sys_actions_remove_all(void) {
  U_MUTEX_GUARD(sys_actions_mutex);
  draft_close();  // a record being written goes too: its COMMIT then finds no draft
  err_h err = NULL;
  uint32_t ids[8];
  // Erasing invalidates the NVS iterator, so each pass lists afresh from the lowest ID.
  while (err == NULL) {
    uint16_t count = 0;
    err = sys_actions_list(0, ids, ARRAY_LEN(ids), &count, NULL);
    if (err != NULL || count == 0) {
      break;
    }
    for (uint16_t i = 0; i < count && err == NULL; i++) {
      err = sys_actions_remove(ids[i]);
    }
  }
  return err;
}

/**
 * @brief Inserts `id` into the sorted `ids` buffer, keeping the `cap` smallest IDs seen so far in ascending order.
 * @param[in,out] ids   Sorted array of up to `cap` IDs.
 * @param[in]     cap   Capacity of `ids`.
 * @param[in,out] count Current number of entries in `ids`.
 * @param[in]     id    Candidate record ID.
 */
static void keep_smallest(uint32_t* ids, uint16_t cap, uint16_t* count, uint32_t id) {
  uint16_t at;
  if (*count < cap) {
    at = (*count)++;
  } else if (id < ids[cap - 1]) {
    at = (uint16_t)(cap - 1);
  } else {
    return;
  }
  ids[at] = id;
  while (at > 0 && ids[at - 1] > ids[at]) {
    const uint32_t t = ids[at];
    ids[at] = ids[at - 1];
    ids[at - 1] = t;
    at--;
  }
}

/** @brief Accumulator state passed through nvs_store_keys() by sys_actions_list(). */
typedef struct {
  uint32_t start;   /**< Minimum record ID to include */
  uint32_t* ids;    /**< Output array of smallest matching IDs */
  uint16_t cap;     /**< Capacity of ids */
  uint16_t* count;  /**< Number of IDs written to ids */
  uint16_t all;     /**< Total count of valid action keys seen */
} list_t;

/**
 * @brief nvs_store_keys() callback: counts stored records and tracks the smallest IDs >= start.
 * @param[in]     key NVS key string.
 * @param[in,out] ctx Pointer to list_t.
 */
static void on_key(const char* key, void* ctx) {
  list_t* l = ctx;
  const uint32_t id = id_of(key);
  if (id != SYS_ACTIONS_ID_NONE) {
    l->all++;
    if (id >= l->start) {
      keep_smallest(l->ids, l->cap, l->count, id);
    }
  }
}

err_h sys_actions_list(uint32_t start, uint32_t* ids, uint16_t cap, uint16_t* count, uint16_t* total) {
  ERR_CHECK(ids != NULL && count != NULL && cap > 0, ERR_BAD_ARG);
  *count = 0;
  list_t l = {.start = start, .ids = ids, .cap = cap, .count = count};
  ERR_TRY(nvs_store_keys(s_nvs, on_key, &l));
  if (total != NULL) {
    *total = l.all;
  }
  return NULL;
}
