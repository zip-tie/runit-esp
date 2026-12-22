/**
 * @file evtest.h
 * @brief What every test file of the sys_event suite uses: two events tables of a test module (one per lane), probe
 *        listeners that log each delivery (which probe, in which task, the event as it came), the reports the error
 *        sink saw, and the subscriptions a test made, taken back after it.
 *
 * A test file calls ev_setup() from its setUp and ev_teardown() from its tearDown.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "board_time.h"
#include "err_sink.h"
#include "errtest.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sys_event.h"

#include "host_freertos.h"
#include "host_test.h"

/** @brief The errors test module (errtest.h), for a probe's failure. */
/* ---- the test module's events ----------------------------------------------------------------------------------- */

/** @brief The test module's numbers: no firmware module has them. */
#define MODULE_TA 0x70u
#define MODULE_TB 0x71u

/** @brief Events of module TA, lane SYS: one without a payload, one that matters to the user, a counter, the largest. */
#define TA_EVENTS(X, P)                                       \
  X(P, PING,  0x01, 0,                {})                     \
  X(P, ALARM, 0x02, SYS_EVENT_NOTIFY, { uint16_t mA; })       \
  X(P, COUNT, 0x03, 0,                { uint16_t n; })        \
  X(P, BIG,   0x04, 0,                { uint8_t b[SYS_EVENT_DATA_MAX]; })
SYS_EVENTS_DECLARE(TA, MODULE_TA, SYS)

/** @brief Events of module TB, lane DEVICE. */
#define TB_EVENTS(X, P)                                       \
  X(P, PING,  0x01, 0,                {})                     \
  X(P, COUNT, 0x02, SYS_EVENT_NOTIFY, { uint16_t n; })
SYS_EVENTS_DECLARE(TB, MODULE_TB, DEVICE)

/** @brief The lanes' tasks (sys_event.c, U_TASK_DEFINE). */
extern TaskHandle_t sys_event_task_SYS;
extern TaskHandle_t sys_event_task_DEVICE;

/** @brief A key of the test's events: source 5, channel 2 unless a test says otherwise. */
#define KEY(tag_) ((sys_event_key_t){.tag = (tag_), .source = 5, .channel = 2})
/** @brief A filter that takes every event. */
#define ANY_KEY ((sys_event_key_t){.tag = SYS_EVENT_ANY_TAG, .source = SYS_EVENT_ANY_SOURCE, \
                                   .channel = SYS_EVENT_ANY_CHANNEL})

/* ---- probes: listeners that log -------------------------------------------------------------------------------- */

/** @brief A listener's context: its name in the log, what it returns, and what it does after logging. */
typedef struct probe {
  char name;                                   /**< Its letter in s_order */
  bool fail;                                   /**< Returns ERR_T_LOW{a = name} when set */
  void (*then)(const sys_event_t* e);          /**< Called after the delivery is logged; NULL: nothing */
} probe_t;

/** @brief One delivery as the listener saw it. */
typedef struct {
  char name;
  TaskHandle_t task;
  bool aligned;  /**< The event lay at a 4 B boundary */
  sys_event_key_t key;
  uint64_t t_ms;
  uint16_t flags;
  uint16_t len;
  uint8_t data[SYS_EVENT_DATA_MAX];
} delivery_t;

#define LOG_MAX 128

static __attribute__((unused)) delivery_t s_log[LOG_MAX];
static __attribute__((unused)) uint32_t s_logged;
static __attribute__((unused)) char s_order[LOG_MAX + 1];  /* the probes' letters in delivery order */

static __attribute__((unused)) probe_t s_a = {.name = 'A'}, s_b = {.name = 'B'}, s_c = {.name = 'C'}, s_d = {.name = 'D'};

/** @brief The listener of every probe: logs the delivery, runs the probe's `then`, fails as the probe says. */
static inline err_h probe_fn(const sys_event_t* e, void* ctx) {
  probe_t* p = ctx;
  if (s_logged < LOG_MAX) {
    delivery_t* d = &s_log[s_logged];
    d->name = p->name;
    d->task = xTaskGetCurrentTaskHandle();
    d->aligned = ((uintptr_t)e % 4u) == 0u;
    d->key = e->key;
    d->t_ms = e->t_ms;
    d->flags = e->flags;
    d->len = e->len;
    memcpy(d->data, e->data, e->len <= SYS_EVENT_DATA_MAX ? e->len : SYS_EVENT_DATA_MAX);
    s_order[s_logged] = p->name;
    s_logged++;
    s_order[s_logged] = '\0';
  }
  if (p->then != NULL) {
    p->then(e);
  }
  return p->fail ? ERR_NEW(ERR_T_LOW, .a = (uint8_t)p->name) : NULL;
}

/** @brief How many deliveries `name` got. */
static inline uint32_t deliveries_of(char name) {
  uint32_t n = 0;
  for (uint32_t i = 0; i < s_logged; i++) {
    n += s_log[i].name == name;
  }
  return n;
}

