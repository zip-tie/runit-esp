/**
 * @file test_queue.c
 * @brief The router's queue (router_queue.md): requests from the router's port and from router_inject, the three tasks,
 *        their order and the turn of the normal commands, the answers to the port a request came from or to its
 *        callback, the refusals answered at once, the reports of what failed, and router_run_urgent.
 */
#include "host_err.h"
#include "rqtest.h"

void setUp(void) {
  rq_setup();
}

void tearDown(void) {
  rq_teardown();
}

/** @brief Bytes of a request [key][dir][code][args] the router keeps of a frame: its key, then its body. */
#define REQ_MAX (CMD_DATA_MAX + 1u)

/** @brief Who sends in these tests: a client, another board. */
#define CLIENT CMD_SRC_CLIENT_FIRST
#define BOARD  0x05

static uint32_t s_fn_runs;
static TaskHandle_t s_fn_task;

static void fn_f(void) {
  s_fn_runs++;
  s_fn_task = xTaskGetCurrentTaskHandle();
  if (s_order_len < sizeof s_order - 1) {
    s_order[s_order_len++] = 'F';
  }
}

static void fn_g(void) {
  s_fn_runs += 100;
}

/** @brief Injects NOTE `c`; the test fails when it is refused. */
static void inject_note(char c, router_flag_e flags) {
  const uint8_t req[] = {QT_KEY, CMD_DIR_WRITE, 0x03, (uint8_t)c};
  TEST_ASSERT_NULL(router_inject((cmd_in_t){req, sizeof req}, flags, NULL, NULL));
}

/** @brief Injects NOTE commands into the ring of `flags` until it is full. @return How many were queued. */
static uint32_t fill_ring(router_flag_e flags, err_h* refusal) {
  const uint8_t req[] = {QT_KEY, CMD_DIR_WRITE, 0x03, 'x'};
  uint32_t n = 0;
  while (n < 10000) {
    err_h e = router_inject((cmd_in_t){req, sizeof req}, flags, NULL, NULL);
    if (e != NULL) {
      *refusal = e;
      return n;
    }
    n++;
  }
  TEST_FAIL_MESSAGE("the ring never filled");
  return n;
}

/** @brief The text of the first log line that contains `needle`, "" when none does. */
static const char* line_with(const char* needle) {
  const host_log_line_t* l = host_log_find(NULL, needle);
  return l != NULL ? l->text : "";
}

/* ---- requests from the port ------------------------------------------------------------------------------------- */

void test_queue_request_from_a_port_is_queued_then_answered_to_that_port_only(void) {
  static const uint8_t frame[] = {HDR(T_REQ(0), 0x05, QT_KEY, 0x1234), CMD_DIR_READ, 0x01, 0x02};
  static const uint8_t want[] = {HDR(CMD_TYPE(CMD_ANSWER), CMD_SRC_NONE, QT_KEY, 0x1234), 0x01, 0x02};

  to_router(&s_a, frame, sizeof frame);
  TEST_ASSERT_EQUAL_UINT32(0, s_ran.runs); /* queued: not run on the sender's task */
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, s_ran.runs);
  TEST_ASSERT_EQUAL_UINT32(1, s_a.frames);
  TEST_ASSERT_EQUAL_HEX16(ROUTER_PORT, s_a.from);
  TEST_ASSERT_EQUAL_HEX8(0, s_a.flags);
  TEST_ASSERT_EQUAL_UINT32(sizeof want, s_a.len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, s_a.data, sizeof want);
  TEST_ASSERT_EQUAL_UINT32(0, s_b.frames);
  TEST_ASSERT_EQUAL_UINT32(0, s_c.frames); /* linked from the router's port, but not the one that asked */
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_queue_request_runs_on_the_work_task_with_its_origin(void) {
  static const uint8_t frame[] = {HDR(T_REQ(0), CLIENT, QT_KEY, 9), CMD_DIR_WRITE, 0x03, 'n'};
  static const uint8_t req[] = {QT_KEY, CMD_DIR_WRITE, 0x03, 'n'};
  static const uint8_t want[] = {HDR(CMD_TYPE(CMD_ANSWER), CMD_SRC_NONE, QT_KEY, 9)};

  to_router(&s_b, frame, sizeof frame);
  host_idle();

  TEST_ASSERT_EQUAL_PTR(router_work_task_h, s_ran.task);
  TEST_ASSERT_TRUE(s_ran.is_task);
  TEST_ASSERT_TRUE(s_ran.had_origin);
  TEST_ASSERT_EQUAL_HEX8(CLIENT, s_ran.origin.src);
  TEST_ASSERT_EQUAL_UINT16(9, s_ran.origin.seq);
  TEST_ASSERT_EQUAL_HEX8(0, s_ran.origin.flags);
  TEST_ASSERT_EQUAL_UINT32(sizeof req, s_ran.origin.req_len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(req, s_ran.req, sizeof req);
  TEST_ASSERT_EQUAL_UINT32(sizeof want, s_b.len); /* a write answers no data */
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, s_b.data, sizeof want);
  TEST_ASSERT_EQUAL_STRING("n", s_order);
}

void test_queue_origin_and_is_task_outside_the_router_tasks(void) {
  TEST_ASSERT_NULL(router_origin());
  TEST_ASSERT_FALSE(router_is_task());

  inject_note('a', 0);
  host_idle();

  TEST_ASSERT_NULL(router_origin()); /* not left behind by the command */
}

void test_queue_origin_outside_the_router_tasks_is_the_fallback_and_no_peer(void) {
  uint8_t peer = 0x42;

  TEST_ASSERT_ERR_IS(ERR_BAD_ARG, router_origin_peer(&peer));

  TEST_ASSERT_EQUAL_HEX8(0x42, peer);
  TEST_ASSERT_EQUAL_HEX8(CMD_SRC_NONE, router_origin_or(CMD_SRC_NONE));
  TEST_ASSERT_EQUAL_HEX8(CMD_SRC_SELF, router_origin_or(CMD_SRC_SELF));
}

