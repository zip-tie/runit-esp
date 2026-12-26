/**
 * @file test_slots.c
 * @brief The device table (sys_device_slots_internal.h): an ID past the table, a driver's call without the slot's
 *        lock, a second CREATE, the calls in flight and the resources' list.
 */
#include "devtest.h"
#include "sys_device_registry_internal.h"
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

void test_the_first_step_of_every_change_refuses_an_id_past_the_table(void) {
  const uint8_t past = SYS_DEVICE_COUNT;
  sys_device_res_t res = {.release = never};

  assert_slot_err(ERR_DEV_BAD_ID, past, sys_device_slot_open(past));
  assert_slot_err(ERR_DEV_BAD_ID, past, sys_device_slot_lock(past, TC_OP_LEVEL));
  TEST_ASSERT_FALSE(sys_device_slot_try_lock(past, TC_OP_LEVEL));
  assert_slot_err(ERR_DEV_BAD_ID, past, sys_device_slot_res_push(past, &res));
  assert_slot_err(ERR_DEV_BAD_ID, past, sys_device_slot_use(past, 3));
}

void test_every_getter_answers_nothing_past_the_table(void) {
  for (uint32_t id = SYS_DEVICE_COUNT; id <= NONE; id += NONE - SYS_DEVICE_COUNT) {
    TEST_ASSERT_FALSE(sys_device_slot_is_installed((uint8_t)id));
    TEST_ASSERT_FALSE(sys_device_slot_is_suspended((uint8_t)id));
    TEST_ASSERT_FALSE(sys_device_slot_is_system((uint8_t)id));
    TEST_ASSERT_FALSE(sys_device_slot_is_kept((uint8_t)id));
    const sys_device_slot_view_t none = sys_device_slot_view((uint8_t)id);
    TEST_ASSERT_NULL(none.type);
    TEST_ASSERT_NULL(none.instance);
    TEST_ASSERT_FALSE(none.suspended);
    TEST_ASSERT_FALSE(none.remote);
    TEST_ASSERT_EQUAL_UINT8(0, sys_device_slot_gen((uint8_t)id));
    TEST_ASSERT_EQUAL_HEX64(0, sys_device_slot_used_by((uint8_t)id));
  }
}

void test_the_view_of_a_slot_follows_its_device(void) {
  TEST_ASSERT_NULL(sys_device_slot_view(3).type);
  mk(3);
  const sys_device_slot_view_t made = sys_device_slot_view(3);
  TEST_ASSERT_EQUAL_PTR(sys_device_type_find(TDEV_TYPE_ID), made.type);
  TEST_ASSERT_NOT_NULL(made.instance);
  TEST_ASSERT_FALSE(made.suspended);
  TEST_ASSERT_FALSE(made.remote);
  TEST_ASSERT_NULL(sys_device_write(3, CONTRACT_SYS_DEVICE_OP_SUSPEND, NULL, 0));
  TEST_ASSERT_TRUE(sys_device_slot_view(3).suspended);
  TEST_ASSERT_NULL(sys_device_write(3, CONTRACT_SYS_DEVICE_OP_REMOVE, NULL, 0));
  const sys_device_slot_view_t gone = sys_device_slot_view(3);
  TEST_ASSERT_NULL(gone.type);
  TEST_ASSERT_NULL(gone.instance);
  TEST_ASSERT_FALSE(gone.suspended);
}

void test_a_driver_without_the_slots_lock_adds_no_resource_and_no_use(void) {
  mk(3);
  mk(4);
  sys_device_res_t res = {.release = never};

  assert_slot_err(ERR_DEV_NOT_LOCKED, 3, sys_device_slot_res_push(3, &res));
  assert_slot_err(ERR_DEV_NOT_LOCKED, 3, sys_device_slot_use(3, 4));

  TEST_ASSERT_NULL(op_write(4, CONTRACT_SYS_DEVICE_OP_REMOVE)); /* 3 does not use it */
}

void test_a_slot_with_a_device_refuses_a_second_create(void) {
  mk(3);
  const uint8_t gen = sys_device_gen(3);
  TEST_ASSERT_NULL(sys_device_slot_lock(3, CONTRACT_SYS_DEVICE_OP_CREATE));

  assert_slot_err(ERR_DEV_ID_TAKEN, 3, sys_device_slot_begin_create(3));

  sys_device_slot_unlock(3);
  TEST_ASSERT_EQUAL_UINT8(gen, sys_device_gen(3));
}

