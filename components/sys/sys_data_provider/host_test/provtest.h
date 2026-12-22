/**
 * @file provtest.h
 * @brief What every test file of the sys_data_provider suite uses: two test driver types (tprov.c) and what their
 *        providers saw, a probe port that sends to them, the registry's events and the error reports the test saw, and
 *        the setup that leaves the registry with only the kept (SYSTEM) providers after each test.
 *
 * A test file calls prov_setup() from its setUp and prov_teardown() from its tearDown.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "data_matrix.h"
#include "err_sink.h"
#include "errtest.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kconfig/sys_data_provider.h"
#include "sys_data_provider.h"
#include "sys_data_provider_driver.h"
#include "sys_data_provider_events.h"
#include "sys_data_provider_internal.h"
#include "sys_data_provider_router.h"
#include "sys_event.h"

#include "host_freertos.h"
#include "host_test.h"

/* ---- the test driver types (tprov.c) ----------------------------------------------------------------------------- */

/** @brief The test types' numbers: no firmware type has them. TPA has own ops, TPB none. */
#define TPA 0xE1u
#define TPB 0xE2u

/** @brief TPA's create struct: the state bits its create() sets, and whether it fails. */
typedef struct __attribute__((packed)) {
  uint8_t state;
  uint8_t fail;
} tpa_cfg_t;

/** @brief TPB's create struct: three bytes, so a wrong size is told from TPA's. */
typedef struct __attribute__((packed)) {
  uint8_t b[3];
} tpb_cfg_t;

/** @brief TPA's own ops: COUNT read only (the packets its `in` got, u32), SET write only (its value = args[0];
 *         0xEE fails), VAL both (read: its value; write: its value = args[0] + 1). */
#define OP_COUNT SYS_DATA_PROVIDER_OWN_OP(1)
#define OP_SET   SYS_DATA_PROVIDER_OWN_OP(2)
#define OP_VAL   SYS_DATA_PROVIDER_OWN_OP(3)

/** @brief The driver's struct. */
typedef struct {
  sys_data_provider_t base;
  uint8_t id;      /**< Its provider ID; 0 until create() sets it */
  uint8_t value;   /**< What SET / VAL keep */
  uint32_t mark;   /**< 0 until create() sets it: create() sees whether the registry zeroed the struct */
} tprov_t;

/** @brief What the provider under one ID saw. */
typedef struct {
  tprov_t* self;               /**< Its struct, from create() */
  bool dirty;                  /**< create() found its struct not zeroed */
  uint8_t created_state;       /**< base.state as create() found it */
  uint32_t ins;                /**< Packets its `in` got */
  data_matrix_port_id_t from;  /**< Of the last packet */
  uint8_t flags;               /**< Of the last packet */
  uint32_t len;                /**< Of the last packet */
  uint8_t data[16];            /**< The last packet, its first bytes */
  uint32_t hold_ms;            /**< Its `in` waits this long (a slow line), 0: none */
  uint32_t create_ms;          /**< Its create() waits this long, 0: none */
} tprov_seen_t;

extern tprov_seen_t tprov_seen[256];

/** @brief One packet a provider's `in` got (what goes onto its line), its first bytes. */
typedef struct {
  uint8_t id;        /**< The provider */
  uint8_t flags;     /**< Its send flags */
  uint16_t len;      /**< Its bytes */
  uint8_t data[40];  /**< Its first bytes */
} tprov_pkt_t;

#define TPROV_LOG_MAX 64

/** @brief Every packet the providers' `in` got, in order, the first TPROV_LOG_MAX. */
extern tprov_pkt_t tprov_log[TPROV_LOG_MAX];
extern uint32_t tprov_logged;
/** @brief The calls into the drivers in order: "C<id> " / "c<id> " the start and the end of create, "X<id> "
 *         remove, "I<id> " / "i<id> " the start and the end of `in`, "O<id> " an own op. */
extern char tprov_trace[512];

/** @brief Forgets what the drivers saw. */
static inline void tprov_reset(void) {
  memset(tprov_seen, 0, sizeof tprov_seen);
  tprov_trace[0] = '\0';
  tprov_logged = 0;
}

