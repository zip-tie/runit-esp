/**
 * @file test_vm_screen_adapter.c
 * @brief Host tests of vm_screen_adapter (vm_screen_adapter.c, vm_screen_template.c): binding validation/limits,
 *        LATEST vs EVERY modes, in-flight call cap, reset accounting, retries, remote boards, UTF-8 truncation,
 *        text templates, time/duration formatting, and requests of the Show block.
 */
#include <math.h>
#include <string.h>

#include "cmd.h"
#include "kconfig/sys_screen.h"
#include "kconfig/vm_core.h"
#include "kconfig/vm_screen_adapter.h"
#include "router_queue.h"
#include "sys_event.h"
#include "sys_screen.h"
#include "sys_screen_router.h"
#include "sys_session.h"
#include "sys_session_events.h"
#include "vm_exec.h"
#include "vm_obj.h"
#include "vm_obj_dyn.h"
#include "vm_screen_adapter.h"
#include "vm_store.h"
#include "vm_text.h"

#include "host_err.h"
#include "host_test.h"

#define SELF CMD_SRC_SELF

/* ---- fake VM: hooks, objects, change window -------------------------------------------------------------------- */

static vm_exec_hooks_t s_hooks;
static int s_hooks_added;

err_h vm_exec_add_hooks(vm_exec_hooks_t hooks) {
  s_hooks = hooks;
  s_hooks_added++;
  return NULL;
}

vm_store_t g_vm_store;
vm_obj_h g_vm_dyn[CONFIG_VM_DYN_MAX];
vm_pass_t g_vm_pass = 1u;

#define OBJ_IDS 256u
static void* s_registry[OBJ_IDS];
/** @brief Objects a test can have: one for each binding, and a few more. */
#define SLOTS (CONFIG_VM_SCREEN_BINDS_MAX + 8u)
/** @brief Bytes of an object: a text longer than a label takes. */
#define OBJ_BYTES (CONFIG_SYS_SCREEN_TEXT_MAX + 16u)
static uint32_t s_mem[SLOTS][(VM_OBJ_MEM_HEAD_SIZE + OBJ_BYTES) / 4u + 1u];
static uint16_t s_slot_id[SLOTS];

static void obj_put(uint32_t slot, uint16_t id, vm_obj_t_e type, const void* data, uint16_t size) {
  if (s_slot_id[slot] != 0u) {
    s_registry[s_slot_id[slot]] = NULL;
  }
  vm_obj_h o = (vm_obj_h)s_mem[slot];
  *o = (vm_obj_t){.head = {.payload_size = size, .d = {.obj_t = type}}, .changed = g_vm_pass};
  memcpy(o->payload, data, size);
  s_registry[id] = o;
  s_slot_id[slot] = id;
  g_vm_store.reg[VM_REG_OBJ] = (vm_registry_t){.items = s_registry, .count = OBJ_IDS};
}

static void obj_i32s(uint32_t slot, uint16_t id, const int32_t* values, uint16_t n) {
  obj_put(slot, id, VM_OBJ_I32, values, (uint16_t)(n * 4u));
}

static void obj_i32(uint32_t slot, uint16_t id, int32_t v) {
  obj_i32s(slot, id, &v, 1u);
}

static void obj_f(uint32_t slot, uint16_t id, float v) {
  obj_put(slot, id, VM_OBJ_F, &v, 4u);
}

static void obj_str(uint32_t slot, uint16_t id, const char* text) {
  obj_put(slot, id, VM_OBJ_STR, text, (uint16_t)strlen(text));
}

/* ---- fake sys_screen: spy of SET calls ------------------------------------------------------------------------- */

typedef struct {
  uint8_t board;
  uint8_t id;
  sys_screen_prop_e prop;
  uint32_t len;
  uint8_t data[CONFIG_SYS_SCREEN_TEXT_MAX];
} set_t;

static set_t s_sets[2u * CONFIG_VM_SCREEN_BINDS_MAX];
static int s_set_n;
static bool s_set_fails;
static uint8_t s_running_board;

err_h sys_screen_set(uint8_t id, sys_screen_prop_e prop, const void* data, uint32_t len) {
  ERR_CHECK(!s_set_fails, ERR_SCREEN_NO_OBJECT, .id = id);
  set_t* s = &s_sets[s_set_n++ % (int)ARRAY_LEN(s_sets)];
  *s = (set_t){.board = s_running_board, .id = id, .prop = prop, .len = len};
  memcpy(s->data, data, len);
  return NULL;
}

ERR_MODULE_DEFINE(MODULE_ID_SCREEN, ERR_SYS_SCREEN_MAP)

static const set_t* last_set(void) {
  TEST_ASSERT_TRUE(s_set_n > 0);
  return &s_sets[(s_set_n - 1) % (int)ARRAY_LEN(s_sets)];
}

static int16_t i16_at(const set_t* s, uint32_t off) {
  int16_t v;
  memcpy(&v, &s->data[off], 2u);
  return v;
}

static int32_t i32_at(const set_t* s, uint32_t off) {
  int32_t v;
  memcpy(&v, &s->data[off], 4u);
  return v;
}

/* ---- fake router_inject and sys_session_request ---------------------------------------------------------------- */

