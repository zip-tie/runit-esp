/**
 * @file pdtest.h
 * @brief What the sys_power_contract suite uses: the sys_device suite's devtest.h (its error sink, helpers and
 *        teardown: this suite builds with that suite's support files) and tpd, a USB-PD test driver whose OPTIONS
 *        answer is the first tpd_answer_len bytes of tpd_options (tpd.c).
 */
#pragma once

#include "../../../sys_device/host_test/devtest.h"
#include "sys_power_usb_pd_contract.h"

/** @brief tpd's type: no firmware type has it. */
#define TPD_TYPE_ID 0x7F31u

/** @brief The options tpd answers: room for one more than a source can offer. */
extern sys_power_usb_pd_option_t tpd_options[SYS_POWER_USB_PD_OPTIONS_MAX + 1];
/** @brief How many bytes of tpd_options OPTIONS answers. */
extern uint32_t tpd_answer_len;
/** @brief How many times OPTIONS ran. */
extern uint32_t tpd_reads;

/** @brief Creates tpd `id`, asserting it worked. */
static inline void mk_pd(uint8_t id) {
  TEST_ASSERT_NULL(create_raw(id, TPD_TYPE_ID, 0, NULL, 0));
}
