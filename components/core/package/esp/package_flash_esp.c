/**
 * @file package_flash_esp.c
 * @brief The packages' flash on the chips (package_flash.h): the partition `packages`, read as data and run as code.
 */
#include <string.h>

#include "errors_esp.h"
#include "esp_memory_utils.h"
#include "esp_partition.h"
#include "package.h"
#include "package_flash.h"
#include "sdkconfig.h"
#if CONFIG_IDF_TARGET_ESP32S3
#include "esp_cache.h"
#include "esp_mmu_map.h"
#endif

#define PARTITION "packages"

static struct {
  const esp_partition_t* partition;
  const uint8_t* data;
  const uint8_t* code;
} s_flash;

err_h package_flash_open(package_flash_t* flash) {
  const esp_partition_t* partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, PARTITION);
  ERR_CHECK(partition != NULL, ERR_ESP_ERR, .code = ESP_ERR_NOT_FOUND);
  const void* data = NULL;
  esp_partition_mmap_handle_t data_map = 0;  // stays, as the ESP32's other one: a device type is read as long as the board runs
  ERR_TRY_ESP(esp_partition_mmap(partition, 0, partition->size, ESP_PARTITION_MMAP_DATA, &data, &data_map));
  const void* code = NULL;
#if CONFIG_IDF_TARGET_ESP32S3
  // One map shows the page to both buses, each at an address of its own. A second one would answer the data's address.
  ERR_TRY_ESP(esp_mmu_paddr_to_vaddr(partition->address, MMU_TARGET_FLASH0, MMU_VADDR_INSTRUCTION, (void**)&code));
#else
  esp_partition_mmap_handle_t code_map = 0;
  ERR_TRY_ESP(esp_partition_mmap(partition, 0, partition->size, ESP_PARTITION_MMAP_INST, &code, &code_map));
#endif
  ERR_CHECK(esp_ptr_executable(code), ERR_ESP_ERR, .code = ESP_ERR_INVALID_STATE);
  s_flash.partition = partition;
  s_flash.data = data;
  s_flash.code = code;
  *flash = (package_flash_t){
      .data = data,
      .code = (uint32_t)(uintptr_t)code,
      .size = partition->size,
#if CONFIG_IDF_TARGET_ESP32S3
      .chip = PACKAGE_CHIP_ESP32S3,
#else
      .chip = PACKAGE_CHIP_ESP32,
#endif
  };
  return NULL;
}

err_h package_flash_refresh(uint32_t at, uint32_t len) {
#if CONFIG_IDF_TARGET_ESP32S3
  // ESP-IDF drops what the caches hold of a page it wrote: on the ESP32 all of it, here only the code's window.
  ERR_TRY_ESP(esp_cache_msync((void*)(uintptr_t)(s_flash.data + at), len, ESP_CACHE_MSYNC_FLAG_DIR_M2C));
  ERR_TRY_ESP(esp_cache_msync((void*)(uintptr_t)(s_flash.code + at), len,
                              ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_TYPE_INST));
#else
  (void)at, (void)len;
#endif
  return NULL;
}

err_h package_flash_erase(uint32_t at, uint32_t len) {
  return ERR_ESP(esp_partition_erase_range(s_flash.partition, at, len));
}

err_h package_flash_write(uint32_t at, const uint32_t* words, uint32_t count) {
  return ERR_ESP(esp_partition_write(s_flash.partition, at, words, count * sizeof(*words)));
}

bool package_flash_shows(uint32_t at, const uint32_t* words, uint32_t count) {
  const volatile uint32_t* code = (const volatile uint32_t*)(const void*)(s_flash.code + at);
  for (uint32_t i = 0; i < count; i++) {  // the instruction bus reads whole words only
    if (code[i] != words[i]) {
      return false;
    }
  }
  return memcmp(s_flash.data + at, words, count * sizeof(*words)) == 0;
}
