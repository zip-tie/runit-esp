/**
 * @file host_events.h
 * @brief Keeps the events the code under test publishes, so a test reads them afterwards. For the suites that build
 *        sys_event.
 *
 * A recorder is a static of the test file. It listens inline, so an event is there when the publish returns.
 * @usage static host_events_t s_events;
 *        host_events_listen(&s_events, SYS_EVENT_FILTER(RENDER_EV_RESET));  // setUp
 *        TEST_ASSERT_EQUAL_UINT32(1, s_events.count);
 *        host_events_stop(&s_events);                                       // tearDown
 */
#pragma once

#include <stdint.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sys_event.h"

#include "host_test.h"

/** @brief The events a recorder keeps: later ones are only counted. */
#define HOST_EVENTS_MAX 64

/** @brief The filters a recorder can listen with at once. */
#define HOST_EVENTS_FILTERS 4

/** @brief One kept event. SYS_EVENT_DATA gives its payload typed. */
typedef struct {
  sys_event_key_t key;
  uint16_t len;                     /**< The payload's bytes */
  uint8_t data[SYS_EVENT_DATA_MAX]; /**< The payload, zeros after it */
  TaskHandle_t task;                /**< The task it was delivered in */
} host_event_t;

/** @brief A recorder. A test reads `count` and sets `then`; the rest is the recorder's own. */
typedef struct {
  uint32_t count;                     /**< The events that came, the ones past HOST_EVENTS_MAX too */
  void (*then)(const sys_event_t* e); /**< Called after each event is kept; NULL: nothing */
  uint32_t filters;
  uint16_t handle[HOST_EVENTS_FILTERS];
  host_event_t kept[HOST_EVENTS_MAX];
} host_events_t;

/** @cond */
static inline err_h host_events_in(const sys_event_t* e, void* ctx) {
  host_events_t* r = ctx;
  if (r->count < HOST_EVENTS_MAX) {
    host_event_t* k = &r->kept[r->count];
    memset(k, 0, sizeof *k);
    k->key = e->key;
    k->len = e->len;
    memcpy(k->data, e->data, e->len);
    k->task = xTaskGetCurrentTaskHandle();
  }
  r->count++;
  if (r->then != NULL) {
    r->then(e);
  }
  return NULL;
}
/** @endcond */

/** @brief Forgets the events so far; `then` and the filters stay. */
static inline void host_events_clear(host_events_t* r) {
  r->count = 0;
}

/** @brief Keeps the events that pass `filter` too. An event that passes two filters is kept twice. */
static inline void host_events_listen(host_events_t* r, sys_event_key_t filter) {
  TEST_ASSERT_LESS_THAN_UINT32_MESSAGE(HOST_EVENTS_FILTERS, r->filters, "too many filters for a recorder");
  TEST_ASSERT_NULL(sys_event_subscribe(filter, host_events_in, r, SYS_EVENT_RUN_INLINE, &r->handle[r->filters]));
  r->filters++;
}

/** @brief Listens no more, and forgets the events, the filters and `then`. */
static inline void host_events_stop(host_events_t* r) {
  while (r->filters > 0) {
    TEST_ASSERT_NULL(sys_event_unsubscribe(r->handle[--r->filters]));
  }
  r->then = NULL;
  host_events_clear(r);
}

/** @brief Event `i`, in the order they came. No such event fails the test. */
static inline const host_event_t* host_event(const host_events_t* r, uint32_t i) {
  if (i >= r->count || i >= HOST_EVENTS_MAX) {
    host_fail("no event %lu, %lu came", (unsigned long)i, (unsigned long)r->count);
  }
  return &r->kept[i];
}

/** @brief How many of the kept events pass `filter`. */
static inline uint32_t host_events_of(const host_events_t* r, sys_event_key_t filter) {
  uint32_t n = 0;
  for (uint32_t i = 0; i < r->count && i < HOST_EVENTS_MAX; i++) {
    const sys_event_t e = {.key = r->kept[i].key};
    n += sys_event_match(&filter, &e);
  }
  return n;
}
