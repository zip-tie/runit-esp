/**
 * @file test_types.c
 * @brief Types that are not in the firmware (sys_device_types_add, _remove): found beside the firmware's, and gone only
 * when no device is of them.
 */
#include "devtest.h"
#include "host_err.h"

#define ADDED 0x7F70u

/** @brief A type that does nothing. */
static err_h nothing(void* ctx) {
  (void)ctx;
  return NULL;
}

static err_h make(uint8_t id, void* ctx, const void* cfg) {
  (void)id, (void)ctx, (void)cfg;
  return NULL;
}

static const sys_device_type_t k_type = {.create = make, .suspend = nothing, .resume = nothing};
static const sys_device_type_entry_t k_entries[] = {{ADDED, &k_type}, {ADDED + 1u, &k_type}};

void setUp(void) {
  dev_setup();
}

void tearDown(void) {
  dev_teardown();
  err_free(sys_device_types_remove(k_entries));
}

static err_h create_type(uint8_t id, uint16_t type) {
  const uint8_t args[] = {(uint8_t)type, (uint8_t)(type >> 8), 0};
  return sys_device_write(id, CONTRACT_SYS_DEVICE_OP_CREATE, args, sizeof(args));
}

void test_a_device_is_made_of_an_added_type(void) {
  TEST_ASSERT_NULL(sys_device_types_add(k_entries, sizeof(k_entries)));

  TEST_ASSERT_NULL(create_type(3, ADDED));

  TEST_ASSERT_EQUAL_HEX16(ADDED, info_of(3).type_id);
}

void test_a_type_is_unknown_before_it_is_added_and_after_it_is_removed(void) {
  TEST_ASSERT_ERR_HAS(ERR_DEV_TYPE_UNKNOWN, create_type(3, ADDED));
  TEST_ASSERT_NULL(sys_device_types_add(k_entries, sizeof(k_entries)));
  TEST_ASSERT_NULL(sys_device_types_remove(k_entries));

  TEST_ASSERT_ERR_HAS(ERR_DEV_TYPE_UNKNOWN, create_type(3, ADDED));
}

void test_types_stay_while_a_device_is_of_one(void) {
  TEST_ASSERT_NULL(sys_device_types_add(k_entries, sizeof(k_entries)));
  TEST_ASSERT_NULL(create_type(4, ADDED));

  err_h err = sys_device_types_remove(k_entries);

  TEST_ASSERT_NOT_NULL(err);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_TYPE_IN_USE, err_tag(err));
  TEST_ASSERT_EQUAL_UINT8(4, ERR_DATA(err, ERR_DEV_TYPE_IN_USE)->id);
  err_free(err);
  TEST_ASSERT_NULL(create_type(5, ADDED)); /* it is still there */
  TEST_ASSERT_NULL(op_write(4, CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_NULL(op_write(5, CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_NULL(sys_device_types_remove(k_entries));
}

void test_a_type_the_firmware_has_is_refused(void) {
  static const sys_device_type_entry_t k_taken[] = {{ADDED + 2u, &k_type}, {TDEV_TYPE_ID, &k_type}};

  TEST_ASSERT_ERR_IS(ERR_DEV_TYPE_TAKEN, sys_device_types_add(k_taken, sizeof(k_taken)));

  TEST_ASSERT_ERR_HAS(ERR_DEV_TYPE_UNKNOWN, create_type(3, ADDED + 2u)); /* nor the other one */
}

void test_one_type_twice_is_refused(void) {
  static const sys_device_type_entry_t k_twice[] = {{ADDED, &k_type}, {ADDED, &k_type}};

  TEST_ASSERT_ERR_IS(ERR_DEV_TYPE_TAKEN, sys_device_types_add(k_twice, sizeof(k_twice)));
}

void test_entries_that_are_not_whole_and_reserved_ids_are_refused(void) {
  static const sys_device_type_entry_t k_reserved = {SYS_DEVICE_TYPE_FIRST - 1u, &k_type};

  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_device_types_add(k_entries, sizeof(k_entries[0]) + 1u));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_device_types_add(k_entries, 0));
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_device_types_add(&k_reserved, sizeof(k_reserved)));
}

void test_a_registry_op_in_an_added_type_is_refused(void) {
  static const sys_device_op_t k_ops[] = {{.op = CONTRACT_SYS_DEVICE_OP_REMOVE}};
  static const sys_device_type_t k_bad = {.create = make, .suspend = nothing, .resume = nothing, .ops = k_ops, .op_count = 1};
  static const sys_device_type_entry_t k_entry = {ADDED, &k_bad};

  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_device_types_add(&k_entry, sizeof(k_entry)));
}

void test_types_that_were_not_added_are_not_removed(void) {
  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, sys_device_types_remove(k_entries));
}