void test_queue_origin_of_a_boards_and_a_clients_request_is_that_peer(void) {
  static const uint8_t k_peers[] = {CMD_SRC_BOARD_FIRST, CMD_SRC_BOARD_LAST, CMD_SRC_CLIENT_FIRST, CMD_SRC_CLIENT_LAST};
  for (uint32_t i = 0; i < sizeof k_peers; i++) {
    const uint8_t frame[] = {HDR(T_REQ(0), k_peers[i], QT_KEY, 1), CMD_DIR_WRITE, QT_OP_NOTE, 'p'};

    to_router(&s_a, frame, sizeof frame);
    host_idle();

    TEST_ASSERT_EQUAL_UINT32(i + 1u, s_ran.runs);
    TEST_ASSERT_EQUAL_HEX8(k_peers[i], s_ran.origin_or);
    TEST_ASSERT_EQUAL_HEX32(0, s_ran.peer_err);
    TEST_ASSERT_EQUAL_HEX8(k_peers[i], s_ran.peer);
  }
}

void test_queue_origin_of_the_boards_own_and_of_an_unsigned_request_is_no_peer(void) {
  inject_note('s', 0);
  host_idle();
  TEST_ASSERT_EQUAL_HEX8(CMD_SRC_SELF, s_ran.origin_or);
  TEST_ASSERT_EQUAL_HEX32(ERR_BAD_ARG, s_ran.peer_err);
  TEST_ASSERT_EQUAL_HEX8(0x42, s_ran.peer);

  static const uint8_t unsigned_note[] = {HDR(T_REQ(0), CMD_SRC_NONE, QT_KEY, 1), CMD_DIR_WRITE, QT_OP_NOTE, 'n'};
  to_router(&s_a, unsigned_note, sizeof unsigned_note);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(2, s_ran.runs);
  TEST_ASSERT_EQUAL_HEX8(CMD_SRC_NONE, s_ran.origin_or); /* a command is routed: not the fallback */
  TEST_ASSERT_EQUAL_HEX32(ERR_BAD_ARG, s_ran.peer_err);
}

void test_queue_urgent_request_runs_on_the_urgent_task_and_its_answer_is_urgent(void) {
  static const uint8_t frame[] = {HDR(T_REQ(ROUTER_FLAG_URGENT), 0x05, QT_KEY, 3), CMD_DIR_READ, 0x01, 0x04};
  static const uint8_t want[] = {HDR(CMD_TYPE(CMD_ANSWER) | ROUTER_FLAG_URGENT, CMD_SRC_NONE, QT_KEY, 3), 0x01, 0x04};

  to_router(&s_a, frame, sizeof frame);
  host_idle();

  TEST_ASSERT_EQUAL_PTR(router_urgent_task_h, s_ran.task);
  TEST_ASSERT_TRUE(s_ran.is_task);
  TEST_ASSERT_EQUAL_HEX8(ROUTER_FLAG_URGENT, s_ran.origin.flags);
  TEST_ASSERT_EQUAL_HEX8(CMD_SEND_URGENT, s_a.flags);
  TEST_ASSERT_EQUAL_UINT32(sizeof want, s_a.len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, s_a.data, sizeof want);
}

void test_queue_whole_answer_of_a_full_frame_goes_to_the_port(void) {
  static const uint8_t frame[] = {HDR(T_REQ(0), 0x05, QT_KEY, 4), CMD_DIR_READ, 0x04};

  to_router(&s_a, frame, sizeof frame);
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(CMD_FRAME_MAX, s_a.len);
  for (uint32_t i = 0; i < CMD_DATA_MAX; i++) {
    TEST_ASSERT_EQUAL_HEX8((uint8_t)(i * 3u), s_a.data[CMD_HEAD + i]);
  }
}

void test_queue_noreply_request_is_run_and_not_answered(void) {
  static const uint8_t frame[] = {HDR(T_REQ(ROUTER_FLAG_NOREPLY), CLIENT, QT_KEY, 3), CMD_DIR_READ, 0x01, 0x04};

  to_router(&s_a, frame, sizeof frame);
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, s_ran.runs);
  TEST_ASSERT_EQUAL_PTR(router_work_task_h, s_ran.task);
  TEST_ASSERT_EQUAL_UINT32(0, s_a.frames);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_queue_failing_request_is_answered_with_its_record_and_reported_with_its_command(void) {
  static const uint8_t frame[] = {HDR(T_REQ(0), 0x05, QT_KEY, 0x0102), CMD_DIR_READ, 0x02};
  static const uint8_t req[] = {QT_KEY, CMD_DIR_READ, 0x02};
  static const uint8_t head[] = {HDR(CMD_TYPE(CMD_ANSWER) | CMD_TYPE_STATUS, CMD_SRC_NONE, QT_KEY, 0x0102)};

  to_router(&s_a, frame, sizeof frame);
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, s_a.frames);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(head, s_a.data, CMD_HEAD);
  TEST_ASSERT_EQUAL_HEX8(0, s_a.flags);
  const uint8_t* record = s_a.data + CMD_HEAD;
  assert_record_cmd(record, s_a.len - CMD_HEAD, 0x05, 0x0102, 0, req, sizeof req);
  assert_record_chain(record, s_a.len - CMD_HEAD, 3, ERR_ROUTER_KEY, ERR_ROUTER_OP, ERR_FULL);

  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_HEX32(ERR_ROUTER_KEY, err_tag(host_report(0)));
  TEST_ASSERT_EQUAL_HEX32(ERR_FULL, err_root_tag(host_report(0)));
  TEST_ASSERT_NOT_NULL(host_report_cmd(0));
  TEST_ASSERT_EQUAL_HEX8(0x05, host_report_cmd(0)->src);
  TEST_ASSERT_EQUAL_UINT16(0x0102, host_report_cmd(0)->seq);
  TEST_ASSERT_EQUAL_UINT32(sizeof req, host_report_cmd(0)->req_len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(req, host_report_cmd(0)->req, sizeof req);
  TEST_ASSERT_EQUAL_STRING("cmd src 05 seq 258 flags 00 req f0 00 02", line_with("cmd src"));
}

