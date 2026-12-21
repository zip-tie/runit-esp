/**
 * @file test_draft_and_run.c
 * @brief Host tests of sys_actions draft upload, replay and router ops (sys_actions.c, router/sys_actions_router.c):
 *        peer-owned drafts, replacement, CRC/offset/size checks, RUN vs RUN_ALL, depth limit, request injection,
 *        and all ACTIONS router ops.
 */
#include <string.h>

#include "crc.h"
#include "data_matrix.h"
#include "err_sink.h"
#include "fake_nvs.h"
#include "kconfig/sys_actions.h"
#include "nvs_store.h"
#include "router.h"
#include "router_queue.h"
#include "router_table.h"
#include "sys_actions.h"
#include "sys_device.h"
#include "sys_actions_errors.h"
#include "sys_actions_router.h"

#include "host_freertos.h"
#include "host_test.h"

#define APP_A  0xF0u
#define APP_B  0xF1u
#define REC(n) SYS_ACTIONS_ID(SYS_ACTIONS_CLASS_USER, (n))
#define AT_KEY 0x7Bu

#define AT_OPERATIONS(X, P)                     \
  X(P, OP_LOG,  0x01, cmd_none_t, uint8_t,    0) \
  X(P, OP_FAIL, 0x02, cmd_none_t, cmd_none_t, 0)
CMD_TABLE_DECLARE(AT)

static uint8_t s_steps[16];
static uint32_t s_step_count;
static uint32_t s_reported;

static void on_report(err_h chain, const cmd_req_t* cmd) {
  (void)chain, (void)cmd;
  s_reported++;
}

/** @brief The LOG value whose handler latches the safe state (a STOP on the urgent task meanwhile). */
#define LOG_LATCHES 0xEEu

ROUTER_WRITE(AT, OP_LOG) {
  if (*args == LOG_LATCHES) {
    sys_device_safe_set(true);
  }
  (void)c, (void)out;
  if (s_step_count < sizeof s_steps) {
    s_steps[s_step_count] = *args;
  }
  s_step_count++;
  return NULL;
}

ROUTER_WRITE(AT, OP_FAIL) {
  (void)c, (void)args, (void)out;
  return ERR_NEW(ERR_BAD_ARG);
}

static const router_op_t k_at_ops[] = {
    ROUTER_ENTRY_W(AT, OP_LOG),
    ROUTER_ENTRY_W(AT, OP_FAIL),
};
ROUTER_MODULE(static at_router, k_at_ops)
ROUTER_MODULE_REGISTER(AT_KEY, at_router)

typedef struct {
  data_matrix_port_t port;
  uint32_t calls;
  uint8_t status;
  uint32_t len;
  uint8_t data[CMD_FRAME_MAX];
} peer_t;

static void peer_in(data_matrix_port_t* self, data_matrix_port_id_t from, uint8_t flags, const uint8_t* data,
                    uint32_t len) {
  (void)from, (void)flags;
  peer_t* p = DATA_MATRIX_OWNER(self, peer_t, port);
  p->calls++;
  p->status = (len >= CMD_HEAD && (data[0] & CMD_TYPE_STATUS)) ? ROUTER_STATUS_ERROR : ROUTER_STATUS_OK;
  p->len = len > CMD_HEAD ? len - CMD_HEAD : 0;
  if (p->len > 0) {
    memcpy(p->data, data + CMD_HEAD, p->len < sizeof p->data ? p->len : sizeof p->data);
  }
}

static peer_t s_peer = {.port = {.id = DATA_MATRIX_PORT(DATA_MATRIX_PORT_PROVIDER, 6), .in = peer_in}};
static bool s_port_reg;

