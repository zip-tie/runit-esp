/**
 * @file test_ops.c
 * @brief A provider's line and its own ops (sys_data_provider.c): a packet reaches the driver's `in` as it was sent;
 *        one sent after REMOVE is dropped; an own op runs the side its direction names, an op or a side the type does
 *        not have refused; and one call into a driver at a time: REMOVE and an own op wait for the `in` in flight.
 */
#include "provtest.h"

void setUp(void) {
  prov_setup();
  TEST_ASSERT_NULL(mk_a(5, 0));
}

void tearDown(void) {
  prov_teardown();
}

/** @brief Own op `op` of provider `id` in direction `dir` with `len` bytes of `args`, its answer into `ans`. */
static err_h own(uint8_t id, cmd_dir_e dir, uint16_t op, const uint8_t* args, uint32_t len, uint8_t* ans, uint32_t cap,
                 uint32_t* got) {
  cmd_out_t out = {.data = ans, .cap = cap, .len = 0};
  const err_h e = sys_data_provider_own_op(id, dir, op, (cmd_in_t){.data = args, .len = len}, &out);
  if (got != NULL) {
    *got = out.len;
  }
  return e;
}

static err_h own_write(uint8_t id, uint16_t op, uint8_t v) {
  return own(id, CMD_DIR_WRITE, op, &v, 1, NULL, 0, NULL);
}

/** @brief VAL of provider `id` as it reads. */
static uint8_t val_of(uint8_t id) {
  uint8_t v = 0xA5;
  uint32_t got = 0;
  TEST_ASSERT_NULL(own(id, CMD_DIR_READ, OP_VAL, NULL, 0, &v, 1, &got));
  TEST_ASSERT_EQUAL_UINT32(1, got);
  return v;
}

void test_a_packet_reaches_the_driver_as_sent(void) {
  const uint8_t pkt[] = {0x10, 0x20, 0x30, 0x40, 0x50};
  TEST_ASSERT_TRUE(send(5, CMD_SEND_NOWAIT, pkt, sizeof pkt));
  TEST_ASSERT_EQUAL_UINT32(1, tprov_seen[5].ins);
  TEST_ASSERT_EQUAL_HEX16(s_probe.id, tprov_seen[5].from);
  TEST_ASSERT_EQUAL_HEX8(CMD_SEND_NOWAIT, tprov_seen[5].flags);
  TEST_ASSERT_EQUAL_UINT32(sizeof pkt, tprov_seen[5].len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(pkt, tprov_seen[5].data, sizeof pkt);
  TEST_ASSERT_EQUAL_STRING("C5 c5 I5 i5 ", tprov_trace);
}

void test_a_packet_after_remove_is_dropped(void) {
  data_matrix_port_t* port = &tprov_seen[5].self->base.port;
  TEST_ASSERT_NULL(sys_data_provider_remove(5));
  tprov_trace[0] = '\0';
  port->in(port, s_probe.id, 0, (cmd_in_t){(const uint8_t*)"x", 1}, (cmd_in_t){0});  // a send whose targets were copied before the REMOVE
  TEST_ASSERT_EQUAL_STRING("", tprov_trace);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_seen[5].ins);
}

void test_own_op_runs_the_side_of_its_direction(void) {
  TEST_ASSERT_NULL(own_write(5, OP_SET, 7));
  TEST_ASSERT_EQUAL_UINT8(7, val_of(5));
  TEST_ASSERT_NULL(own_write(5, OP_VAL, 7));  // VAL's write keeps its arg + 1
  TEST_ASSERT_EQUAL_UINT8(8, val_of(5));
  uint8_t ans[4] = {0};
  uint32_t got = 0;
  TEST_ASSERT_TRUE(send(5, 0, (const uint8_t*)"ab", 2));
  TEST_ASSERT_TRUE(send(5, 0, (const uint8_t*)"c", 1));
  TEST_ASSERT_NULL(own(5, CMD_DIR_READ, OP_COUNT, NULL, 0, ans, sizeof ans, &got));
  TEST_ASSERT_EQUAL_UINT32(4, got);
  uint32_t n = 0;
  memcpy(&n, ans, sizeof n);
  TEST_ASSERT_EQUAL_UINT32(2, n);
}

void test_own_op_reaches_its_own_provider(void) {
  TEST_ASSERT_NULL(mk_a(6, 0));
  TEST_ASSERT_NULL(own_write(6, OP_SET, 3));
  TEST_ASSERT_NULL(own_write(5, OP_SET, 4));
  TEST_ASSERT_EQUAL_UINT8(4, val_of(5));
  TEST_ASSERT_EQUAL_UINT8(3, val_of(6));
}