typedef struct {
  uint8_t board;
  uint8_t req[CMD_DATA_MAX + 1u];
  uint32_t len;
  router_done_f done;
  void* ctx;
} call_t;

static call_t s_calls[2u * CONFIG_VM_SCREEN_BINDS_MAX];
static int s_call_first;
static int s_call_n;
static bool s_refuse;

static err_h keep(uint8_t board, cmd_in_t req, router_done_f done, void* ctx) {
  ERR_CHECK(!s_refuse, ERR_FULL, .max = 0u);
  TEST_ASSERT_TRUE(s_call_n < (int)ARRAY_LEN(s_calls));
  call_t* c = &s_calls[s_call_n++];
  c->board = board;
  c->len = req.len;
  memcpy(c->req, req.data, req.len);
  c->done = done;
  c->ctx = ctx;
  return NULL;
}

err_h router_inject(cmd_in_t req, router_flag_e flags, router_done_f done, void* ctx) {
  TEST_ASSERT_EQUAL_UINT8(0u, flags);
  return keep(SELF, req, done, ctx);
}

err_h sys_session_request(uint8_t peer, cmd_in_t req, router_flag_e flags, uint32_t timeout_ms, router_done_f cb,
                          void* ctx) {
  (void)flags, (void)timeout_ms;
  return keep(peer, req, cb, ctx);
}

static int on_way(void) {
  return s_call_n - s_call_first;
}

static void answer_next(bool run) {
  TEST_ASSERT_TRUE(on_way() > 0);
  call_t* c = &s_calls[s_call_first++];
  router_status_e status = ROUTER_STATUS_ERROR;
  if (run) {
    TEST_ASSERT_TRUE(c->len >= 3u + sizeof(sys_screen_set_t));
    TEST_ASSERT_EQUAL_UINT8(MODULE_ID_SCREEN, c->req[0]);
    TEST_ASSERT_EQUAL_UINT8(CMD_DIR_WRITE, c->req[1]);
    TEST_ASSERT_EQUAL_UINT8(SCREEN_OP_SET, c->req[2]);
    sys_screen_set_t head;
    memcpy(&head, &c->req[3], sizeof head);
    s_running_board = c->board;
    err_h e = sys_screen_set(head.id, head.prop, &c->req[3u + sizeof head], c->len - 3u - sizeof head);
    status = e == NULL ? ROUTER_STATUS_OK : ROUTER_STATUS_ERROR;
    err_free(e);
  }
  const cmd_req_t cmd = {.req = c->req, .req_len = c->len, .src = SELF};
  TEST_ASSERT_NULL(c->done(c->ctx, &cmd, status, NULL, 0u));
}

static void run_all(void) {
  while (on_way() > 0) {
    answer_next(true);
  }
  s_call_first = s_call_n = 0;
}

static void sample(void) {
  vm_obj_pass_close();
  s_hooks.sample();
}

static void pass(void) {
  sample();
  run_all();
}

void setUp(void) {
  TEST_ASSERT_EQUAL_INT(1, s_hooks_added);
  s_hooks.reset();
  run_all();
  memset(s_registry, 0, sizeof s_registry);
  memset(s_slot_id, 0, sizeof s_slot_id);
  s_set_n = 0;
  s_set_fails = false;
  s_refuse = false;
}

void tearDown(void) {
  run_all();
}

/* ---- binding validation ---------------------------------------------------------------------------------------- */

void test_every_single_value_property_is_bound_and_no_other(void) {
  for (sys_screen_prop_e prop = 1u; prop <= SYS_SCREEN_PROP_LAST; prop++) {
    err_h e = vm_screen_adapter_bind(prop, 0u, SELF, 3u, prop, VM_SCREEN_MODE_LATEST);
    if (prop == SYS_SCREEN_PROP_RANGE) {
      TEST_ASSERT_ERR_IS(ERR_VM_SCREEN_PROP, e);
    } else {
      TEST_ASSERT_NULL(e);
    }
  }
  uint8_t bad[] = {0u, SYS_SCREEN_PROP_LAST + 1u};
  for (uint32_t i = 0u; i < ARRAY_LEN(bad); i++) {
    err_h e = vm_screen_adapter_bind(10u, 0u, SELF, 4u, bad[i], VM_SCREEN_MODE_LATEST);
    TEST_ASSERT_EQUAL_HEX32(ERR_VM_SCREEN_PROP, err_tag(e));
    TEST_ASSERT_EQUAL_UINT8(bad[i], ERR_DATA(e, ERR_VM_SCREEN_PROP)->prop);
    err_free(e);
  }
  err_h e = vm_screen_adapter_bind(10u, 0u, SELF, 4u, SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_LAST + 1u);
  TEST_ASSERT_EQUAL_HEX32(ERR_VM_SCREEN_MODE, err_tag(e));
  TEST_ASSERT_EQUAL_UINT8(VM_SCREEN_MODE_LAST + 1u, ERR_DATA(e, ERR_VM_SCREEN_MODE)->mode);
  err_free(e);
}