void test_queue_noreply_request_that_fails_is_reported_and_not_answered(void) {
  static const uint8_t frame[] = {HDR(T_REQ(ROUTER_FLAG_NOREPLY), 0x06, QT_KEY, 5), CMD_DIR_READ, 0x02};

  to_router(&s_a, frame, sizeof frame);
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(0, s_a.frames);
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_HEX32(ERR_FULL, err_root_tag(host_report(0)));
  TEST_ASSERT_EQUAL_HEX8(ROUTER_FLAG_NOREPLY, host_report_cmd(0)->flags);
  TEST_ASSERT_EQUAL_STRING("cmd src 06 seq 5 flags 02 req f0 00 02", line_with("cmd src"));
}

/** @brief The line a report logs for a command of this board: "cmd src fe seq S flags F req" and the bytes shown. */
static const char* self_line(uint16_t seq, router_flag_e flags, const uint8_t* req, uint32_t shown, bool dots) {
  static char line[64 + 3 * CMD_FRAME_MAX];
  int pos = snprintf(line, sizeof line, "cmd src fe seq %u flags %02x req", seq, flags);
  for (uint32_t i = 0; i < shown; i++) {
    pos += snprintf(line + pos, sizeof line - (size_t)pos, " %02x", req[i]);
  }
  snprintf(line + pos, sizeof line - (size_t)pos, "%s", dots ? " ..." : "");
  return line;
}

void test_queue_report_shows_the_first_bytes_of_a_long_request_then_dots(void) {
  uint8_t req[CONFIG_ERRORS_RECORD_REQ_MAX + 1] = {QT_KEY, CMD_DIR_READ, 0x02};
  for (uint32_t i = 3; i < sizeof req; i++) {
    req[i] = (uint8_t)(0xA0 + i);
  }

  TEST_ASSERT_NULL(router_inject((cmd_in_t){req, sizeof req}, 0, NULL, NULL)); /* FAIL with args: BAD_LEN */
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_STRING(self_line(host_report_cmd(0)->seq, 0, req, CONFIG_ERRORS_RECORD_REQ_MAX, true),
                           line_with("cmd src"));
}

void test_queue_report_of_a_request_of_the_record_size_shows_it_whole(void) {
  uint8_t req[CONFIG_ERRORS_RECORD_REQ_MAX] = {QT_KEY, CMD_DIR_READ, 0x02};
  for (uint32_t i = 3; i < sizeof req; i++) {
    req[i] = (uint8_t)(0x10 + i);
  }

  TEST_ASSERT_NULL(router_inject((cmd_in_t){req, sizeof req}, ROUTER_FLAG_URGENT, NULL, NULL));
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_STRING(self_line(host_report_cmd(0)->seq, ROUTER_FLAG_URGENT, req, sizeof req, false),
                           line_with("cmd src"));
}

/* ---- the order ------------------------------------------------------------------------------------------------ */

void test_queue_urgent_commands_run_before_normal_ones_queued_earlier(void) {
  inject_note('a', 0);
  inject_note('U', ROUTER_FLAG_URGENT);
  inject_note('b', 0);
  inject_note('V', ROUTER_FLAG_URGENT);

  host_idle();

  TEST_ASSERT_EQUAL_STRING("UVab", s_order);
}

void test_queue_normal_commands_of_clients_and_of_this_board_run_in_the_order_they_came(void) {
  static const uint8_t one[] = {HDR(T_REQ(0), CLIENT, QT_KEY, 1), CMD_DIR_WRITE, 0x03, '1'};
  static const uint8_t three[] = {HDR(T_REQ(0), CLIENT, QT_KEY, 2), CMD_DIR_WRITE, 0x03, '3'};

  to_router(&s_a, one, sizeof one);
  inject_note('2', 0);
  to_router(&s_b, three, sizeof three);
  inject_note('4', 0);
  host_idle();

  TEST_ASSERT_EQUAL_STRING("1234", s_order);
  TEST_ASSERT_EQUAL_UINT32(1, s_a.frames);
  TEST_ASSERT_EQUAL_UINT32(1, s_b.frames);
}

/* ---- router_inject ---------------------------------------------------------------------------------------------- */

void test_queue_inject_runs_the_command_and_answers_to_done_with_its_ctx(void) {
  uint8_t req[] = {QT_KEY, CMD_DIR_READ, 0x01, 0x03};
  static const uint8_t want[] = {0x01, 0x03};
  static int ctx;

  TEST_ASSERT_NULL(router_inject((cmd_in_t){req, sizeof req}, 0, done, &ctx));
  req[3] = 0x09; /* copied at the call */
  TEST_ASSERT_EQUAL_UINT32(0, s_done.calls);
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, s_done.calls);
  TEST_ASSERT_EQUAL_PTR(&ctx, s_done.ctx);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, s_done.status);
  TEST_ASSERT_EQUAL_UINT32(sizeof want, s_done.len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, s_done.data, sizeof want);
  TEST_ASSERT_EQUAL_HEX8(CMD_SRC_SELF, s_done.cmd.src);
  TEST_ASSERT_EQUAL_HEX8(0, s_done.cmd.flags);
  TEST_ASSERT_EQUAL_UINT32(4, s_done.cmd.req_len);
  TEST_ASSERT_EQUAL_HEX8(0x03, s_done.req[3]);
  TEST_ASSERT_EQUAL_PTR(router_work_task_h, s_done.task);
  TEST_ASSERT_EQUAL_UINT32(0, s_a.frames + s_b.frames + s_c.frames); /* to no port */
}

