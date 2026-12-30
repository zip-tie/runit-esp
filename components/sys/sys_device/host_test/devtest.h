/**
 * @file devtest.h
 * @brief What every test file of the sys_device suite uses: the test contracts, the test drivers' types and create
 *        structs (tdev.c, tplain.c), the spy the drivers write to (tspy.c), the registry's events and the error reports
 *        the test saw, and the setup that leaves the registry empty after each test.
 *
 * A test file calls dev_setup() from its setUp and dev_teardown() from its tearDown.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "board_time.h"
#include "errtest.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kconfig/sys_device.h"
#include "sys_device.h"
#include "sys_device_driver.h"
#include "sys_device_events.h"
#include "sys_device_hooks.h"
#include "sys_event.h"

#include "host_events.h"
#include "host_freertos.h"
#include "host_reports.h"
#include "host_test.h"

/* ---- the test contracts ----------------------------------------------------------------------------------------- */

/** @brief The test contracts' numbers: no firmware contract has them. */
#define TC_ID 0x1Eu
#define TI_ID 0x1Du

/** @brief A channel's key and its level. */
typedef struct __attribute__((packed)) {
  uint8_t ch;
} tc_ch_t;
typedef struct __attribute__((packed)) {
  uint8_t ch;
  uint16_t v;
} tc_level_t;
/** @brief A byte. */
typedef struct __attribute__((packed)) {
  uint8_t v;
} tc_byte_t;
/** @brief A pointer the op writes the device's ID through (a LOCAL op's args carry a pointer). */
typedef struct __attribute__((packed)) {
  uint32_t* p;
} tc_ptr_t;
/** @brief How long the op takes. */
typedef struct __attribute__((packed)) {
  uint16_t ms;
} tc_ms_t;
/** @brief tc_call_t's `dir` for a step (sys_device_step of `op` at the target's generation) in place of a call. */
#define TC_CALL_STEP 2u
/** @brief A call the op makes to another device: its answer is the op's. */
typedef struct __attribute__((packed)) {
  uint8_t target;
  cmd_dir_e dir;
  uint16_t op;
  uint8_t len;
  uint8_t data[3];
} tc_call_t;

/**
 * @brief The test contract TC: a level per channel (both sides), a write that runs while suspended, a C-only op, an op
 *        without the lock, an op that keeps the lock a while, an op that calls another device, a costly read.
 */
#define TC_OPERATIONS(X, P)                                             \
  X(P, OP_LEVEL,  0x00, tc_ch_t,    tc_level_t, 0)                      \
  X(P, OP_ALWAYS, 0x01, cmd_none_t, tc_byte_t,  SYS_DEVICE_OP_ALWAYS)   \
  X(P, OP_LOCAL,  0x02, cmd_none_t, tc_ptr_t,   SYS_DEVICE_OP_LOCAL)    \
  X(P, OP_SLOW,   0x03, cmd_none_t, tc_ms_t,    SYS_DEVICE_OP_NOLOCK)   \
  X(P, OP_HOLD,   0x04, cmd_none_t, tc_ms_t,    0)                      \
  X(P, OP_CALL,   0x05, cmd_none_t, tc_call_t,  0)                      \
  X(P, OP_DIRECT, 0x06, cmd_none_t, tc_byte_t,  SYS_DEVICE_OP_DIRECT)
SYS_DEVICE_CONTRACT_DECLARE(TC, TC_ID)

/** @brief The intercepted test contract TI: one value, both sides. */
typedef struct __attribute__((packed)) {
  uint16_t v;
} ti_value_t;
#define TI_OPERATIONS(X, P)                                             \
  X(P, OP_SET,  0x00, cmd_none_t, ti_value_t, 0)                        \
  X(P, OP_BYTE, 0x01, cmd_none_t, tc_byte_t,  0)
SYS_DEVICE_CONTRACT_DECLARE(TI, TI_ID)

/* ---- the test drivers -------------------------------------------------------------------------------------------- */

/** @brief The type IDs of the test drivers. */
#define TDEV_TYPE_ID   0x7F01u
#define TPLAIN_TYPE_ID 0x7F02u
#define TBAD_TYPE_ID   0x7F03u /**< A type whose table has the last registry op (tbad.c): asserted at CREATE */
#define TBAD0_TYPE_ID  0x7F04u /**< The same with the first registry op (tbad0.c) */

