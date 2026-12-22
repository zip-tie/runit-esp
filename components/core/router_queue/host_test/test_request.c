/**
 * @file test_request.c
 * @brief This board's calls (router_queue.md "a call to another board"): the request out of the router's port, its
 *        seq, its end by its answer, its timeout, its link going down or the waiter giving up, exactly once; the
 *        refusals; the remote chain; router_request_wait.
 */
#include "host_err.h"
#include "rqtest.h"

extern TaskHandle_t board_timer_task_h;

void setUp(void) {
  rq_setup();
}

void tearDown(void) {
  rq_teardown();
}

static const uint8_t k_req[] = {QT_KEY, CMD_DIR_READ, 0x01, 0x05};

/** @brief Makes a call of k_req to `to` with the done callback; the test fails when it is refused. */
static void call(data_matrix_port_id_t to, uint32_t timeout_ms) {
  TEST_ASSERT_NULL(router_request(to, (cmd_in_t){k_req, sizeof k_req}, 0, timeout_ms, done, &s_done));
}

/** @brief The seq of the last request probe `p` got. */
static uint16_t seq_of(const probe_t* p) {
  return (uint16_t)(p->data[3] | (p->data[4] << 8));
}

/** @brief Sends an answer to seq out of probe `p` to the router's port: OK with `body`, or ERROR with it as the record. */
static void answer(probe_t* p, uint16_t seq, bool error, uint8_t board, const uint8_t* body, uint32_t len) {
  uint8_t frame[CMD_FRAME_MAX] = {HDR(CMD_TYPE(CMD_ANSWER) | (error ? CMD_TYPE_STATUS : 0u), board, QT_KEY, seq)};
  memcpy(frame + CMD_HEAD, body, len);
  to_router(p, frame, CMD_HEAD + len);
}

/** @brief Writes the record of another board's chain FULL{3} under ROUTER_KEY{0xF0}. @return Its bytes. */
static uint32_t remote_record(uint8_t* buf, uint32_t cap) {
  static const uint8_t rreq[] = {QT_KEY, CMD_DIR_READ, 0x02};
  const cmd_req_t rcmd = {.req = rreq, .req_len = sizeof rreq, .seq = 0x33, .src = 0x01};
  err_h chain = ERR_WRAP(ERR_NEW(ERR_FULL, .max = 3), ERR_ROUTER_KEY, .key = QT_KEY);
  const uint32_t n = err_record_cmd(&rcmd, chain, buf, cap);
  err_free(chain);
  return n;
}

/** @brief Probe A's input that answers every request at once, OK with 0x5A: before router_request returns. */
static void answer_at_once(probe_t* p) {
  static const uint8_t body[] = {0x5A};
  p->then = NULL;
  answer(p, seq_of(p), false, 0x02, body, sizeof body);
}

/* ---- the request ------------------------------------------------------------------------------------------------ */

void test_request_goes_out_of_the_routers_port_to_the_port_named_nowait(void) {
  call(0x8101, 100);

  TEST_ASSERT_EQUAL_UINT32(1, s_a.frames);
  TEST_ASSERT_EQUAL_UINT32(0, s_b.frames + s_c.frames);
  TEST_ASSERT_EQUAL_HEX16(ROUTER_PORT, s_a.from);
  TEST_ASSERT_EQUAL_HEX8(CMD_SEND_NOWAIT, s_a.flags);
  const uint16_t seq = seq_of(&s_a);
  const uint8_t want[] = {HDR(CMD_TYPE(CMD_REQUEST), CMD_SRC_NONE, QT_KEY, seq), CMD_DIR_READ, 0x01, 0x05};
  TEST_ASSERT_EQUAL_UINT32(sizeof want, s_a.len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, s_a.data, sizeof want);
  TEST_ASSERT_EQUAL_UINT32(0, s_done.calls);
}

