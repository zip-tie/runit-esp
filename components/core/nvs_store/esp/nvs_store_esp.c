/**
 * @file nvs_store_esp.c
 * @brief The store's implementation of this chip (nvs_store_iface.h): ESP-IDF's nvs_flash, as `nvs_store_impl`. The
 * one file that names it.
 */

#include "errors_esp.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "nvs_store_iface.h"

#define TAG __FILE_NAME__

_Static_assert(sizeof(nvs_handle_t) == sizeof(nvs_store_ns_t), "a namespace is ESP-IDF's handle");

/**
 * @brief Converts an ESP-IDF result: its "not found" becomes ERR_NVS_NOT_FOUND, any other code ERR_ESP_ERR.
 * @param rc The ESP-IDF result.
 * @return NULL on ESP_OK, else the error node.
 */
static err_h check(esp_err_t rc) {
  ERR_CHECK(rc != ESP_ERR_NVS_NOT_FOUND, ERR_NVS_NOT_FOUND);
  return ERR_ESP(rc);
}

/**
 * @brief Makes the partition ready. An unusable partition is erased and made ready empty: ERR_NVS_ERASED says what was lost.
 * @param partition The partition's label.
 * @return NULL; ERR_NVS_ERASED (erased and ready empty), ERR_ESP_ERR (the ESP-IDF error).
 */
static err_h flash_init(const char* partition) {
  const esp_err_t rc = nvs_flash_init_partition(partition);
  if (rc != ESP_ERR_NVS_NO_FREE_PAGES && rc != ESP_ERR_NVS_NEW_VERSION_FOUND) {
    return ERR_ESP(rc);
  }
  ESP_LOGW(TAG, "partition '%s' unusable (%s): erasing", partition, esp_err_to_name(rc));
  ERR_TRY_ESP(nvs_flash_erase_partition(partition));
  ERR_TRY_ESP(nvs_flash_init_partition(partition));
  return ERR_NEW(ERR_NVS_ERASED, .code = (uint32_t)rc);
}

/**
 * @brief Opens a namespace of a partition in read-write mode.
 * @param partition The partition's label.
 * @param name      The namespace.
 * @param[out] ns   The namespace's handle.
 * @return NULL; ERR_ESP_ERR (the ESP-IDF error).
 */
static err_h flash_open(const char* partition, const char* name, nvs_store_ns_t* ns) {
  nvs_handle_t h = 0;
  ERR_TRY_ESP(nvs_open_from_partition(partition, name, NVS_READWRITE, &h));
  *ns = (nvs_store_ns_t)h;
  return NULL;
}

/**
 * @brief Reads a blob.
 * @param ns         The namespace.
 * @param key        The key.
 * @param[out] buf   The blob, or NULL for its size only.
 * @param[in,out] len In: the room in buf; out: the blob's size.
 * @return NULL; ERR_NVS_NOT_FOUND, ERR_ESP_ERR.
 */
static err_h flash_get(nvs_store_ns_t ns, const char* key, void* buf, uint32_t* len) {
  size_t size = *len;
  ERR_TRY(check(nvs_get_blob((nvs_handle_t)ns, key, buf, &size)));
  *len = (uint32_t)size;
  return NULL;
}

/**
 * @brief Writes a blob and commits it.
 * @param ns    The namespace.
 * @param key   The key.
 * @param data  The blob.
 * @param len   Its size.
 * @return NULL; ERR_ESP_ERR (the ESP-IDF error).
 */
static err_h flash_set(nvs_store_ns_t ns, const char* key, const void* data, uint32_t len) {
  ERR_TRY_ESP(nvs_set_blob((nvs_handle_t)ns, key, data, len));
  return ERR_ESP(nvs_commit((nvs_handle_t)ns));
}

/**
 * @brief Erases one key, or every key of the namespace when `key` is NULL, and commits.
 * @param ns   The namespace.
 * @param key  The key, or NULL.
 * @return NULL; ERR_NVS_NOT_FOUND, ERR_ESP_ERR.
 */
static err_h flash_erase(nvs_store_ns_t ns, const char* key) {
  ERR_TRY(check(key != NULL ? nvs_erase_key((nvs_handle_t)ns, key) : nvs_erase_all((nvs_handle_t)ns)));
  return ERR_ESP(nvs_commit((nvs_handle_t)ns));
}

/**
 * @brief Calls `fn` with each key of the namespace.
 * @param ns   The namespace.
 * @param fn   Called per key.
 * @param ctx  Given to `fn`.
 * @return NULL; ERR_ESP_ERR (the ESP-IDF error).
 */
static err_h flash_keys(nvs_store_ns_t ns, nvs_store_key_f fn, void* ctx) {
  nvs_iterator_t it = NULL;
  esp_err_t rc = nvs_entry_find_in_handle((nvs_handle_t)ns, NVS_TYPE_ANY, &it);
  while (rc == ESP_OK) {
    nvs_entry_info_t info;
    rc = nvs_entry_info(it, &info);
    if (rc != ESP_OK) {
      break;
    }
    fn(info.key, ctx);
    rc = nvs_entry_next(&it);
  }
  nvs_release_iterator(it);
  return rc == ESP_ERR_NVS_NOT_FOUND ? NULL : ERR_ESP(rc);
}

const nvs_store_iface_t nvs_store_impl = {
    .init = flash_init,
    .open = flash_open,
    .get = flash_get,
    .set = flash_set,
    .erase = flash_erase,
    .keys = flash_keys,
};
