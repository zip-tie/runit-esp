/**
 * @file test_log.c
 * @brief Host tests of sys_log (sys_log.c, router/sys_log_router.c): config validation and router ops, ESP_LOG
 *        hooking, console mirroring, ANSI/CRLF stripping, two-part line joining, ISR and reentrancy guards, error
 *        history ring wraparound, urgent ERRORS push, and remote error relay.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "data_matrix.h"
#include "err_record.h"
#include "errors_id.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kconfig/sys_log.h"
#include "router.h"
#include "sdkconfig.h"
#include "sys_log.h"
#include "sys_log_router.h"

#include "host_freertos.h"
#include "host_log.h"
#include "host_err.h"
#include "host_packet.h"
#include "host_test.h"

#define MOD_LOGS   DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, MODULE_ID_LOG)
#define MOD_ERRORS DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, MODULE_ID_ERRORS)

typedef struct {
  data_matrix_port_t port;
  uint32_t calls;
  cmd_send_flag_e flags;
  uint32_t len;
  uint8_t data[CMD_FRAME_MAX];
  bool log_inside;
  bool report_inside;
} sink_t;

static vprintf_like_t s_log_hook;
static uint32_t s_console_calls;
static int s_console_ret = 42;
static bool s_inited;

/** @brief Writes a line as ESP_LOG does: it is queued, and goes out once the timers' task runs. */
static int queue_line(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  const int r = s_log_hook(fmt, ap);
  va_end(ap);
  return r;
}

/** @brief A line written and sent. */
#define emit_vprintf(...) emitted(queue_line(__VA_ARGS__))

static int emitted(int r) {
  host_idle();
  return r;
}

static int fake_console(const char* fmt, va_list ap) {
  (void)fmt, (void)ap;
  s_console_calls++;
  return s_console_ret;
}

static void sink_in(data_matrix_port_t* self, data_matrix_port_id_t from, cmd_send_flag_e flags, cmd_in_t head,
                    cmd_in_t body) {
  uint8_t data[HOST_PACKET_MAX];
  const uint32_t len = host_packet_join(data, head, body);
  (void)from;
  sink_t* s = DATA_MATRIX_OWNER(self, sink_t, port);
  s->calls++;
  s->flags = flags;
  s->len = len;
  memcpy(s->data, data, len < sizeof s->data ? len : sizeof s->data);
  if (s->log_inside) {
    s->log_inside = false;
    queue_line("nested log line\n");
  }
  if (s->report_inside) {
    s->report_inside = false;
    err_h e = ERR_NEW(ERR_BAD_ARG);
    sys_log_report(e, NULL);
    err_free(e);
  }
}

static sink_t s_log_sink = {.port = {.id = DATA_MATRIX_PORT(DATA_MATRIX_PORT_PROVIDER, 1), .in = sink_in}};
static sink_t s_err_a = {.port = {.id = DATA_MATRIX_PORT(DATA_MATRIX_PORT_PROVIDER, 2), .in = sink_in}};
static sink_t s_err_b = {.port = {.id = DATA_MATRIX_PORT(DATA_MATRIX_PORT_PROVIDER, 3), .in = sink_in}};

static uint8_t s_ans[CMD_DATA_MAX];
static uint32_t s_ans_len;

static err_h route_log(cmd_dir_e dir, uint8_t op, const void* args, uint32_t len) {
  uint8_t req[64] = {MODULE_ID_LOG, dir, op};
  if (len > 0) {
    memcpy(req + 3, args, len);
  }
  cmd_out_t out = {.data = s_ans, .cap = sizeof s_ans, .len = 0};
  const err_h e = router_route((cmd_in_t){req, 3u + len}, &out);
  s_ans_len = out.len;
  return e;
}