static uint8_t queue_act(uint8_t src, uint8_t dir, uint8_t op, const void* payload, uint32_t len) {
  uint8_t f[CMD_HEAD + 2u + 64u];
  const cmd_hdr_t h = {.type = CMD_TYPE(CMD_REQUEST), .src = src, .key = MODULE_ID_ACTIONS, .seq = 1};
  memcpy(f, &h, CMD_HEAD);
  f[CMD_HEAD] = dir;
  f[CMD_HEAD + 1] = op;
  if (len > 0) {
    memcpy(f + CMD_HEAD + 2, payload, len);
  }
  s_peer.calls = 0;
  TEST_ASSERT_TRUE(data_matrix_send_to(&s_peer.port, ROUTER_PORT, 0, f, CMD_HEAD + 2u + len));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(1, s_peer.calls);
  return s_peer.status;
}

static void assert_tag(uint32_t want, err_h e) {
  TEST_ASSERT_NOT_NULL_MESSAGE(e, "expected error");
  TEST_ASSERT_EQUAL_HEX32(want, err_tag(e));
  err_free(e);
}

void setUp(void) {
  fake_nvs_reset();
  TEST_ASSERT_NULL(nvs_store_init(CONFIG_SYS_ACTIONS_PARTITION));
  TEST_ASSERT_NULL(sys_actions_init());
  if (!s_port_reg) {
    TEST_ASSERT_NULL(data_matrix_register(&s_peer.port));
    TEST_ASSERT_NULL(data_matrix_connect(&(data_matrix_link_t){ROUTER_PORT, s_peer.port.id}));
    s_port_reg = true;
  }
  err_set_sink(on_report);
  s_step_count = 0;
  s_reported = 0;
}

void tearDown(void) {
  sys_actions_abort();
  err_set_sink(NULL);
}