void test_one_binding_per_widget_property(void) {
  TEST_ASSERT_NULL(vm_screen_adapter_bind(10u, 0u, SELF, 3u, SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_LATEST));
  err_h e = vm_screen_adapter_bind(11u, 0u, SELF, 3u, SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_EVERY);
  TEST_ASSERT_EQUAL_HEX32(ERR_VM_SCREEN_BIND_TAKEN, err_tag(e));
  TEST_ASSERT_EQUAL_UINT8(SYS_SCREEN_PROP_VALUE, ERR_DATA(e, ERR_VM_SCREEN_BIND_TAKEN)->prop);
  err_free(e);
  TEST_ASSERT_NULL(vm_screen_adapter_bind(11u, 0u, SELF, 3u, SYS_SCREEN_PROP_WIDTH, VM_SCREEN_MODE_LATEST));
  TEST_ASSERT_NULL(vm_screen_adapter_bind(12u, 0u, SELF, 3u, SYS_SCREEN_PROP_HEIGHT, VM_SCREEN_MODE_LATEST));
}

void test_at_most_binds_max(void) {
  for (uint32_t i = 0u; i < CONFIG_VM_SCREEN_BINDS_MAX; i++) {
    TEST_ASSERT_NULL(
        vm_screen_adapter_bind((uint16_t)i, 0u, SELF, (uint8_t)(i + 1u), SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_LATEST));
  }
  err_h e = vm_screen_adapter_bind(500u, 0u, SELF, 255u, SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_LATEST);
  TEST_ASSERT_EQUAL_HEX32(ERR_VM_SCREEN_BINDS_FULL, err_tag(e));
  TEST_ASSERT_EQUAL_UINT8(CONFIG_VM_SCREEN_BINDS_MAX, ERR_DATA(e, ERR_VM_SCREEN_BINDS_FULL)->max);
  err_free(e);
}

/* ---- delivery, LATEST vs EVERY, overflow, reset ---------------------------------------------------------------- */

void test_a_value_is_set_first_then_only_when_its_window_says_it_changed(void) {
  obj_i32(0u, 10u, 42);
  TEST_ASSERT_NULL(vm_screen_adapter_bind(10u, 0u, SELF, 3u, SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_LATEST));
  pass();
  TEST_ASSERT_EQUAL_INT(1, s_set_n);
  TEST_ASSERT_EQUAL_UINT8(3u, last_set()->id);
  TEST_ASSERT_EQUAL_UINT8(SYS_SCREEN_PROP_VALUE, last_set()->prop);
  TEST_ASSERT_EQUAL_UINT32(4u, last_set()->len);
  TEST_ASSERT_EQUAL_INT32(42, i32_at(last_set(), 0u));
  pass();
  TEST_ASSERT_EQUAL_INT(1, s_set_n);
  obj_i32(0u, 10u, 43);
  pass();
  TEST_ASSERT_EQUAL_INT(2, s_set_n);
  TEST_ASSERT_EQUAL_INT32(43, i32_at(last_set(), 0u));
}

void test_binding_added_after_passes_still_sends_initial_value(void) {
  obj_i32(0u, 10u, 99);
  pass();
  pass();
  TEST_ASSERT_NULL(vm_screen_adapter_bind(10u, 0u, SELF, 3u, SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_LATEST));
  pass();
  TEST_ASSERT_EQUAL_INT(1, s_set_n);
  TEST_ASSERT_EQUAL_INT32(99, i32_at(last_set(), 0u));
  pass();
  TEST_ASSERT_EQUAL_INT(1, s_set_n);
}

void test_latest_waits_for_its_set_and_sends_the_last_value(void) {
  obj_i32(0u, 10u, 1);
  TEST_ASSERT_NULL(vm_screen_adapter_bind(10u, 0u, SELF, 3u, SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_LATEST));
  sample();
  obj_i32(0u, 10u, 2);
  sample();
  obj_i32(0u, 10u, 3);
  sample();
  TEST_ASSERT_EQUAL_INT(1, on_way());
  run_all();
  TEST_ASSERT_EQUAL_INT(1, s_set_n);
  TEST_ASSERT_EQUAL_INT32(1, i32_at(last_set(), 0u));
  pass();
  TEST_ASSERT_EQUAL_INT(2, s_set_n);
  TEST_ASSERT_EQUAL_INT32(3, i32_at(last_set(), 0u));
  pass();
  TEST_ASSERT_EQUAL_INT(2, s_set_n);
}

void test_every_sends_each_changed_pass_without_waiting(void) {
  obj_i32(0u, 10u, 10);
  TEST_ASSERT_NULL(vm_screen_adapter_bind(10u, 0u, SELF, 3u, SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_EVERY));
  sample();
  obj_i32(0u, 10u, 20);
  sample();
  sample();
  obj_i32(0u, 10u, 30);
  sample();
  run_all();
  TEST_ASSERT_EQUAL_INT(3, s_set_n);
  TEST_ASSERT_EQUAL_INT32(10, i32_at(&s_sets[0], 0u));
  TEST_ASSERT_EQUAL_INT32(20, i32_at(&s_sets[1], 0u));
  TEST_ASSERT_EQUAL_INT32(30, i32_at(&s_sets[2], 0u));
  pass();
  TEST_ASSERT_EQUAL_INT(3, s_set_n);
}

_Static_assert(CONFIG_VM_SCREEN_BINDS_MAX > CONFIG_VM_SCREEN_CALLS_MAX, "more bindings than calls");

