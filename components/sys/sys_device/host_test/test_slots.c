/**
 * @file test_slots.c
 * @brief The device table's own checks (sys_device_slots_internal.h): an ID past the table, a caller without the
 *        slot's lock, a slot in the wrong state, the calls in flight and the resources' list. The registry never gets
 *        past them; a change of the registry that did would meet them here.
 */
#include "devtest.h"
#include "sys_device_slots_internal.h"

void setUp(void) {
  dev_setup();
}

void tearDown(void) {
  dev_teardown();
}

static err_h never(void* arg) {
  (void)arg;
  return NULL;
}

/** @brief Asserts `e` is `tag` for `id` (a slot error's only field) and frees it. */
static void assert_slot_err(uint32_t tag, uint8_t id, err_h e) {
  TEST_ASSERT_EQUAL_HEX32(tag, err_tag(e));
  TEST_ASSERT_EQUAL_UINT8(id, ((const uint8_t*)err_data(e))[0]);
  err_free(e);
}

void test_every_setter_refuses_an_id_past_the_table(void) {
  const uint8_t past = SYS_DEVICE_COUNT;
  sys_device_res_t res = {.release = never};

  assert_slot_err(ERR_DEV_BAD_ID, past, sys_device_slot_lock(past, TC_OP_LEVEL));
  assert_slot_err(ERR_DEV_BAD_ID, past, sys_device_slot_begin_create(past));
  assert_slot_err(ERR_DEV_BAD_ID, past, sys_device_slot_install(past, NULL, NULL, 0, false));
  assert_slot_err(ERR_DEV_BAD_ID, past, sys_device_slot_uninstall(past));
  assert_slot_err(ERR_DEV_BAD_ID, past, sys_device_slot_set_suspended(past, true));
  assert_slot_err(ERR_DEV_BAD_ID, past, sys_device_slot_enter(past));
  assert_slot_err(ERR_DEV_BAD_ID, past, sys_device_slot_res_push(past, &res));
  assert_slot_err(ERR_DEV_BAD_ID, past, sys_device_slot_use(past, 3));
  uint64_t users = 99;
  TEST_ASSERT_FALSE(sys_device_slot_begin_remove(past, &users));
  TEST_ASSERT_EQUAL_HEX64(0, users);
  TEST_ASSERT_NULL(sys_device_slot_res_pop(past));
  TEST_ASSERT_FALSE(sys_device_slot_try_lock(past, TC_OP_LEVEL));
  sys_device_slot_unlock(past);
  sys_device_slot_leave(past);
  sys_device_slot_drain(past);
}

void test_every_getter_answers_nothing_past_the_table(void) {
  for (uint32_t id = SYS_DEVICE_COUNT; id <= NONE; id += NONE - SYS_DEVICE_COUNT) {
    TEST_ASSERT_FALSE(sys_device_slot_is_installed((uint8_t)id));
    TEST_ASSERT_FALSE(sys_device_slot_is_suspended((uint8_t)id));
    TEST_ASSERT_FALSE(sys_device_slot_is_system((uint8_t)id));
    TEST_ASSERT_FALSE(sys_device_slot_is_kept((uint8_t)id));
    TEST_ASSERT_FALSE(sys_device_slot_is_remote((uint8_t)id));
    TEST_ASSERT_NULL(sys_device_slot_type((uint8_t)id));
    TEST_ASSERT_NULL(sys_device_slot_instance((uint8_t)id));
    TEST_ASSERT_EQUAL_UINT8(0, sys_device_slot_gen((uint8_t)id));
    TEST_ASSERT_EQUAL_HEX64(0, sys_device_slot_used_by((uint8_t)id));
  }
}

void test_every_setter_refuses_a_caller_without_the_slots_lock(void) {
  mk(3);
  mk(4);
  sys_device_res_t res = {.release = never};

  assert_slot_err(ERR_DEV_NOT_LOCKED, 5, sys_device_slot_begin_create(5));
  assert_slot_err(ERR_DEV_NOT_LOCKED, 5, sys_device_slot_install(5, NULL, NULL, 0, false));
  assert_slot_err(ERR_DEV_NOT_LOCKED, 3, sys_device_slot_uninstall(3));
  assert_slot_err(ERR_DEV_NOT_LOCKED, 3, sys_device_slot_set_suspended(3, true));
  assert_slot_err(ERR_DEV_NOT_LOCKED, 3, sys_device_slot_enter(3));
  assert_slot_err(ERR_DEV_NOT_LOCKED, 3, sys_device_slot_res_push(3, &res));
  assert_slot_err(ERR_DEV_NOT_LOCKED, 3, sys_device_slot_use(3, 4));
  uint64_t users = 99;
  TEST_ASSERT_FALSE(sys_device_slot_begin_remove(3, &users));
  TEST_ASSERT_EQUAL_HEX64(0, users);
  TEST_ASSERT_NULL(sys_device_slot_res_pop(3));

  TEST_ASSERT_TRUE(sys_device_slot_is_installed(3)); /* none of them changed it */
  TEST_ASSERT_FALSE(sys_device_slot_is_suspended(3));
  TEST_ASSERT_FALSE(sys_device_slot_is_installed(5));
  TEST_ASSERT_NULL(op_write(4, CONTRACT_SYS_DEVICE_OP_REMOVE)); /* 3 does not use it */
}

