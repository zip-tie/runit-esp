/**
 * @file evctest.h
 * @brief What every test file of the sys_device_event_contract suite uses: the listener test driver (tlisten.c) and
 *        what it saw, the test events, the error reports, and the setup that leaves no device and no subscription
 *        after a test.
 *
 * A test file calls evc_setup() from its setUp and evc_teardown() from its tearDown.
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
#include "sys_device.h"
#include "sys_device_driver.h"
#include "sys_device_event_contract.h"
#include "sys_event.h"

#include "host_freertos.h"
#include "host_test.h"

/* ---- the listener driver (tlisten.c) ----------------------------------------------------------------------------- */

/** @brief The listener's type: no firmware type has it. */
#define TLISTEN_TYPE_ID 0x7F11u

/**
 * @brief The listener's own ops: EV receives an event and runs while suspended, QUIET receives one and does not,
 *        PLAIN is a write without a tail.
 */
#define OWN_TL_OPERATIONS(X, P)                                                              \
  X(P, OP_EV,    0x00, cmd_none_t, sys_event_t, SYS_DEVICE_OP_ALWAYS | SYS_DEVICE_OP_TAIL)  \
  X(P, OP_QUIET, 0x01, cmd_none_t, sys_event_t, SYS_DEVICE_OP_TAIL)                         \
  X(P, OP_PLAIN, 0x02, cmd_none_t, cmd_none_t,  0)
SYS_DEVICE_OWN_DECLARE(OWN_TL)

/** @brief An own op no listener has. */
#define TL_OP_NONE SYS_DEVICE_OWN_OP(0x7Fu)

/** @brief The listener's create struct: `sub` not 0 when create() subscribes the device to TEV HIT itself. */
typedef struct __attribute__((packed)) {
  uint8_t sub;
} tlisten_cfg_t;

/** @brief What a listener's ops saw last, and how many events they got. */
typedef struct {
  uint32_t hits;       /**< Events received, by any op */
  char what;           /**< 'O' ON_EVENT, 'V' own EV, 'Q' own QUIET */
  uint8_t self;        /**< sys_device_self() */
  bool suspended;      /**< sys_device_self_suspended() */
  TaskHandle_t task;   /**< The task it ran on */
  sys_event_key_t key; /**< The event's key */
  uint16_t len;        /**< Its payload's size */
  uint8_t data[8];     /**< Its first payload bytes */
} tl_seen_t;

extern tl_seen_t tl_seen[SYS_DEVICE_COUNT];
/** @brief What create() gave when it subscribed the device itself, and the handle it got. */
extern err_h tl_create_err[SYS_DEVICE_COUNT];
extern uint16_t tl_create_handle[SYS_DEVICE_COUNT];

/* ---- the test events ------------------------------------------------------------------------------------------- */

/** @brief Test events (module 0x73, lane DEVICE): HIT with three bytes, TICK with one. */
#define TEV_EVENTS(X, P)                                     \
  X(P, HIT,  0x01, 0, { uint8_t a; uint8_t b; uint8_t c; }) \
  X(P, TICK, 0x02, 0, { uint8_t n; })
SYS_EVENTS_DECLARE(TEV, 0x73, DEVICE)

/** @brief A filter: `tag` from `source` on any channel. */
static inline sys_event_key_t key_of(uint32_t tag, uint16_t source) {
  return (sys_event_key_t){.tag = tag, .source = source, .channel = SYS_EVENT_ANY_CHANNEL};
}

/** @brief Publishes TEV HIT{a, b, c} from `source` on `channel`, asserting it worked. */
static inline void hit(uint16_t source, uint16_t channel, uint8_t a, uint8_t b, uint8_t c) {
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(TEV_EV_HIT, source, channel, .a = a, .b = b, .c = c));
}

/* ---- error reports --------------------------------------------------------------------------------------------- */

/** @brief An error report the sink got: the tags down its chain and the delivery's context. */
typedef struct {
  uint32_t tag[4];   /**< The chain's tags from the outside in, 0 past its end */
  uint16_t source;   /**< ERR_EVENT_DELIVERY's */
  uint32_t event;    /**< ERR_EVENT_DELIVERY's */
  uint8_t id;        /**< The first ERR_DEV_ID's */
} report_t;

#define REPORTS_MAX 8

static __attribute__((unused)) report_t s_reports[REPORTS_MAX];
static __attribute__((unused)) uint32_t s_reported;

static inline void sink(err_h chain, const cmd_req_t* cmd) {
  (void)cmd;
  if (s_reported >= REPORTS_MAX) {
    return;
  }
  report_t* r = &s_reports[s_reported++];
  memset(r, 0, sizeof *r);
  uint32_t n = 0;
  for (err_h e = chain; e != NULL && n < 4u; e = err_cause(e)) {
    r->tag[n++] = err_tag(e);
    if (err_tag(e) == ERR_EVENT_DELIVERY) {
      r->source = ERR_DATA(e, ERR_EVENT_DELIVERY)->source;
      r->event = ERR_DATA(e, ERR_EVENT_DELIVERY)->event;
    } else if (err_tag(e) == ERR_DEV_ID && r->id == 0u) {
      r->id = ERR_DATA(e, ERR_DEV_ID)->id;
    }
  }
}

