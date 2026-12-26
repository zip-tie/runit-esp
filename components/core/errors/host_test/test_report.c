/**
 * @file test_report.c
 * @brief A chain as log lines (err_log.c) and its report (err_sink.c): the line of a node, the level of a chain, the
 *        sink, and err_boot.
 */
#include <stdio.h>
#include <string.h>

#include "err_internal.h"
#include "err_log.h"
#include "err_record.h"
#include "err_sink.h"
#include "errtest.h"

#include "host_assert.h"
#include "host_log.h"
#include "host_test.h"

#define POOL    CONFIG_ERRORS_POOL_BLOCKS
#define LOG_TAG "err_log.c"

/** @brief What the test sink saw, one entry per call. */
static struct {
  uint32_t calls;
  uint32_t tag;          /**< err_tag of the chain it got */
  uint32_t root;         /**< err_root_tag of the chain it got */
  const cmd_req_t* cmd;  /**< the command it got */
  size_t log_lines;      /**< log lines written before the call */
  uint32_t free_nodes;   /**< free pool nodes during the call */
} s_sink;

static void sink(err_h chain, const cmd_req_t* cmd) {
  s_sink.calls++;
  s_sink.tag = err_tag(chain);
  s_sink.root = err_root_tag(chain);
  s_sink.cmd = cmd;
  s_sink.log_lines = host_log_count();
  s_sink.free_nodes = errtest_free_nodes();
}

void setUp(void) {
  memset(&s_sink, 0, sizeof s_sink);
}

void tearDown(void) {
  err_set_sink(NULL);
  err_log_enable(true);
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(POOL, errtest_free_nodes(), "a test left nodes taken");
}

/**
 * @brief The line a node made at `line` of this file in `func` has: `head` (index, name, payload) and the call site
 * where nodes carry one.
 */
static const char* expected(const char* head, int line, const char* func) {
  static char full[512];
#if CONFIG_ERRORS_INFO
  snprintf(full, sizeof full, "%s @ test_report.c:%d %s()", head, line, func);
#else
  (void)line;
  (void)func;
  snprintf(full, sizeof full, "%s", head);
#endif
  return full;
}

/** @brief The text of log line `i`; fails the test when there is none. */
static const char* line_at(size_t i) {
  const host_log_line_t* l = host_log_at(i);
  TEST_ASSERT_NOT_NULL_MESSAGE(l, "fewer log lines");
  TEST_ASSERT_EQUAL_STRING(LOG_TAG, l->tag);
  return l->text;
}

/** @brief The level of log line `i`. */
static esp_log_level_t level_at(size_t i) {
  const host_log_line_t* l = host_log_at(i);
  TEST_ASSERT_NOT_NULL_MESSAGE(l, "fewer log lines");
  return l->level;
}

/* ---- the line of a node ----------------------------------------------------------------------------------------- */

void test_err_log_line_is_index_name_module_code_severity_payload_and_call_site(void) {
  const int line = __LINE__ + 1;
  err_h e = ERR_NEW(ERR_T_CRIT, .b = 0xA1B2);

  err_log(e);

  TEST_ASSERT_EQUAL_UINT32(1, host_log_count());
  TEST_ASSERT_EQUAL_STRING(expected("[0] ERR_T_CRIT (ERRTEST.3) CRITICAL data: b2 a1", line, __func__), line_at(0));
  err_free(e);
}

void test_err_log_writes_one_line_per_node_outermost_first(void) {
  const int line = __LINE__ + 1;
  err_h root = ERR_NEW(ERR_FULL, .max = 0x0102);
  const int line2 = __LINE__ + 1;
  err_h chain = ERR_WRAP(root, ERR_T_LOW, .a = 0x7F);

  err_log(chain);

  TEST_ASSERT_EQUAL_UINT32(2, host_log_count());
  TEST_ASSERT_EQUAL_STRING(expected("[0] ERR_T_LOW (ERRTEST.2) LOW data: 7f", line2, __func__), line_at(0));
  TEST_ASSERT_EQUAL_STRING(expected("[1] ERR_FULL (CORE.9) MEDIUM data: 02 01", line, __func__), line_at(1));
  err_free(chain);
}