void test_draft_upload_ownership_validation_and_abort(void) {
  const uint8_t img[] = {4, 0, AT_KEY, CMD_DIR_WRITE, AT_OP_LOG, 0xA1};
  const uint32_t crc = crc32_ieee(0, img, sizeof img);

  /* Direct C validation of draft bounds. */
  assert_tag(ERR_ACTION_BAD_ID, sys_actions_record_begin(SYS_ACTIONS_ID_NONE, sizeof img));
  assert_tag(ERR_ACTION_EMPTY, sys_actions_record_begin(REC(1), 0));
  assert_tag(ERR_ACTION_TOO_BIG, sys_actions_record_begin(REC(1), CONFIG_SYS_ACTIONS_MAX_BYTES + 1));
  assert_tag(ERR_ACTION_NO_DRAFT, sys_actions_record_write(0, img, sizeof img));
  assert_tag(ERR_BAD_ARG, sys_actions_record_write(0, NULL, 1));
  assert_tag(ERR_ACTION_NO_DRAFT, sys_actions_record_commit(crc));

  /* APP_A begins, writes in two chunks, commits via router_queue. */
  const sys_actions_begin_args_t beg = {.id = REC(1), .len = sizeof img};
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, queue_act(APP_A, CMD_DIR_WRITE, ACTIONS_OP_BEGIN, &beg, sizeof beg));

  /* APP_B replaces APP_A's draft; APP_A's write/commit fail and APP_A's abort leaves APP_B's draft intact. */
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, queue_act(APP_B, CMD_DIR_WRITE, ACTIONS_OP_BEGIN, &beg, sizeof beg));
  uint8_t wr[sizeof(sys_actions_write_args_t) + sizeof img];
  const sys_actions_write_args_t w0 = {.offset = 0};
  memcpy(wr, &w0, sizeof w0);
  memcpy(wr + sizeof w0, img, 2);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, queue_act(APP_A, CMD_DIR_WRITE, ACTIONS_OP_WRITE, wr, sizeof w0 + 2));
  const sys_actions_commit_args_t com = {.crc32 = crc};
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, queue_act(APP_A, CMD_DIR_WRITE, ACTIONS_OP_COMMIT, &com, sizeof com));
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, queue_act(APP_A, CMD_DIR_WRITE, ACTIONS_OP_ABORT, NULL, 0));

  /* APP_B checks bad offset, incomplete commit (closes draft), re-begins, overflow, bad CRC, bad frames, abort. */
  const sys_actions_write_args_t w_bad = {.offset = 1};
  memcpy(wr, &w_bad, sizeof w_bad);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, queue_act(APP_B, CMD_DIR_WRITE, ACTIONS_OP_WRITE, wr, sizeof w_bad + 2));
  memcpy(wr, &w0, sizeof w0);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, queue_act(APP_B, CMD_DIR_WRITE, ACTIONS_OP_WRITE, wr, sizeof w0 + 2));
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, queue_act(APP_B, CMD_DIR_WRITE, ACTIONS_OP_COMMIT, &com, sizeof com));
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, queue_act(APP_B, CMD_DIR_WRITE, ACTIONS_OP_BEGIN, &beg, sizeof beg));
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, queue_act(APP_B, CMD_DIR_WRITE, ACTIONS_OP_WRITE, wr, sizeof w0 + 2));
  const sys_actions_write_args_t w2 = {.offset = 2};
  memcpy(wr, &w2, sizeof w2);
  memcpy(wr + sizeof w2, img + 2, sizeof img - 2);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR,
                          queue_act(APP_B, CMD_DIR_WRITE, ACTIONS_OP_WRITE, wr, sizeof w2 + sizeof img));
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK,
                          queue_act(APP_B, CMD_DIR_WRITE, ACTIONS_OP_WRITE, wr, sizeof w2 + sizeof img - 2));
  const sys_actions_commit_args_t bad_crc = {.crc32 = crc ^ 1u};
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR,
                          queue_act(APP_B, CMD_DIR_WRITE, ACTIONS_OP_COMMIT, &bad_crc, sizeof bad_crc));

  /* Draft with valid CRC but invalid frame layout fails commit. */
  const uint8_t bad_img[] = {0, 0, 0, 0};
  const sys_actions_begin_args_t beg_bad = {.id = REC(1), .len = sizeof bad_img};
  const sys_actions_commit_args_t com_bad = {.crc32 = crc32_ieee(0, bad_img, sizeof bad_img)};
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK,
                          queue_act(APP_B, CMD_DIR_WRITE, ACTIONS_OP_BEGIN, &beg_bad, sizeof beg_bad));
  memcpy(wr, &w0, sizeof w0);
  memcpy(wr + sizeof w0, bad_img, sizeof bad_img);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK,
                          queue_act(APP_B, CMD_DIR_WRITE, ACTIONS_OP_WRITE, wr, sizeof w0 + sizeof bad_img));
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR,
                          queue_act(APP_B, CMD_DIR_WRITE, ACTIONS_OP_COMMIT, &com_bad, sizeof com_bad));

  /* Owner abort discards the draft so subsequent commit fails. */
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, queue_act(APP_B, CMD_DIR_WRITE, ACTIONS_OP_BEGIN, &beg, sizeof beg));
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, queue_act(APP_B, CMD_DIR_WRITE, ACTIONS_OP_ABORT, NULL, 0));
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, queue_act(APP_B, CMD_DIR_WRITE, ACTIONS_OP_COMMIT, &com, sizeof com));

  /* Re-upload and commit cleanly. */
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, queue_act(APP_B, CMD_DIR_WRITE, ACTIONS_OP_BEGIN, &beg, sizeof beg));
  memcpy(wr, &w0, sizeof w0);
  memcpy(wr + sizeof w0, img, sizeof img);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK,
                          queue_act(APP_B, CMD_DIR_WRITE, ACTIONS_OP_WRITE, wr, sizeof w0 + sizeof img));
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, queue_act(APP_B, CMD_DIR_WRITE, ACTIONS_OP_COMMIT, &com, sizeof com));

  /* Router READ / INFO / LIST / REMOVE / REMOVE_ALL. */
  const sys_actions_id_args_t id_arg = {.id = REC(1)};
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, queue_act(APP_B, CMD_DIR_READ, ACTIONS_OP_INFO, &id_arg, sizeof id_arg));
  TEST_ASSERT_EQUAL_UINT32(sizeof(sys_actions_info_t), s_peer.len);

  const sys_actions_read_args_t rd = {.id = REC(1), .offset = 0};
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, queue_act(APP_B, CMD_DIR_READ, ACTIONS_OP_READ, &rd, sizeof rd));
  TEST_ASSERT_EQUAL_UINT32(sizeof img, s_peer.len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(img, s_peer.data, sizeof img);

  const sys_actions_list_args_t ls = {.start = 0};
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, queue_act(APP_B, CMD_DIR_READ, ACTIONS_OP_LIST, &ls, sizeof ls));
  TEST_ASSERT_TRUE(s_peer.len >= sizeof(uint16_t) + sizeof(uint32_t));
  uint16_t list_total = 0;
  memcpy(&list_total, s_peer.data, sizeof list_total);
  TEST_ASSERT_EQUAL_UINT16(4, list_total);  // 4 records total (REC(1) replaced onboard slot 1 or onboard + user)

  /* OP_LIST with cap too small fails with ERR_CMD_OUT_FULL. */
  uint8_t ls_req[3 + sizeof ls] = {MODULE_ID_ACTIONS, CMD_DIR_READ, ACTIONS_OP_LIST};
  memcpy(ls_req + 3, &ls, sizeof ls);
  uint8_t tiny[4];
  cmd_out_t out = {.data = tiny, .cap = sizeof tiny};
  err_h e = router_route((cmd_in_t){ls_req, sizeof ls_req}, &out);
  TEST_ASSERT_NOT_NULL(e);
  TEST_ASSERT_EQUAL_HEX32(ERR_CMD_OUT_FULL, err_root_tag(e));
  err_free(e);

  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, queue_act(APP_B, CMD_DIR_WRITE, ACTIONS_OP_REMOVE, &id_arg, sizeof id_arg));
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR,
                          queue_act(APP_B, CMD_DIR_WRITE, ACTIONS_OP_REMOVE, &id_arg, sizeof id_arg));
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, queue_act(APP_B, CMD_DIR_WRITE, ACTIONS_OP_REMOVE_ALL, NULL, 0));
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, queue_act(APP_B, CMD_DIR_READ, ACTIONS_OP_LIST, &ls, sizeof ls));
  memcpy(&list_total, s_peer.data, sizeof list_total);
  TEST_ASSERT_EQUAL_UINT16(0, list_total);
}