void test_queue_inject_gives_each_command_the_next_seq(void) {
  const uint8_t req[] = {QT_KEY, CMD_DIR_READ, 0x01, 0x03};

  TEST_ASSERT_NULL(router_inject((cmd_in_t){req, sizeof req}, 0, done, NULL));
  host_idle();
  const uint16_t first = s_done.cmd.seq;
  TEST_ASSERT_NULL(router_inject((cmd_in_t){req, sizeof req}, 0, done, NULL));
  host_idle();

  TEST_ASSERT_EQUAL_UINT16((uint16_t)(first + 1u), s_done.cmd.seq);
  TEST_ASSERT_EQUAL_UINT16((uint16_t)(first + 1u), s_ran.origin.seq);
}

void test_queue_inject_urgent_runs_on_the_urgent_task_and_answers_there(void) {
  const uint8_t req[] = {QT_KEY, CMD_DIR_READ, 0x01, 0x03};

  TEST_ASSERT_NULL(router_inject((cmd_in_t){req, sizeof req}, ROUTER_FLAG_URGENT, done, NULL));
  host_idle();

  TEST_ASSERT_EQUAL_PTR(router_urgent_task_h, s_ran.task);
  TEST_ASSERT_EQUAL_PTR(router_urgent_task_h, s_done.task);
  TEST_ASSERT_EQUAL_HEX8(ROUTER_FLAG_URGENT, s_done.cmd.flags);
}

void test_queue_inject_that_fails_answers_done_with_its_record_and_reports_it(void) {
  const uint8_t req[] = {QT_KEY, CMD_DIR_READ, 0x02};

  TEST_ASSERT_NULL(router_inject((cmd_in_t){req, sizeof req}, 0, done, NULL));
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, s_done.calls);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, s_done.status);
  assert_record_cmd(s_done.data, s_done.len, CMD_SRC_SELF, s_done.cmd.seq, 0, req, sizeof req);
  assert_record_chain(s_done.data, s_done.len, 3, ERR_ROUTER_KEY, ERR_ROUTER_OP, ERR_FULL);
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_HEX32(ERR_FULL, err_root_tag(host_report(0)));
  TEST_ASSERT_EQUAL_UINT16(s_done.cmd.seq, host_report_cmd(0)->seq);
}

void test_queue_inject_noreply_runs_and_does_not_call_done(void) {
  const uint8_t req[] = {QT_KEY, CMD_DIR_READ, 0x01, 0x03};

  TEST_ASSERT_NULL(router_inject((cmd_in_t){req, sizeof req}, ROUTER_FLAG_NOREPLY, done, NULL));
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, s_ran.runs);
  TEST_ASSERT_EQUAL_UINT32(0, s_done.calls);
}

void test_queue_inject_with_no_done_answers_nowhere(void) {
  const uint8_t req[] = {QT_KEY, CMD_DIR_READ, 0x01, 0x03};
  probe_t zero = {.port = {.id = 0x0000, .in = probe_in}}; /* the name an injected command has for no port */
  TEST_ASSERT_NULL(data_matrix_register(&zero.port));

  TEST_ASSERT_NULL(router_inject((cmd_in_t){req, sizeof req}, 0, NULL, NULL));
  host_idle();

  TEST_ASSERT_NULL(data_matrix_unregister(&zero.port));
  TEST_ASSERT_EQUAL_UINT32(1, s_ran.runs);
  TEST_ASSERT_EQUAL_UINT32(0, s_a.frames + s_b.frames + s_c.frames + zero.frames);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_queue_done_that_fails_is_reported_with_its_command(void) {
  const uint8_t req[] = {QT_KEY, CMD_DIR_READ, 0x01, 0x03};
  s_done.give_back = ERR_NEW(ERR_FULL, .max = 3);

  TEST_ASSERT_NULL(router_inject((cmd_in_t){req, sizeof req}, 0, done, NULL));
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_HEX32(ERR_FULL, err_tag(host_report(0)));
  TEST_ASSERT_NOT_NULL(host_report_cmd(0));
  TEST_ASSERT_EQUAL_UINT16(s_done.cmd.seq, host_report_cmd(0)->seq);
  TEST_ASSERT_EQUAL_HEX8(CMD_SRC_SELF, host_report_cmd(0)->src);
}

void test_queue_normal_commands_run_on_the_links_core_and_urgent_ones_beside_the_program(void) {
  TEST_ASSERT_EQUAL(U_CORE_IO, xTaskGetCoreID(router_work_task_h));
  TEST_ASSERT_EQUAL(U_CORE_IO, xTaskGetCoreID(router_peer_task_h));
  TEST_ASSERT_EQUAL(U_CORE_APP, xTaskGetCoreID(router_urgent_task_h));
}

void test_queue_inject_of_no_data_is_bad_arg(void) {
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, router_inject((cmd_in_t){NULL, 3}, 0, done, NULL));

  host_idle();
  TEST_ASSERT_EQUAL_UINT32(0, s_ran.runs);
  TEST_ASSERT_EQUAL_UINT32(0, s_done.calls);
}

