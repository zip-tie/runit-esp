/**
 * @file nvs_store.c
 * @brief The store (nvs_store.h): each call goes to the build's implementation through its interface (nvs_store_impl,
 * nvs_store_iface.h); the JSON file of chunks is built on those calls, and the module's error tags are registered here,
 * which every implementation raises.
 */

#include "nvs_store.h"

#include "crc.h"
#include <stdio.h>
#include <string.h>

#include "nvs_store_iface.h"
#include "utils.h"

ERR_MODULE_DEFINE(MODULE_ID_NVS, ERR_NVS_STORE_MAP)

#define KEY_INFO "info"
#define KEY_LEN  7u  // "c" + a u16 in decimal + NUL

/** @brief Guards the JSON files' info and chunks: both router tasks write them. */
U_MUTEX_DEFINE(nvs_store_mutex);

/* ----------------------------------------------------------------------------
 * The store: the build's implementation
 * ------------------------------------------------------------------------- */

err_h nvs_store_init(const char* partition) {
  return nvs_store_impl.init(partition);
}

err_h nvs_store_open(const char* partition, const char* name, nvs_store_ns_t* ns) {
  return nvs_store_impl.open(partition, name, ns);
}

err_h nvs_store_get(nvs_store_ns_t ns, const char* key, void* buf, uint32_t* len) {
  return nvs_store_impl.get(ns, key, buf, len);
}

err_h nvs_store_set(nvs_store_ns_t ns, const char* key, const void* data, uint32_t len) {
  return nvs_store_impl.set(ns, key, data, len);
}

err_h nvs_store_erase(nvs_store_ns_t ns, const char* key) {
  return nvs_store_impl.erase(ns, key);
}

err_h nvs_store_keys(nvs_store_ns_t ns, nvs_store_key_f fn, void* ctx) {
  return nvs_store_impl.keys(ns, fn, ctx);
}

/* ----------------------------------------------------------------------------
 * A JSON file
 * ------------------------------------------------------------------------- */

/**
 * @brief Writes the NVS key of a chunk: "c" and its index in decimal.
 * @param chunk      The chunk's index.
 * @param[out] key   KEY_LEN bytes, NUL-terminated.
 */
static void chunk_key(uint16_t chunk, char key[KEY_LEN]) {
  snprintf(key, KEY_LEN, "c%u", (unsigned)chunk);
}

err_h nvs_store_json_open(nvs_store_json_t* file, const char* partition, const char* name) {
  memset(file, 0, sizeof(*file));
  ERR_TRY(nvs_store_open(partition, name, &file->ns));
  uint32_t size = sizeof(file->info);
  err_h err = nvs_store_get(file->ns, KEY_INFO, &file->info, &size);
  (void)err_drop(&err, ERR_NVS_NOT_FOUND);  // an empty file
  return err;
}

/**
 * @brief Stores a chunk, then the info that makes it part of the file. Called under nvs_store_mutex.
 * @param[in,out] file   The file; its info advances once the chunk is stored.
 * @param offset         Must be the file's length.
 * @param data           The chunk.
 * @param len            Chunk size in bytes.
 * @return NULL; ERR_BAD_OFFSET (offset is not the file's length), ERR_FULL (UINT16_MAX chunks), the store's error.
 */
static err_h append_locked(nvs_store_json_t* file, uint32_t offset, const uint8_t* data, uint32_t len) {
  ERR_CHECK(offset == file->info.bytes, ERR_BAD_OFFSET, .got = offset, .want = file->info.bytes);
  ERR_CHECK(file->info.chunks < UINT16_MAX, ERR_FULL, .max = UINT16_MAX);
  char key[KEY_LEN];
  chunk_key(file->info.chunks, key);
  ERR_TRY(nvs_store_set(file->ns, key, data, len));
  const nvs_store_json_info_t next = {.bytes = file->info.bytes + len,
                                      .crc32 = crc32_ieee(file->info.crc32, data, len),
                                      .chunks = file->info.chunks + 1u};
  ERR_TRY(nvs_store_set(file->ns, KEY_INFO, &next, sizeof(next)));
  file->info = next;
  return NULL;
}

err_h nvs_store_json_append(nvs_store_json_t* file, uint32_t offset, const uint8_t* data, uint32_t len) {
  ERR_CHECK(data != NULL && len > 0, ERR_BAD_ARG);
  U_MUTEX_GUARD(nvs_store_mutex);
  return append_locked(file, offset, data, len);
}

err_h nvs_store_json_erase(nvs_store_json_t* file) {
  U_MUTEX_GUARD(nvs_store_mutex);
  err_h err = nvs_store_erase(file->ns, NULL);
  if (err == NULL) {
    memset(&file->info, 0, sizeof(file->info));
  }
  return err;
}

/**
 * @brief Reads a chunk of the file. Called under nvs_store_mutex.
 * @param file         The file.
 * @param chunk        Index, 0..chunks-1.
 * @param[out] buf     Buffer for the chunk.
 * @param cap          Size of buf.
 * @param[out] len     The chunk's bytes.
 * @return NULL; ERR_NVS_NO_CHUNK (past the last chunk), the store's error.
 */
static err_h get_locked(nvs_store_json_t* file, uint16_t chunk, uint8_t* buf, uint32_t cap, uint32_t* len) {
  ERR_CHECK(chunk < file->info.chunks, ERR_NVS_NO_CHUNK, .chunk = chunk);
  char key[KEY_LEN];
  chunk_key(chunk, key);
  *len = cap;
  return nvs_store_get(file->ns, key, buf, len);
}

err_h nvs_store_json_get(nvs_store_json_t* file, uint16_t chunk, uint8_t* buf, uint32_t cap, uint32_t* len) {
  U_MUTEX_GUARD(nvs_store_mutex);
  return get_locked(file, chunk, buf, cap, len);
}

nvs_store_json_info_t nvs_store_json_info(nvs_store_json_t* file) {
  U_MUTEX_GUARD(nvs_store_mutex);
  return file->info;
}