void test_run_run_all_depth_limit_and_request(void) {
  /* Outside router task -> ERR_ACTION_WRONG_TASK. */
  assert_tag(ERR_ACTION_WRONG_TASK, sys_actions_run(REC(1), false));
  assert_tag(ERR_ACTION_BAD_ID, sys_actions_request(SYS_ACTIONS_ID_NONE, false));

  /* Record with LOG(1), FAIL, LOG(2), FAIL, LOG(3). */
  const uint8_t rec[] = {
      4, 0, AT_KEY, CMD_DIR_WRITE, AT_OP_LOG, 1,
      3, 0, AT_KEY, CMD_DIR_WRITE, AT_OP_FAIL,
      4, 0, AT_KEY, CMD_DIR_WRITE, AT_OP_LOG, 2,
      3, 0, AT_KEY, CMD_DIR_WRITE, AT_OP_FAIL,
      4, 0, AT_KEY, CMD_DIR_WRITE, AT_OP_LOG, 3,
  };
  TEST_ASSERT_NULL(sys_actions_set(REC(10), rec, sizeof rec));
  const sys_actions_id_args_t id10 = {.id = REC(10)};

  /* OP_RUN stops at first failure (step 1). */
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, queue_act(APP_A, CMD_DIR_WRITE, ACTIONS_OP_RUN, &id10, sizeof id10));
  TEST_ASSERT_EQUAL_UINT32(1, s_step_count);
  TEST_ASSERT_EQUAL_UINT8(1, s_steps[0]);

  /* OP_RUN_ALL runs all 5 steps, returns first error and reports second failure. */
  s_step_count = 0;
  s_reported = 0;
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, queue_act(APP_A, CMD_DIR_WRITE, ACTIONS_OP_RUN_ALL, &id10, sizeof id10));
  TEST_ASSERT_EQUAL_UINT32(3, s_step_count);
  TEST_ASSERT_EQUAL_UINT8(1, s_steps[0]);
  TEST_ASSERT_EQUAL_UINT8(2, s_steps[1]);
  TEST_ASSERT_EQUAL_UINT8(3, s_steps[2]);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(2, s_reported);

  /* Self-calling record hits CONFIG_SYS_ACTIONS_MAX_DEPTH after exactly MAX_DEPTH executions. */
  const uint32_t self_id = REC(11);
  uint8_t loop[6 + 2 + 3 + sizeof self_id] = {
      4, 0, AT_KEY, CMD_DIR_WRITE, AT_OP_LOG, 0x77,
      7, 0, MODULE_ID_ACTIONS, CMD_DIR_WRITE, ACTIONS_OP_RUN,
  };
  memcpy(loop + 11, &self_id, sizeof self_id);
  TEST_ASSERT_NULL(sys_actions_set(self_id, loop, sizeof loop));
  const sys_actions_id_args_t id11 = {.id = self_id};
  s_step_count = 0;
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, queue_act(APP_A, CMD_DIR_WRITE, ACTIONS_OP_RUN, &id11, sizeof id11));
  TEST_ASSERT_EQUAL_UINT32(CONFIG_SYS_ACTIONS_MAX_DEPTH, s_step_count);

  /* sys_actions_request runs a valid record asynchronously on both normal and urgent lanes. */
  const uint8_t ok[] = {4, 0, AT_KEY, CMD_DIR_WRITE, AT_OP_LOG, 0x55};
  TEST_ASSERT_NULL(sys_actions_set(REC(12), ok, sizeof ok));
  s_step_count = 0;
  TEST_ASSERT_NULL(sys_actions_request(REC(12), false));
  TEST_ASSERT_NULL(sys_actions_request(REC(12), true));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(2, s_step_count);
  TEST_ASSERT_EQUAL_UINT8(0x55, s_steps[0]);
  TEST_ASSERT_EQUAL_UINT8(0x55, s_steps[1]);
}

