/**
 * @file test_types.c
 * @brief Registering a driver type (sys_data_provider_type_register): a type with a function missing, an own op table
 *        missing or with an op that is not SYS_DATA_PROVIDER_OWN_OP, and one more type than
 *        CONFIG_SYS_DATA_PROVIDER_TYPES fail at boot; a type registered later is found by CREATE.
 */
#include "host_err.h"
#include "provtest.h"

void setUp(void) {
  prov_setup();
}

void tearDown(void) {
  prov_teardown();
}

static err_h t_create(sys_data_provider_t* p, const void* cfg) {
  (void)p, (void)cfg;
  return NULL;
}

static void t_remove(sys_data_provider_t* p) {
  (void)p;
}

static void t_in(data_matrix_port_t* self, data_matrix_port_id_t from, cmd_send_flag_e flags, cmd_in_t head,
                 cmd_in_t body) {
  (void)self, (void)from, (void)flags, (void)head, (void)body;
}

static err_h t_op(CMD_F_PARAMS) {
  (void)ctx, (void)in, (void)out;
  return NULL;
}

/** @brief A whole type of number `type` with a cfg of 1 byte. */
static sys_data_provider_type_t whole(sys_data_provider_type_e type) {
  return (sys_data_provider_type_t){.type = type, .cfg_size = 1, .create = t_create, .remove = t_remove, .in = t_in};
}

void test_a_type_without_a_function_fails(void) {
  HOST_EXPECT_FAIL("assert(", sys_data_provider_type_register(NULL));
  sys_data_provider_type_t t = whole(0xD1);
  t.create = NULL;
  HOST_EXPECT_FAIL("assert(", sys_data_provider_type_register(&t));
  t = whole(0xD1);
  t.remove = NULL;
  HOST_EXPECT_FAIL("assert(", sys_data_provider_type_register(&t));
  t = whole(0xD1);
  t.in = NULL;
  HOST_EXPECT_FAIL("assert(", sys_data_provider_type_register(&t));
  const uint8_t cfg = 0;
  TEST_ASSERT_ERR_ONLY(ERR_PROV_TYPE_UNKNOWN, sys_data_provider_create(5, 0xD1, false, &cfg, 1));  // none was kept
}

void test_an_own_op_table_must_be_there_and_own(void) {
  static sys_data_provider_type_t t;  // the registry keeps the pointer
  t = whole(0xD2);
  t.op_count = 1;
  HOST_EXPECT_FAIL("assert(type->op_count == 0 || type->ops != NULL)", sys_data_provider_type_register(&t));
  static const sys_data_provider_op_t ops[] = {
      {.op = SYS_DATA_PROVIDER_OWN_OP(1), .read = t_op},
      {.op = 0xFE02, .read = t_op},
  };
  static const sys_data_provider_op_t first_bad[] = {{.op = 0x2B01, .read = t_op}};
  t.ops = first_bad;
  HOST_EXPECT_FAIL("SYS_DATA_PROVIDER_OWN_OP", sys_data_provider_type_register(&t));
  t.ops = ops;
  t.op_count = 2;
  HOST_EXPECT_FAIL("SYS_DATA_PROVIDER_OWN_OP", sys_data_provider_type_register(&t));
  t.op_count = 1;  // the first row alone is own
  sys_data_provider_type_register(&t);
  const uint8_t cfg = 0;
  TEST_ASSERT_NULL(sys_data_provider_create(5, 0xD2, false, &cfg, 1));
  TEST_ASSERT_TRUE(listed(5));
}

void test_one_type_more_than_the_table_fails(void) {
  static sys_data_provider_type_t extra[CONFIG_SYS_DATA_PROVIDER_TYPES];
  // TPA, TPB and 0xD2 of the test before are registered
  const uint32_t n = CONFIG_SYS_DATA_PROVIDER_TYPES - 3;
  for (uint32_t i = 0; i < n; i++) {
    extra[i] = whole((uint8_t)(0xC0 + i));
    sys_data_provider_type_register(&extra[i]);
  }
  extra[n] = whole((uint8_t)(0xC0 + n));
  HOST_EXPECT_FAIL("more provider types than SYS_DATA_PROVIDER_TYPES", sys_data_provider_type_register(&extra[n]));
  const uint8_t cfg = 0;
  TEST_ASSERT_NULL(sys_data_provider_create(5, (uint8_t)(0xC0 + n - 1), false, &cfg, 1));  // the last one kept
  TEST_ASSERT_ERR_ONLY(ERR_PROV_TYPE_UNKNOWN, sys_data_provider_create(6, (uint8_t)(0xC0 + n), false, &cfg, 1));
}