/** @brief A tdev's own ops: a step, an event delivery, a publish, a use declared by an op, a plain write. */
typedef struct __attribute__((packed)) {
  uint16_t v;
} tdev_ev_t;
#define OWN_TDEV_OPERATIONS(X, P)                                       \
  X(P, OP_TICK,    0x00, cmd_none_t, cmd_none_t, SYS_DEVICE_OP_LOCAL)   \
  X(P, OP_EVENT,   0x01, cmd_none_t, tdev_ev_t,  SYS_DEVICE_OP_ALWAYS)  \
  X(P, OP_PUBLISH, 0x02, cmd_none_t, tc_byte_t,  0)                     \
  X(P, OP_USE,     0x03, cmd_none_t, tc_byte_t,  0)                     \
  X(P, OP_PLAIN,   0x04, cmd_none_t, cmd_none_t, 0)
SYS_DEVICE_OWN_DECLARE(OWN_TDEV)

/**
 * @brief tdev's create struct: `res` resources added (0..3), a device it uses, a device it uses and needs the LEVEL
 *        write of, and a device whose LEVEL it writes in create() (SYS_DEVICE_ID_NONE: none).
 */
typedef struct __attribute__((packed)) {
  uint8_t res;
  uint8_t use;
  uint8_t need;
  uint8_t call;
} tdev_cfg_t;

/** @brief tplain's create struct: `no_level` not 0 when it is wired without the LEVEL read (has_op); create() notes it
 *         in tspy_seen[id].v. */
typedef struct __attribute__((packed)) {
  uint8_t no_level;
} tplain_cfg_t;

/** @brief A tplain answers this level. */
#define TPLAIN_LEVEL 7u

/** @brief Test events (module 0x72, lane DEVICE): what tdev's PUBLISH sends. */
#define TEV_EVENTS(X, P) X(P, HIT, 0x01, 0, { uint8_t id; })
SYS_EVENTS_DECLARE(TEV, 0x72, DEVICE)

/* ---- the spy (tspy.c) -------------------------------------------------------------------------------------------- */

/** @brief What a tdev fails (tspy_fail[id]): with ERR_T_LOW{a = id}. */
#define FAIL_CREATE  0x01u
#define FAIL_SUSPEND 0x02u
#define FAIL_RESUME  0x04u
#define FAIL_RESET   0x08u
#define FAIL_RELEASE 0x10u /**< every release, ERR_T_LOW{a = id * 10 + k}: ids up to 25 */
#define FAIL_LEVEL   0x20u /**< the LEVEL write, TICK, SLOW once it waited, and PUBLISH once it published */

/** @brief What a device's last hook or op saw. */
typedef struct {
  uint8_t self;       /**< sys_device_self() */
  uint8_t caller;     /**< sys_device_caller() */
  uint8_t gen;        /**< sys_device_gen(self) */
  bool suspended;     /**< sys_device_self_suspended() */
  bool zeroed;        /**< create(): the struct came zeroed */
  uint16_t v;         /**< the value the op got */
  uint8_t ch;         /**< its channel */
  bool unlocked;      /**< a tdev's has_op ran with nobody holding the device's lock */
} tspy_seen_t;

/** @brief The hooks and ops in the order they ran: "<letter><id> " each (C create, S suspend, R resume, X reset,
 *         L<id>.<k> release, W level write, A always, N slow, H hold, T tick, E event, P plain; lowercase: tplain). */
extern char tspy_trace[1024];
extern uint8_t tspy_fail[SYS_DEVICE_COUNT];
extern tspy_seen_t tspy_seen[SYS_DEVICE_COUNT];
/** @brief How long every tdev's suspend() waits (to let another task run in a sweep). */
extern uint16_t tspy_suspend_ms;
/** @brief A tdev's create() / resume() latches the safe state: it comes while the hook runs. */
extern bool tspy_create_latches;
extern bool tspy_resume_latches;
/** @brief The device whose LEVEL a tdev's suspend() writes (SYS_DEVICE_ID_NONE: none), and what that write gave. */
extern uint8_t tspy_suspend_calls[SYS_DEVICE_COUNT];
extern err_h tspy_suspend_call_err[SYS_DEVICE_COUNT];

/** @brief Appends "<what><id> " to the trace. */
void tspy_log(char what, uint8_t id);
/** @brief Clears the trace, the failures, the seen values and the suspend() calls. */
void tspy_reset(void);

/* ---- the registry's events and the test's ----------------------------------------------------------------------- */

