/**
 * @file test_board_mem.c
 * @brief Host tests of board_mem (mem.md) on both ESP32-S3 and classic ESP32 target rules.
 */
#include <stdint.h>

#include "board_mem.h"
#include "sdkconfig.h"

#include "host_test.h"

void test_board_mem_alloc_and_free_internal_and_spiram(void) {
  TEST_ASSERT_NO_LEAK({
    void* a = board_mem_alloc(128, BOARD_MEM_INTERNAL);
    TEST_ASSERT_NOT_NULL(a);
    TEST_ASSERT_EQUAL_UINT(0, ((uintptr_t)a) % 8u);

    void* b = board_mem_alloc(256, BOARD_MEM_SPIRAM);
    TEST_ASSERT_NOT_NULL(b);
    TEST_ASSERT_EQUAL_UINT(0, ((uintptr_t)b) % 8u);

    board_mem_free(a);
    board_mem_free(b);
    board_mem_free(NULL);
  });
}

void test_board_mem_calloc_zeros_memory(void) {
  TEST_ASSERT_NO_LEAK({
    uint8_t* p = board_mem_calloc(64, BOARD_MEM_INTERNAL);
    TEST_ASSERT_NOT_NULL(p);
    for (uint32_t i = 0; i < 64; i++) {
      TEST_ASSERT_EQUAL_UINT8(0, p[i]);
    }
    board_mem_free(p);
  });
}

void test_board_mem_rejects_zero_size_and_impossible_caps(void) {
  TEST_ASSERT_NULL(board_mem_alloc(0, BOARD_MEM_INTERNAL));
  TEST_ASSERT_NULL(board_mem_alloc(32, BOARD_MEM_INTERNAL | BOARD_MEM_SPIRAM));
  TEST_ASSERT_EQUAL_UINT32(0, board_mem_largest_free(BOARD_MEM_INTERNAL | BOARD_MEM_SPIRAM));
  TEST_ASSERT_EQUAL_UINT32(0, board_mem_free_size(BOARD_MEM_INTERNAL | BOARD_MEM_SPIRAM));
}

void test_board_mem_dma_alignment_and_spiram_target_rule(void) {
  TEST_ASSERT_NO_LEAK({
    void* d = board_mem_alloc(100, BOARD_MEM_INTERNAL | BOARD_MEM_DMA);
    TEST_ASSERT_NOT_NULL(d);
    TEST_ASSERT_EQUAL_UINT(0, ((uintptr_t)d) % 64u);
    board_mem_free(d);

    void* sd = board_mem_alloc(100, BOARD_MEM_SPIRAM | BOARD_MEM_DMA);
#if CONFIG_IDF_TARGET_ESP32
    TEST_ASSERT_NULL(sd);
    TEST_ASSERT_EQUAL_UINT32(0, board_mem_largest_free(BOARD_MEM_SPIRAM | BOARD_MEM_DMA));
#else
    TEST_ASSERT_NOT_NULL(sd);
    TEST_ASSERT_EQUAL_UINT(0, ((uintptr_t)sd) % 64u);
    board_mem_free(sd);
#endif
  });
}

void test_board_mem_free_size_tracks_allocations(void) {
  const uint32_t before = board_mem_free_size(BOARD_MEM_INTERNAL);
  TEST_ASSERT_GREATER_THAN_UINT32(0, before);
  TEST_ASSERT_GREATER_THAN_UINT32(0, board_mem_largest_free(BOARD_MEM_INTERNAL));

  void* p = board_mem_alloc(512, BOARD_MEM_INTERNAL);
  TEST_ASSERT_NOT_NULL(p);
  TEST_ASSERT_LESS_THAN_UINT32(before, board_mem_free_size(BOARD_MEM_INTERNAL));
  board_mem_free(p);
  TEST_ASSERT_EQUAL_UINT32(before, board_mem_free_size(BOARD_MEM_INTERNAL));
}
