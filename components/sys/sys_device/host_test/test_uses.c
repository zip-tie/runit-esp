/**
 * @file test_uses.c
 * @brief The uses between devices (sys_device.md "Dependencies"): a device used can't be removed, a use can't close a
 *        cycle, a use of a device that is not there fails create(), require_op checks the op, a use of a remote device
 *        is told of.
 */
#include "devtest.h"

void setUp(void) {
  dev_setup();
}

void tearDown(void) {
  dev_teardown();
}

/** @brief Device `user` declares in an op that it uses `dep`. */
static err_h use_by_op(uint8_t user, uint8_t dep) {
  const tc_byte_t args = {.v = dep};
  return SYS_DEVICE_WRITE(user, OWN_TDEV, OP_USE, &args);
}

void test_a_device_used_by_others_cannot_be_removed_and_its_users_are_named(void) {
  mk(4);
  TEST_ASSERT_NULL(create_tdev(3, tcfg(0, 4, NONE, NONE)));
  TEST_ASSERT_NULL(create_tdev(9, tcfg(0, 4, NONE, NONE)));
  tspy_trace[0] = '\0';

  err_h e = op_write(4, CONTRACT_SYS_DEVICE_OP_REMOVE);

  const err_h cause = unwrap(e, 4, CONTRACT_SYS_DEVICE_OP_REMOVE, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_IN_USE, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT8(4, ERR_DATA(cause, ERR_DEV_IN_USE)->id);
  TEST_ASSERT_EQUAL_HEX64((1ULL << 3) | (1ULL << 9), ERR_DATA(cause, ERR_DEV_IN_USE)->users);
  err_free(e);
  TEST_ASSERT_EQUAL_STRING("", tspy_trace); /* not suspended */
  TEST_ASSERT_TRUE(exists(4));
}

void test_a_device_is_removable_once_its_users_are_gone(void) {
  mk(4);
  TEST_ASSERT_NULL(create_tdev(3, tcfg(0, 4, NONE, NONE)));
  TEST_ASSERT_NULL(create_tdev(9, tcfg(0, 4, NONE, NONE)));
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_REMOVE));
  assert_call_err(ERR_DEV_IN_USE, op_write(4, CONTRACT_SYS_DEVICE_OP_REMOVE), 4, CONTRACT_SYS_DEVICE_OP_REMOVE,
                  CMD_DIR_WRITE);
  TEST_ASSERT_NULL(op_write(9, CONTRACT_SYS_DEVICE_OP_REMOVE));

  TEST_ASSERT_NULL(op_write(4, CONTRACT_SYS_DEVICE_OP_REMOVE));
}

void test_a_use_declared_twice_is_one_use(void) {
  mk(4);
  TEST_ASSERT_NULL(create_tdev(3, tcfg(0, 4, NONE, NONE)));

  TEST_ASSERT_NULL(use_by_op(3, 4));

  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_NULL(op_write(4, CONTRACT_SYS_DEVICE_OP_REMOVE));
}

void test_a_use_of_a_device_that_is_not_there_fails_create(void) {
  err_h e = create_tdev(3, tcfg(0, 4, NONE, NONE));

  const err_h install = unwrap(e, 3, CONTRACT_SYS_DEVICE_OP_CREATE, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_INSTALL, err_tag(install));
  const err_h cause = err_cause(install);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_NOT_FOUND, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT8(4, ERR_DATA(cause, ERR_DEV_NOT_FOUND)->id);
  err_free(e);
  TEST_ASSERT_FALSE(exists(3));
}