void test_err_log_line_of_a_tag_with_no_payload_has_no_data(void) {
  const int line = __LINE__ + 1;
  err_h e = ERR_NEW(ERR_T_CONTEXT);

  err_log(e);

  TEST_ASSERT_EQUAL_STRING(expected("[0] ERR_T_CONTEXT (ERRTEST.1) NONE", line, __func__), line_at(0));
  err_free(e);
}

void test_err_log_line_of_an_esp_error_names_the_code(void) {
  const int line = __LINE__ + 1;
  err_h e = ERR_NEW(ERR_ESP_ERR, .code = ESP_ERR_NO_MEM);

  err_log(e);

  TEST_ASSERT_EQUAL_STRING(expected("[0] ERR_ESP_ERR (CORE.2) HIGH ESP_ERR_NO_MEM (0x101)", line, __func__),
                           line_at(0));
  err_free(e);
}

void test_err_log_line_of_a_tag_no_module_registered_is_the_tag_in_hex(void) {
  static const uint8_t data[] = {0xAA};
  const int line = __LINE__ + 1;
  err_h e = ERR__NEW(ERR_T_UNKNOWN, data, sizeof data, NULL);

  err_log(e);

  TEST_ASSERT_EQUAL_STRING(expected("[0] unknown tag 0x00f10007", line, __func__), line_at(0));
  err_free(e);
}

void test_err_log_line_of_a_severity_past_the_known_ones_is_a_question_mark(void) {
  /* 5: the first value past CRITICAL. */
  static const err_tag_info_t tags[] = {{.tag = ERR_TAG(0x87, 1), .name = "ODD", .size = 0, .sev = 5}};
  static const err_module_t module = {.id = 0x87, .name = "M87", .tags = tags, .count = 1};
  err__register_module(&module);
  const int line = __LINE__ + 1;
  err_h e = ERR__NEW(ERR_TAG(0x87, 1), NULL, 0, NULL);

  err_log(e);

  TEST_ASSERT_EQUAL_STRING(expected("[0] ODD (M87.1) ?", line, __func__), line_at(0));
  TEST_ASSERT_EQUAL_INT(ESP_LOG_ERROR, level_at(0)); /* above high */
  err_free(e);
}

void test_err_log_line_of_a_node_from_a_record_has_no_call_site(void) {
  static const uint8_t record[] = {0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0x01, 0x02, 0x00, 0xF0, 0x00, 0x01, 0x33};
  err_h chain = NULL;
  TEST_ASSERT_NULL(err_record_parse(record, sizeof record, &chain));

  err_log(chain);

  TEST_ASSERT_EQUAL_STRING("[0] ERR_T_LOW (ERRTEST.2) LOW data: 33", line_at(0));
  err_free(chain);
}

void test_err_log_line_of_the_longest_payload_is_whole(void) {
  uint8_t data[ERR_DATA_MAX];
  char head[16 + 3 * ERR_DATA_MAX + 64] = "[0] ERR_T_FULL (ERRTEST.4) MEDIUM data:";
  for (uint32_t i = 0; i < ERR_DATA_MAX; i++) {
    data[i] = (uint8_t)(0xC0 + i);
    snprintf(head + strlen(head), sizeof head - strlen(head), " %02x", data[i]);
  }
  const int line = __LINE__ + 1;
  err_h e = ERR__NEW(ERR_T_FULL, data, sizeof data, NULL);

  err_log(e);

  TEST_ASSERT_EQUAL_STRING(expected(head, line, __func__), line_at(0));
  err_free(e);
}

/* ---- the level of a chain --------------------------------------------------------------------------------------- */

void test_err_log_writes_every_line_of_a_chain_at_the_level_of_its_highest_severity(void) {
  err_h chain = ERR_WRAP(ERR_WRAP(ERR_NEW(ERR_T_LOW, .a = 1), ERR_T_CRIT, .b = 1), ERR_T_CONTEXT);

  err_log(chain);

  TEST_ASSERT_EQUAL_UINT32(3, host_log_count());
  TEST_ASSERT_EQUAL_UINT32(3, host_log_count_level(ESP_LOG_ERROR));
  err_free(chain);
}