void test_queue_inject_takes_requests_of_two_to_a_frames_bytes_and_refuses_the_others(void) {
  static uint8_t req[REQ_MAX + 1] = {QT_KEY, CMD_DIR_READ, 0x04};

  err_h one = router_inject((cmd_in_t){req, 1}, 0, done, NULL);
  err_h over = router_inject((cmd_in_t){req, REQ_MAX + 1}, 0, done, NULL);
  TEST_ASSERT_NULL(router_inject((cmd_in_t){req, 2}, 0, done, NULL));
  TEST_ASSERT_NULL(router_inject((cmd_in_t){req, REQ_MAX}, 0, done, NULL));

  TEST_ASSERT_EQUAL_HEX32(ERR_ROUTER_FRAME_LEN, err_tag(one));
  TEST_ASSERT_EQUAL_HEX8(CMD_SRC_SELF, ERR_DATA(one, ERR_ROUTER_FRAME_LEN)->src);
  TEST_ASSERT_EQUAL_UINT16(1, ERR_DATA(one, ERR_ROUTER_FRAME_LEN)->len);
  TEST_ASSERT_EQUAL_UINT16(REQ_MAX, ERR_DATA(one, ERR_ROUTER_FRAME_LEN)->max);
  TEST_ASSERT_EQUAL_UINT16(REQ_MAX + 1, ERR_DATA(over, ERR_ROUTER_FRAME_LEN)->len);
  TEST_ASSERT_ERR_ONLY(ERR_ROUTER_FRAME_LEN, one);
  TEST_ASSERT_ERR_ONLY(ERR_ROUTER_FRAME_LEN, over);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(2, s_done.calls); /* the two taken ran: [key][dir] and the longest */
  TEST_ASSERT_EQUAL_UINT32(REQ_MAX, s_done.cmd.req_len);
}

/* ---- the port's other frames ------------------------------------------------------------------------------------ */