void test_at_most_calls_max_on_their_way_the_next_passes_send_the_rest(void) {
  const uint32_t n = CONFIG_VM_SCREEN_BINDS_MAX;
  for (uint32_t i = 0u; i < n; i++) {
    obj_i32(i, (uint16_t)(100u + i), (int32_t)i);
    TEST_ASSERT_NULL(vm_screen_adapter_bind((uint16_t)(100u + i), 0u, SELF, (uint8_t)(i + 1u), SYS_SCREEN_PROP_VALUE,
                                            VM_SCREEN_MODE_LATEST));
  }
  sample();
  TEST_ASSERT_EQUAL_INT(CONFIG_VM_SCREEN_CALLS_MAX, on_way());
  sample();
  TEST_ASSERT_EQUAL_INT(CONFIG_VM_SCREEN_CALLS_MAX, on_way());
  run_all();
  for (uint32_t k = 0u; k < n / CONFIG_VM_SCREEN_CALLS_MAX + 1u; k++) {
    pass();
  }
  TEST_ASSERT_EQUAL_INT((int)n, s_set_n);
}

void test_a_refused_call_loses_nothing_the_next_pass_sends_it(void) {
  obj_i32(0u, 10u, 5);
  TEST_ASSERT_NULL(vm_screen_adapter_bind(10u, 0u, SELF, 3u, SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_LATEST));
  s_refuse = true;
  pass();
  TEST_ASSERT_EQUAL_INT(0, s_set_n);
  s_refuse = false;
  pass();
  TEST_ASSERT_EQUAL_INT(1, s_set_n);
  TEST_ASSERT_EQUAL_INT32(5, i32_at(last_set(), 0u));
}

void test_a_reset_keeps_the_count_of_the_sets_still_on_their_way(void) {
  for (uint32_t i = 0u; i < CONFIG_VM_SCREEN_CALLS_MAX; i++) {
    obj_i32(i, (uint16_t)(100u + i), (int32_t)i);
    TEST_ASSERT_NULL(vm_screen_adapter_bind((uint16_t)(100u + i), 0u, SELF, (uint8_t)(i + 1u), SYS_SCREEN_PROP_VALUE,
                                            VM_SCREEN_MODE_LATEST));
  }
  sample();
  s_hooks.reset();
  obj_i32(10u, 10u, 7);
  TEST_ASSERT_NULL(vm_screen_adapter_bind(10u, 0u, SELF, 50u, SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_LATEST));
  sample();
  TEST_ASSERT_EQUAL_INT(CONFIG_VM_SCREEN_CALLS_MAX, on_way());
  answer_next(true);
  sample();
  TEST_ASSERT_EQUAL_INT(CONFIG_VM_SCREEN_CALLS_MAX, on_way());
  run_all();
  TEST_ASSERT_EQUAL_UINT8(50u, last_set()->id);
  TEST_ASSERT_EQUAL_INT32(7, i32_at(last_set(), 0u));
}

void test_a_refused_or_lost_set_is_sent_again_at_the_next_pass(void) {
  obj_i32(0u, 10u, 1);
  TEST_ASSERT_NULL(vm_screen_adapter_bind(10u, 0u, SELF, 3u, SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_LATEST));
  s_set_fails = true;
  pass();
  TEST_ASSERT_EQUAL_INT(0, s_set_n);
  s_set_fails = false;
  sample();
  answer_next(false);
  TEST_ASSERT_EQUAL_INT(0, s_set_n);
  pass();
  TEST_ASSERT_EQUAL_INT(1, s_set_n);
  TEST_ASSERT_EQUAL_INT32(1, i32_at(last_set(), 0u));
  pass();
  TEST_ASSERT_EQUAL_INT(1, s_set_n);
}

/* ---- remote board ---------------------------------------------------------------------------------------------- */

void test_another_boards_widget_is_set_by_a_call_to_that_board(void) {
  obj_i32(0u, 10u, 42);
  TEST_ASSERT_NULL(vm_screen_adapter_bind(10u, 0u, 5u, 3u, SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_LATEST));
  TEST_ASSERT_NULL(vm_screen_adapter_bind(10u, 0u, SELF, 3u, SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_LATEST));
  TEST_ASSERT_ERR_IS(ERR_VM_SCREEN_BIND_TAKEN,
                     vm_screen_adapter_bind(10u, 0u, 5u, 3u, SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_LATEST));
  pass();
  TEST_ASSERT_EQUAL_INT(2, s_set_n);
  TEST_ASSERT_EQUAL_UINT8(5u, s_sets[0].board);
  TEST_ASSERT_EQUAL_UINT8(SELF, s_sets[1].board);
  TEST_ASSERT_EQUAL_UINT8(3u, s_sets[0].id);
  TEST_ASSERT_EQUAL_INT32(42, i32_at(&s_sets[0], 0u));
}