void setUp(void) {
  if (!s_inited) {
    TEST_ASSERT_NULL(data_matrix_register(&s_log_sink.port));
    TEST_ASSERT_NULL(data_matrix_register(&s_err_a.port));
    TEST_ASSERT_NULL(data_matrix_register(&s_err_b.port));
    esp_log_set_vprintf(fake_console);
    TEST_ASSERT_NULL(sys_log_init());
    /* Check defaults applied by sys_log_init() before any sys_log_set(). */
    sys_log_cfg_t init_cfg = {0};
    sys_log_get(&init_cfg);
    TEST_ASSERT_EQUAL_UINT8(CONFIG_LOG_DEFAULT_LEVEL, init_cfg.level);
    TEST_ASSERT_EQUAL_UINT8(0, init_cfg.mirror_serial);
    TEST_ASSERT_EQUAL_UINT8(1, init_cfg.trace_errors);
    TEST_ASSERT_EQUAL((esp_log_level_t)CONFIG_LOG_DEFAULT_LEVEL, esp_log_level_get("*"));
    s_log_hook = esp_log_set_vprintf(NULL);
    esp_log_set_vprintf(s_log_hook);
    TEST_ASSERT_NOT_NULL(s_log_hook);
    s_inited = true;
  } else {
    /* Re-install hook after host_reset() resets esp_log's vprintf to default. */
    esp_log_set_vprintf(s_log_hook);
    const sys_log_cfg_t def = {.level = CONFIG_LOG_DEFAULT_LEVEL, .mirror_serial = 0, .trace_errors = 1};
    TEST_ASSERT_NULL(sys_log_set(&def));
  }
  s_console_calls = 0;
  s_log_sink.calls = 0;
  s_log_sink.log_inside = false;
  s_log_sink.report_inside = false;
  s_err_a.calls = 0;
  s_err_a.log_inside = false;
  s_err_a.report_inside = false;
  s_err_b.calls = 0;
}

void tearDown(void) {
  err_free(data_matrix_disconnect(&(data_matrix_link_t){MOD_LOGS, s_log_sink.port.id}));
  err_free(data_matrix_disconnect(&(data_matrix_link_t){MOD_ERRORS, s_err_a.port.id}));
  err_free(data_matrix_disconnect(&(data_matrix_link_t){MOD_ERRORS, s_err_b.port.id}));
  host_isr_set(false);
}

/* ---- config and router ------------------------------------------------------------------------------------------- */

void test_config_defaults_validation_and_router(void) {
  sys_log_cfg_t cfg = {0};
  TEST_ASSERT_NULL(route_log(CMD_DIR_READ, LOG_OP_CONFIG, NULL, 0));
  TEST_ASSERT_EQUAL_UINT32(sizeof cfg, s_ans_len);
  memcpy(&cfg, s_ans, sizeof cfg);
  TEST_ASSERT_EQUAL_UINT8(CONFIG_LOG_DEFAULT_LEVEL, cfg.level);
  TEST_ASSERT_EQUAL_UINT8(0, cfg.mirror_serial);
  TEST_ASSERT_EQUAL_UINT8(1, cfg.trace_errors);

  /* Valid bounds: level 0 and CONFIG_LOG_MAXIMUM_LEVEL. */
  cfg = (sys_log_cfg_t){.level = 0, .mirror_serial = 1, .trace_errors = 0};
  TEST_ASSERT_NULL(route_log(CMD_DIR_WRITE, LOG_OP_CONFIG, &cfg, sizeof cfg));
  TEST_ASSERT_EQUAL(ESP_LOG_NONE, esp_log_level_get("*"));

  cfg = (sys_log_cfg_t){.level = CONFIG_LOG_MAXIMUM_LEVEL, .mirror_serial = 0, .trace_errors = 1};
  TEST_ASSERT_NULL(route_log(CMD_DIR_WRITE, LOG_OP_CONFIG, &cfg, sizeof cfg));
  TEST_ASSERT_EQUAL((esp_log_level_t)CONFIG_LOG_MAXIMUM_LEVEL, esp_log_level_get("*"));

  /* Invalid configs rejected without changing current settings. */
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, sys_log_set(NULL));
  sys_log_cfg_t bad = {.level = CONFIG_LOG_MAXIMUM_LEVEL + 1, .mirror_serial = 0, .trace_errors = 1};
  TEST_ASSERT_ERR_ROOT(ERR_RANGE, route_log(CMD_DIR_WRITE, LOG_OP_CONFIG, &bad, sizeof bad));
  bad = (sys_log_cfg_t){.level = 2, .mirror_serial = 2, .trace_errors = 1};
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, route_log(CMD_DIR_WRITE, LOG_OP_CONFIG, &bad, sizeof bad));
  bad = (sys_log_cfg_t){.level = 2, .mirror_serial = 0, .trace_errors = 2};
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, route_log(CMD_DIR_WRITE, LOG_OP_CONFIG, &bad, sizeof bad));

  sys_log_get(&cfg);
  TEST_ASSERT_EQUAL_UINT8(CONFIG_LOG_MAXIMUM_LEVEL, cfg.level);
  TEST_ASSERT_EQUAL_UINT8(0, cfg.mirror_serial);
  TEST_ASSERT_EQUAL_UINT8(1, cfg.trace_errors);
}

