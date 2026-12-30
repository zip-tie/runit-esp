/**
 * @file rqtest.h
 * @brief What the router queue suite's files share: a test module at the root (key 0xF0) whose ops note where and how
 *        they ran, probe ports of the data matrix that keep the frames they got, a done callback that keeps what it
 *        got, and the reports (host_reports.h). A test file calls rq_setup and rq_teardown from its own setUp and
 *        tearDown.
 */
#pragma once

#include <stdarg.h>
#include <string.h>

#include "board_timer.h"
#include "err_record.h"
#include "errtest.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kconfig/errors.h"
#include "kconfig/router_queue.h"
#include "router_queue.h"
#include "router_table.h"

#include "host_freertos.h"
#include "host_log.h"
#include "host_reports.h"
#include "host_packet.h"
#include "host_test.h"

extern TaskHandle_t router_work_task_h;
extern TaskHandle_t router_peer_task_h;
extern TaskHandle_t router_urgent_task_h;

/** @brief The test module's key at the root. */
#define QT_KEY 0xF0

/* ---- the test module -------------------------------------------------------------------------------------------- */

/**
 * ECHO  R  key u8 -> u16 (key * 0x100 + 1)
 * FAIL  R  -> ERR_FULL{max 7}
 * NOTE  W  u8: appended to s_order, then where it ran is kept
 * BIG   R  -> CMD_DATA_MAX bytes, byte i = i * 3
 * GATE  W  u8 letter: appended to s_order, then waits for a notification of its task, then the letter in upper case
 * CALL  W  u8 letter: as GATE, but what it waits for is the answer of a request to port A (100 ms at most)
 * STEP  W  as CALL, with router_turn_resume after the answer, as a replay does before its next command
 */
#define QT_OPERATIONS(X, P)                          \
  X(P, OP_ECHO, 0x01, uint8_t,    uint16_t,   0)     \
  X(P, OP_FAIL, 0x02, cmd_none_t, cmd_none_t, 0)     \
  X(P, OP_NOTE, 0x03, cmd_none_t, uint8_t,    0)     \
  X(P, OP_BIG,  0x04, cmd_none_t, cmd_none_t, 0)     \
  X(P, OP_GATE, 0x05, cmd_none_t, uint8_t,    0)     \
  X(P, OP_CALL, 0x06, cmd_none_t, uint8_t,    0)     \
  X(P, OP_STEP, 0x07, cmd_none_t, uint8_t,    0)
CMD_TABLE_DECLARE(QT)

/** @brief Where the last op ran: its task, router_is_task, a copy of router_origin, and who it says sent it. */
static struct {
  uint32_t runs;
  TaskHandle_t task;
  bool is_task;
  bool had_origin;
  cmd_req_t origin;     /**< req points into req */
  uint8_t req[CMD_FRAME_MAX];
  uint8_t origin_or;    /**< router_origin_or(0x42) */
  uint8_t peer;         /**< of router_origin_peer, 0x42 when it wrote none */
  uint32_t peer_err;    /**< tag of its error, 0 for none */
} s_ran;
/** @brief The values of NOTE, GATE, CALL and STEP in the order they ran. */
static char s_order[64];
static uint32_t s_order_len;

static void note(char letter) {
  if (s_order_len < sizeof s_order - 1) {
    s_order[s_order_len++] = letter;
  }
}

static void note_where(void) {
  s_ran.runs++;
  s_ran.task = xTaskGetCurrentTaskHandle();
  s_ran.is_task = router_is_task();
  const cmd_req_t* o = router_origin();
  s_ran.had_origin = o != NULL;
  if (o != NULL) {
    s_ran.origin = *o;
    memcpy(s_ran.req, o->req, o->req_len < sizeof s_ran.req ? o->req_len : sizeof s_ran.req);
    s_ran.origin.req = s_ran.req;
  }
  s_ran.origin_or = router_origin_or(0x42);
  s_ran.peer = 0x42;
  const err_h e = router_origin_peer(&s_ran.peer);
  s_ran.peer_err = err_tag(e);
  err_free(e);
}

ROUTER_READ(QT, OP_ECHO) {
  (void)c;
  note_where();
  *value = (uint16_t)(*args * 0x100u + 1u);
  return NULL;
}

ROUTER_READ(QT, OP_FAIL) {
  (void)c;
  (void)args;
  note_where();
  return ERR_NEW(ERR_FULL, .max = 7);
}

ROUTER_WRITE(QT, OP_NOTE) {
  (void)c;
  (void)out;
  note((char)*args);
  note_where();
  return NULL;
}

/** @brief A letter of s_order in upper case: the end of the op that wrote it. */
#define END_OF(letter) (char)((letter) - 'a' + 'A')