void test_a_replay_ends_when_the_safe_state_comes_and_one_started_in_it_runs(void) {
  const uint8_t rec[] = {
      4, 0, AT_KEY, CMD_DIR_WRITE, AT_OP_LOG, 1,
      4, 0, AT_KEY, CMD_DIR_WRITE, AT_OP_LOG, LOG_LATCHES,
      4, 0, AT_KEY, CMD_DIR_WRITE, AT_OP_LOG, 3,
  };
  TEST_ASSERT_NULL(sys_actions_set(REC(20), rec, sizeof rec));
  const sys_actions_id_args_t id = {.id = REC(20)};

  s_step_count = 0;
  const uint8_t ended = queue_act(APP_A, CMD_DIR_WRITE, ACTIONS_OP_RUN_ALL, &id, sizeof id);
  const uint32_t ran = s_step_count;
  s_step_count = 0;
  const uint8_t in_it = queue_act(APP_A, CMD_DIR_WRITE, ACTIONS_OP_RUN_ALL, &id, sizeof id);
  sys_device_safe_set(false);

  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_ERROR, ended);
  TEST_ASSERT_EQUAL_UINT32(2, ran);
  TEST_ASSERT_EQUAL_UINT8(ROUTER_STATUS_OK, in_it);
  TEST_ASSERT_EQUAL_UINT32(3, s_step_count);
}
