/**
 * @file test_reports.c
 * @brief The recorder of reported errors (host_reports.h): what it keeps of a chain and of its command, and what it
 *        does past its room and for a report that did not come.
 */
#include "errtest.h"

#include "host_reports.h"
#include "host_test.h"

void setUp(void) {
  host_reports_start();
}

void tearDown(void) {
  host_reports_stop();
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(CONFIG_ERRORS_POOL_BLOCKS, errtest_free_nodes(), "a node was not freed");
}

/** @brief ERR_T_CONTEXT around ERR_T_CRIT{2} around ERR_T_LOW{a}. */
static err_h chain_make(uint8_t a) {
  return ERR_WRAP(ERR_WRAP(ERR_NEW(ERR_T_LOW, .a = a), ERR_T_CRIT, .b = 2), ERR_T_CONTEXT);
}

void test_reports_keep_a_chain_with_its_payloads_after_it_was_freed(void) {
  err_report(chain_make(7));
  err_free(chain_make(9)); /* takes the blocks the reported chain had */

  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  err_h e = host_report(0);
  TEST_ASSERT_EQUAL_HEX32(ERR_T_CONTEXT, err_tag(e));
  TEST_ASSERT_EQUAL_HEX32(ERR_T_CRIT, err_tag(err_cause(e)));
  TEST_ASSERT_EQUAL_HEX32(ERR_T_LOW, err_root_tag(e));
  TEST_ASSERT_EQUAL_UINT16(2, HOST_REPORT_DATA(0, ERR_T_CRIT)->b);
  TEST_ASSERT_EQUAL_UINT8(7, HOST_REPORT_DATA(0, ERR_T_LOW)->a);
  TEST_ASSERT_EQUAL_PTR(xTaskGetCurrentTaskHandle(), host_report_task(0));
  TEST_ASSERT_NULL(host_report_cmd(0));
}

void test_reports_keep_a_copy_of_the_command(void) {
  uint8_t req[] = {1, 2, 3};
  const cmd_req_t cmd = {.req = req, .req_len = sizeof req, .seq = 0x0102, .src = 5, .flags = 4};
  err_report_ex(ERR_NEW(ERR_T_CONTEXT), NULL, &cmd);
  memset(req, 0, sizeof req);

  const cmd_req_t* kept = host_report_cmd(0);
  TEST_ASSERT_NOT_NULL(kept);
  TEST_ASSERT_EQUAL_UINT16(0x0102, kept->seq);
  TEST_ASSERT_EQUAL_UINT8(5, kept->src);
  TEST_ASSERT_EQUAL_UINT8(4, kept->flags);
  TEST_ASSERT_EQUAL_UINT32(3, kept->req_len);
  static const uint8_t want[] = {1, 2, 3};
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, kept->req, sizeof want);
}

void test_reports_keep_the_pool_empty_node(void) {
  err_h held[CONFIG_ERRORS_POOL_BLOCKS];
  for (uint32_t i = 0; i < CONFIG_ERRORS_POOL_BLOCKS; i++) {
    held[i] = ERR_NEW(ERR_T_CONTEXT);
  }
  err_report(ERR_NEW(ERR_T_CONTEXT));
  for (uint32_t i = 0; i < CONFIG_ERRORS_POOL_BLOCKS; i++) {
    err_free(held[i]);
  }

  TEST_ASSERT_EQUAL_HEX32(ERR_POOL_EMPTY, err_tag(host_report(0)));
  TEST_ASSERT_NULL(err_cause(host_report(0)));
}

void test_reports_with_a_tag_are_counted_wherever_it_is_in_the_chain(void) {
  err_report(chain_make(1));
  err_report(ERR_NEW(ERR_T_CRIT, .b = 1));
  err_report(ERR_NEW(ERR_T_CONTEXT));

  TEST_ASSERT_EQUAL_UINT32(1, host_reports_with(ERR_T_LOW));
  TEST_ASSERT_EQUAL_UINT32(2, host_reports_with(ERR_T_CRIT));
  TEST_ASSERT_EQUAL_UINT32(2, host_reports_with(ERR_T_CONTEXT));
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_with(ERR_T_FULL));
}

void test_reports_past_the_room_are_counted_and_not_kept(void) {
  for (uint32_t i = 0; i <= HOST_REPORTS_MAX; i++) {
    err_report(ERR_NEW(ERR_T_LOW, .a = (uint8_t)i));
  }

  TEST_ASSERT_EQUAL_UINT32(HOST_REPORTS_MAX + 1u, host_reports_count());
  TEST_ASSERT_EQUAL_UINT32(HOST_REPORTS_MAX, host_reports_with(ERR_T_LOW));
  HOST_EXPECT_FAIL("no report 32", (void)host_report(HOST_REPORTS_MAX));
}

void test_reports_that_did_not_come_fail_the_test(void) {
  HOST_EXPECT_FAIL("no report 0", (void)host_report(0));

  err_report(ERR_NEW(ERR_T_CONTEXT));

  HOST_EXPECT_FAIL("no tag", (void)HOST_REPORT_DATA(0, ERR_T_LOW)->a);
  HOST_EXPECT_FAIL("no report 1", (void)host_report_task(1));
}

void test_reports_are_forgotten_by_clear_and_not_kept_after_stop(void) {
  err_report(ERR_NEW(ERR_T_CONTEXT));
  host_reports_clear();
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());

  err_report(ERR_NEW(ERR_T_CONTEXT));
  host_reports_stop();
  err_report(ERR_NEW(ERR_T_CONTEXT));

  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
}
