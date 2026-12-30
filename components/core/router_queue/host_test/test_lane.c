/**
 * @file test_lane.c
 * @brief The router's lanes (router_queue.md): a module's normal commands handed on to another task, their order, what
 *        runs meanwhile, their answers, a full lane, and one whose task has not started. The test is the lane's task.
 */
#include "rqtest.h"

/** @brief The key of the module on the lane: the ops of the test module (rqtest.h). */
#define LANE_KEY 0xF1
#define CLIENT   CMD_SRC_CLIENT_FIRST
#define BOARD    0x05
#define LANE_SIZE 256u

U_RINGBUFFER_DEFINE(s_lane_rb, LANE_SIZE, RINGBUF_TYPE_NOSPLIT);

/** @brief The lane's task: whether it has started, and how often it was woken. */
static bool s_started;
static uint32_t s_wakes;
static uint8_t s_buf[CMD_FRAME_MAX];

static bool wake(void) {
  s_wakes += s_started ? 1u : 0u;
  return s_started;
}

static const router_lane_t k_lane = {.rb = &s_lane_rb, .wake = wake};

ROUTER_MODULE(static lane_router, k_qt_ops)
ROUTER_MODULE_REGISTER(LANE_KEY, lane_router)
ROUTER_LANE_REGISTER(LANE_KEY, &k_lane)

void setUp(void) {
  rq_setup();
  s_started = true;
  s_wakes = 0;
}

void tearDown(void) {
  router_lane_run(&k_lane, s_buf);
  rq_teardown();
}

/** @brief Injects NOTE `letter` for the module `key`, answered to done(). */
static void inject_note(uint8_t key, char letter, router_flag_e flags) {
  const uint8_t req[] = {key, CMD_DIR_WRITE, QT_OP_NOTE, (uint8_t)letter};
  TEST_ASSERT_NULL(router_inject((cmd_in_t){req, sizeof req}, flags, done, NULL));
}

void test_lane_command_runs_on_the_lanes_task_and_is_answered_to_its_port(void) {
  static const uint8_t frame[] = {HDR(T_REQ(0), CLIENT, LANE_KEY, 0x1234), CMD_DIR_READ, QT_OP_ECHO, 0x02};
  static const uint8_t want[] = {HDR(CMD_TYPE(CMD_ANSWER), CMD_SRC_NONE, LANE_KEY, 0x1234), 0x01, 0x02};

  to_router(&s_a, frame, sizeof frame);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(0, s_ran.runs); /* handed on, not run */
  TEST_ASSERT_EQUAL_UINT32(1, s_wakes);

  router_lane_run(&k_lane, s_buf);

  TEST_ASSERT_EQUAL_UINT32(1, s_ran.runs);
  TEST_ASSERT_EQUAL_PTR(xTaskGetCurrentTaskHandle(), s_ran.task);
  TEST_ASSERT_TRUE(s_ran.had_origin);
  TEST_ASSERT_EQUAL_HEX8(CLIENT, s_ran.origin.src);
  TEST_ASSERT_EQUAL_UINT16(0x1234, s_ran.origin.seq);
  TEST_ASSERT_NULL(router_origin()); /* not left behind by the command */
  TEST_ASSERT_EQUAL_UINT32(1, s_a.frames);
  TEST_ASSERT_EQUAL_UINT32(sizeof want, s_a.len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, s_a.data, sizeof want);
}

void test_lane_command_waits_while_the_other_modules_ones_run(void) {
  inject_note(LANE_KEY, 's', 0);
  inject_note(QT_KEY, 'n', 0);
  host_idle();
  TEST_ASSERT_EQUAL_STRING("n", s_order);

  router_lane_run(&k_lane, s_buf);
  TEST_ASSERT_EQUAL_STRING("ns", s_order);
}