void test_queue_port_ignores_a_frame_shorter_than_a_header(void) {
  static const uint8_t frame[] = {T_REQ(0), 1, QT_KEY, 0};

  to_router(&s_a, frame, sizeof frame);
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(0, s_ran.runs);
  TEST_ASSERT_EQUAL_UINT32(0, s_a.frames);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_queue_port_ignores_push_and_control_frames(void) {
  static const uint8_t push[] = {HDR(CMD_TYPE(CMD_PUSH), 1, QT_KEY, 1), CMD_DIR_WRITE, 0x03, 'p'};
  static const uint8_t control[] = {HDR(CMD_TYPE(CMD_CONTROL), 1, QT_KEY, 1), CMD_DIR_WRITE, 0x03, 'c'};

  to_router(&s_a, push, sizeof push);
  to_router(&s_a, control, sizeof control);
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(0, s_ran.runs);
  TEST_ASSERT_EQUAL_UINT32(0, s_a.frames);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_queue_port_drops_an_answer_no_call_waits_for(void) {
  static const uint8_t answer[] = {HDR(CMD_TYPE(CMD_ANSWER), 1, QT_KEY, 0x7777), 0x01};

  to_router(&s_a, answer, sizeof answer);
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(0, s_ran.runs);
  TEST_ASSERT_EQUAL_UINT32(0, s_a.frames);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

/* ---- refusals --------------------------------------------------------------------------------------------------- */

void test_queue_request_of_a_header_alone_is_refused_at_once_with_frame_len(void) {
  static const uint8_t frame[] = {HDR(T_REQ(0), 0x05, QT_KEY, 0x0203)};
  static const uint8_t req[] = {QT_KEY};
  static const uint8_t head[] = {HDR(CMD_TYPE(CMD_ANSWER) | CMD_TYPE_STATUS, CMD_SRC_NONE, QT_KEY, 0x0203)};

  to_router(&s_a, frame, sizeof frame);

  TEST_ASSERT_EQUAL_UINT32(1, s_a.frames); /* at once, on the sender's task */
  TEST_ASSERT_EQUAL_HEX8(CMD_SEND_NOWAIT, s_a.flags);
  TEST_ASSERT_EQUAL_HEX16(ROUTER_PORT, s_a.from);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(head, s_a.data, CMD_HEAD);
  const uint32_t at = assert_record_cmd(s_a.data + CMD_HEAD, s_a.len - CMD_HEAD, 0x05, 0x0203, 0, req, 1);
  TEST_ASSERT_EQUAL_UINT32(at + 1u + 5u + 5u, s_a.len - CMD_HEAD); /* one node: [count][tag][len][src len max] */
  err_h chain = NULL;
  TEST_ASSERT_NULL(err_record_parse(s_a.data + CMD_HEAD, s_a.len - CMD_HEAD, &chain));
  TEST_ASSERT_EQUAL_HEX32(ERR_ROUTER_FRAME_LEN, err_tag(chain));
  TEST_ASSERT_EQUAL_HEX8(0x05, ERR_DATA(chain, ERR_ROUTER_FRAME_LEN)->src);
  TEST_ASSERT_EQUAL_UINT16(1, ERR_DATA(chain, ERR_ROUTER_FRAME_LEN)->len);
  TEST_ASSERT_EQUAL_UINT16(REQ_MAX, ERR_DATA(chain, ERR_ROUTER_FRAME_LEN)->max);
  TEST_ASSERT_NULL(err_cause(chain));
  err_free(chain);
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_HEX32(ERR_ROUTER_FRAME_LEN, err_tag(host_report(0)));
  TEST_ASSERT_EQUAL_UINT32(1, host_report_cmd(0)->req_len);
  TEST_ASSERT_EQUAL_HEX8(QT_KEY, host_report_cmd(0)->req[0]);
  TEST_ASSERT_EQUAL_UINT16(0x0203, host_report_cmd(0)->seq);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(0, s_ran.runs);
  TEST_ASSERT_EQUAL_UINT32(1, s_a.frames);
}

void test_queue_request_of_a_whole_frame_is_queued_and_of_a_byte_more_refused(void) {
  static uint8_t frame[CMD_FRAME_MAX + 1] = {HDR(T_REQ(0), 0x05, QT_KEY, 1), CMD_DIR_READ, 0x04};

  to_router(&s_a, frame, CMD_FRAME_MAX);
  TEST_ASSERT_EQUAL_UINT32(0, s_a.frames);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, s_a.frames); /* run: BIG with args, the router's BAD_LEN */
  assert_record_chain(s_a.data + CMD_HEAD, s_a.len - CMD_HEAD, 3, ERR_ROUTER_KEY, ERR_ROUTER_OP, ERR_CMD_BAD_LEN);

  to_router(&s_a, frame, CMD_FRAME_MAX + 1);

  TEST_ASSERT_EQUAL_UINT32(2, s_a.frames); /* at once */
  assert_record_chain(s_a.data + CMD_HEAD, s_a.len - CMD_HEAD, 1, ERR_ROUTER_FRAME_LEN);
}

void test_queue_refused_request_keeps_the_first_bytes_of_its_request_for_the_record(void) {
  static uint8_t frame[CMD_FRAME_MAX + 1] = {HDR(T_REQ(0), 0x05, QT_KEY, 1)};
  uint8_t req[CONFIG_ERRORS_RECORD_REQ_MAX] = {QT_KEY};
  for (uint32_t i = CMD_HEAD; i < sizeof frame; i++) {
    frame[i] = (uint8_t)(i + 1u);
  }
  for (uint32_t i = 1; i < sizeof req; i++) {
    req[i] = frame[CMD_HEAD + i - 1u];
  }

  to_router(&s_a, frame, sizeof frame);

  TEST_ASSERT_EQUAL_UINT32(sizeof req, host_report_cmd(0)->req_len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(req, host_report_cmd(0)->req, sizeof req);
  assert_record_cmd(s_a.data + CMD_HEAD, s_a.len - CMD_HEAD, 0x05, 1, 0, req, sizeof req);
}

void test_queue_refused_urgent_request_is_answered_urgent(void) {
  static const uint8_t frame[] = {HDR(T_REQ(ROUTER_FLAG_URGENT), 0x05, QT_KEY, 1)};

  to_router(&s_a, frame, sizeof frame);

  TEST_ASSERT_EQUAL_HEX8(CMD_SEND_NOWAIT | CMD_SEND_URGENT, s_a.flags);
  TEST_ASSERT_EQUAL_HEX8(CMD_TYPE(CMD_ANSWER) | CMD_TYPE_STATUS | ROUTER_FLAG_URGENT, s_a.data[0]);
  TEST_ASSERT_EQUAL_HEX8(ROUTER_FLAG_URGENT, host_report_cmd(0)->flags);
}

void test_queue_refused_noreply_request_is_reported_and_not_answered(void) {
  static const uint8_t frame[] = {HDR(T_REQ(ROUTER_FLAG_NOREPLY), 0x05, QT_KEY, 1)};

  to_router(&s_a, frame, sizeof frame);

  TEST_ASSERT_EQUAL_UINT32(0, s_a.frames);
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  TEST_ASSERT_EQUAL_HEX32(ERR_ROUTER_FRAME_LEN, err_tag(host_report(0)));
  TEST_ASSERT_EQUAL_HEX8(ROUTER_FLAG_NOREPLY, host_report_cmd(0)->flags);
}

/* ---- full rings ------------------------------------------------------------------------------------------------- */

/**
 * @brief Asserts how many NOTE commands (4 bytes) a ring of `size` bytes took: ESP-IDF's no-split ring puts each item
 *        after an 8-byte header, its length rounded up to 4; the item is the queue's header (two pointers, then 8
 *        bytes) and the request. Where the ring's free space starts is left by the tests before (a file is one boot):
 *        the space past the last whole item before the end may be lost to a wrap, so one item fewer may fit.
 */
static void assert_notes_in(uint32_t size, uint32_t n) {
  const uint32_t item = (uint32_t)(2u * sizeof(void*) + 8u) + 4u;
  const uint32_t most = size / (8u + ((item + 3u) & ~3u));
  TEST_ASSERT_LESS_OR_EQUAL_UINT32(most, n);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(most - 1u, n);
}

void test_queue_inject_into_a_full_work_ring_is_queue_full_and_the_queued_ones_all_run(void) {
  err_h refusal = NULL;

  const uint32_t n = fill_ring(0, &refusal);

  assert_notes_in(CONFIG_ROUTER_WORK_QUEUE_SIZE, n);
  TEST_ASSERT_EQUAL_HEX32(ERR_ROUTER_QUEUE_FULL, err_tag(refusal));
  TEST_ASSERT_EQUAL_HEX8(CMD_SRC_SELF, ERR_DATA(refusal, ERR_ROUTER_QUEUE_FULL)->src);
  TEST_ASSERT_EQUAL_UINT8(0, ERR_DATA(refusal, ERR_ROUTER_QUEUE_FULL)->urgent);
  TEST_ASSERT_ERR_ONLY(ERR_ROUTER_QUEUE_FULL, refusal);
  inject_note('u', ROUTER_FLAG_URGENT); /* the other ring has room */
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(n + 1u, s_ran.runs);
  inject_note('a', 0); /* room again */
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(n + 2u, s_ran.runs);
}

void test_queue_inject_into_a_full_urgent_ring_is_queue_full_urgent(void) {
  err_h refusal = NULL;

  const uint32_t n = fill_ring(ROUTER_FLAG_URGENT, &refusal);

  assert_notes_in(CONFIG_ROUTER_URGENT_QUEUE_SIZE, n);
  TEST_ASSERT_EQUAL_UINT8(1, ERR_DATA(refusal, ERR_ROUTER_QUEUE_FULL)->urgent);
  TEST_ASSERT_ERR_ONLY(ERR_ROUTER_QUEUE_FULL, refusal);
  inject_note('a', 0);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(n + 1u, s_ran.runs);
}

void test_queue_request_from_a_port_into_a_full_ring_is_refused_at_once_with_queue_full(void) {
  static const uint8_t frame[] = {HDR(T_REQ(0), CLIENT, QT_KEY, 6), CMD_DIR_WRITE, 0x03, 'p'};
  err_h refusal = NULL;
  const uint32_t n = fill_ring(0, &refusal);
  err_free(refusal);

  to_router(&s_a, frame, sizeof frame);

  TEST_ASSERT_EQUAL_UINT32(1, s_a.frames);
  err_h chain = NULL;
  TEST_ASSERT_NULL(err_record_parse(s_a.data + CMD_HEAD, s_a.len - CMD_HEAD, &chain));
  TEST_ASSERT_EQUAL_HEX32(ERR_ROUTER_QUEUE_FULL, err_tag(chain));
  TEST_ASSERT_EQUAL_HEX8(CLIENT, ERR_DATA(chain, ERR_ROUTER_QUEUE_FULL)->src);
  err_free(chain);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(n, s_ran.runs);
  TEST_ASSERT_NULL(strchr(s_order, 'p'));
}

/* ---- the commands of other boards, and the turn ------------------------------------------------------------------ */

/** @brief Sends the write `code` with `letter` from `src` out of probe B; its answer goes there too. */
static void write_from(uint8_t src, uint8_t code, char letter) {
  const uint8_t frame[] = {HDR(T_REQ(0), src, QT_KEY, 1), CMD_DIR_WRITE, code, (uint8_t)letter};
  to_router(&s_b, frame, sizeof frame);
}

/** @brief Port A answers the last request it got. */
static void port_a_answers(void) {
  const uint8_t frame[] = {HDR(CMD_TYPE(CMD_ANSWER), BOARD, QT_KEY, s_a.data[3] | (s_a.data[4] << 8)), 0x5A};
  to_router(&s_a, frame, sizeof frame);
}

void test_queue_request_of_a_board_runs_on_the_peer_task_as_a_router_task(void) {
  write_from(BOARD, QT_OP_NOTE, 'b');
  host_idle();

  TEST_ASSERT_EQUAL_PTR(router_peer_task_h, s_ran.task);
  TEST_ASSERT_TRUE(s_ran.is_task);
  TEST_ASSERT_EQUAL_HEX8(BOARD, s_ran.origin.src);
  TEST_ASSERT_EQUAL_UINT32(1, s_b.frames);
}

void test_queue_a_boards_command_runs_and_is_answered_while_one_waits_for_a_board(void) {
  write_from(CLIENT, QT_OP_CALL, 'c');
  write_from(CLIENT, QT_OP_NOTE, 'n');
  write_from(BOARD, QT_OP_NOTE, 'b');
  host_idle();

  TEST_ASSERT_EQUAL_STRING("cb", s_order); /* the client's next one keeps its place behind */
  TEST_ASSERT_EQUAL_UINT32(1, s_b.frames);
  port_a_answers();
  host_idle();
  TEST_ASSERT_EQUAL_STRING("cbCn", s_order);
  TEST_ASSERT_EQUAL_UINT32(3, s_b.frames);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_count());
}

void test_queue_a_clients_command_runs_while_a_boards_one_waits_for_a_board(void) {
  write_from(BOARD, QT_OP_CALL, 'b');
  host_idle();
  write_from(CLIENT, QT_OP_NOTE, 'n');
  host_idle();

  TEST_ASSERT_EQUAL_STRING("bn", s_order);
  port_a_answers();
  host_idle();
  TEST_ASSERT_EQUAL_STRING("bnB", s_order);
}

void test_queue_normal_commands_of_both_tasks_run_one_at_a_time(void) {
  write_from(CLIENT, QT_OP_GATE, 'c');
  host_idle();
  write_from(BOARD, QT_OP_GATE, 'b');
  host_idle();
  TEST_ASSERT_EQUAL_STRING("c", s_order); /* it waits for something else than a board: the turn stays its own */

  xTaskNotifyGive(router_work_task_h);
  host_idle();
  TEST_ASSERT_EQUAL_STRING("cCb", s_order);
  write_from(CLIENT, QT_OP_NOTE, 'n');
  host_idle();
  TEST_ASSERT_EQUAL_STRING("cCb", s_order);

  xTaskNotifyGive(router_peer_task_h);
  host_idle();
  TEST_ASSERT_EQUAL_STRING("cCbBn", s_order);
}

void test_queue_a_command_that_waited_for_a_board_is_answered_without_the_turn(void) {
  write_from(CLIENT, QT_OP_CALL, 'c');
  write_from(BOARD, QT_OP_GATE, 'b');
  host_idle();
  port_a_answers();
  host_idle();

  TEST_ASSERT_EQUAL_STRING("cbC", s_order); /* its handler goes on without the turn: it may hold what the other wants */
  TEST_ASSERT_EQUAL_UINT32(1, s_b.frames);
  xTaskNotifyGive(router_peer_task_h);
  host_idle();
  TEST_ASSERT_EQUAL_STRING("cbCB", s_order);
  TEST_ASSERT_EQUAL_UINT32(2, s_b.frames);
}

void test_queue_done_of_a_command_that_waited_for_a_board_runs_in_the_turn(void) {
  const uint8_t req[] = {QT_KEY, CMD_DIR_WRITE, QT_OP_CALL, 'c'};
  TEST_ASSERT_NULL(router_inject((cmd_in_t){req, sizeof req}, 0, done, NULL));
  write_from(BOARD, QT_OP_GATE, 'b');
  host_idle();
  port_a_answers();
  host_idle();

  TEST_ASSERT_EQUAL_STRING("cbC", s_order);
  TEST_ASSERT_EQUAL_UINT32(0, s_done.calls);
  xTaskNotifyGive(router_peer_task_h);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, s_done.calls);
}

/** @brief A slow client's port: its frame finds no room until the task that sends it is notified. */
static void waits_for_room(probe_t* p) {
  (void)p;
  (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
}

void test_queue_an_answer_that_waits_for_room_does_not_hold_up_a_boards_command(void) {
  s_c.then = waits_for_room;
  const uint8_t slow[] = {HDR(T_REQ(0), CLIENT, QT_KEY, 1), CMD_DIR_WRITE, QT_OP_NOTE, 'c'};
  to_router(&s_c, slow, sizeof slow);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, s_c.frames);

  write_from(BOARD, QT_OP_NOTE, 'b');
  host_idle();
  TEST_ASSERT_EQUAL_STRING("cb", s_order);
  TEST_ASSERT_EQUAL_UINT32(1, s_b.frames);

  s_c.then = NULL;
  write_from(CLIENT, QT_OP_NOTE, 'n');
  xTaskNotifyGive(router_work_task_h);
  host_idle();
  TEST_ASSERT_EQUAL_STRING("cbn", s_order); /* the work task took the turn again for its next one */
}

void test_queue_turn_resume_waits_for_the_command_that_has_the_turn(void) {
  write_from(CLIENT, QT_OP_STEP, 's');
  write_from(BOARD, QT_OP_GATE, 'b');
  host_idle();
  port_a_answers();
  host_idle();

  TEST_ASSERT_EQUAL_STRING("sb", s_order);
  xTaskNotifyGive(router_peer_task_h);
  host_idle();
  TEST_ASSERT_EQUAL_STRING("sbBS", s_order);
}

void test_queue_turn_resume_outside_a_command_does_nothing(void) {
  router_turn_resume();

  write_from(CLIENT, QT_OP_NOTE, 'n');
  host_idle();

  TEST_ASSERT_EQUAL_STRING("n", s_order);
}

void test_queue_a_full_work_ring_leaves_a_boards_command_its_room(void) {
  err_h refusal = NULL;
  const uint32_t n = fill_ring(0, &refusal);
  err_free(refusal);

  write_from(BOARD, QT_OP_NOTE, 'b');
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(n + 1u, s_ran.runs);
  TEST_ASSERT_EQUAL_UINT32(CMD_HEAD, s_b.len); /* run and answered, not refused */
}

/* ---- urgent work ------------------------------------------------------------------------------------------------ */

void test_queue_run_urgent_of_null_is_bad_arg(void) {
  TEST_ASSERT_ERR_ONLY(ERR_BAD_ARG, router_run_urgent(NULL));
}

void test_queue_run_urgent_runs_the_fn_once_on_the_urgent_task(void) {
  s_fn_runs = 0;

  TEST_ASSERT_NULL(router_run_urgent(fn_f));
  TEST_ASSERT_EQUAL_UINT32(0, s_fn_runs);
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, s_fn_runs);
  TEST_ASSERT_EQUAL_PTR(router_urgent_task_h, s_fn_task);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, s_fn_runs);
}