void test_own_op_passes_the_driver_s_error_on(void) {
  err_h e = own_write(5, OP_SET, 0xEE);
  TEST_ASSERT_NOT_NULL(e);
  TEST_ASSERT_EQUAL_HEX32(ERR_T_LOW, err_tag(e));
  TEST_ASSERT_EQUAL_UINT8(5, ERR_DATA(e, ERR_T_LOW)->a);
  TEST_ASSERT_NULL(err_cause(e));
  err_free(e);
  assert_bad_len(2, 1, own(5, CMD_DIR_WRITE, OP_SET, (const uint8_t*)"ab", 2, NULL, 0, NULL));
}

void test_own_op_refuses_an_op_or_a_side_the_type_has_not(void) {
  uint8_t v = 0;
  tprov_trace[0] = '\0';
  assert_unknown_op(SYS_DATA_PROVIDER_OWN_OP(4), own(5, CMD_DIR_READ, SYS_DATA_PROVIDER_OWN_OP(4), NULL, 0, &v, 1,
                                                       NULL));
  assert_unknown_op(OP_COUNT, own_write(5, OP_COUNT, 1));                                  // read only
  assert_unknown_op(OP_SET, own(5, CMD_DIR_READ, OP_SET, NULL, 0, &v, 1, NULL));            // write only
  assert_unknown_op(OP_VAL, own(5, 2, OP_VAL, &v, 1, &v, 1, NULL));                         // no such direction
  TEST_ASSERT_EQUAL_STRING("", tprov_trace);
  TEST_ASSERT_NULL(mk_b(6));
  assert_unknown_op(OP_VAL, own(6, CMD_DIR_READ, OP_VAL, NULL, 0, &v, 1, NULL));            // TPB has no ops
}

void test_own_op_refuses_a_provider_that_is_not_there(void) {
  assert_prov_err(ERR_PROV_NOT_FOUND, 6, own_write(6, OP_SET, 1));
  TEST_ASSERT_NULL(sys_data_provider_remove(5));
  assert_prov_err(ERR_PROV_NOT_FOUND, 5, own_write(5, OP_SET, 1));
}

/* ---- a packet waiting on its line holds up nobody else ---------------------------------------------------------------------------- */

static const uint8_t k_pkt[] = {1, 2, 3};

static void send_task(void* arg) {
  (void)arg;
  (void)send(5, 0, k_pkt, sizeof k_pkt);
  vTaskDelete(NULL);
}

/** @brief Starts a task whose packet is in 5's `in`, waiting on its line for 20 ms. */
static void start_slow_send(void) {
  tprov_seen[5].hold_ms = 20;
  tprov_trace[0] = '\0';
  TaskHandle_t h = NULL;
  TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(send_task, "send", 4096, NULL, 5, &h));
  host_idle();
  TEST_ASSERT_EQUAL_STRING("I5 ", tprov_trace);
}

void test_remove_waits_for_the_in_in_flight(void) {
  start_slow_send();
  TEST_ASSERT_NULL(sys_data_provider_remove(5));
  TEST_ASSERT_EQUAL_STRING("I5 i5 X5 ", tprov_trace);
}

void test_an_own_op_does_not_wait_for_the_in_in_flight(void) {
  start_slow_send();
  TEST_ASSERT_NULL(own_write(5, OP_SET, 1));
  TEST_ASSERT_EQUAL_STRING("I5 O5 ", tprov_trace);
}

void test_a_nowait_packet_does_not_wait_for_a_sender_that_waits_for_room(void) {
  start_slow_send();
  tprov_seen[5].hold_ms = 0;
  const TickType_t start = xTaskGetTickCount();
  TEST_ASSERT_TRUE(send(5, CMD_SEND_NOWAIT, k_pkt, 1));
  TEST_ASSERT_EQUAL_UINT32(0, xTaskGetTickCount() - start);
  TEST_ASSERT_EQUAL_STRING("I5 I5 i5 ", tprov_trace);
}

void test_remove_waits_for_every_in_in_flight(void) {
  start_slow_send();
  host_ms(10);
  tprov_seen[5].hold_ms = 40;
  TaskHandle_t h = NULL;
  TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(send_task, "send2", 4096, NULL, 5, &h));
  host_idle();
  TEST_ASSERT_NULL(sys_data_provider_remove(5));
  TEST_ASSERT_EQUAL_STRING("I5 I5 i5 i5 X5 ", tprov_trace);
}

void test_another_provider_s_in_does_not_wait(void) {
  TEST_ASSERT_NULL(mk_a(6, 0));
  start_slow_send();
  TEST_ASSERT_TRUE(send(6, 0, k_pkt, 1));
  TEST_ASSERT_NULL(own_write(6, OP_SET, 1));
  TEST_ASSERT_EQUAL_STRING("I5 I6 i6 O6 ", tprov_trace);
  host_ms(30);
  TEST_ASSERT_EQUAL_STRING("I5 I6 i6 O6 i5 ", tprov_trace);
}