void test_request_each_call_has_the_next_seq(void) {
  call(0x8101, 100);
  const uint16_t first = seq_of(&s_a);
  call(0x8101, 100);

  TEST_ASSERT_EQUAL_UINT16((uint16_t)(first + 1u), seq_of(&s_a));
}

void test_request_urgent_is_urgent_on_the_way_and_in_its_type_and_noreply_is_not_sent(void) {
  TEST_ASSERT_NULL(router_request(0x8101, (cmd_in_t){k_req, sizeof k_req}, ROUTER_FLAG_URGENT | ROUTER_FLAG_NOREPLY,
                                  100, done, NULL));

  TEST_ASSERT_EQUAL_HEX8(CMD_SEND_NOWAIT | CMD_SEND_URGENT, s_a.flags);
  TEST_ASSERT_EQUAL_HEX8(CMD_TYPE(CMD_REQUEST) | ROUTER_FLAG_URGENT, s_a.data[0]);
}

void test_request_of_a_whole_frame_goes_and_out_of_bounds_is_bad_arg(void) {
  static uint8_t req[CMD_DATA_MAX + 2] = {QT_KEY, CMD_DIR_READ};

  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, router_request(0x8101, (cmd_in_t){NULL, 4}, 0, 100, done, NULL));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, router_request(0x8101, (cmd_in_t){req, 1}, 0, 100, done, NULL));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, router_request(0x8101, (cmd_in_t){req, CMD_DATA_MAX + 2}, 0, 100, done, NULL));
  TEST_ASSERT_EQUAL_UINT32(0, s_a.frames);

  TEST_ASSERT_NULL(router_request(0x8101, (cmd_in_t){req, 2}, 0, 100, done, NULL));
  TEST_ASSERT_EQUAL_UINT32(CMD_HEAD + 1u, s_a.len);
  TEST_ASSERT_NULL(router_request(0x8101, (cmd_in_t){req, CMD_DATA_MAX + 1}, 0, 100, done, NULL));
  TEST_ASSERT_EQUAL_UINT32(CMD_FRAME_MAX, s_a.len);
  TEST_ASSERT_EQUAL_UINT32(0, s_done.calls);
}

/* ---- the answer ------------------------------------------------------------------------------------------------- */

void test_request_ok_answer_ends_the_call_once_with_its_data(void) {
  static const uint8_t body[] = {0xAA, 0xBB};
  call(0x8101, 100);
  const uint16_t seq = seq_of(&s_a);

  answer(&s_a, seq, false, 0x02, body, sizeof body);

  TEST_ASSERT_EQUAL_UINT32(1, s_done.calls); /* on the task that brought it */
  TEST_ASSERT_EQUAL_PTR(&s_done, s_done.ctx);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, s_done.status);
  TEST_ASSERT_EQUAL_UINT32(sizeof body, s_done.len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(body, s_done.data, sizeof body);
  TEST_ASSERT_EQUAL_UINT16(seq, s_done.cmd.seq);
  TEST_ASSERT_EQUAL_HEX8(CMD_SRC_SELF, s_done.cmd.src);
  TEST_ASSERT_EQUAL_UINT32(sizeof k_req, s_done.cmd.req_len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(k_req, s_done.req, sizeof k_req);

  answer(&s_a, seq, false, 0x02, body, sizeof body); /* again: the call ended */
  host_ms(200);                                      /* no timeout either */
  TEST_ASSERT_EQUAL_UINT32(1, s_done.calls);
}

void test_request_answer_from_another_port_or_to_another_seq_ends_nothing(void) {
  static const uint8_t body[] = {0x01};
  call(0x8101, 100);
  const uint16_t seq = seq_of(&s_a);

  answer(&s_b, seq, false, 0x02, body, sizeof body);
  answer(&s_a, (uint16_t)(seq + 1u), false, 0x02, body, sizeof body);
  answer(&s_a, (uint16_t)(seq - 1u), false, 0x02, body, sizeof body);
  TEST_ASSERT_EQUAL_UINT32(0, s_done.calls);

  answer(&s_a, seq, false, 0x02, body, sizeof body);
  TEST_ASSERT_EQUAL_UINT32(1, s_done.calls);
}

void test_request_answers_end_their_own_calls_whatever_their_order(void) {
  static const uint8_t one[] = {0x01};
  static const uint8_t two[] = {0x02};
  call(0x8101, 100);
  const uint16_t first = seq_of(&s_a);
  call(0x8101, 100);
  const uint16_t second = seq_of(&s_a);

  answer(&s_a, second, false, 0x02, two, sizeof two);
  TEST_ASSERT_EQUAL_UINT16(second, s_done.cmd.seq);
  TEST_ASSERT_EQUAL_HEX8(0x02, s_done.data[0]);
  answer(&s_a, first, false, 0x02, one, sizeof one);
  TEST_ASSERT_EQUAL_UINT16(first, s_done.cmd.seq);
  TEST_ASSERT_EQUAL_HEX8(0x01, s_done.data[0]);
  TEST_ASSERT_EQUAL_UINT32(2, s_done.calls);
}

void test_request_answer_before_the_send_returns_ends_the_call(void) {
  s_a.then = answer_at_once;

  call(0x8101, 100);

  TEST_ASSERT_EQUAL_UINT32(1, s_done.calls);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, s_done.status);
  TEST_ASSERT_EQUAL_HEX8(0x5A, s_done.data[0]);
  host_ms(200);
  TEST_ASSERT_EQUAL_UINT32(1, s_done.calls);
}

