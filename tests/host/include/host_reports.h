/**
 * @file host_reports.h
 * @brief Keeps the errors the code under test reports (err_report, err_report_ex), so a test reads them afterwards. For
 *        the suites that build errors.
 *
 * A kept chain is a copy with nodes of its own: err_tag, err_cause, err_find, err_root_tag and ERR_DATA read it like the
 * reported one, and the pool is not used for it. It belongs to the recorder: never free it. A test file calls
 * host_reports_start from its setUp and host_reports_stop from its tearDown.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "cmd_types.h"
#include "err_internal.h"
#include "err_sink.h"
#include "errors.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "host_test.h"

/** @brief The reports kept: later ones are only counted. */
#define HOST_REPORTS_MAX 32

/** @brief The longest request kept with a report, in bytes: a whole frame's. */
#define HOST_REPORT_REQ_MAX 512

/**
 * @brief The payload of the first node with `tag` in the chain of report `i`, as err_data_<tag>_t. A chain without the
 *        tag fails the test.
 * @usage TEST_ASSERT_EQUAL_UINT8(5, HOST_REPORT_DATA(0, ERR_DEV_ID)->id);
 */
#define HOST_REPORT_DATA(i, tag) ((const err_data_##tag##_t*)host_report_data((i), (tag)))

/** @cond */
typedef struct {
  uint8_t node[ERR_CHAIN_MAX][CONFIG_ERRORS_POOL_BLOCK_SIZE] __attribute__((aligned(4)));
  TaskHandle_t task;
  bool has_cmd;
  cmd_req_t cmd; /* req points into req */
  uint8_t req[HOST_REPORT_REQ_MAX];
} host_report_t;

static __attribute__((unused)) struct {
  uint32_t count;
  host_report_t kept[HOST_REPORTS_MAX];
} s_host_reports;

static inline void host_reports_sink(err_h chain, const cmd_req_t* cmd) {
  const uint32_t at = s_host_reports.count++;
  if (at >= HOST_REPORTS_MAX) {
    return;
  }
  host_report_t* r = &s_host_reports.kept[at];
  memset(r, 0, sizeof *r);
  r->task = xTaskGetCurrentTaskHandle();
  err_h outer = NULL;
  uint32_t n = 0;
  for (err_h e = chain; e != NULL; e = err_cause(e)) {
    if (n == ERR_CHAIN_MAX) {
      host_fail("a reported chain has a cycle");
    }
    err_h copy = (err_h)(void*)r->node[n++];
    /* The pool-empty node is a header alone; every other one is a whole block. */
    memcpy(copy, e, err_tag(e) == ERR_POOL_EMPTY ? sizeof *e : sizeof r->node[0]);
    copy->next = NULL;
    if (outer != NULL) {
      outer->next = copy;
    }
    outer = copy;
  }
  if (cmd != NULL) {
    if (cmd->req_len > sizeof r->req) {
      host_fail("a reported command has a request of %lu bytes", (unsigned long)cmd->req_len);
    }
    r->has_cmd = true;
    r->cmd = *cmd;
    if (cmd->req_len > 0) {
      memcpy(r->req, cmd->req, cmd->req_len);
    }
    r->cmd.req = r->req;
  }
}

static inline host_report_t* host_report_kept(uint32_t i) {
  if (i >= s_host_reports.count || i >= HOST_REPORTS_MAX) {
    host_fail("no report %lu, %lu came", (unsigned long)i, (unsigned long)s_host_reports.count);
  }
  return &s_host_reports.kept[i];
}
/** @endcond */

/** @brief Forgets the reports so far. */
static inline void host_reports_clear(void) {
  s_host_reports.count = 0;
}

/** @brief Forgets the reports so far and keeps every one from now on. */
static inline void host_reports_start(void) {
  host_reports_clear();
  err_set_sink(host_reports_sink);
}

/** @brief Keeps no more reports. The ones so far can still be read. */
static inline void host_reports_stop(void) {
  err_set_sink(NULL);
}

/** @brief How many errors were reported, the ones past HOST_REPORTS_MAX too. */
static inline uint32_t host_reports_count(void) {
  return s_host_reports.count;
}

/** @brief The chain of report `i`, in the order they came. Borrowed. No such report fails the test. */
static inline err_h host_report(uint32_t i) {
  return (err_h)(void*)host_report_kept(i)->node[0];
}

/** @brief How many of the kept reports have `tag` in their chain. */
static inline uint32_t host_reports_with(uint32_t tag) {
  uint32_t n = 0;
  for (uint32_t i = 0; i < s_host_reports.count && i < HOST_REPORTS_MAX; i++) {
    n += err_find(host_report(i), tag) != NULL;
  }
  return n;
}

/** @brief The task that made report `i`. */
static inline TaskHandle_t host_report_task(uint32_t i) {
  return host_report_kept(i)->task;
}

/** @brief The command report `i` belongs to, with its request; NULL when it came without one. */
static inline const cmd_req_t* host_report_cmd(uint32_t i) {
  const host_report_t* r = host_report_kept(i);
  return r->has_cmd ? &r->cmd : NULL;
}

/** @cond */
static inline const void* host_report_data(uint32_t i, uint32_t tag) {
  err_h node = err_find(host_report(i), tag);
  if (node == NULL) {
    host_fail("no tag 0x%08lX in report %lu", (unsigned long)tag, (unsigned long)i);
  }
  return err_data(node);
}
/** @endcond */