ROUTER_WRITE(QT, OP_GATE) {
  (void)c;
  (void)out;
  note((char)*args);
  (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
  note(END_OF(*args));
  return NULL;
}

/** @brief A request to port A, waited for: what a command that uses another board does. */
static err_h ask_port_a(void) {
  static const uint8_t req[] = {QT_KEY, CMD_DIR_READ, 0x01, 0x05};
  uint8_t buf[4];
  uint32_t len = 0;
  return router_request_wait(0x8101, (cmd_in_t){req, sizeof req}, 0, 100, buf, sizeof buf, &len);
}

ROUTER_WRITE(QT, OP_CALL) {
  (void)c;
  (void)out;
  note((char)*args);
  ERR_TRY(ask_port_a());
  note(END_OF(*args));
  return NULL;
}

ROUTER_WRITE(QT, OP_STEP) {
  (void)c;
  (void)out;
  note((char)*args);
  ERR_TRY(ask_port_a());
  router_turn_resume();
  note(END_OF(*args));
  return NULL;
}

ROUTER_READ_OUT(QT, OP_BIG) {
  (void)c;
  (void)args;
  note_where();
  for (uint32_t i = 0; i < out->cap; i++) {
    out->data[i] = (uint8_t)(i * 3u);
  }
  out->len = out->cap;
  return NULL;
}

static const router_op_t k_qt_ops[] = {
    ROUTER_ENTRY_R(QT, OP_ECHO),
    ROUTER_ENTRY_R(QT, OP_FAIL),
    ROUTER_ENTRY_W(QT, OP_NOTE),
    ROUTER_ENTRY_R(QT, OP_BIG),
    ROUTER_ENTRY_W(QT, OP_GATE),
    ROUTER_ENTRY_W(QT, OP_CALL),
    ROUTER_ENTRY_W(QT, OP_STEP),
};
ROUTER_MODULE(static qt_router, k_qt_ops)
ROUTER_MODULE_REGISTER(QT_KEY, qt_router)

/* ---- probe ports ------------------------------------------------------------------------------------------------ */

/** @brief A port of the data matrix and the frames it got. */
typedef struct probe {
  data_matrix_port_t port;
  uint32_t frames;
  data_matrix_port_id_t from;     /**< of the last frame */
  router_flag_e flags;            /**< of the last frame */
  uint32_t len;                   /**< of the last frame */
  uint8_t data[CMD_FRAME_MAX + 8];
  void (*then)(struct probe* p);  /**< what its input does after it kept the frame, NULL: nothing */
} probe_t;

/** @brief Session-like ports: A (0x8101), B (0x8201), and C (0x8301), which is linked from the router's port. */
static probe_t s_a, s_b, s_c;

static void probe_in(data_matrix_port_t* self, data_matrix_port_id_t from, cmd_send_flag_e flags, cmd_in_t head,
                     cmd_in_t body) {
  uint8_t data[HOST_PACKET_MAX];
  const uint32_t len = host_packet_join(data, head, body);
  probe_t* p = DATA_MATRIX_OWNER(self, probe_t, port);
  p->frames++;
  p->from = from;
  p->flags = flags;
  p->len = len;
  memcpy(p->data, data, len < sizeof p->data ? len : sizeof p->data);
  if (p->then != NULL) {
    p->then(p);
  }
}

/** @brief A frame's header as bytes: [type][src][key][seq LE]. */
#define HDR(type, src, key, seq) (uint8_t)(type), (uint8_t)(src), (uint8_t)(key), (uint8_t)((seq) & 0xFF), \
                                 (uint8_t)((seq) >> 8)

/** @brief The type byte of a request with ROUTER_FLAG_* `flags`. */
#define T_REQ(flags) (CMD_TYPE(CMD_REQUEST) | (flags))

/** @brief Sends a frame out of probe `p` to the router's port. */
static inline void to_router(probe_t* p, const uint8_t* frame, uint32_t len) {
  TEST_ASSERT_TRUE(data_matrix_send_to(&p->port, ROUTER_PORT, 0, (cmd_in_t){frame, len}, (cmd_in_t){0}));
}

/* ---- the done callback ------------------------------------------------------------------------------------------ */

/** @brief What the done callbacks got. */
static struct {
  uint32_t calls;
  void* ctx;
  cmd_req_t cmd;          /**< req points into req */
  uint8_t req[CMD_FRAME_MAX];
  router_status_e status;
  uint32_t len;
  uint8_t data[CMD_FRAME_MAX];
  TaskHandle_t task;
  err_h give_back;        /**< what the callback returns once, NULL: nothing */
} s_done;

static err_h done(void* ctx, const cmd_req_t* cmd, router_status_e status, const uint8_t* data, uint32_t len) {
  s_done.calls++;
  s_done.ctx = ctx;
  s_done.cmd = *cmd;
  memcpy(s_done.req, cmd->req, cmd->req_len < sizeof s_done.req ? cmd->req_len : sizeof s_done.req);
  s_done.cmd.req = s_done.req;
  s_done.status = status;
  s_done.len = len;
  memcpy(s_done.data, data, len < sizeof s_done.data ? len : sizeof s_done.data);
  s_done.task = xTaskGetCurrentTaskHandle();
  err_h back = s_done.give_back;
  s_done.give_back = NULL;
  return back;
}

/* ---- records ---------------------------------------------------------------------------------------------------- */

/**
 * @brief Asserts the chain a record holds, outermost tag first, and frees it.
 * @param record The record.
 * @param len    Its bytes.
 * @param n      How many tags follow.
 */
static void assert_record_chain(const uint8_t* record, uint32_t len, uint32_t n, ...) {
  err_h chain = NULL;
  err_h bad = err_record_parse(record, len, &chain);
  TEST_ASSERT_NULL_MESSAGE(bad, "the record does not parse");
  va_list tags;
  va_start(tags, n);
  err_h node = chain;
  for (uint32_t i = 0; i < n; i++) {
    TEST_ASSERT_NOT_NULL_MESSAGE(node, "the chain is shorter");
    TEST_ASSERT_EQUAL_HEX32(va_arg(tags, uint32_t), err_tag(node));
    node = err_cause(node);
  }
  va_end(tags);
  TEST_ASSERT_NULL_MESSAGE(node, "the chain is longer");
  err_free(chain);
}

/**
 * @brief Asserts the head of a command's record: ERR_RECORD_SRC_COMMAND, then after the stamp the command [from][seq
 *        LE][flags][req_len, bit 7 cut] and the request, cut to CONFIG_ERRORS_RECORD_REQ_MAX.
 * @return The bytes of the head, where the chain starts.
 */
static inline uint32_t assert_record_cmd(const uint8_t* record, uint32_t len, uint8_t from, uint16_t seq,
                                         router_flag_e flags, const uint8_t* req, uint32_t req_len) {
  const uint32_t kept = req_len < CONFIG_ERRORS_RECORD_REQ_MAX ? req_len : CONFIG_ERRORS_RECORD_REQ_MAX;
  const uint32_t at = 1u + ERR_RECORD_STAMP_BYTES;
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(at + 5u + kept + 1u, len);
  TEST_ASSERT_EQUAL_HEX8(ERR_RECORD_SRC_COMMAND, record[0]);
  TEST_ASSERT_EQUAL_HEX8(from, record[at]);
  TEST_ASSERT_EQUAL_HEX8(seq & 0xFF, record[at + 1]);
  TEST_ASSERT_EQUAL_HEX8(seq >> 8, record[at + 2]);
  TEST_ASSERT_EQUAL_HEX8(flags, record[at + 3]);
  TEST_ASSERT_EQUAL_HEX8(kept | (kept < req_len ? ERR_RECORD_REQ_CUT : 0u), record[at + 4]);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(req, record + at + 5, kept);
  return at + 5u + kept;
}

/* ---- set up, tear down ------------------------------------------------------------------------------------------ */

static inline void rq_setup(void) {
  memset(&s_ran, 0, sizeof s_ran);
  memset(s_order, 0, sizeof s_order);
  s_order_len = 0;
  memset(&s_done, 0, sizeof s_done);
  memset(&s_a, 0, sizeof s_a);
  memset(&s_b, 0, sizeof s_b);
  memset(&s_c, 0, sizeof s_c);
  s_a.port = (data_matrix_port_t){.id = 0x8101, .in = probe_in};
  s_b.port = (data_matrix_port_t){.id = 0x8201, .in = probe_in};
  s_c.port = (data_matrix_port_t){.id = 0x8301, .in = probe_in};
  TEST_ASSERT_NULL(data_matrix_register(&s_a.port));
  TEST_ASSERT_NULL(data_matrix_register(&s_b.port));
  TEST_ASSERT_NULL(data_matrix_register(&s_c.port));
  const data_matrix_link_t to_c = {.from = ROUTER_PORT, .to = 0x8301};
  TEST_ASSERT_NULL(data_matrix_connect(&to_c));
  host_reports_start();
  host_idle();
}

static inline void rq_teardown(void) {
  s_a.then = s_b.then = s_c.then = NULL;
  router_request_fail_to(0x8101); /* a call a test left ends now, its callback still the test's */
  router_request_fail_to(0x8201);
  router_request_fail_to(0x8301);
  host_idle();
  TEST_ASSERT_NULL(data_matrix_unregister(&s_a.port));
  TEST_ASSERT_NULL(data_matrix_unregister(&s_b.port));
  TEST_ASSERT_NULL(data_matrix_unregister(&s_c.port));
  host_reports_stop();
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(CONFIG_ERRORS_POOL_BLOCKS, errtest_free_nodes(), "an error was not freed");
}
