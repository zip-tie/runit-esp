/**
 * @file test_subscribe.c
 * @brief Host tests of sys_uart_port_subscribe (sys_uart_contract.c): argument checks, requiring SUBSCRIBE on the
 *        port, forwarding SUBSCRIBE op, rollback on port error, and automatic release on owner removal.
 */
#include "../../../sys_device/host_test/devtest.h"

#include "sys_uart_contract.h"

#define TUART_TYPE_ID 0x7F71u
#define TUSER_TYPE_ID 0x7F12u

extern uint32_t tuart_sub_calls;
extern uint16_t tuart_sub_ops[8];
extern bool tuart_sub_fail;

#define OWN_TUSER_OPERATIONS(X, P) \
  X(P, OP_RX, 0x00, cmd_none_t, sys_uart_rx_t, SYS_DEVICE_OP_ALWAYS | SYS_DEVICE_OP_LOCAL | SYS_DEVICE_OP_TAIL)
SYS_DEVICE_OWN_DECLARE(OWN_TUSER)
SYS_DEVICE_TYPE_DECLARE(TUSER, 0x7F12)

typedef struct __attribute__((packed)) {
  uint8_t port;
  uint16_t op;
  uint8_t null_sub;
} tuser_cfg_t;

typedef struct {
  sys_uart_port_t sub;
} tuser_t;

#define SYS_DEVICE_CTX tuser_t

OP_DECLARE_WRITE_TAIL(OWN_TUSER, OP_RX) {
  (void)c, (void)args, (void)tail, (void)tail_len;
  return NULL;
}

static err_h tuser_create(uint8_t id, tuser_t* c, const tuser_cfg_t* cfg) {
  return sys_uart_port_subscribe(id, cfg->null_sub ? NULL : &c->sub, cfg->port, cfg->op);
}

static err_h tuser_hook(tuser_t* c) {
  (void)c;
  return NULL;
}

static const sys_device_op_t k_tuser_ops[] = {
    OP_ENTRY_W(OWN_TUSER, OP_RX),
};

SYS_DEVICE_TYPE_DEFINE(TUSER, tuser_cfg_t, tuser_create, tuser_hook, tuser_hook, k_tuser_ops)

void setUp(void) {
  dev_setup();
  tuart_sub_calls = 0;
  memset(tuart_sub_ops, 0, sizeof tuart_sub_ops);
  tuart_sub_fail = false;
}

void tearDown(void) {
  dev_teardown();
}

static void assert_root(uint32_t want, err_h e) {
  TEST_ASSERT_NOT_NULL_MESSAGE(e, "expected error");
  TEST_ASSERT_EQUAL_HEX32(want, err_root_tag(e));
  err_free(e);
}

void test_subscribe_validates_args_and_requires_port_op(void) {
  TEST_ASSERT_NULL(create_raw(1, TUART_TYPE_ID, 0, NULL, 0));
  mk(2);  // tdev has no CONTRACT_UART_OP_SUBSCRIBE

  const tuser_cfg_t null_sub = {.port = 1, .op = OWN_TUSER_OP_RX, .null_sub = 1};
  assert_root(ERR_BAD_ARG, create_raw(3, TUSER_TYPE_ID, 0, &null_sub, sizeof null_sub));

  const tuser_cfg_t zero_op = {.port = 1, .op = 0};
  assert_root(ERR_BAD_ARG, create_raw(3, TUSER_TYPE_ID, 0, &zero_op, sizeof zero_op));

  const tuser_cfg_t wrong_port = {.port = 2, .op = OWN_TUSER_OP_RX};
  assert_root(ERR_DEV_UNKNOWN_OP, create_raw(3, TUSER_TYPE_ID, 0, &wrong_port, sizeof wrong_port));

  TEST_ASSERT_EQUAL_UINT32(0, tuart_sub_calls);
}

void test_subscribe_failed_port_does_not_release_and_success_releases_on_remove(void) {
  TEST_ASSERT_NULL(create_raw(1, TUART_TYPE_ID, 0, NULL, 0));
  const tuser_cfg_t cfg = {.port = 1, .op = OWN_TUSER_OP_RX};

  /* Port refuses SUBSCRIBE -> rollback release sees subscribed==0 and skips unsubscribe. */
  tuart_sub_fail = true;
  err_h e = create_raw(3, TUSER_TYPE_ID, 0, &cfg, sizeof cfg);
  TEST_ASSERT_NOT_NULL(e);
  TEST_ASSERT_EQUAL_HEX32(ERR_UART_IN_USE, err_root_tag(e));
  err_free(e);
  TEST_ASSERT_EQUAL_UINT32(1, tuart_sub_calls);
  TEST_ASSERT_EQUAL_HEX16(OWN_TUSER_OP_RX, tuart_sub_ops[0]);

  /* Success subscribes with OWN_TUSER_OP_RX; removing owner unsubscribes with op 0. */
  tuart_sub_fail = false;
  tuart_sub_calls = 0;
  TEST_ASSERT_NULL(create_raw(3, TUSER_TYPE_ID, 0, &cfg, sizeof cfg));
  TEST_ASSERT_EQUAL_UINT32(1, tuart_sub_calls);
  TEST_ASSERT_EQUAL_HEX16(OWN_TUSER_OP_RX, tuart_sub_ops[0]);

  TEST_ASSERT_NULL(sys_device_write(3, CONTRACT_SYS_DEVICE_OP_REMOVE, NULL, 0));
  TEST_ASSERT_EQUAL_UINT32(2, tuart_sub_calls);
  TEST_ASSERT_EQUAL_HEX16(0, tuart_sub_ops[1]);
}