/* ---- creating providers ------------------------------------------------------------------------------------------ */

/** @brief Creates TPA `id` (not SYSTEM) whose create() sets `state`. */
static inline err_h mk_a(uint8_t id, uint8_t state) {
  const tpa_cfg_t cfg = {.state = state};
  return sys_data_provider_create(id, TPA, false, &cfg, sizeof cfg);
}

/** @brief Creates TPB `id` (not SYSTEM). */
static inline err_h mk_b(uint8_t id) {
  const tpb_cfg_t cfg = {{1, 2, 3}};
  return sys_data_provider_create(id, TPB, false, &cfg, sizeof cfg);
}

/** @brief The providers now, into `rows`; how many. */
static inline uint32_t list(sys_data_provider_row_t rows[CONFIG_SYS_DATA_PROVIDER_MAX]) {
  return sys_data_provider_list(rows);
}

/** @brief Whether provider `id` is listed. */
static inline bool listed(uint8_t id) {
  sys_data_provider_row_t rows[CONFIG_SYS_DATA_PROVIDER_MAX];
  const uint32_t n = list(rows);
  bool found = false;
  for (uint32_t i = 0; i < n; i++) {
    found = found || rows[i].id == id;
  }
  return found;
}

/* ---- a probe port that sends ------------------------------------------------------------------------------------- */

static void probe_in(data_matrix_port_t* self, data_matrix_port_id_t from, uint8_t flags, const uint8_t* data,
                     uint32_t len) {
  (void)self, (void)from, (void)flags, (void)data, (void)len;
}

/** @brief A module's port the tests send from, registered by prov_setup. */
static __attribute__((unused)) data_matrix_port_t s_probe = {.id = DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, 0x7E),
                                                             .in = probe_in};

/** @brief The name of provider `id`'s port. */
static inline data_matrix_port_id_t port_of(uint8_t id) {
  return DATA_MATRIX_PORT(DATA_MATRIX_PORT_PROVIDER, id);
}

/** @brief Sends `len` bytes of `data` from the probe to provider `id`'s port; whether it took them. */
static inline bool send(uint8_t id, uint8_t flags, const uint8_t* data, uint32_t len) {
  return data_matrix_send_to(&s_probe, port_of(id), flags, data, len);
}

/* ---- the registry's events --------------------------------------------------------------------------------------- */

/** @brief One event the listener got. */
typedef struct {
  uint32_t tag;
  uint16_t source;
  uint16_t channel;
  uint16_t len;
  uint8_t data[2];
} ev_t;

#define EVS_MAX 64

static __attribute__((unused)) ev_t s_evs[EVS_MAX];
static __attribute__((unused)) uint32_t s_ev_count;
static __attribute__((unused)) uint16_t s_listener;

static inline err_h listener(const sys_event_t* e, void* ctx) {
  (void)ctx;
  if (s_ev_count < EVS_MAX) {
    ev_t* v = &s_evs[s_ev_count++];
    v->tag = e->key.tag;
    v->source = e->key.source;
    v->channel = e->key.channel;
    v->len = e->len;
    memset(v->data, 0, sizeof v->data);
    memcpy(v->data, e->data, e->len < sizeof v->data ? e->len : sizeof v->data);
  }
  return NULL;
}

/** @brief Asserts event `i`: its tag, its source, channel 0, and its payload's size. */
static inline void assert_ev(uint32_t i, uint32_t tag, uint8_t source, uint16_t len) {
  TEST_ASSERT_TRUE_MESSAGE(i < s_ev_count, "no such event");
  TEST_ASSERT_EQUAL_HEX32(tag, s_evs[i].tag);
  TEST_ASSERT_EQUAL_UINT16(source, s_evs[i].source);
  TEST_ASSERT_EQUAL_UINT16(0, s_evs[i].channel);
  TEST_ASSERT_EQUAL_UINT16(len, s_evs[i].len);
}

/* ---- reports ----------------------------------------------------------------------------------------------------- */

#define REPORTS_MAX 16

