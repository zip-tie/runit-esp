/**
 * @file test_usb_pd_options.c
 * @brief sys_power_usb_pd_list_options(): its argument checks, the options a device answers copied up to the caller's
 *        room, an answer that is not whole options, and the device's error passed on.
 */
#include "host_err.h"
#include "pdtest.h"

#define MAX SYS_POWER_USB_PD_OPTIONS_MAX

static sys_power_usb_pd_option_t s_got[MAX + 1];
static const sys_power_usb_pd_option_t k_blank = {.slot = 0xEE, .type = 0xEE, .min_mV = 0xEEEE, .max_mV = 0xEEEE,
                                                   .max_mA = 0xEEEE};

void setUp(void) {
  dev_setup();
  for (uint32_t i = 0; i <= MAX; i++) {
    tpd_options[i] = (sys_power_usb_pd_option_t){.slot = (uint8_t)(i + 1u), .type = (uint8_t)(i % 3u),
                                                 .min_mV = (uint16_t)(5000u + i), .max_mV = (uint16_t)(20000u + i),
                                                 .max_mA = (uint16_t)(1000u + i)};
    s_got[i] = k_blank;
  }
  tpd_answer_len = 0;
  tpd_reads = 0;
}

void tearDown(void) {
  dev_teardown();
}

/** @brief Asserts s_got holds the device's first `n` options and is untouched after them. */
static void assert_got(uint32_t n) {
  for (uint32_t i = 0; i <= MAX; i++) {
    const sys_power_usb_pd_option_t* want = i < n ? &tpd_options[i] : &k_blank;
    TEST_ASSERT_EQUAL_HEX8_ARRAY_MESSAGE(want, &s_got[i], sizeof s_got[i], "option");
  }
}

void test_refuses_null_and_too_many(void) {
  mk_pd(5);
  uint8_t count = 0xAB;
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_power_usb_pd_list_options(5, NULL, 1, &count));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_power_usb_pd_list_options(5, s_got, 1, NULL));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_power_usb_pd_list_options(5, s_got, MAX + 1, &count));
  TEST_ASSERT_EQUAL_UINT32(0, tpd_reads);
  TEST_ASSERT_EQUAL_HEX8(0xAB, count);
  assert_got(0);
}

void test_gives_every_option_that_fits(void) {
  mk_pd(5);
  tpd_answer_len = 3 * sizeof(sys_power_usb_pd_option_t);
  uint8_t count = 0;
  TEST_ASSERT_NULL(sys_power_usb_pd_list_options(5, s_got, 5, &count));
  TEST_ASSERT_EQUAL_UINT8(3, count);
  assert_got(3);
  TEST_ASSERT_EQUAL_UINT32(1, tpd_reads);
}

void test_gives_as_many_as_the_caller_has_room_for(void) {
  mk_pd(5);
  tpd_answer_len = 4 * sizeof(sys_power_usb_pd_option_t);
  uint8_t count = 0;
  TEST_ASSERT_NULL(sys_power_usb_pd_list_options(5, s_got, 2, &count));
  TEST_ASSERT_EQUAL_UINT8(2, count);
  assert_got(2);
  TEST_ASSERT_NULL(sys_power_usb_pd_list_options(5, s_got, 4, &count));
  TEST_ASSERT_EQUAL_UINT8(4, count);
  assert_got(4);
}

void test_room_for_none_gives_none(void) {
  mk_pd(5);
  tpd_answer_len = 2 * sizeof(sys_power_usb_pd_option_t);
  uint8_t count = 0xAB;
  TEST_ASSERT_NULL(sys_power_usb_pd_list_options(5, s_got, 0, &count));
  TEST_ASSERT_EQUAL_UINT8(0, count);
  assert_got(0);
}

void test_no_options_is_none(void) {
  mk_pd(5);
  uint8_t count = 0xAB;
  TEST_ASSERT_NULL(sys_power_usb_pd_list_options(5, s_got, MAX, &count));
  TEST_ASSERT_EQUAL_UINT8(0, count);
  assert_got(0);
}

void test_takes_the_most_a_source_offers(void) {
  mk_pd(5);
  tpd_answer_len = MAX * sizeof(sys_power_usb_pd_option_t);
  uint8_t count = 0;
  TEST_ASSERT_NULL(sys_power_usb_pd_list_options(5, s_got, MAX, &count));
  TEST_ASSERT_EQUAL_UINT8(MAX, count);
  assert_got(MAX);
}

void test_an_answer_over_the_most_fails_in_the_device(void) {
  mk_pd(5);
  tpd_answer_len = (MAX + 1) * sizeof(sys_power_usb_pd_option_t);
  uint8_t count = 0xAB;
  assert_call_err(ERR_CMD_OUT_FULL, sys_power_usb_pd_list_options(5, s_got, MAX, &count), 5, CONTRACT_PD_OP_OPTIONS,
                  CMD_DIR_READ);
  TEST_ASSERT_EQUAL_HEX8(0xAB, count);
  assert_got(0);
}

void test_an_answer_of_part_of_an_option_is_a_bad_length(void) {
  mk_pd(5);
  const uint32_t lens[] = {1, sizeof(sys_power_usb_pd_option_t) - 1u, 2 * sizeof(sys_power_usb_pd_option_t) + 3u};
  for (uint32_t i = 0; i < sizeof lens / sizeof lens[0]; i++) {
    tpd_answer_len = lens[i];
    uint8_t count = 0xAB;
    err_h e = sys_power_usb_pd_list_options(5, s_got, MAX, &count);
    TEST_ASSERT_EQUAL_HEX32(ERR_CMD_BAD_LEN, err_tag(e));
    TEST_ASSERT_EQUAL_UINT16(lens[i], ERR_DATA(e, ERR_CMD_BAD_LEN)->got);
    TEST_ASSERT_EQUAL_UINT16(sizeof(sys_power_usb_pd_option_t), ERR_DATA(e, ERR_CMD_BAD_LEN)->need);
    err_free(e);
    TEST_ASSERT_EQUAL_HEX8(0xAB, count);
  }
  assert_got(0);
}

void test_passes_the_device_s_error_on(void) {
  uint8_t count = 0xAB;
  assert_call_err(ERR_DEV_NOT_FOUND, sys_power_usb_pd_list_options(7, s_got, MAX, &count), 7, CONTRACT_PD_OP_OPTIONS,
                  CMD_DIR_READ);
  mk(8);  // a device without OPTIONS
  assert_call_err(ERR_DEV_UNKNOWN_OP, sys_power_usb_pd_list_options(8, s_got, MAX, &count), 8,
                  CONTRACT_PD_OP_OPTIONS, CMD_DIR_READ);
  TEST_ASSERT_EQUAL_HEX8(0xAB, count);
  assert_got(0);
}

void test_asks_the_device_it_was_given(void) {
  mk_pd(5);
  mk(6);
  tpd_answer_len = sizeof(sys_power_usb_pd_option_t);
  uint8_t count = 0;
  TEST_ASSERT_NULL(sys_power_usb_pd_list_options(5, s_got, MAX, &count));
  TEST_ASSERT_EQUAL_UINT8(1, count);
  err_free(sys_power_usb_pd_list_options(6, s_got, MAX, &count));
  TEST_ASSERT_EQUAL_UINT32(1, tpd_reads);
}
