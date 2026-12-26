/**
 * @file test_task_start.c
 * @brief Host test of when sys_device_remote starts its task: not at boot, but at the first subscription. In a file of
 *        its own: the task stays, so only the first test of an executable sees the board without it.
 */
#include "host_err.h"
#include "host_platform.h"
#include "../../sys_session/host_test/sesstest.h"

#include "freertos/task.h"
#include "sys_device_events.h"
#include "sys_device_remote.h"

#define MOD_REMOTE DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, MODULE_ID_REMOTE)

extern TaskHandle_t sys_device_remote_task_h;

static const sys_session_sub_t k_peer_rows[] = {{MODULE_ID_ROUTER, 0}, {MODULE_ID_REMOTE, 0}};

void setUp(void) {
  sess_setup();
  TEST_ASSERT_NULL(sys_session_set_boards(k_peer_rows, ARRAY_LEN(k_peer_rows)));
}

void tearDown(void) {
  host_heap_fail_after(-1);
  TEST_ASSERT_NULL(sys_session_detach(3));
  host_idle();
  sess_teardown();
}

void test_the_task_starts_with_the_first_subscription_and_is_kept(void) {
  mk_line(3, FRAMED_UP);
  TEST_ASSERT_NULL(sys_session_attach(3, 0, 0, NULL, 0));
  hello_from(3, PEER, 0xB0070001u, 0xB111D001u);
  link_ok(SYS_SESSION_PORT(3, MODULE_ID_REMOTE), MOD_REMOTE);
  link_ok(MOD_REMOTE, SYS_SESSION_PORT(3, MODULE_ID_REMOTE));
  host_idle();
  TEST_ASSERT_NULL(sys_device_remote_task_h);  // a session alone is no use of the module

  /* A frame nothing asked for is dropped: it starts no task and gets no answer. */
  tprov_logged = 0;
  uint8_t body[2 + sizeof(sys_event_t)] = {5, SYS_DEVICE_REMOTE_EVENT};
  peer_send(3, frame(CMD_TYPE(CMD_PUSH), PEER, MODULE_ID_REMOTE, 1, body, sizeof body));
  host_idle();
  TEST_ASSERT_NULL(sys_device_remote_task_h);
  TEST_ASSERT_EQUAL_UINT32(0, tprov_logged);

  /* A refused subscription starts none either. */
  TEST_ASSERT_ERR_ROOT(ERR_SESSION_NO_ROUTE, sys_device_remote_subscribe(1, CLIENT));
  TEST_ASSERT_NULL(sys_device_remote_task_h);

#if defined(CONFIG_IDF_TARGET_ESP32) /* where the stack is allocated when the task starts */
  host_heap_fail_after(0);
  err_h err = sys_device_remote_subscribe(1, PEER);
  host_heap_fail_after(-1);
  TEST_ASSERT_ERR_ROOT(ERR_NO_MEM, err);
  TEST_ASSERT_NULL(sys_device_remote_task_h);
#endif

  /* The next one tries again. */
  TEST_ASSERT_NULL(sys_device_remote_subscribe(1, PEER));
  const TaskHandle_t task = sys_device_remote_task_h;
  TEST_ASSERT_NOT_NULL(task);

  /* Now a frame for a device this board does not have is answered: the task runs, the dropped one is not in its queue. */
  peer_send(3, frame(CMD_TYPE(CMD_PUSH), PEER, MODULE_ID_REMOTE, 2, body, sizeof body));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, tprov_logged);

  sys_device_remote_unsubscribe(1, PEER);
  TEST_ASSERT_NULL(sys_device_remote_subscribe(2, PEER));
  TEST_ASSERT_EQUAL_PTR(task, sys_device_remote_task_h);
}