void test_a_device_cannot_use_itself_nor_an_id_past_the_table(void) {
  mk(3);

  err_h e = use_by_op(3, 3);
  const err_h cause = unwrap(e, 3, OWN_TDEV_OP_USE, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_NOT_FOUND, err_tag(cause)); /* not a cycle */
  TEST_ASSERT_EQUAL_UINT8(3, ERR_DATA(cause, ERR_DEV_NOT_FOUND)->id);
  err_free(e);
  e = use_by_op(3, SYS_DEVICE_COUNT);
  TEST_ASSERT_EQUAL_UINT8(SYS_DEVICE_COUNT,
                          ERR_DATA(unwrap(e, 3, OWN_TDEV_OP_USE, CMD_DIR_WRITE), ERR_DEV_NOT_FOUND)->id);
  err_free(e);
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_REMOVE)); /* no use was kept */
}

void test_a_use_back_to_a_device_that_uses_this_one_is_a_cycle(void) {
  mk(4);
  TEST_ASSERT_NULL(create_tdev(3, tcfg(0, 4, NONE, NONE)));

  err_h e = use_by_op(4, 3);

  const err_h cause = unwrap(e, 4, OWN_TDEV_OP_USE, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_CYCLE, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT8(4, ERR_DATA(cause, ERR_DEV_CYCLE)->id);
  TEST_ASSERT_EQUAL_UINT8(3, ERR_DATA(cause, ERR_DEV_CYCLE)->dep);
  err_free(e);
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_NULL(op_write(4, CONTRACT_SYS_DEVICE_OP_REMOVE)); /* the refused use was not kept */
}

void test_a_cycle_through_other_devices_is_refused_too(void) {
  mk(5);
  mk(7);
  TEST_ASSERT_NULL(create_tdev(4, tcfg(0, 5, NONE, NONE)));
  TEST_ASSERT_NULL(use_by_op(4, 7));                         /* 4 uses 5 and 7 */
  TEST_ASSERT_NULL(create_tdev(3, tcfg(0, 4, NONE, NONE)));  /* 3 uses 4 */

  assert_call_err(ERR_DEV_CYCLE, use_by_op(7, 3), 7, OWN_TDEV_OP_USE, CMD_DIR_WRITE);
  assert_call_err(ERR_DEV_CYCLE, use_by_op(5, 3), 5, OWN_TDEV_OP_USE, CMD_DIR_WRITE);
  TEST_ASSERT_NULL(use_by_op(5, 7)); /* not a cycle: 7 uses nothing */
}

void test_a_use_of_a_device_once_it_was_removed_fails(void) {
  mk(4);
  mk(3);
  TEST_ASSERT_NULL(op_write(4, CONTRACT_SYS_DEVICE_OP_REMOVE));

  assert_call_err(ERR_DEV_NOT_FOUND, use_by_op(3, 4), 3, OWN_TDEV_OP_USE, CMD_DIR_WRITE);
}

void test_removing_a_user_frees_every_device_it_used(void) {
  mk(4);
  mk(5);
  TEST_ASSERT_NULL(create_tdev(3, tcfg(0, 4, 5, NONE)));

  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_REMOVE));

  TEST_ASSERT_NULL(op_write(4, CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_NULL(op_write(5, CONTRACT_SYS_DEVICE_OP_REMOVE));
}

void test_a_cycle_through_device_0_is_refused(void) {
  mk(5);
  TEST_ASSERT_NULL(create_tdev(0, tcfg(0, 5, NONE, NONE)));
  TEST_ASSERT_NULL(create_tdev(3, tcfg(0, 0, NONE, NONE))); /* 3 uses 0 uses 5 */

  assert_call_err(ERR_DEV_CYCLE, use_by_op(5, 3), 5, OWN_TDEV_OP_USE, CMD_DIR_WRITE);
}

void test_a_device_that_uses_devices_0_and_1_is_walked_and_removed_whole(void) {
  mk(0);
  mk(1);
  mk(9);
  TEST_ASSERT_NULL(create_tdev(3, tcfg(0, 0, 1, NONE)));

  TEST_ASSERT_NULL(use_by_op(9, 3)); /* walks 3's uses: 0 and 1 */
  TEST_ASSERT_NULL(op_write(9, CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_REMOVE));

  TEST_ASSERT_NULL(op_write(0, CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_NULL(op_write(1, CONTRACT_SYS_DEVICE_OP_REMOVE));
}

void test_a_new_device_under_an_id_uses_nothing_of_the_one_before(void) {
  mk(4);
  TEST_ASSERT_NULL(create_tdev(3, tcfg(0, 4, NONE, NONE)));
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_REMOVE));
  mk(3);

  TEST_ASSERT_NULL(use_by_op(4, 3)); /* no cycle: the new 3 does not use 4 */
}

void test_a_use_without_the_lock_of_the_user_is_refused(void) {
  mk(3);
  mk(4);

  err_h e = sys_device_use(3, 4);

  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_NOT_LOCKED, err_tag(e));
  TEST_ASSERT_EQUAL_UINT8(3, ERR_DATA(e, ERR_DEV_NOT_LOCKED)->id);
  err_free(e);
  e = sys_device_use(SYS_DEVICE_COUNT, 4);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_BAD_ID, err_tag(e));
  err_free(e);
  TEST_ASSERT_NULL(op_write(4, CONTRACT_SYS_DEVICE_OP_REMOVE));
}

