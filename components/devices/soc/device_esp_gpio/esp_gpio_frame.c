/**
 * @file esp_gpio_frame.c
 * @brief The edges of a frame from the symbols an RMT receiver took (esp_gpio_frame.h).
 */
#include "esp_gpio_frame.h"

#define LEVEL_BIT 0x8000u

/** @brief The level that half `i` of the symbols says, and for how long (0: the frame was over before it). */
static uint16_t half(const uint32_t* words, size_t i) {
  return (uint16_t)(words[i / 2u] >> (i % 2u * 16u));
}

void esp_gpio_frame_edges(const uint32_t* words, size_t n, uint32_t end, sys_io_edges_t* edges) {
  size_t levels = 0;
  uint32_t length = 0;
  while (levels < 2u * n && (half(words, levels) & ~LEVEL_BIT) != 0) {
    length += half(words, levels++) & ~LEVEL_BIT;
  }
  uint16_t count = 0;
  uint32_t at = end - edges->frame_us - length;
  // Every level starts with an edge, and one more ends the last of them: into the level that stayed.
  for (size_t i = 0; levels != 0 && i <= levels && count < edges->max; i++) {
    const bool high = i < levels ? (half(words, i) & LEVEL_BIT) != 0 : (half(words, i - 1u) & LEVEL_BIT) == 0;
    if (edges->mode == SYS_IO_INTR_MODE_BOTH_EDGES || high == (edges->mode == SYS_IO_INTR_MODE_RISING_EDGE)) {
      edges->us[count++] = at;
    }
    at += i < levels ? half(words, i) & ~LEVEL_BIT : 0u;
  }
  edges->count = count;
}