void test_request_error_answer_is_the_remote_chain_under_remote_in_this_boards_record(void) {
  uint8_t record[ERR_RECORD_MAX];
  const uint32_t n = remote_record(record, sizeof record);
  call(0x8101, 100);
  const uint16_t seq = seq_of(&s_a);

  answer(&s_a, seq, true, 0x09, record, n);

  TEST_ASSERT_EQUAL_UINT32(1, s_done.calls);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, s_done.status);
  assert_record_cmd(s_done.data, s_done.len, CMD_SRC_SELF, seq, 0, k_req, sizeof k_req);
  err_h chain = NULL;
  TEST_ASSERT_NULL(err_record_parse(s_done.data, s_done.len, &chain));
  TEST_ASSERT_EQUAL_HEX32(ERR_REMOTE, err_tag(chain));
  TEST_ASSERT_EQUAL_HEX8(0x09, ERR_DATA(chain, ERR_REMOTE)->board);
  TEST_ASSERT_EQUAL_UINT16(seq, ERR_DATA(chain, ERR_REMOTE)->seq);
  err_free(chain);
  assert_record_chain(s_done.data, s_done.len, 3, ERR_REMOTE, ERR_ROUTER_KEY, ERR_FULL);
}

void test_request_callback_with_no_one_wanting_the_answer_frees_its_slot(void) {
  static const uint8_t body[] = {0x01};
  for (uint32_t i = 0; i + 1u < CONFIG_ROUTER_CALLS; i++) {
    call(0x8201, 1000);
  }
  TEST_ASSERT_NULL(router_request(0x8101, (cmd_in_t){k_req, sizeof k_req}, 0, 1000, NULL, NULL));

  answer(&s_a, seq_of(&s_a), false, 0x02, body, sizeof body);

  TEST_ASSERT_EQUAL_UINT32(0, s_done.calls);
  call(0x8101, 1000); /* its slot is free */
  TEST_ASSERT_ERR_ONLY(ERR_FULL, router_request(0x8101, (cmd_in_t){k_req, sizeof k_req}, 0, 1000, done, NULL));
}

void test_request_callback_that_fails_is_reported(void) {
  static const uint8_t body[] = {0x01};
  call(0x8101, 100);
  s_done.give_back = ERR_NEW(ERR_FULL, .max = 5);

  answer(&s_a, seq_of(&s_a), false, 0x02, body, sizeof body);

  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_HEX32(ERR_FULL, err_tag(host_report(0)));
  TEST_ASSERT_NULL(host_report_cmd(0));
}