/** @brief Asserts the one report is a failed delivery of TEV HIT from `source` to device `id`, failing with `cause`
 *         under the call's wrapping. */
static inline void assert_delivery_failed(uint16_t source, uint8_t id, uint32_t cause) {
  TEST_ASSERT_EQUAL_UINT32(1, s_reported);
  const report_t* r = &s_reports[0];
  TEST_ASSERT_EQUAL_HEX32(ERR_EVENT_DELIVERY, r->tag[0]);
  TEST_ASSERT_EQUAL_HEX32(TEV_EV_HIT, r->event);
  TEST_ASSERT_EQUAL_UINT16(source, r->source);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_ID, r->tag[1]);
  TEST_ASSERT_EQUAL_UINT8(id, r->id);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_OP, r->tag[2]);
  TEST_ASSERT_EQUAL_HEX32(cause, r->tag[3]);
}

/* ---- devices and subscriptions --------------------------------------------------------------------------------- */

/** @brief Creates listener `id`, subscribing itself in create() when `sub`. */
static inline err_h create_listener(uint8_t id, uint8_t sub) {
  uint8_t frame[SYS_DEVICE_CREATE_HDR + sizeof(tlisten_cfg_t)];
  const uint16_t type = TLISTEN_TYPE_ID;
  memcpy(frame, &type, sizeof type);
  frame[2] = 0;
  frame[SYS_DEVICE_CREATE_HDR] = sub;
  return sys_device_write(id, CONTRACT_SYS_DEVICE_OP_CREATE, frame, sizeof frame);
}

/** @brief Creates listener `id`, asserting it worked. */
static inline void mk(uint8_t id) {
  TEST_ASSERT_NULL(create_listener(id, 0));
}

/** @brief Whether `id` exists: INFO answers. */
static inline bool exists(uint8_t id) {
  sys_device_info_t info;
  const err_h e = SYS_DEVICE_GET(id, CONTRACT_SYS_DEVICE, OP_INFO, &info);
  err_free(e);
  return e == NULL;
}

static inline err_h op_write(uint8_t id, uint16_t op) {
  return sys_device_write(id, op, NULL, 0);
}

#define SUBS_MAX 8

static __attribute__((unused)) uint16_t s_subs[SUBS_MAX];
static __attribute__((unused)) uint32_t s_nsubs;

/** @brief Notes a handle for the teardown to unsubscribe. */
static inline void keep(uint16_t handle) {
  TEST_ASSERT_LESS_THAN_UINT32(SUBS_MAX, s_nsubs);
  s_subs[s_nsubs++] = handle;
}

/** @brief Subscribes device `id`'s `op` to `filter`, asserting it worked, and gives the handle (kept). */
static inline uint16_t sub_op(sys_event_key_t filter, uint8_t id, uint16_t op) {
  uint16_t h = 0;
  TEST_ASSERT_NULL(sys_device_event_subscribe_op(filter, id, op, &h));
  keep(h);
  return h;
}

/** @brief Unsubscribes a kept handle now, asserting it worked. */
static inline void unsub(uint16_t handle) {
  for (uint32_t i = 0; i < s_nsubs; i++) {
    if (s_subs[i] == handle) {
      s_subs[i] = s_subs[--s_nsubs];
      TEST_ASSERT_NULL(sys_event_unsubscribe(handle));
      return;
    }
  }
  TEST_FAIL_MESSAGE("not a kept handle");
}

static inline void evc_setup(void) {
  memset(tl_seen, 0, sizeof tl_seen);
  memset(tl_create_handle, 0, sizeof tl_create_handle);
  s_reported = 0;
  s_nsubs = 0;
  err_set_sink(sink);
  TEST_ASSERT_TRUE(board_time_set(2000000000000ull));
}

/** @brief Unsubscribes what the test kept, removes every device and checks no error leaked. */
static inline void evc_teardown(void) {
  host_ms(20);
  for (uint32_t i = 0; i < s_nsubs; i++) {
    err_free(sys_event_unsubscribe(s_subs[i]));
  }
  s_nsubs = 0;
  for (uint8_t id = 0; id < SYS_DEVICE_COUNT; id++) {
    err_free(tl_create_err[id]);
    tl_create_err[id] = NULL;
    if (tl_create_handle[id] != 0u) {
      err_free(sys_event_unsubscribe(tl_create_handle[id]));
      tl_create_handle[id] = 0;
    }
  }
  const err_h swept = sys_device_sweep(CONTRACT_SYS_DEVICE_OP_REMOVE);
  host_idle();
  err_set_sink(NULL);
  TEST_ASSERT_NULL(swept);
  for (uint8_t id = 0; id < SYS_DEVICE_COUNT; id++) {
    TEST_ASSERT_FALSE_MESSAGE(exists(id), "a device was left");
  }
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(CONFIG_ERRORS_POOL_BLOCKS, errtest_free_nodes(), "an error was not freed");
}