void test_lane_command_comes_after_what_was_queued_before_it(void) {
  inject_note(QT_KEY, 'a', 0);
  const uint8_t gate[] = {QT_KEY, CMD_DIR_WRITE, QT_OP_GATE, 'g'};
  TEST_ASSERT_NULL(router_inject((cmd_in_t){gate, sizeof gate}, 0, NULL, NULL));
  inject_note(LANE_KEY, 's', 0);
  host_idle();
  router_lane_run(&k_lane, s_buf);
  TEST_ASSERT_EQUAL_STRING("ag", s_order); /* the lane has nothing yet: the gate still runs */

  xTaskNotifyGive(router_work_task_h);
  host_idle();
  router_lane_run(&k_lane, s_buf);
  TEST_ASSERT_EQUAL_STRING("agGs", s_order);
}

void test_lane_commands_of_clients_and_of_boards_run_in_the_order_they_were_handed_on(void) {
  static const char k_letters[] = "1234";
  for (uint32_t i = 0; i < 4; i++) {
    const uint8_t src = (i & 1u) ? BOARD : CLIENT;
    const uint8_t frame[] = {HDR(T_REQ(0), src, LANE_KEY, i), CMD_DIR_WRITE, QT_OP_NOTE, (uint8_t)k_letters[i]};
    to_router(&s_b, frame, sizeof frame);
    host_idle();
  }

  router_lane_run(&k_lane, s_buf);

  TEST_ASSERT_EQUAL_STRING(k_letters, s_order);
  TEST_ASSERT_EQUAL_UINT32(4, s_b.frames);
}

void test_lane_command_that_fails_is_answered_with_its_record_and_reported(void) {
  const uint8_t req[] = {LANE_KEY, CMD_DIR_READ, QT_OP_FAIL};

  TEST_ASSERT_NULL(router_inject((cmd_in_t){req, sizeof req}, 0, done, NULL));
  host_idle();
  router_lane_run(&k_lane, s_buf);

  TEST_ASSERT_EQUAL_UINT32(1, s_done.calls);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, s_done.status);
  assert_record_chain(s_done.data, s_done.len, 3, ERR_ROUTER_KEY, ERR_ROUTER_OP, ERR_FULL);
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
}

void test_lane_whose_task_has_not_started_is_run_by_the_router_task(void) {
  s_started = false;

  inject_note(LANE_KEY, 'a', 0);
  inject_note(QT_KEY, 'b', 0);
  inject_note(LANE_KEY, 'c', 0);
  host_idle();

  TEST_ASSERT_EQUAL_STRING("abc", s_order);
  TEST_ASSERT_EQUAL_PTR(router_work_task_h, s_ran.task);
  TEST_ASSERT_EQUAL_UINT32(3, s_done.calls);
}

void test_full_lane_refuses_a_command_and_the_queued_ones_all_run(void) {
  const uint32_t most = LANE_SIZE / (8u + 2u * sizeof(void*) + 8u + 4u); /* a NOTE: the ring's header, the queue's, 4 */

  for (uint32_t i = 0; i <= most; i++) {
    inject_note(LANE_KEY, 'x', 0);
  }
  host_idle();

  const uint32_t refused = s_done.calls;
  TEST_ASSERT_GREATER_THAN_UINT32(0, refused);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, s_done.status);
  assert_record_chain(s_done.data, s_done.len, 1, ERR_ROUTER_QUEUE_FULL);
  TEST_ASSERT_EQUAL_UINT32(refused, host_reports_count());
  router_lane_run(&k_lane, s_buf);
  TEST_ASSERT_EQUAL_UINT32(most + 1u - refused, s_ran.runs);
  TEST_ASSERT_EQUAL_UINT32(most + 1u, s_done.calls);
}

void test_urgent_command_of_a_lanes_module_runs_on_the_urgent_task(void) {
  inject_note(LANE_KEY, 'u', ROUTER_FLAG_URGENT);
  host_idle();

  TEST_ASSERT_EQUAL_STRING("u", s_order);
  TEST_ASSERT_EQUAL_PTR(router_urgent_task_h, s_ran.task);
  TEST_ASSERT_EQUAL_UINT32(0, s_wakes);
}
