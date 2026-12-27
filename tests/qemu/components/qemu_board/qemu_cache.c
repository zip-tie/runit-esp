/**
 * @file qemu_cache.c
 * @brief The caches' refresh in QEMU: it copies a page of the flash when the page is mapped, and an invalidation does not
 * make it read the page again. A write of the page's entry in the MMU's table does, so the refresh becomes that.
 */
#include "esp_cache.h"
#include "esp_ipc_isr.h"
#include "sdkconfig.h"
#include "soc/ext_mem_defs.h"
#include "soc/soc.h"

#if CONFIG_IDF_TARGET_ESP32S3

esp_err_t __real_esp_cache_msync(void* addr, size_t size, int flags);

esp_err_t __wrap_esp_cache_msync(void* addr, size_t size, int flags) {
  if (flags == ESP_CACHE_MSYNC_FLAG_DIR_M2C) {  // the data's window: the code's has the same entry
    volatile uint32_t* table = (volatile uint32_t*)DR_REG_MMU_TABLE;
    const uint32_t first = ((uint32_t)addr & SOC_MMU_VADDR_MASK) / CONFIG_MMU_PAGE_SIZE;
    const uint32_t last = (((uint32_t)addr + size - 1u) & SOC_MMU_VADDR_MASK) / CONFIG_MMU_PAGE_SIZE;
    for (uint32_t page = first; page <= last; page++) {
      esp_ipc_isr_stall_other_cpu();  // it may run code of this page
      const uint32_t entry = table[page];
      table[page] = SOC_MMU_INVALID;
      table[page] = entry;
      esp_ipc_isr_release_other_cpu();
    }
  }
  return __real_esp_cache_msync(addr, size, flags);
}

#endif
