/**
 * @file board_random.h
 * @brief The board's random number generator (random.md): one call, with the chip's implementation behind it (esp/).
 */

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Returns one 32-bit hardware random word.
 * @return 32-bit random value
 */
uint32_t board_random_u32(void);

#ifdef __cplusplus
}
#endif