void test_another_board_out_of_reach_gets_the_newest_value_once_reached(void) {
  obj_i32(0u, 10u, 1);
  TEST_ASSERT_NULL(vm_screen_adapter_bind(10u, 0u, 5u, 3u, SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_LATEST));
  s_refuse = true;
  pass();
  obj_i32(0u, 10u, 2);
  pass();
  TEST_ASSERT_EQUAL_INT(0, s_set_n);
  s_refuse = false;
  pass();
  TEST_ASSERT_EQUAL_INT(1, s_set_n);
  TEST_ASSERT_EQUAL_UINT8(5u, last_set()->board);
  TEST_ASSERT_EQUAL_INT32(2, i32_at(last_set(), 0u));
}

void test_a_board_reached_again_gets_every_value_of_its_screen(void) {
  obj_i32(0u, 10u, 1);
  obj_i32(1u, 11u, 2);
  TEST_ASSERT_NULL(vm_screen_adapter_bind(10u, 0u, 5u, 3u, SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_LATEST));
  TEST_ASSERT_NULL(vm_screen_adapter_bind(11u, 0u, SELF, 4u, SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_LATEST));
  pass();
  TEST_ASSERT_EQUAL_INT(2, s_set_n);
  pass();
  TEST_ASSERT_EQUAL_INT(2, s_set_n);
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SESSION_EV_REACHED, 5u, 0));
  host_idle();
  pass();
  TEST_ASSERT_EQUAL_INT(3, s_set_n);
  TEST_ASSERT_EQUAL_UINT8(5u, last_set()->board);
  TEST_ASSERT_EQUAL_INT32(1, i32_at(last_set(), 0u));
}

/* ---- SET payload encoding -------------------------------------------------------------------------------------- */

void test_an_element_a_float_rounded_and_scalar_geometry(void) {
  const int32_t arr[] = {5, 120, -8};
  obj_i32s(0u, 10u, arr, 3u);
  obj_f(1u, 11u, 2.6f);
  TEST_ASSERT_NULL(vm_screen_adapter_bind(10u, 0u, SELF, 3u, SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_LATEST));
  TEST_ASSERT_NULL(vm_screen_adapter_bind(11u, 0u, SELF, 4u, SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_LATEST));
  TEST_ASSERT_NULL(vm_screen_adapter_bind(10u, 1u, SELF, 5u, SYS_SCREEN_PROP_WIDTH, VM_SCREEN_MODE_LATEST));
  TEST_ASSERT_NULL(vm_screen_adapter_bind(10u, 2u, SELF, 5u, SYS_SCREEN_PROP_Y, VM_SCREEN_MODE_LATEST));
  pass();
  TEST_ASSERT_EQUAL_INT(4, s_set_n);
  TEST_ASSERT_EQUAL_INT32(5, i32_at(&s_sets[0], 0u));
  TEST_ASSERT_EQUAL_INT32(3, i32_at(&s_sets[1], 0u));
  TEST_ASSERT_EQUAL_UINT8(SYS_SCREEN_PROP_WIDTH, s_sets[2].prop);
  TEST_ASSERT_EQUAL_UINT32(2u, s_sets[2].len);
  TEST_ASSERT_EQUAL_INT16(120, i16_at(&s_sets[2], 0u));
  TEST_ASSERT_EQUAL_UINT8(SYS_SCREEN_PROP_Y, s_sets[3].prop);
  TEST_ASSERT_EQUAL_UINT32(2u, s_sets[3].len);
  TEST_ASSERT_EQUAL_INT16(-8, i16_at(&s_sets[3], 0u));
}

void test_a_charts_sample_keeps_its_fraction(void) {
  obj_f(0u, 10u, 24.4f);
  TEST_ASSERT_NULL(vm_screen_adapter_bind(10u, 0u, SELF, 3u, SYS_SCREEN_PROP_SAMPLE, VM_SCREEN_MODE_LATEST));
  pass();
  float sent;
  TEST_ASSERT_EQUAL_UINT32(sizeof sent, last_set()->len);
  memcpy(&sent, last_set()->data, sizeof sent);
  TEST_ASSERT_EQUAL_FLOAT(24.4f, sent);
}

void test_a_text_whole_a_long_one_cut_between_characters(void) {
  obj_str(0u, 10u, "RUN");
  TEST_ASSERT_NULL(vm_screen_adapter_bind(10u, 0u, SELF, 3u, SYS_SCREEN_PROP_TEXT, VM_SCREEN_MODE_LATEST));
  pass();
  TEST_ASSERT_EQUAL_UINT32(3u, last_set()->len);
  TEST_ASSERT_EQUAL_STRING_LEN("RUN", (const char*)last_set()->data, 3u);

  char long_text[CONFIG_SYS_SCREEN_TEXT_MAX + 2u];
  memset(long_text, 'a', CONFIG_SYS_SCREEN_TEXT_MAX - 1u);
  memcpy(&long_text[CONFIG_SYS_SCREEN_TEXT_MAX - 1u], "\xC3\xB3", 2u);
  long_text[CONFIG_SYS_SCREEN_TEXT_MAX + 1u] = '\0';
  obj_str(0u, 10u, long_text);
  pass();
  TEST_ASSERT_EQUAL_UINT32(CONFIG_SYS_SCREEN_TEXT_MAX - 1u, last_set()->len);
}