void test_queue_run_urgent_runs_after_the_urgent_commands_queued(void) {
  inject_note('U', ROUTER_FLAG_URGENT);
  TEST_ASSERT_NULL(router_run_urgent(fn_f));
  inject_note('V', ROUTER_FLAG_URGENT);

  host_idle();

  TEST_ASSERT_EQUAL_STRING("UVF", s_order);
}

void test_queue_run_urgent_of_the_same_fn_again_before_it_ran_runs_it_once(void) {
  s_fn_runs = 0;

  TEST_ASSERT_NULL(router_run_urgent(fn_f));
  TEST_ASSERT_NULL(router_run_urgent(fn_f));
  host_idle();

  TEST_ASSERT_EQUAL_UINT32(1, s_fn_runs);
}

void test_queue_run_urgent_of_another_fn_while_one_waits_is_busy_until_it_ran(void) {
  s_fn_runs = 0;
  TEST_ASSERT_NULL(router_run_urgent(fn_f));

  TEST_ASSERT_ERR_ONLY(ERR_BUSY, router_run_urgent(fn_g));

  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, s_fn_runs);
  TEST_ASSERT_NULL(router_run_urgent(fn_g));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(101, s_fn_runs);
}

/** @brief Work that waits for a notification of its own, as a call to another board does, and gets a command's. */
static void fn_waits(void) {
  inject_note('W', ROUTER_FLAG_URGENT);
  (void)ulTaskNotifyTake(pdTRUE, 0);
}