void test_mirror_serial_controls_console_forwarding(void) {
  TEST_ASSERT_EQUAL_INT(0, emit_vprintf("quiet\n"));
  TEST_ASSERT_EQUAL_UINT32(0, s_console_calls);

  const sys_log_cfg_t on = {.level = 3, .mirror_serial = 1, .trace_errors = 1};
  TEST_ASSERT_NULL(sys_log_set(&on));
  TEST_ASSERT_EQUAL_INT(s_console_ret, emit_vprintf("loud\n"));
  TEST_ASSERT_EQUAL_UINT32(1, s_console_calls);

  /* trace_errors controls err_log_enable(). */
  const sys_log_cfg_t trace_off = {.level = 3, .mirror_serial = 0, .trace_errors = 0};
  TEST_ASSERT_NULL(sys_log_set(&trace_off));
  err_report(ERR_NEW(ERR_BAD_ARG));
  TEST_ASSERT_NOT_LOGGED(NULL, "ERR_BAD_ARG");

  const sys_log_cfg_t trace_on = {.level = 3, .mirror_serial = 1, .trace_errors = 1};
  TEST_ASSERT_NULL(sys_log_set(&trace_on));
  s_console_calls = 0;
  err_report(ERR_NEW(ERR_BAD_ARG));
  TEST_ASSERT_GREATER_THAN_UINT32(0, s_console_calls);
}

/* ---- log port, ANSI cleaning, guards ----------------------------------------------------------------------------- */

void test_log_ansi_stripping_unlinked_skip_and_truncation(void) {
  /* Unlinked: nothing sent. */
  emit_vprintf("\x1b[0;32mI (10) tag: hi\x1b[0m\r\n");
  TEST_ASSERT_EQUAL_UINT32(0, s_log_sink.calls);

  TEST_ASSERT_NULL(data_matrix_connect(&(data_matrix_link_t){MOD_LOGS, s_log_sink.port.id}));

  /* ANSI sequences with boundary terminators A, Z, a, z separated by text + trailing CR/LF stripped. */
  emit_vprintf("\x1b[1A1\x1b[2Z2\x1b[3a3\x1b[4z4\x1b[0m\r\n");
  TEST_ASSERT_EQUAL_UINT32(1, s_log_sink.calls);
  TEST_ASSERT_EQUAL_HEX8(CMD_SEND_NOWAIT, s_log_sink.flags);
  TEST_ASSERT_EQUAL_HEX8(CMD_TYPE(CMD_PUSH), s_log_sink.data[0]);
  TEST_ASSERT_EQUAL_HEX8(MODULE_ID_LOG, s_log_sink.data[2]);
  const char* want = "1234";
  TEST_ASSERT_EQUAL_UINT32(CMD_HEAD + strlen(want), s_log_sink.len);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(want, s_log_sink.data + CMD_HEAD, strlen(want));

  /* Single-byte write (n == 1) and single-byte cleaned line (len == 1). */
  emit_vprintf("!");
  emit_vprintf("\n");
  TEST_ASSERT_EQUAL_UINT32(2, s_log_sink.calls);
  TEST_ASSERT_EQUAL_UINT32(CMD_HEAD + 1u, s_log_sink.len);
  TEST_ASSERT_EQUAL_UINT8('!', s_log_sink.data[CMD_HEAD]);

  /* Empty or ANSI/CRLF-only line is dropped. */
  emit_vprintf("");
  emit_vprintf("\x1b[0m\r\n");
  TEST_ASSERT_EQUAL_UINT32(2, s_log_sink.calls);

  /* Over-long line is truncated to CMD_DATA_MAX - 1 bytes. */
  char big[CMD_DATA_MAX + 32];
  memset(big, 'X', sizeof big - 1);
  big[sizeof big - 1] = '\0';
  emit_vprintf("%s", big);
  TEST_ASSERT_EQUAL_UINT32(3, s_log_sink.calls);
  TEST_ASSERT_EQUAL_UINT32(CMD_HEAD + CMD_DATA_MAX - 1u, s_log_sink.len);
}