void test_invalid_or_missing_values_set_nothing(void) {
  obj_i32(0u, 10u, 1);
  obj_f(1u, 11u, NAN);
  obj_f(2u, 12u, INFINITY);
  TEST_ASSERT_NULL(vm_screen_adapter_bind(10u, 1u, SELF, 3u, SYS_SCREEN_PROP_X, VM_SCREEN_MODE_LATEST));
  TEST_ASSERT_NULL(vm_screen_adapter_bind(10u, 0u, SELF, 4u, SYS_SCREEN_PROP_TEXT, VM_SCREEN_MODE_LATEST));
  TEST_ASSERT_NULL(vm_screen_adapter_bind(99u, 0u, SELF, 5u, SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_LATEST));
  TEST_ASSERT_NULL(vm_screen_adapter_bind(11u, 0u, SELF, 6u, SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_LATEST));
  TEST_ASSERT_NULL(vm_screen_adapter_bind(12u, 0u, SELF, 7u, SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_LATEST));
  pass();
  TEST_ASSERT_EQUAL_INT(0, s_set_n);
}

/* ---- text templates -------------------------------------------------------------------------------------------- */

static err_h bind_tpl(uint8_t widget_id, vm_screen_mode_e mode, const vm_screen_slot_t* slots, uint8_t slot_n,
                      const uint8_t* text, uint32_t text_len) {
  uint8_t buf[256];
  const uint32_t sb = (uint32_t)slot_n * sizeof(vm_screen_slot_t);
  if (sb > 0u) {
    memcpy(buf, slots, sb);
  }
  if (text_len > 0u) {
    memcpy(&buf[sb], text, text_len);
  }
  return vm_screen_adapter_bind_template(SELF, widget_id, mode, slot_n, buf, sb + text_len);
}

void test_template_formats_floats_ints_and_concatenates_strings(void) {
  obj_f(0u, 10u, 23.46f);
  obj_str(1u, 11u, "OK");
  obj_i32(2u, 12u, -7);
  const vm_screen_slot_t slots[] = {
      {.obj_id = 10u, .idx = 0u, .decimals = 1u},
      {.obj_id = 11u, .idx = 0u, .decimals = 0u},
      {.obj_id = 12u, .idx = 0u, .decimals = 3u},
  };
  const uint8_t fmt[] = {'T', ':', ' ', 0xFFu, ' ', 'C', ' ', '[', 0xFFu, ']', ' ', 0xFFu};
  TEST_ASSERT_NULL(bind_tpl(3u, VM_SCREEN_MODE_LATEST, slots, 3u, fmt, sizeof fmt));
  pass();
  TEST_ASSERT_EQUAL_INT(1, s_set_n);
  TEST_ASSERT_EQUAL_UINT8(SYS_SCREEN_PROP_TEXT, last_set()->prop);
  const char* expected = "T: 23.5 C [OK] -7";
  TEST_ASSERT_EQUAL_UINT32((uint32_t)strlen(expected), last_set()->len);
  TEST_ASSERT_EQUAL_STRING_LEN(expected, (const char*)last_set()->data, strlen(expected));

  pass();
  TEST_ASSERT_EQUAL_INT(1, s_set_n);

  obj_str(1u, 11u, "WARN");
  pass();
  TEST_ASSERT_EQUAL_INT(2, s_set_n);
  const char* expected2 = "T: 23.5 C [WARN] -7";
  TEST_ASSERT_EQUAL_UINT32((uint32_t)strlen(expected2), last_set()->len);
  TEST_ASSERT_EQUAL_STRING_LEN(expected2, (const char*)last_set()->data, strlen(expected2));
}

void test_a_text_shorter_than_its_buffer_goes_without_the_zeros_after_it(void) {
  obj_put(1u, 11u, VM_OBJ_STR, "OK\0\0\0\0\0", 8u);
  obj_put(2u, 12u, VM_OBJ_STR, "\0\0\0\0", 4u);
  const vm_screen_slot_t slots[] = {{.obj_id = 11u}, {.obj_id = 12u}};
  const uint8_t text[] = {'[', 0xFFu, ']', 0xFFu, '!'};
  TEST_ASSERT_NULL(bind_tpl(3u, VM_SCREEN_MODE_LATEST, slots, 2u, text, sizeof text));
  pass();
  TEST_ASSERT_EQUAL_UINT32(5u, last_set()->len);
  TEST_ASSERT_EQUAL_STRING_LEN("[OK]!", (const char*)last_set()->data, 5u);

  TEST_ASSERT_NULL(vm_screen_adapter_bind(11u, 0u, SELF, 4u, SYS_SCREEN_PROP_TEXT, VM_SCREEN_MODE_LATEST));
  pass();
  TEST_ASSERT_EQUAL_UINT8(4u, last_set()->id);
  TEST_ASSERT_EQUAL_UINT32(2u, last_set()->len);
}