static __attribute__((unused)) uint32_t s_reported;
/** @brief The tags of the reported chains, the first REPORTS_MAX. */
static __attribute__((unused)) uint32_t s_report_tags[REPORTS_MAX];

static inline void sink(err_h chain, const cmd_req_t* cmd) {
  (void)cmd;
  if (s_reported < REPORTS_MAX) {
    s_report_tags[s_reported] = err_tag(chain);
  }
  s_reported++;
}

/** @brief Asserts ERR_PROV_*{provider} of one node, and frees it. */
static inline void assert_prov_err(uint32_t tag, uint8_t id, err_h e) {
  TEST_ASSERT_NOT_NULL_MESSAGE(e, "no error");
  TEST_ASSERT_EQUAL_HEX32(tag, err_tag(e));
  TEST_ASSERT_NULL(err_cause(e));
  TEST_ASSERT_EQUAL_UINT8(id, ERR_DATA(e, ERR_PROV_NOT_FOUND)->provider);  // every ERR_PROV_* with an id has it first
  err_free(e);
}

/** @brief Asserts ERR_PROV_UNKNOWN_OP{op} of one node, and frees it. */
static inline void assert_unknown_op(uint16_t op, err_h e) {
  TEST_ASSERT_NOT_NULL_MESSAGE(e, "no error");
  TEST_ASSERT_EQUAL_HEX32(ERR_PROV_UNKNOWN_OP, err_tag(e));
  TEST_ASSERT_NULL(err_cause(e));
  TEST_ASSERT_EQUAL_HEX16(op, ERR_DATA(e, ERR_PROV_UNKNOWN_OP)->op);
  err_free(e);
}

/** @brief Asserts ERR_CMD_BAD_LEN{got, need} of one node, and frees it. */
static inline void assert_bad_len(uint16_t got, uint16_t need, err_h e) {
  TEST_ASSERT_NOT_NULL_MESSAGE(e, "no error");
  TEST_ASSERT_EQUAL_HEX32(ERR_CMD_BAD_LEN, err_tag(e));
  TEST_ASSERT_NULL(err_cause(e));
  TEST_ASSERT_EQUAL_UINT16(got, ERR_DATA(e, ERR_CMD_BAD_LEN)->got);
  TEST_ASSERT_EQUAL_UINT16(need, ERR_DATA(e, ERR_CMD_BAD_LEN)->need);
  err_free(e);
}

/* ---- the setup of every test ------------------------------------------------------------------------------------- */

/** @brief The SYSTEM providers of the test file, kept between tests (they can't be removed). */
static __attribute__((unused)) uint32_t s_kept;

static inline void prov_setup(void) {
  tprov_reset();
  s_ev_count = 0;
  s_reported = 0;
  err_set_sink(sink);
  TEST_ASSERT_NULL(data_matrix_register(&s_probe));
  const sys_event_key_t mine = {.tag = EVT_TAG(MODULE_ID_PROVIDER, SYS_EVENT_ANY_CODE),
                                .source = SYS_EVENT_ANY_SOURCE, .channel = SYS_EVENT_ANY_CHANNEL};
  TEST_ASSERT_NULL(sys_event_subscribe(mine, listener, NULL, SYS_EVENT_RUN_INLINE, &s_listener));
}

/** @brief Lets the tasks end, removes every provider the test left (the SYSTEM ones aside) and checks that nothing
 *         was reported and no error leaked. */
static inline void prov_teardown(void) {
  host_ms(50);
  sys_data_provider_row_t rows[CONFIG_SYS_DATA_PROVIDER_MAX];
  const uint32_t n = list(rows);
  for (uint32_t i = 0; i < n; i++) {
    if ((rows[i].state & SYS_DATA_PROVIDER_STATE_SYSTEM) == 0) {
      err_free(sys_data_provider_remove(rows[i].id));
    }
  }
  host_idle();
  err_free(data_matrix_unregister(&s_probe));
  err_free(sys_event_unsubscribe(s_listener));
  err_set_sink(NULL);
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(s_kept, list(rows), "a provider was left");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, s_reported, "an error was reported");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(CONFIG_ERRORS_POOL_BLOCKS, errtest_free_nodes(), "an error was not freed");
}