void test_err_log_level_is_error_from_high_warn_at_medium_info_below(void) {
  err_h high = ERR_NEW(ERR_BAD_ARG);
  err_h medium = ERR_NEW(ERR_FULL, .max = 1);
  err_h low = ERR_NEW(ERR_T_LOW, .a = 1);
  err_h none = ERR_NEW(ERR_T_CONTEXT);

  err_log(high);
  err_log(medium);
  err_log(low);
  err_log(none);

  TEST_ASSERT_EQUAL_INT(ESP_LOG_ERROR, level_at(0));
  TEST_ASSERT_EQUAL_INT(ESP_LOG_WARN, level_at(1));
  TEST_ASSERT_EQUAL_INT(ESP_LOG_INFO, level_at(2));
  TEST_ASSERT_EQUAL_INT(ESP_LOG_INFO, level_at(3));
  err_free(high);
  err_free(medium);
  err_free(low);
  err_free(none);
}

void test_err_log_ctx_writes_the_context_first_at_the_chains_level(void) {
  err_h chain = ERR_NEW(ERR_FULL, .max = 1);

  err_log_ctx(chain, "cmd 0x24 failed");

  TEST_ASSERT_EQUAL_UINT32(2, host_log_count());
  TEST_ASSERT_EQUAL_STRING("cmd 0x24 failed", line_at(0));
  TEST_ASSERT_EQUAL_INT(ESP_LOG_WARN, level_at(0));
  TEST_ASSERT_EQUAL_STRING_LEN("[0] ERR_FULL", line_at(1), 12);
  err_free(chain);
}

void test_err_log_of_no_error_writes_nothing_even_with_a_context(void) {
  err_log(NULL);
  err_log_ctx(NULL, "context");

  TEST_ASSERT_EQUAL_UINT32(0, host_log_count());
}

void test_err_log_enable_off_silences_chains_and_on_brings_them_back(void) {
  err_h chain = ERR_NEW(ERR_BAD_ARG);

  err_log_enable(false);
  err_log_ctx(chain, "context");
  err_report(ERR_NEW(ERR_BAD_ARG));
  TEST_ASSERT_EQUAL_UINT32(0, host_log_count());

  err_log_enable(true);
  err_log(chain);
  TEST_ASSERT_EQUAL_UINT32(1, host_log_count());
  err_free(chain);
}

void test_err_log_of_the_longest_chain_writes_every_node_and_no_warning(void) {
  err_h held[POOL];
  for (uint32_t i = 0; i < POOL; i++) {
    held[i] = ERR_NEW(ERR_T_CONTEXT);
  }
  err_h chain = ERR_NEW(ERR_T_CONTEXT); /* the pool-empty node */
  for (uint32_t i = 0; i < POOL; i++) {
    err_free(held[i]);
  }
  for (uint32_t i = 0; i < POOL; i++) {
    chain = ERR_WRAP(chain, ERR_T_CONTEXT);
  }

  err_log(chain);

  TEST_ASSERT_EQUAL_UINT32(POOL + 1, host_log_count());
  char last[48];
  snprintf(last, sizeof last, "[%u] ERR_POOL_EMPTY (CORE.1) LOW", (unsigned)POOL);
  TEST_ASSERT_EQUAL_STRING(last, line_at(POOL));
  TEST_ASSERT_LOGGED(LOG_TAG, "ERR_POOL_EMPTY");
  TEST_ASSERT_NOT_LOGGED(LOG_TAG, "stopped");
  err_free(chain);
}

void test_err_log_of_a_cyclic_chain_stops_after_the_longest_chain_and_says_so(void) {
  err_h a = ERR_NEW(ERR_T_LOW, .a = 1);
  err_h b = ERR_WRAP(a, ERR_T_CONTEXT);
  a->next = b; /* a cycle: only a corrupted chain has one */

  err_log(b);

  a->next = NULL;
  TEST_ASSERT_EQUAL_UINT32(ERR_CHAIN_MAX + 1, host_log_count());
  TEST_ASSERT_EQUAL_STRING("chain longer than the pool - corrupted (cycle?), stopped", line_at(ERR_CHAIN_MAX));
  TEST_ASSERT_EQUAL_INT(ESP_LOG_INFO, level_at(ERR_CHAIN_MAX)); /* the chain's level: low */
  err_free(b);
}