/** @brief The u16 at the start of delivery `i`'s payload (a COUNT event's n). */
static inline uint16_t count_of(uint32_t i) {
  uint16_t n;
  memcpy(&n, s_log[i].data, sizeof n);
  return n;
}

static inline void log_clear(void) {
  s_logged = 0;
  s_order[0] = '\0';
}

/* ---- subscriptions the test made -------------------------------------------------------------------------------- */

#define SUBS_KEPT (CONFIG_SYS_EVENT_MAX_SUBS + 4)

static __attribute__((unused)) uint16_t s_subs[SUBS_KEPT];
static __attribute__((unused)) uint32_t s_sub_count;

/** @brief Subscribes `p` with `filter` and `run`, asserts it worked, and keeps the handle for ev_teardown. */
static inline uint16_t sub(sys_event_key_t filter, probe_t* p, sys_event_run_e run) {
  uint16_t h = 0;
  TEST_ASSERT_NULL(sys_event_subscribe(filter, probe_fn, p, run, &h));
  TEST_ASSERT_LESS_THAN_UINT32(SUBS_KEPT, s_sub_count);
  s_subs[s_sub_count++] = h;
  return h;
}

/** @brief Unsubscribes `h` now (asserting it was there) so ev_teardown leaves it. */
static inline void unsub(uint16_t h) {
  TEST_ASSERT_NULL(sys_event_unsubscribe(h));
  for (uint32_t i = 0; i < s_sub_count; i++) {
    if (s_subs[i] == h) {
      s_subs[i] = 0;
    }
  }
}

/* ---- reports ---------------------------------------------------------------------------------------------------- */

/** @brief A chain the sink got: its tag, its cause's tag and the head's fields of the event errors. */
typedef struct {
  uint32_t tag;
  uint32_t cause;
  uint8_t cause_a;     /**< ERR_T_LOW's `a`: the failing probe's name */
  uint16_t source;
  uint32_t event;
  uint16_t channel;    /**< ERR_EVENT_DELIVERY */
  uint32_t dropped;    /**< ERR_EVENT_QUEUE_FULL */
  TaskHandle_t task;   /**< Where it was reported */
} report_t;

#define REPORTS_MAX 16

static __attribute__((unused)) report_t s_reports[REPORTS_MAX];
static __attribute__((unused)) uint32_t s_reported;

static inline void sink(err_h chain, const cmd_req_t* cmd) {
  (void)cmd;
  if (s_reported >= REPORTS_MAX) {
    return;
  }
  report_t* r = &s_reports[s_reported++];
  memset(r, 0, sizeof *r);
  r->tag = err_tag(chain);
  r->task = xTaskGetCurrentTaskHandle();
  err_h cause = err_cause(chain);
  r->cause = cause != NULL ? err_tag(cause) : 0;
  if (r->cause == ERR_T_LOW) {
    r->cause_a = ERR_DATA(cause, ERR_T_LOW)->a;
  }
  if (r->tag == ERR_EVENT_DELIVERY) {
    r->source = ERR_DATA(chain, ERR_EVENT_DELIVERY)->source;
    r->event = ERR_DATA(chain, ERR_EVENT_DELIVERY)->event;
    r->channel = ERR_DATA(chain, ERR_EVENT_DELIVERY)->channel;
  } else if (r->tag == ERR_EVENT_QUEUE_FULL) {
    r->source = ERR_DATA(chain, ERR_EVENT_QUEUE_FULL)->source;
    r->event = ERR_DATA(chain, ERR_EVENT_QUEUE_FULL)->event;
    r->dropped = ERR_DATA(chain, ERR_EVENT_QUEUE_FULL)->dropped;
  }
}

/* ---- the setup of every test ------------------------------------------------------------------------------------ */

/** @brief The clock the tests set: 2033-05-18, well past "set". */
#define CLOCK_MS 2000000000000ull

static inline void ev_setup(void) {
  log_clear();
  s_reported = 0;
  s_sub_count = 0;
  s_a = (probe_t){.name = 'A'};
  s_b = (probe_t){.name = 'B'};
  s_c = (probe_t){.name = 'C'};
  s_d = (probe_t){.name = 'D'};
  err_set_sink(sink);
  TEST_ASSERT_TRUE(board_time_set(CLOCK_MS));
}

/** @brief Lets the lanes empty, takes back the test's subscriptions, and checks no error was left unfreed. */
static inline void ev_teardown(void) {
  host_isr_set(false);
  host_idle();
  for (uint32_t i = 0; i < s_sub_count; i++) {
    if (s_subs[i] != 0) {
      err_free(sys_event_unsubscribe(s_subs[i]));
    }
  }
  host_idle();
  err_set_sink(NULL);
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(CONFIG_ERRORS_POOL_BLOCKS, errtest_free_nodes(), "an error was not freed");
}