/** @brief The IDs these tests use only here: the locks of the others may be there from an earlier test. */
#define FRESH_LOCK   40u
#define FRESH_CREATE 41u
#define FRESH_NO_MEM 42u

void test_an_id_that_had_no_device_has_no_lock_and_a_call_to_it_makes_none(void) {
  const size_t before = host_heap_in_use(0);

  assert_slot_err(ERR_DEV_NOT_FOUND, FRESH_LOCK, sys_device_slot_lock(FRESH_LOCK, TC_OP_LEVEL));
  TEST_ASSERT_FALSE(sys_device_slot_try_lock(FRESH_LOCK, TC_OP_LEVEL));
  sys_device_res_t res = {.release = never};
  assert_slot_err(ERR_DEV_NOT_LOCKED, FRESH_LOCK, sys_device_slot_res_push(FRESH_LOCK, &res));
  TEST_ASSERT_FALSE(sys_device_has_op(FRESH_LOCK, CMD_DIR_WRITE, TC_OP_LEVEL));
  assert_call_err(ERR_DEV_NOT_FOUND, op_write(FRESH_LOCK, CONTRACT_SYS_DEVICE_OP_REMOVE), FRESH_LOCK,
                  CONTRACT_SYS_DEVICE_OP_REMOVE, CMD_DIR_WRITE);
  TEST_ASSERT_NULL(sys_device_deliver(FRESH_LOCK, 1, TC_OP_ALWAYS, NULL, 0)); /* as to a device that is gone */

  TEST_ASSERT_EQUAL_size_t(before, host_heap_in_use(0));
}

void test_the_first_create_makes_the_lock_and_it_stays_for_the_next_device(void) {
  const size_t before = host_heap_in_use(0);
  mk(FRESH_CREATE);
  TEST_ASSERT_NULL(op_write(FRESH_CREATE, CONTRACT_SYS_DEVICE_OP_REMOVE));
  host_idle();
  const size_t with_lock = host_heap_in_use(0);
  TEST_ASSERT_GREATER_THAN_size_t(before, with_lock);

  TEST_ASSERT_TRUE(sys_device_slot_try_lock(FRESH_CREATE, TC_OP_LEVEL)); /* no device, and its lock is there */
  sys_device_slot_unlock(FRESH_CREATE);
  mk(FRESH_CREATE);
  TEST_ASSERT_NULL(op_write(FRESH_CREATE, CONTRACT_SYS_DEVICE_OP_REMOVE));
  host_idle();
  TEST_ASSERT_EQUAL_size_t(with_lock, host_heap_in_use(0));
}

void test_a_slot_whose_lock_finds_no_memory_opens_the_next_time(void) {
  host_heap_fail_after(0);
  err_h e = sys_device_slot_open(FRESH_NO_MEM);
  host_heap_fail_after(-1);
  TEST_ASSERT_EQUAL_HEX32(ERR_NO_MEM, err_tag(e));
  err_free(e);
  assert_slot_err(ERR_DEV_NOT_FOUND, FRESH_NO_MEM, sys_device_slot_lock(FRESH_NO_MEM, TC_OP_LEVEL));

  TEST_ASSERT_NULL(sys_device_slot_open(FRESH_NO_MEM));
  TEST_ASSERT_NULL(sys_device_slot_open(FRESH_NO_MEM)); /* there already */
  TEST_ASSERT_NULL(sys_device_slot_lock(FRESH_NO_MEM, TC_OP_LEVEL));
  sys_device_slot_unlock(FRESH_NO_MEM);
}

void test_a_lock_taken_twice_by_its_holder_is_reentry_and_a_try_fails(void) {
  TEST_ASSERT_NULL(sys_device_slot_open(5));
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
  const uint64_t t0 = host_now_ms();
  TEST_ASSERT_NULL(op_write(3, CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_EQUAL_UINT64(t0, host_now_ms());
}

void test_the_resources_come_back_last_added_first_unlinked(void) {
  TEST_ASSERT_NULL(sys_device_slot_open(5));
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