void test_log_skipped_in_isr_and_during_reentrant_send(void) {
  TEST_ASSERT_NULL(data_matrix_connect(&(data_matrix_link_t){MOD_LOGS, s_log_sink.port.id}));
  TEST_ASSERT_NULL(data_matrix_connect(&(data_matrix_link_t){MOD_ERRORS, s_err_a.port.id}));

  host_isr_set(true);
  queue_line("from isr\n");
  host_isr_set(false);
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(0, s_log_sink.calls);

  /* Reentrant log and report inside sink_in are suppressed by s_sending. */
  s_log_sink.log_inside = true;
  s_log_sink.report_inside = true;
  emit_vprintf("outer\n");
  TEST_ASSERT_EQUAL_UINT32(1, s_log_sink.calls);
  TEST_ASSERT_EQUAL_UINT32(0, s_err_a.calls);

  /* Next normal log works again (s_sending was cleared). */
  emit_vprintf("after\n");
  TEST_ASSERT_EQUAL_UINT32(2, s_log_sink.calls);
}

/* ---- the queue ---------------------------------------------------------------------------------------------------- */

void test_log_line_goes_out_of_the_timers_task_and_not_of_its_own(void) {
  TEST_ASSERT_NULL(data_matrix_connect(&(data_matrix_link_t){MOD_LOGS, s_log_sink.port.id}));

  queue_line("first\n");
  queue_line("second\n");
  TEST_ASSERT_EQUAL_UINT32(0, s_log_sink.calls);

  host_idle();
  TEST_ASSERT_EQUAL_UINT32(2, s_log_sink.calls);
  TEST_ASSERT_EQUAL_UINT8_ARRAY("second", s_log_sink.data + CMD_HEAD, 6);
}

void test_log_lines_past_the_queues_room_are_lost_and_the_next_ones_go_out(void) {
  TEST_ASSERT_NULL(data_matrix_connect(&(data_matrix_link_t){MOD_LOGS, s_log_sink.port.id}));
  const uint32_t lines = CONFIG_SYS_LOG_QUEUE_BYTES / CMD_FRAME_MAX; /* more than fit: each has a header too */

  for (uint32_t i = 0; i < lines; i++) {
    queue_line("%u\n", (unsigned)(i % 10u));
  }
  host_idle();
  TEST_ASSERT_GREATER_THAN_UINT32(1, s_log_sink.calls);
  TEST_ASSERT_LESS_THAN_UINT32(lines, s_log_sink.calls);
  /* The first ones, in order. */
  TEST_ASSERT_EQUAL_UINT8('0' + (s_log_sink.calls - 1u) % 10u, s_log_sink.data[CMD_HEAD]);

  s_log_sink.calls = 0;
  emit_vprintf("again\n");
  TEST_ASSERT_EQUAL_UINT32(1, s_log_sink.calls);
}

void test_log_line_queued_before_its_link_ends_is_dropped(void) {
  const data_matrix_link_t link = {MOD_LOGS, s_log_sink.port.id};
  TEST_ASSERT_NULL(data_matrix_connect(&link));
  queue_line("late\n");
  TEST_ASSERT_NULL(data_matrix_disconnect(&link));

  host_idle();
  TEST_ASSERT_EQUAL_UINT32(0, s_log_sink.calls);
}

/* ---- two-part line joining --------------------------------------------------------------------------------------- */

static void other_task_log(void* arg) {
  (void)arg;
  queue_line("from other\n");
  vTaskDelete(NULL);
}