void test_template_missing_nan_and_utf8_truncation(void) {
  obj_f(0u, 10u, NAN);
  const vm_screen_slot_t slots[] = {
      {.obj_id = 10u, .idx = 0u, .decimals = 1u},
      {.obj_id = 99u, .idx = 0u, .decimals = 0u},
  };
  const uint8_t fmt[] = {0xFFu, '/', 0xFFu};
  TEST_ASSERT_NULL(bind_tpl(3u, VM_SCREEN_MODE_LATEST, slots, 2u, fmt, sizeof fmt));
  pass();
  TEST_ASSERT_EQUAL_INT(1, s_set_n);
  TEST_ASSERT_EQUAL_UINT32(5u, last_set()->len);
  TEST_ASSERT_EQUAL_STRING_LEN("--/--", (const char*)last_set()->data, 5u);

  char big[CONFIG_SYS_SCREEN_TEXT_MAX + 2u];
  memset(big, 'x', CONFIG_SYS_SCREEN_TEXT_MAX - 2u);
  memcpy(&big[CONFIG_SYS_SCREEN_TEXT_MAX - 2u], "\xC3\xB3", 2u);
  big[CONFIG_SYS_SCREEN_TEXT_MAX] = '\0';
  obj_str(1u, 20u, big);
  const vm_screen_slot_t s1[] = {{.obj_id = 20u, .idx = 0u, .decimals = 0u}};
  const uint8_t fmt2[] = {'!', 0xFFu};
  TEST_ASSERT_NULL(bind_tpl(4u, VM_SCREEN_MODE_LATEST, s1, 1u, fmt2, sizeof fmt2));
  pass();
  TEST_ASSERT_EQUAL_UINT32(CONFIG_SYS_SCREEN_TEXT_MAX - 1u, last_set()->len);
}

void test_template_shows_seconds_as_a_time_of_day_or_a_duration(void) {
  obj_i32(0u, 10u, 1700000000 + 7200);
  obj_f(1u, 11u, 93785.9f);
  obj_i32(2u, 12u, -65);
  const vm_screen_slot_t slots[] = {
      {.obj_id = 10u, .idx = 0u, .format = VM_TEXT_TIME},
      {.obj_id = 11u, .idx = 0u, .decimals = 2u, .format = VM_TEXT_DURATION},
      {.obj_id = 12u, .idx = 0u, .format = VM_TEXT_DURATION},
  };
  const uint8_t fmt[] = {0xFFu, ' ', 0xFFu, ' ', 0xFFu};
  TEST_ASSERT_NULL(bind_tpl(3u, VM_SCREEN_MODE_LATEST, slots, 3u, fmt, sizeof fmt));
  pass();
  const char* expected = "00:13:20 26:03:05 -0:01:05";
  TEST_ASSERT_EQUAL_UINT32((uint32_t)strlen(expected), last_set()->len);
  TEST_ASSERT_EQUAL_STRING_LEN(expected, (const char*)last_set()->data, strlen(expected));
}

void test_template_shows_seconds_as_a_date_and_a_short_time(void) {
  static const struct {
    float seconds;
    vm_text_format_e format;
    const char* shown;
  } k_cases[] = {
      {0.0f, VM_TEXT_DATE_TIME, "01.01.1970 00:00"},
      {-1.0f, VM_TEXT_DATE_TIME, "31.12.1969 23:59"},
      {951782400.0f, VM_TEXT_DATE, "29.02.2000"},
      {1709164800.0f, VM_TEXT_DATE, "29.02.2024"},
      {4107542400.0f, VM_TEXT_DATE, "01.03.2100"},  // no leap year
      {3661.0f, VM_TEXT_TIME_SHORT, "01:01"},
      {-1.0f, VM_TEXT_TIME_SHORT, "23:59"},
      {1e12f, VM_TEXT_DATE, "--"},  // past the year 9999
      {-1e12f, VM_TEXT_DATE_TIME, "--"},
  };
  const uint8_t fmt[] = {0xFFu};
  for (size_t i = 0; i < sizeof k_cases / sizeof k_cases[0]; i++) {
    vm_screen_adapter_clear();
    obj_f(0u, 10u, k_cases[i].seconds);
    const vm_screen_slot_t slot = {.obj_id = 10u, .format = k_cases[i].format};
    TEST_ASSERT_NULL(bind_tpl(3u, VM_SCREEN_MODE_LATEST, &slot, 1u, fmt, sizeof fmt));
    pass();
    TEST_ASSERT_EQUAL_UINT32((uint32_t)strlen(k_cases[i].shown), last_set()->len);
    TEST_ASSERT_EQUAL_STRING_LEN(k_cases[i].shown, (const char*)last_set()->data, strlen(k_cases[i].shown));
  }
}

/* ---- show and validation --------------------------------------------------------------------------------------- */

void test_show_queues_sys_screens_show_to_this_boards_router_unanswered(void) {
  TEST_ASSERT_NULL(vm_screen_adapter_show(7u));
  TEST_ASSERT_EQUAL_INT(1, on_way());
  const call_t* c = &s_calls[s_call_first];
  TEST_ASSERT_EQUAL_UINT8(SELF, c->board);
  const uint8_t want[] = {MODULE_ID_SCREEN, CMD_DIR_WRITE, SCREEN_OP_SHOW, 7u};
  TEST_ASSERT_EQUAL_UINT32(sizeof want, c->len);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(want, c->req, sizeof want);
  TEST_ASSERT_NULL(c->done);
  s_call_first = s_call_n = 0;

  s_refuse = true;
  err_h e = vm_screen_adapter_show(7u);
  TEST_ASSERT_NOT_NULL(e);
  err_free(e);
  TEST_ASSERT_EQUAL_INT(0, on_way());
}