void test_request_keeps_the_first_bytes_of_a_long_request_for_its_callback(void) {
  uint8_t req[CONFIG_ERRORS_RECORD_REQ_MAX + 9] = {QT_KEY, CMD_DIR_READ};
  for (uint32_t i = 2; i < sizeof req; i++) {
    req[i] = (uint8_t)(i * 5u);
  }
  TEST_ASSERT_NULL(router_request(0x8101, (cmd_in_t){req, sizeof req}, 0, 100, done, NULL));

  router_request_fail_to(0x8101);

  TEST_ASSERT_EQUAL_UINT32(CONFIG_ERRORS_RECORD_REQ_MAX, s_done.cmd.req_len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(req, s_done.req, CONFIG_ERRORS_RECORD_REQ_MAX);
  TEST_ASSERT_EQUAL_UINT32(sizeof req + CMD_HEAD - 1u, s_a.len); /* the whole request went out */
}

/* ---- the timeout ------------------------------------------------------------------------------------------------ */

void test_request_with_no_answer_ends_at_its_timeout_with_call_timeout_on_the_timers_task(void) {
  static const uint8_t body[] = {0x01};
  call(0x8101, 100);
  const uint16_t seq = seq_of(&s_a);

  host_ms(99);
  TEST_ASSERT_EQUAL_UINT32(0, s_done.calls);
  host_ms(BOARD_TIMER_STEP_MS);

  TEST_ASSERT_EQUAL_UINT32(1, s_done.calls);
  TEST_ASSERT_EQUAL_PTR(board_timer_task_h, s_done.task);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, s_done.status);
  err_h chain = NULL;
  TEST_ASSERT_NULL(err_record_parse(s_done.data, s_done.len, &chain));
  TEST_ASSERT_EQUAL_HEX32(ERR_ROUTER_CALL_TIMEOUT, err_tag(chain));
  TEST_ASSERT_EQUAL_HEX16(0x8101, ERR_DATA(chain, ERR_ROUTER_CALL_TIMEOUT)->port);
  TEST_ASSERT_EQUAL_UINT16(seq, ERR_DATA(chain, ERR_ROUTER_CALL_TIMEOUT)->seq);
  TEST_ASSERT_NULL(err_cause(chain));
  err_free(chain);
  assert_record_cmd(s_done.data, s_done.len, CMD_SRC_SELF, seq, 0, k_req, sizeof k_req);

  answer(&s_a, seq, false, 0x02, body, sizeof body); /* late: dropped */
  TEST_ASSERT_EQUAL_UINT32(1, s_done.calls);
}

void test_request_timeout_of_0_is_the_configured_one(void) {
  call(0x8101, 0);

  host_ms(CONFIG_ROUTER_CALL_TIMEOUT_MS - 1u);
  TEST_ASSERT_EQUAL_UINT32(0, s_done.calls);
  host_ms(BOARD_TIMER_STEP_MS);

  TEST_ASSERT_EQUAL_UINT32(1, s_done.calls);
}

void test_request_timeout_of_1_ms_is_its_own(void) {
  call(0x8101, 1);

  host_ms(1 + BOARD_TIMER_STEP_MS);

  TEST_ASSERT_EQUAL_UINT32(1, s_done.calls);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, s_done.status);
}

void test_request_calls_end_at_their_own_timeouts(void) {
  call(0x8101, 300);
  const uint16_t late = seq_of(&s_a);
  call(0x8201, 100);
  const uint16_t soon = seq_of(&s_b);

  host_ms(100 + BOARD_TIMER_STEP_MS);
  TEST_ASSERT_EQUAL_UINT32(1, s_done.calls);
  TEST_ASSERT_EQUAL_UINT16(soon, s_done.cmd.seq);
  host_ms(200 - BOARD_TIMER_STEP_MS - 1u);
  TEST_ASSERT_EQUAL_UINT32(1, s_done.calls);
  host_ms(BOARD_TIMER_STEP_MS + 1u);
  TEST_ASSERT_EQUAL_UINT32(2, s_done.calls);
  TEST_ASSERT_EQUAL_UINT16(late, s_done.cmd.seq);
}