/** @brief The events of the registry and of the test module (0x72) since dev_setup. */
static __attribute__((unused)) host_events_t s_dev_events;

/** @brief The first byte of event `i`: a CREATED's and a REMOVED's gen, a TEV HIT's id. */
static inline uint8_t ev_gen(uint32_t i) {
  return host_event(&s_dev_events, i)->data[0];
}

/** @brief How many events of `tag` from `source` came, on channel 0: the registry's (and the tests'). */
static inline uint32_t evs_of(uint32_t tag, uint16_t source) {
  return host_events_of(&s_dev_events, (sys_event_key_t){.tag = tag, .source = source, .channel = 0});
}

/* ---- errors ----------------------------------------------------------------------------------------------------- */

/**
 * @brief Asserts a call's wrapping, ERR_DEV_ID{id} around ERR_DEV_OP{op, dir}, and gives what they wrap (still owned by
 *        `e`: free `e` when done).
 */
static inline err_h unwrap(err_h e, uint8_t id, uint16_t op, cmd_dir_e dir) {
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_ID, err_tag(e));
  TEST_ASSERT_EQUAL_UINT8(id, ERR_DATA(e, ERR_DEV_ID)->id);
  const err_h in_op = err_cause(e);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_OP, err_tag(in_op));
  TEST_ASSERT_EQUAL_HEX16(op, ERR_DATA(in_op, ERR_DEV_OP)->op);
  TEST_ASSERT_EQUAL_UINT8(dir, ERR_DATA(in_op, ERR_DEV_OP)->dir);
  const err_h cause = err_cause(in_op);
  TEST_ASSERT_NOT_NULL(cause);
  return cause;
}

/** @brief Asserts a call failed with `cause` under its wrapping, and frees it. */
static inline void assert_call_err(uint32_t cause, err_h e, uint8_t id, uint16_t op, cmd_dir_e dir) {
  TEST_ASSERT_EQUAL_HEX32(cause, err_tag(unwrap(e, id, op, dir)));
  err_free(e);
}

/* ---- calls ------------------------------------------------------------------------------------------------------ */

#define NONE SYS_DEVICE_ID_NONE

/** @brief A tdev create struct: `res` resources, the devices it uses, needs and calls (NONE: none). */
static inline tdev_cfg_t tcfg(uint8_t res, uint8_t use, uint8_t need, uint8_t call) {
  return (tdev_cfg_t){.res = res, .use = use, .need = need, .call = call};
}

/** @brief A tdev create struct with nothing in it. */
#define TDEV_CFG() tcfg(0, NONE, NONE, NONE)

/** @brief CREATE of `id`: [type][flags][cfg]. */
static inline err_h create_raw(uint8_t id, uint16_t type, sys_device_create_flag_e flags, const void* cfg,
                               uint32_t len) {
  uint8_t frame[SYS_DEVICE_CREATE_HDR + 64];
  TEST_ASSERT_LESS_OR_EQUAL_UINT32(sizeof frame - SYS_DEVICE_CREATE_HDR, len);
  memcpy(frame, &type, sizeof type);
  frame[2] = flags;
  if (len > 0) {
    memcpy(frame + SYS_DEVICE_CREATE_HDR, cfg, len);
  }
  return sys_device_write(id, CONTRACT_SYS_DEVICE_OP_CREATE, frame, SYS_DEVICE_CREATE_HDR + len);
}

/** @brief Creates tdev `id` with `cfg`. */
static inline err_h create_tdev(uint8_t id, tdev_cfg_t cfg) {
  return create_raw(id, TDEV_TYPE_ID, 0, &cfg, sizeof cfg);
}

/** @brief Creates tdev `id` with nothing in its cfg, asserting it worked. */
static inline void mk(uint8_t id) {
  TEST_ASSERT_NULL(create_tdev(id, TDEV_CFG()));
}

/** @brief Creates tplain `id`, asserting it worked. */
static inline void mk_plain(uint8_t id, uint8_t no_level) {
  const tplain_cfg_t cfg = {.no_level = no_level};
  TEST_ASSERT_NULL(create_raw(id, TPLAIN_TYPE_ID, 0, &cfg, sizeof cfg));
}