void test_set_visible_queues_the_set_of_a_widget_to_this_boards_router_unanswered(void) {
  for (uint8_t on = 0; on <= 1; on++) {
    TEST_ASSERT_NULL(vm_screen_adapter_set_visible(9u, on != 0));
    const call_t* c = &s_calls[s_call_first];
    TEST_ASSERT_EQUAL_UINT8(SELF, c->board);
    const uint8_t want[] = {MODULE_ID_SCREEN, CMD_DIR_WRITE, SCREEN_OP_SET, 9u, SYS_SCREEN_PROP_VISIBLE, on};
    TEST_ASSERT_EQUAL_UINT32(sizeof want, c->len);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(want, c->req, sizeof want);
    TEST_ASSERT_NULL(c->done);
    s_call_first = s_call_n = 0;
  }
}

void test_every_makes_its_source_count_every_write_latest_not(void) {
  obj_i32(0u, 10u, 1);
  obj_i32(1u, 11u, 2);
  obj_i32(2u, 12u, 3);
  TEST_ASSERT_NULL(vm_screen_adapter_bind(10u, 0u, SELF, 3u, SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_EVERY));
  TEST_ASSERT_NULL(vm_screen_adapter_bind(11u, 0u, SELF, 4u, SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_LATEST));
  const vm_screen_slot_t slot = {.obj_id = 12u};
  const uint8_t mark = VM_TEXT_SLOT_MARK;
  TEST_ASSERT_NULL(bind_tpl(5u, VM_SCREEN_MODE_EVERY, &slot, 1u, &mark, 1u));
  TEST_ASSERT_NULL(vm_screen_adapter_bind(13u, 0u, SELF, 6u, SYS_SCREEN_PROP_VALUE, VM_SCREEN_MODE_EVERY));
  TEST_ASSERT_EQUAL_UINT8(1u, ((vm_obj_h)s_registry[10])->head.f.every_write);
  TEST_ASSERT_EQUAL_UINT8(0u, ((vm_obj_h)s_registry[11])->head.f.every_write);
  TEST_ASSERT_EQUAL_UINT8(1u, ((vm_obj_h)s_registry[12])->head.f.every_write);
}

void test_template_validation_and_limits(void) {
  const vm_screen_slot_t one[] = {{.obj_id = 10u, .idx = 0u, .decimals = 1u}};
  const uint8_t no_mark[] = {'a', 'b'};
  const uint8_t one_mark[] = {'a', 0xFFu};
  const uint8_t two_marks[] = {0xFFu, 0xFFu};

  TEST_ASSERT_ERR_IS(ERR_VM_SCREEN_TEMPLATE, bind_tpl(3u, VM_SCREEN_MODE_LATEST, one, 1u, no_mark, sizeof no_mark));
  TEST_ASSERT_ERR_IS(ERR_VM_SCREEN_TEMPLATE, bind_tpl(3u, VM_SCREEN_MODE_LATEST, one, 1u, two_marks, sizeof two_marks));
  TEST_ASSERT_ERR_IS(ERR_VM_SCREEN_TEMPLATE, bind_tpl(3u, VM_SCREEN_MODE_LATEST, one, 0u, no_mark, sizeof no_mark));
  const vm_screen_slot_t bad_dec[] = {{.obj_id = 10u, .idx = 0u, .decimals = VM_TEXT_DECIMALS_MAX + 1u}};
  TEST_ASSERT_ERR_IS(ERR_VM_SCREEN_TEMPLATE,
                     bind_tpl(3u, VM_SCREEN_MODE_LATEST, bad_dec, 1u, one_mark, sizeof one_mark));
  const vm_screen_slot_t bad_fmt[] = {{.obj_id = 10u, .idx = 0u, .format = VM_TEXT_FORMAT_CNT}};
  TEST_ASSERT_ERR_IS(ERR_VM_SCREEN_TEMPLATE,
                     bind_tpl(3u, VM_SCREEN_MODE_LATEST, bad_fmt, 1u, one_mark, sizeof one_mark));
  TEST_ASSERT_ERR_IS(ERR_VM_SCREEN_MODE, bind_tpl(3u, VM_SCREEN_MODE_LAST + 1u, one, 1u, one_mark, sizeof one_mark));

  TEST_ASSERT_NULL(vm_screen_adapter_bind(10u, 0u, SELF, 3u, SYS_SCREEN_PROP_TEXT, VM_SCREEN_MODE_LATEST));
  TEST_ASSERT_ERR_IS(ERR_VM_SCREEN_BIND_TAKEN, bind_tpl(3u, VM_SCREEN_MODE_LATEST, one, 1u, one_mark, sizeof one_mark));

  for (uint32_t i = 0u; i < CONFIG_VM_SCREEN_TEMPLATES_MAX; i++) {
    TEST_ASSERT_NULL(bind_tpl((uint8_t)(10u + i), VM_SCREEN_MODE_LATEST, one, 1u, one_mark, sizeof one_mark));
  }
  TEST_ASSERT_ERR_IS(ERR_VM_SCREEN_TEMPLATES_FULL,
                     bind_tpl(99u, VM_SCREEN_MODE_LATEST, one, 1u, one_mark, sizeof one_mark));
}
