/**
 * @file test_err.c
 * @brief The error assertions of host_err.h: what each accepts, and what makes it fail.
 */
#include "errtest.h"

#include "host_err.h"
#include "host_test.h"

/** @brief ERR_T_CONTEXT around ERR_T_CRIT around ERR_T_LOW: the outer node, a middle one and the root cause. */
static err_h chain_make(void) {
  return ERR_WRAP(ERR_WRAP(ERR_NEW(ERR_T_LOW, .a = 1), ERR_T_CRIT, .b = 2), ERR_T_CONTEXT);
}

void test_err_assertions_pass_and_free_the_error(void) {
  const uint32_t free_before = errtest_free_nodes();

  TEST_ASSERT_ERR_IS(ERR_T_CONTEXT, chain_make());
  TEST_ASSERT_ERR_ONLY(ERR_T_LOW, ERR_NEW(ERR_T_LOW, .a = 1));
  TEST_ASSERT_ERR_ROOT(ERR_T_LOW, chain_make());
  TEST_ASSERT_ERR_HAS(ERR_T_CRIT, chain_make());

  TEST_ASSERT_EQUAL_UINT32(free_before, errtest_free_nodes());
}

void test_err_assertions_fail_on_no_error(void) {
  HOST_EXPECT_FAIL("no error", TEST_ASSERT_ERR_IS(ERR_T_LOW, NULL));
  HOST_EXPECT_FAIL("no error", TEST_ASSERT_ERR_ONLY(ERR_T_LOW, NULL));
  HOST_EXPECT_FAIL("no error", TEST_ASSERT_ERR_ROOT(ERR_T_LOW, NULL));
  HOST_EXPECT_FAIL("no error", TEST_ASSERT_ERR_HAS(ERR_T_LOW, NULL));
}

void test_err_is_fails_when_only_a_cause_has_the_tag(void) {
  err_h e = chain_make();

  HOST_EXPECT_FAIL("error tag", TEST_ASSERT_ERR_IS(ERR_T_LOW, e));

  err_free(e);
}

void test_err_only_fails_on_an_error_with_a_cause(void) {
  err_h e = chain_make();

  HOST_EXPECT_FAIL("has a cause", TEST_ASSERT_ERR_ONLY(ERR_T_CONTEXT, e));

  err_free(e);
}

void test_err_root_fails_on_the_outer_tag(void) {
  err_h e = chain_make();

  HOST_EXPECT_FAIL("root tag", TEST_ASSERT_ERR_ROOT(ERR_T_CONTEXT, e));

  err_free(e);
}

void test_err_has_fails_on_a_tag_the_chain_lacks(void) {
  err_h e = chain_make();

  HOST_EXPECT_FAIL("in the chain", TEST_ASSERT_ERR_HAS(ERR_T_FULL, e));

  err_free(e);
}