/* ---- the link down ---------------------------------------------------------------------------------------------- */

void test_request_fail_to_ends_every_call_to_that_port_with_call_down(void) {
  static const uint8_t body[] = {0x01};
  call(0x8101, 1000);
  call(0x8201, 1000);
  const uint16_t to_b = seq_of(&s_b);
  call(0x8101, 1000);

  router_request_fail_to(0x8101);

  TEST_ASSERT_EQUAL_UINT32(2, s_done.calls); /* on the caller's task */
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, s_done.status);
  err_h chain = NULL;
  TEST_ASSERT_NULL(err_record_parse(s_done.data, s_done.len, &chain));
  TEST_ASSERT_EQUAL_HEX32(ERR_ROUTER_CALL_DOWN, err_tag(chain));
  TEST_ASSERT_EQUAL_HEX16(0x8101, ERR_DATA(chain, ERR_ROUTER_CALL_DOWN)->port);
  err_free(chain);

  answer(&s_b, to_b, false, 0x02, body, sizeof body); /* the other port's call is still there */
  TEST_ASSERT_EQUAL_UINT32(3, s_done.calls);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, s_done.status);
  host_ms(1100);
  TEST_ASSERT_EQUAL_UINT32(3, s_done.calls); /* nothing left to time out */
}

void test_request_fail_to_of_a_port_with_no_call_does_nothing(void) {
  call(0x8101, 100);

  router_request_fail_to(0x8201);

  TEST_ASSERT_EQUAL_UINT32(0, s_done.calls);
}

/* ---- refusals --------------------------------------------------------------------------------------------------- */

void test_request_past_the_calls_in_flight_is_full_until_one_ends(void) {
  static const uint8_t body[] = {0x01};
  for (uint32_t i = 0; i < CONFIG_ROUTER_CALLS; i++) {
    call(0x8101, 1000);
  }
  const uint16_t last = seq_of(&s_a);

  err_h e = router_request(0x8201, (cmd_in_t){k_req, sizeof k_req}, 0, 1000, done, NULL);
  TEST_ASSERT_EQUAL_HEX32(ERR_FULL, err_tag(e));
  TEST_ASSERT_EQUAL_UINT16(CONFIG_ROUTER_CALLS, ERR_DATA(e, ERR_FULL)->max);
  TEST_ASSERT_ERR_ONLY(ERR_FULL, e);
  TEST_ASSERT_EQUAL_UINT32(0, s_b.frames);

  answer(&s_a, last, false, 0x02, body, sizeof body);
  call(0x8201, 1000);
  TEST_ASSERT_EQUAL_UINT32(1, s_b.frames);
}

void test_request_to_a_port_not_registered_or_with_no_input_is_no_port_and_frees_its_slot(void) {
  static data_matrix_port_t mute = {.id = 0x8401};
  TEST_ASSERT_NULL(data_matrix_register(&mute));
  for (uint32_t i = 0; i + 1u < CONFIG_ROUTER_CALLS; i++) {
    call(0x8101, 1000);
  }

  err_h none = router_request(0x8901, (cmd_in_t){k_req, sizeof k_req}, 0, 1000, done, NULL);
  err_h no_in = router_request(0x8401, (cmd_in_t){k_req, sizeof k_req}, 0, 1000, done, NULL);

  TEST_ASSERT_EQUAL_HEX32(ERR_ROUTER_NO_PORT, err_tag(none));
  TEST_ASSERT_EQUAL_HEX16(0x8901, ERR_DATA(none, ERR_ROUTER_NO_PORT)->port);
  TEST_ASSERT_EQUAL_HEX16(0x8401, ERR_DATA(no_in, ERR_ROUTER_NO_PORT)->port);
  TEST_ASSERT_ERR_ONLY(ERR_ROUTER_NO_PORT, none);
  TEST_ASSERT_ERR_ONLY(ERR_ROUTER_NO_PORT, no_in);
  TEST_ASSERT_EQUAL_UINT32(0, s_done.calls);
  call(0x8101, 1000); /* the last slot is free */
  TEST_ASSERT_ERR_ONLY(ERR_FULL, router_request(0x8101, (cmd_in_t){k_req, sizeof k_req}, 0, 1000, done, NULL));
  TEST_ASSERT_NULL(data_matrix_unregister(&mute));
}