void test_require_op_takes_a_device_that_has_the_op_on_that_side(void) {
  mk(4);

  TEST_ASSERT_NULL(create_tdev(3, tcfg(0, NONE, 4, NONE)));

  assert_call_err(ERR_DEV_IN_USE, op_write(4, CONTRACT_SYS_DEVICE_OP_REMOVE), 4, CONTRACT_SYS_DEVICE_OP_REMOVE,
                  CMD_DIR_WRITE);
}

void test_require_op_of_a_device_without_that_side_fails_create_and_keeps_no_use(void) {
  mk_plain(4, 0); /* LEVEL has the read side only */

  err_h e = create_tdev(3, tcfg(0, NONE, 4, NONE));

  const err_h install = unwrap(e, 3, CONTRACT_SYS_DEVICE_OP_CREATE, CMD_DIR_WRITE);
  const err_h cause = err_cause(install);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_UNKNOWN_OP, err_tag(cause));
  TEST_ASSERT_EQUAL_HEX16(TC_OP_LEVEL, ERR_DATA(cause, ERR_DEV_UNKNOWN_OP)->op);
  err_free(e);
  TEST_ASSERT_NULL(op_write(4, CONTRACT_SYS_DEVICE_OP_REMOVE));
}

void test_require_op_of_a_device_that_is_not_there_fails_create(void) {
  err_h e = create_tdev(3, tcfg(0, NONE, 4, NONE));

  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_NOT_FOUND,
                          err_tag(err_cause(unwrap(e, 3, CONTRACT_SYS_DEVICE_OP_CREATE, CMD_DIR_WRITE))));
  err_free(e);
}

void test_a_use_of_a_remote_device_is_allowed_and_told_of(void) {
  TEST_ASSERT_NULL(create_remote(4, TDEV_TYPE_ID, 2, 7, SYS_DEVICE_REMOTE_WIRED));

  TEST_ASSERT_NULL(create_tdev(3, tcfg(0, 4, NONE, NONE)));

  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_REMOTE_DEP, err_tag(host_report(0)));
  TEST_ASSERT_EQUAL_UINT8(3, HOST_REPORT_DATA(0, ERR_DEV_REMOTE_DEP)->id);
  TEST_ASSERT_EQUAL_UINT8(4, HOST_REPORT_DATA(0, ERR_DEV_REMOTE_DEP)->dep);
  assert_call_err(ERR_DEV_IN_USE, op_write(4, CONTRACT_SYS_DEVICE_OP_REMOVE), 4, CONTRACT_SYS_DEVICE_OP_REMOVE,
                  CMD_DIR_WRITE);
}

void test_a_use_of_a_local_device_tells_nothing(void) {
  mk(4);

  TEST_ASSERT_NULL(create_tdev(3, tcfg(0, 4, NONE, NONE)));

  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}