void test_log_joins_two_part_line_from_same_task_only(void) {
  TEST_ASSERT_NULL(data_matrix_connect(&(data_matrix_link_t){MOD_LOGS, s_log_sink.port.id}));

  /* Short prefix (< 32 B) without '\n' is held; rest from same task is joined. */
  emit_vprintf("%c (%d) %s:", 'I', 42, "wifi");
  TEST_ASSERT_EQUAL_UINT32(0, s_log_sink.calls);
  emit_vprintf("state: %s\n", "up");
  TEST_ASSERT_EQUAL_UINT32(1, s_log_sink.calls);
  const char* want = "I (42) wifi:state: up";
  TEST_ASSERT_EQUAL_UINT32(CMD_HEAD + strlen(want), s_log_sink.len);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(want, s_log_sink.data + CMD_HEAD, strlen(want));

  /* Next line has nothing prepended. */
  emit_vprintf("plain\n");
  TEST_ASSERT_EQUAL_UINT32(2, s_log_sink.calls);
  TEST_ASSERT_EQUAL_UINT32(CMD_HEAD + 5u, s_log_sink.len);

  /* Prefix of exactly PART_MAX (32) bytes without '\n' is NOT held. */
  emit_vprintf("01234567890123456789012345678901");
  TEST_ASSERT_EQUAL_UINT32(3, s_log_sink.calls);

  /* Prefix held by test thread is NOT joined with another task's line. */
  emit_vprintf("prefix:");
  TEST_ASSERT_EQUAL_UINT32(3, s_log_sink.calls);
  TaskHandle_t h = NULL;
  TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(other_task_log, "ot", 4096, NULL, 5, &h));
  host_idle();
  TEST_ASSERT_EQUAL_UINT32(4, s_log_sink.calls);
  TEST_ASSERT_EQUAL_UINT32(CMD_HEAD + 10u, s_log_sink.len);
  TEST_ASSERT_EQUAL_UINT8_ARRAY("from other", s_log_sink.data + CMD_HEAD, 10);

  /* Over-long second part does not overflow; sends second part alone and clears held prefix. */
  char long_rest[CMD_DATA_MAX];
  memset(long_rest, 'A', sizeof long_rest - 2);
  long_rest[sizeof long_rest - 2] = '\n';
  long_rest[sizeof long_rest - 1] = '\0';
  emit_vprintf("%s", long_rest);
  TEST_ASSERT_EQUAL_UINT32(5, s_log_sink.calls);
  TEST_ASSERT_EQUAL_UINT8('A', s_log_sink.data[CMD_HEAD]);
}

/* ---- error history, urgent push and relay ------------------------------------------------------------------------ */