/* ---- reports ---------------------------------------------------------------------------------------------------- */

void test_err_report_ex_logs_then_gives_the_chain_and_command_to_the_sink_then_frees_it(void) {
  const cmd_req_t cmd = {.req = NULL, .req_len = 0, .seq = 3, .src = 1, .flags = 0};
  err_set_sink(sink);
  err_h chain = ERR_WRAP(ERR_NEW(ERR_T_CRIT, .b = 1), ERR_T_LOW, .a = 2);

  err_report_ex(chain, "context", &cmd);

  TEST_ASSERT_EQUAL_UINT32(1, s_sink.calls);
  TEST_ASSERT_EQUAL_HEX32(ERR_T_LOW, s_sink.tag);
  TEST_ASSERT_EQUAL_HEX32(ERR_T_CRIT, s_sink.root);
  TEST_ASSERT_EQUAL_PTR(&cmd, s_sink.cmd);
  TEST_ASSERT_EQUAL_UINT32(3, s_sink.log_lines);         /* context and both nodes, before the sink */
  TEST_ASSERT_EQUAL_UINT32(POOL - 2, s_sink.free_nodes); /* the chain, still whole in the sink */
  TEST_ASSERT_EQUAL_STRING("context", line_at(0));
  TEST_ASSERT_EQUAL_UINT32(POOL, errtest_free_nodes()); /* freed after */
}

void test_err_report_is_a_report_without_context_or_command(void) {
  err_set_sink(sink);

  err_report(ERR_NEW(ERR_T_CRIT, .b = 1));

  TEST_ASSERT_EQUAL_UINT32(1, s_sink.calls);
  TEST_ASSERT_NULL(s_sink.cmd);
  TEST_ASSERT_EQUAL_UINT32(1, host_log_count());
  TEST_ASSERT_EQUAL_STRING_LEN("[0] ERR_T_CRIT", line_at(0), 14);
}

void test_err_report_without_a_sink_logs_and_frees(void) {
  err_report(ERR_NEW(ERR_T_CRIT, .b = 1));

  TEST_ASSERT_EQUAL_UINT32(1, host_log_count());
  TEST_ASSERT_EQUAL_UINT32(POOL, errtest_free_nodes());
}

void test_err_set_sink_null_takes_the_sink_away(void) {
  err_set_sink(sink);
  err_set_sink(NULL);

  err_report(ERR_NEW(ERR_T_LOW, .a = 1));

  TEST_ASSERT_EQUAL_UINT32(0, s_sink.calls);
}

void test_err_report_of_no_error_does_nothing(void) {
  err_set_sink(sink);

  err_report(NULL);
  err_report_ex(NULL, "context", NULL);

  TEST_ASSERT_EQUAL_UINT32(0, s_sink.calls);
  TEST_ASSERT_EQUAL_UINT32(0, host_log_count());
}

/* ---- boot ------------------------------------------------------------------------------------------------------- */

void test_err_boot_of_no_error_goes_on(void) {
  err_boot(NULL);

  TEST_ASSERT_EQUAL_UINT32(0, host_log_count());
}

void test_err_boot_of_an_error_logs_it_and_aborts(void) {
  err_set_sink(sink);
  static err_h chain;
  chain = ERR_NEW(ERR_T_CRIT, .b = 1);

  HOST_EXPECT_FAIL("abort() called at ", err_boot(chain));

  TEST_ASSERT_EQUAL_UINT32(1, host_log_count());
  TEST_ASSERT_EQUAL_STRING_LEN("[0] ERR_T_CRIT", line_at(0), 14);
  TEST_ASSERT_EQUAL_UINT32(0, s_sink.calls); /* at boot there is no sink yet: the log only */
  err_free(chain);
}