/* ---- the remote chain ------------------------------------------------------------------------------------------- */

void test_request_remote_chain_puts_remote_over_the_records_chain(void) {
  uint8_t record[ERR_RECORD_MAX];
  const uint32_t n = remote_record(record, sizeof record);

  err_h chain = router_remote_chain(record, n, 0x0C, 0x1234);

  TEST_ASSERT_EQUAL_HEX32(ERR_REMOTE, err_tag(chain));
  TEST_ASSERT_EQUAL_HEX8(0x0C, ERR_DATA(chain, ERR_REMOTE)->board);
  TEST_ASSERT_EQUAL_UINT16(0x1234, ERR_DATA(chain, ERR_REMOTE)->seq);
  TEST_ASSERT_EQUAL_HEX32(ERR_ROUTER_KEY, err_tag(err_cause(chain)));
  TEST_ASSERT_EQUAL_HEX32(ERR_FULL, err_root_tag(chain));
  TEST_ASSERT_EQUAL_UINT16(3, ERR_DATA(err_cause(err_cause(chain)), ERR_FULL)->max);
  TEST_ASSERT_EQUAL_UINT8(ERR_SEV_NONE, err_sev(chain)); /* context: the remote board's chain says how bad */
  err_free(chain);
}

void test_request_remote_chain_of_a_record_that_does_not_parse_is_remote_alone(void) {
  static const uint8_t junk[] = {0x07};

  err_h chain = router_remote_chain(junk, sizeof junk, 0x0C, 1);

  TEST_ASSERT_EQUAL_HEX32(ERR_REMOTE, err_tag(chain));
  TEST_ASSERT_NULL(err_cause(chain));
  err_free(chain);
}

/* ---- waiting ---------------------------------------------------------------------------------------------------- */

static board_timer_t s_later;
static uint8_t s_later_body[CMD_DATA_MAX];
static uint32_t s_later_len;
static bool s_later_error;

/** @brief The board timer's answer to A's last request, s_later_body. */
static void answer_later(void* ctx) {
  (void)ctx;
  answer(&s_a, seq_of(&s_a), s_later_error, 0x09, s_later_body, s_later_len);
}

/** @brief Answers A's next request after `ms` with `len` bytes of `body`. */
static void answer_in(uint32_t ms, bool error, const uint8_t* body, uint32_t len) {
  memcpy(s_later_body, body, len);
  s_later_len = len;
  s_later_error = error;
  board_timer_init(&s_later, answer_later, NULL);
  board_timer_once(&s_later, ms);
}