void test_error_report_null_ignored_and_history_wraps_with_urgent_push(void) {
  TEST_ASSERT_NULL(data_matrix_connect(&(data_matrix_link_t){MOD_ERRORS, s_err_a.port.id}));
  TEST_ASSERT_NULL(data_matrix_connect(&(data_matrix_link_t){MOD_ERRORS, s_err_b.port.id}));

  /* Report with command context encodes cmd into the record; readable before wraparound. */
  const uint8_t req_bytes[] = {0x12, 0x01, 0x03};
  const cmd_req_t cmd = {.req = req_bytes, .req_len = sizeof req_bytes, .src = 0x20, .seq = 7};
  err_h first = ERR_NEW(ERR_BAD_ARG);
  sys_log_report(first, &cmd);
  err_free(first);
  TEST_ASSERT_EQUAL_UINT32(1, s_err_a.calls);
  uint8_t rec0[ERR_RECORD_MAX];
  uint32_t total0 = 0;
  const uint32_t len0 = sys_log_error_get(0, rec0, &total0);
  TEST_ASSERT_GREATER_THAN_UINT32(0, total0);
  TEST_ASSERT_LESS_THAN_UINT32(CONFIG_SYS_LOG_ERRORS_KEPT, total0);
  TEST_ASSERT_GREATER_THAN_UINT32(0, len0);
  err_h p0 = NULL;
  TEST_ASSERT_NULL(err_record_parse(rec0, len0, &p0));
  TEST_ASSERT_EQUAL_HEX32(ERR_BAD_ARG, err_tag(p0));
  err_free(p0);
  s_err_a.calls = 0;
  s_err_b.calls = 0;

  /* Push CONFIG_SYS_LOG_ERRORS_KEPT + 2 errors so the ring wraps by 2. */
  for (int i = 0; i < CONFIG_SYS_LOG_ERRORS_KEPT + 2; i++) {
    err_h e = ERR_NEW(ERR_RANGE, .value = i, .min = 0, .max = 100);
    sys_log_report(e, NULL);
    err_free(e);
  }
  TEST_ASSERT_EQUAL_UINT32(CONFIG_SYS_LOG_ERRORS_KEPT + 2, s_err_a.calls);
  TEST_ASSERT_EQUAL_UINT32(CONFIG_SYS_LOG_ERRORS_KEPT + 2, s_err_b.calls);
  TEST_ASSERT_EQUAL_HEX8(CMD_SEND_NOWAIT | CMD_SEND_URGENT, s_err_a.flags);
  TEST_ASSERT_EQUAL_HEX8(CMD_TYPE(CMD_PUSH) | CMD_SEND_URGENT, s_err_a.data[0]);
  TEST_ASSERT_EQUAL_HEX8(MODULE_ID_ERRORS, s_err_a.data[2]);

  /* Oldest kept (index 0) has value 2; newest has value CONFIG_SYS_LOG_ERRORS_KEPT + 1. */
  sys_log_errors_args_t a = {.index = 0};
  TEST_ASSERT_NULL(route_log(CMD_DIR_READ, LOG_OP_ERRORS, &a, sizeof a));
  TEST_ASSERT_EQUAL_UINT8(CONFIG_SYS_LOG_ERRORS_KEPT, s_ans[0]);
  TEST_ASSERT_GREATER_THAN_UINT32(1, s_ans_len);
  err_h parsed = NULL;
  TEST_ASSERT_NULL(err_record_parse(s_ans + 1, s_ans_len - 1u, &parsed));
  TEST_ASSERT_EQUAL_HEX32(ERR_RANGE, err_tag(parsed));
  TEST_ASSERT_EQUAL_INT32(2, ERR_DATA(parsed, ERR_RANGE)->value);
  err_free(parsed);

  a.index = CONFIG_SYS_LOG_ERRORS_KEPT - 1;
  TEST_ASSERT_NULL(route_log(CMD_DIR_READ, LOG_OP_ERRORS, &a, sizeof a));
  TEST_ASSERT_NULL(err_record_parse(s_ans + 1, s_ans_len - 1u, &parsed));
  TEST_ASSERT_EQUAL_INT32(CONFIG_SYS_LOG_ERRORS_KEPT + 1, ERR_DATA(parsed, ERR_RANGE)->value);
  err_free(parsed);

  /* Index past end returns only [total]. */
  a.index = CONFIG_SYS_LOG_ERRORS_KEPT;
  TEST_ASSERT_NULL(route_log(CMD_DIR_READ, LOG_OP_ERRORS, &a, sizeof a));
  TEST_ASSERT_EQUAL_UINT32(1, s_ans_len);
  TEST_ASSERT_EQUAL_UINT8(CONFIG_SYS_LOG_ERRORS_KEPT, s_ans[0]);

  /* Relay: incoming record on ERRORS from err_a goes to err_b, not back to err_a. */
  s_err_a.calls = 0;
  s_err_b.calls = 0;
  const uint8_t fwd[] = {0xDE, 0xAD, 0xBE, 0xEF};
  TEST_ASSERT_TRUE(data_matrix_send_to(&s_err_a.port, MOD_ERRORS, CMD_SEND_URGENT,
                                       (cmd_in_t){fwd, sizeof fwd}, (cmd_in_t){0}));
  TEST_ASSERT_EQUAL_UINT32(0, s_err_a.calls);
  TEST_ASSERT_EQUAL_UINT32(1, s_err_b.calls);
  TEST_ASSERT_EQUAL_HEX8(CMD_SEND_URGENT, s_err_b.flags);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(fwd, s_err_b.data, sizeof fwd);
}