void test_a_slot_with_a_device_refuses_a_second_create(void) {
  mk(3);
  const uint8_t gen = sys_device_gen(3);
  TEST_ASSERT_NULL(sys_device_slot_lock(3, CONTRACT_SYS_DEVICE_OP_CREATE));

  assert_slot_err(ERR_DEV_ID_TAKEN, 3, sys_device_slot_begin_create(3));
  assert_slot_err(ERR_DEV_ID_TAKEN, 3, sys_device_slot_install(3, NULL, NULL, SYS_DEVICE_CREATE_SYSTEM, false));

  sys_device_slot_unlock(3);
  TEST_ASSERT_EQUAL_UINT8(gen, sys_device_gen(3));
  TEST_ASSERT_FALSE(sys_device_slot_is_system(3));
}

void test_a_free_slot_refuses_what_needs_a_device(void) {
  TEST_ASSERT_NULL(sys_device_slot_lock(5, TC_OP_LEVEL));
  uint64_t users = 99;

  assert_slot_err(ERR_DEV_NOT_FOUND, 5, sys_device_slot_set_suspended(5, true));
  assert_slot_err(ERR_DEV_NOT_FOUND, 5, sys_device_slot_enter(5));
  TEST_ASSERT_FALSE(sys_device_slot_begin_remove(5, &users));
  TEST_ASSERT_EQUAL_HEX64(0, users);
  TEST_ASSERT_NULL(sys_device_slot_uninstall(5)); /* a free slot is left as it is */

  sys_device_slot_unlock(5);
  TEST_ASSERT_FALSE(sys_device_slot_is_installed(5));
}

void test_a_lock_taken_twice_by_its_holder_is_reentry_and_a_try_fails(void) {
  TEST_ASSERT_NULL(sys_device_slot_lock(5, TC_OP_LEVEL));

  assert_slot_err(ERR_DEV_REENTRY, 5, sys_device_slot_lock(5, TC_OP_LEVEL));
  TEST_ASSERT_FALSE(sys_device_slot_try_lock(5, TC_OP_LEVEL));

  sys_device_slot_unlock(5);
  TEST_ASSERT_TRUE(sys_device_slot_try_lock(5, TC_OP_LEVEL));
  sys_device_slot_unlock(5);
}

void test_a_device_counts_up_to_255_calls_in_flight(void) {
  mk(3);
  TEST_ASSERT_NULL(sys_device_slot_lock(3, TC_OP_SLOW));
  for (uint32_t i = 0; i < UINT8_MAX; i++) {
    TEST_ASSERT_NULL(sys_device_slot_enter(3));
  }

  err_h e = sys_device_slot_enter(3);

  TEST_ASSERT_EQUAL_HEX32(ERR_FULL, err_tag(e));
  TEST_ASSERT_EQUAL_UINT32(UINT8_MAX, ERR_DATA(e, ERR_FULL)->max);
  err_free(e);
  sys_device_slot_unlock(3);
  for (uint32_t i = 0; i < UINT8_MAX; i++) {
    sys_device_slot_leave(3);
  }
  sys_device_slot_leave(3); /* one more: the count stays 0 */
  const uint64_t t0 = host_now_ms();
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_EQUAL_UINT64(t0, host_now_ms());
}

void test_the_resources_come_back_last_added_first_unlinked(void) {
  TEST_ASSERT_NULL(sys_device_slot_lock(5, TC_OP_LEVEL));
  sys_device_res_t a = {.release = never}, b = {.release = never};
  TEST_ASSERT_NULL(sys_device_slot_res_push(5, &a));
  TEST_ASSERT_NULL(sys_device_slot_res_push(5, &b));

  TEST_ASSERT_EQUAL_PTR(&b, sys_device_slot_res_pop(5));
  TEST_ASSERT_NULL(b.next);
  TEST_ASSERT_EQUAL_PTR(&a, sys_device_slot_res_pop(5));
  TEST_ASSERT_NULL(sys_device_slot_res_pop(5));

  sys_device_slot_unlock(5);
}