void test_request_wait_returns_the_answer_when_it_comes(void) {
  static const uint8_t body[] = {0x11, 0x22, 0x33};
  uint8_t buf[8] = {0};
  uint32_t len = 0;
  answer_in(30, false, body, sizeof body);
  const uint64_t start = host_now_ms();

  TEST_ASSERT_NULL(router_request_wait(0x8101, (cmd_in_t){k_req, sizeof k_req}, 0, 100, buf, sizeof buf, &len));

  TEST_ASSERT_EQUAL_UINT64(30, host_now_ms() - start);
  TEST_ASSERT_EQUAL_UINT32(sizeof body, len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(body, buf, sizeof body);
  TEST_ASSERT_EQUAL_HEX8(0, buf[3]);
}

void test_request_wait_of_an_answer_before_the_send_returns_does_not_wait(void) {
  uint8_t buf[4] = {0};
  uint32_t len = 0;
  s_a.then = answer_at_once;
  const uint64_t start = host_now_ms();

  TEST_ASSERT_NULL(router_request_wait(0x8101, (cmd_in_t){k_req, sizeof k_req}, 0, 100, buf, sizeof buf, &len));

  TEST_ASSERT_EQUAL_UINT64(0, host_now_ms() - start);
  TEST_ASSERT_EQUAL_UINT32(1, len);
  TEST_ASSERT_EQUAL_HEX8(0x5A, buf[0]);
}

void test_request_wait_of_an_answer_longer_than_the_buffer_is_bad_len_and_writes_nothing(void) {
  static const uint8_t body[] = {1, 2, 3, 4, 5};
  uint8_t buf[4] = {0};
  uint32_t len = 77;
  answer_in(10, false, body, sizeof body);

  err_h e = router_request_wait(0x8101, (cmd_in_t){k_req, sizeof k_req}, 0, 100, buf, sizeof buf, &len);

  TEST_ASSERT_EQUAL_HEX32(ERR_CMD_BAD_LEN, err_tag(e));
  TEST_ASSERT_EQUAL_UINT16(5, ERR_DATA(e, ERR_CMD_BAD_LEN)->got);
  TEST_ASSERT_EQUAL_UINT16(4, ERR_DATA(e, ERR_CMD_BAD_LEN)->need);
  TEST_ASSERT_ERR_ONLY(ERR_CMD_BAD_LEN, e);
  TEST_ASSERT_EQUAL_UINT32(77, len);
  TEST_ASSERT_EQUAL_HEX8(0, buf[0]);
}

void test_request_wait_of_an_answer_that_fills_the_buffer_takes_it(void) {
  static const uint8_t body[] = {1, 2, 3, 4};
  uint8_t buf[4] = {0};
  uint32_t len = 0;
  answer_in(10, false, body, sizeof body);

  TEST_ASSERT_NULL(router_request_wait(0x8101, (cmd_in_t){k_req, sizeof k_req}, 0, 100, buf, sizeof buf, &len));

  TEST_ASSERT_EQUAL_UINT32(4, len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(body, buf, 4);
}

void test_request_wait_of_an_error_answer_is_the_remote_chain(void) {
  uint8_t record[ERR_RECORD_MAX];
  const uint32_t n = remote_record(record, sizeof record);
  uint8_t buf[4];
  uint32_t len = 0;
  answer_in(10, true, record, n);

  err_h e = router_request_wait(0x8101, (cmd_in_t){k_req, sizeof k_req}, 0, 100, buf, sizeof buf, &len);

  TEST_ASSERT_EQUAL_HEX32(ERR_REMOTE, err_tag(e));
  TEST_ASSERT_EQUAL_HEX8(0x09, ERR_DATA(e, ERR_REMOTE)->board);
  TEST_ASSERT_EQUAL_HEX32(ERR_ROUTER_KEY, err_tag(err_cause(e)));
  TEST_ASSERT_EQUAL_HEX32(ERR_FULL, err_root_tag(e));
  err_free(e);
  TEST_ASSERT_EQUAL_UINT32(0, len);
}

void test_request_wait_of_an_error_answer_with_no_record_is_the_remote_error_alone(void) {
  uint8_t buf[4];
  uint32_t len = 0;
  answer_in(10, true, (const uint8_t*)"", 0); /* an ERROR answer that says nothing of the error */

  err_h e = router_request_wait(0x8101, (cmd_in_t){k_req, sizeof k_req}, 0, 100, buf, sizeof buf, &len);

  TEST_ASSERT_EQUAL_HEX32(ERR_REMOTE, err_tag(e)); /* still an error: the wait fails, never an empty success */
  TEST_ASSERT_EQUAL_HEX8(0x09, ERR_DATA(e, ERR_REMOTE)->board);
  TEST_ASSERT_NULL(err_cause(e));
  err_free(e);
  TEST_ASSERT_EQUAL_UINT32(0, len);
}

void test_request_wait_with_no_answer_is_call_timeout_from_the_timer_in_its_time(void) {
  uint8_t buf[4];
  uint32_t len = 0;
  const uint64_t start = host_now_ms();

  err_h e = router_request_wait(0x8101, (cmd_in_t){k_req, sizeof k_req}, 0, 100, buf, sizeof buf, &len);

  const uint64_t spent = host_now_ms() - start;
  TEST_ASSERT_GREATER_OR_EQUAL_UINT64(100, spent);
  TEST_ASSERT_LESS_THAN_UINT64(100 + BOARD_TIMER_STEP_MS, spent);
  TEST_ASSERT_EQUAL_HEX32(ERR_ROUTER_CALL_TIMEOUT, err_tag(e));
  TEST_ASSERT_EQUAL_HEX16(0x8101, ERR_DATA(e, ERR_ROUTER_CALL_TIMEOUT)->port);
  TEST_ASSERT_EQUAL_UINT16(seq_of(&s_a), ERR_DATA(e, ERR_ROUTER_CALL_TIMEOUT)->seq);
  TEST_ASSERT_ERR_ONLY(ERR_ROUTER_CALL_TIMEOUT, e);
}

void test_request_wait_of_a_refused_call_is_its_refusal_at_once(void) {
  uint8_t buf[4];
  uint32_t len = 0;

  TEST_ASSERT_ERR_ONLY(ERR_ROUTER_NO_PORT,
                       router_request_wait(0x8901, (cmd_in_t){k_req, sizeof k_req}, 0, 100, buf, sizeof buf, &len));
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, router_request_wait(0x8101, (cmd_in_t){k_req, 1}, 0, 100, buf, sizeof buf, &len));
}

/** @brief What a wait on the board timers' task saw. */
static struct {
  err_h err;
  uint64_t spent;
  uint16_t seq;
} s_on_timer;

static void wait_on_timer(void* ctx) {
  (void)ctx;
  uint8_t buf[4];
  uint32_t len = 0;
  const uint64_t start = host_now_ms();
  s_on_timer.err = router_request_wait(0x8101, (cmd_in_t){k_req, sizeof k_req}, 0, 100, buf, sizeof buf, &len);
  s_on_timer.spent = host_now_ms() - start;
  s_on_timer.seq = seq_of(&s_a);
}

static void nothing(void* ctx) {
  (void)ctx;
}

void test_request_wait_on_the_timers_task_gives_up_itself_a_margin_after_the_timeout(void) {
  static const uint8_t body[] = {0x01};
  board_timer_t t;
  board_timer_t other;
  memset(&s_on_timer, 0, sizeof s_on_timer);
  board_timer_init(&t, wait_on_timer, NULL);
  board_timer_init(&other, nothing, NULL);
  board_timer_once(&t, 0);

  host_ms(60);
  board_timer_start(&other, 1000); /* wakes the timers' task, the waiter: no end, it waits the rest of its limit */
  host_ms(240);
  board_timer_stop(&other);

  TEST_ASSERT_EQUAL_UINT64(150, s_on_timer.spent); /* the timeout and the wait's own margin of 50 ms */
  TEST_ASSERT_EQUAL_HEX32(ERR_ROUTER_CALL_TIMEOUT, err_tag(s_on_timer.err));
  TEST_ASSERT_EQUAL_HEX16(0x8101, ERR_DATA(s_on_timer.err, ERR_ROUTER_CALL_TIMEOUT)->port);
  TEST_ASSERT_EQUAL_UINT16(s_on_timer.seq, ERR_DATA(s_on_timer.err, ERR_ROUTER_CALL_TIMEOUT)->seq);
  TEST_ASSERT_ERR_ONLY(ERR_ROUTER_CALL_TIMEOUT, s_on_timer.err);
  answer(&s_a, s_on_timer.seq, false, 0x02, body, sizeof body); /* the call is gone: no one gets this */
  board_timer_stop(&t);
}