void test_queue_a_command_queued_while_the_urgent_fn_waits_runs_though_the_fn_took_its_wake(void) {
  TEST_ASSERT_NULL(router_run_urgent(fn_waits));

  host_idle();

  TEST_ASSERT_EQUAL_STRING("W", s_order);
}

void test_queue_refused_request_keeps_its_request_whole_up_to_the_records_size(void) {
  static uint8_t frame[CMD_HEAD + CONFIG_ERRORS_RECORD_REQ_MAX] = {HDR(T_REQ(0), CLIENT, QT_KEY, 8)};
  for (uint32_t i = CMD_HEAD; i < sizeof frame; i++) {
    frame[i] = (uint8_t)(0x40 + i);
  }
  err_h refusal = NULL;
  const uint32_t n = fill_ring(0, &refusal); /* a full ring refuses a request of any length */
  err_free(refusal);
  uint8_t req[CONFIG_ERRORS_RECORD_REQ_MAX] = {QT_KEY};
  memcpy(req + 1, frame + CMD_HEAD, sizeof req - 1u);

  for (uint32_t body = CONFIG_ERRORS_RECORD_REQ_MAX - 3u; body <= CONFIG_ERRORS_RECORD_REQ_MAX; body++) {
    host_reports_clear();
    to_router(&s_a, frame, CMD_HEAD + body);

    const uint32_t kept = body + 1u < CONFIG_ERRORS_RECORD_REQ_MAX ? body + 1u : CONFIG_ERRORS_RECORD_REQ_MAX;
    TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
    TEST_ASSERT_EQUAL_UINT32(kept, host_report_cmd(0)->req_len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(req, host_report_cmd(0)->req, kept);
    assert_record_cmd(s_a.data + CMD_HEAD, s_a.len - CMD_HEAD, CLIENT, 8, 0, req, kept);
  }
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(n, s_ran.runs);
}