/** @brief CREATE_REMOTE of `id`: [type][board][remote_id][flags]. */
static inline err_h create_remote(uint8_t id, uint16_t type, uint8_t board, uint8_t remote_id,
                                  sys_device_remote_flag_e flags) {
  uint8_t frame[5];
  memcpy(frame, &type, sizeof type);
  frame[2] = board;
  frame[3] = remote_id;
  frame[4] = flags;
  return sys_device_write(id, CONTRACT_SYS_DEVICE_OP_CREATE_REMOTE, frame, sizeof frame);
}

static inline err_h op_write(uint8_t id, uint16_t op) {
  return sys_device_write(id, op, NULL, 0);
}

static inline err_h level_w(uint8_t id, uint8_t ch, uint16_t v) {
  return SYS_DEVICE_SET(id, TC, OP_LEVEL, .ch = ch, .v = v);
}

/** @brief The level of channel `ch` of `id`, asserting the read worked and answered that channel. */
static inline uint16_t level_of(uint8_t id, uint8_t ch) {
  tc_level_t got = {0};
  TEST_ASSERT_NULL(SYS_DEVICE_GET(id, TC, OP_LEVEL, &got, .ch = ch));
  TEST_ASSERT_EQUAL_UINT8(ch, got.ch);
  return got.v;
}

/** @brief INFO of `id`, asserting it worked. */
static inline sys_device_info_t info_of(uint8_t id) {
  sys_device_info_t info = {0};
  TEST_ASSERT_NULL(SYS_DEVICE_GET(id, CONTRACT_SYS_DEVICE, OP_INFO, &info));
  return info;
}

/** @brief Whether `id` exists: INFO answers. */
static inline bool exists(uint8_t id) {
  sys_device_info_t info;
  const err_h e = SYS_DEVICE_GET(id, CONTRACT_SYS_DEVICE, OP_INFO, &info);
  err_free(e);
  return e == NULL;
}

/** @brief The number of devices LIST answers. */
static inline uint32_t listed(void) {
  sys_device_list_row_t rows[SYS_DEVICE_COUNT];
  cmd_out_t out = {.data = (uint8_t*)rows, .cap = sizeof rows, .len = 0};
  TEST_ASSERT_NULL(sys_device_list(&out));
  return out.len / sizeof(sys_device_list_row_t);
}

/* ---- calls on other tasks --------------------------------------------------------------------------------------- */

/** @brief A call another task makes: a write of op `op` of `id` with a tc_ms_t of `ms`, or the sweep of `op`; its
 *         error when `done`. */
typedef struct {
  uint8_t id;
  uint16_t op;
  uint16_t ms;
  bool sweep;
  err_h err;
  bool done;
} job_t;

static inline void job_task(void* arg) {
  job_t* j = arg;
  const tc_ms_t args = {.ms = j->ms};
  j->err = j->sweep ? sys_device_sweep(j->op) : sys_device_write(j->id, j->op, &args, sizeof args);
  j->done = true;
  vTaskDelete(NULL);
}

/** @brief Starts `j` on a task of its own and lets it run until it waits (it holds what it took by then). */
static inline TaskHandle_t start_job(job_t* j) {
  TaskHandle_t h = NULL;
  TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(job_task, "job", 4096, j, 5, &h));
  host_idle();
  return h;
}

/* ---- the setup of every test ------------------------------------------------------------------------------------ */

/** @brief The devices of the test file it keeps between tests (SYSTEM ones): teardown leaves them. */
static __attribute__((unused)) uint32_t s_kept;

static inline void dev_setup(void) {
  tspy_reset();
  host_reports_start();
  TEST_ASSERT_TRUE(board_time_set(2000000000000ull));
  host_events_listen(&s_dev_events, SYS_EVENT_FILTER(EVT_TAG(MODULE_ID_SYS_DEVICE, SYS_EVENT_ANY_CODE)));
  host_events_listen(&s_dev_events, SYS_EVENT_FILTER(EVT_TAG(0x72u, SYS_EVENT_ANY_CODE)));
}

/** @brief Lets the tasks end, removes every device the test left (the kept ones aside) and checks no error leaked. */
static inline void dev_teardown(void) {
  host_ms(50);
  tspy_reset();
  s_dev_events.then = NULL;
  sys_device_set_remote(NULL);
  const err_h swept = sys_device_sweep(CONTRACT_SYS_DEVICE_OP_REMOVE);
  host_events_stop(&s_dev_events);
  host_idle();
  host_reports_stop();
  TEST_ASSERT_NULL(swept);
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(s_kept, listed(), "a device was left");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(CONFIG_ERRORS_POOL_BLOCKS, errtest_free_nodes(), "an error was not freed");
}
