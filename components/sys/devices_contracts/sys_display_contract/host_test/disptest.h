/**
 * @file disptest.h
 * @brief What the sys_display_contract suite uses: the sys_device suite's devtest.h (its error sink, helpers and
 *        teardown: this suite builds with that suite's support files) and tdisp, a display test driver that keeps
 *        what its BACKLIGHT, ORIENTATION and FLUSH writes got and answers their reads (tdisp.c).
 */
#pragma once

#include "../../../sys_device/host_test/devtest.h"
#include "sys_display_contract.h"

/** @brief tdisp's type: no firmware type has it. */
#define TDISP_TYPE_ID 0x7F51u

/** @brief What a tdisp got, and what its reads answer. */
typedef struct {
  uint32_t writes;                        /**< BACKLIGHT, ORIENTATION and FLUSH writes taken */
  uint16_t brightness_duty;               /**< The last BACKLIGHT write; what its read answers */
  sys_display_orientation_e orientation;  /**< The last ORIENTATION write; what its read answers */
  display_flush_args_t flush;             /**< The last FLUSH's args */
  bool fail;                              /**< Every op fails with ERR_T_LOW{a = id} */
} tdisp_seen_t;

extern tdisp_seen_t tdisp_seen[SYS_DEVICE_COUNT];

/** @brief Creates tdisp `id`, asserting it worked. */
static inline void mk_disp(uint8_t id) {
  TEST_ASSERT_NULL(create_raw(id, TDISP_TYPE_ID, 0, NULL, 0));
}
