/**
 * @file test_vm_blocks.c
 * @brief Host tests of vm_blocks (core/ logic blocks): EXPR, EXPR_BIT, IF, SWITCH, SET, CLONE, INCREMENT, COUNTER,
 *        ITERATE, EDGE, LATCH, TIMER, PERIODIC, FOR, MAP, RAMP, THRESHOLD, RANDOM, CLOCK, ACTION, SHOW_SCREEN, ON_EVENT, and the messages
 *        (MQTT_SEND, MQTT_RECV, BLE_SEND, BLE_RECV).
 */
#include <math.h>

#include "board_time.h"
#include "esp_random.h"
#include "sys_event.h"
#include "vm_blocks.h"
/* Each block is one self-contained source (VM_BLOCKS.MD); include them here to access their state structs. */
#include "core/action/vm_block_action.c"
#include "core/ble_recv/vm_block_ble_recv.c"
#include "core/ble_send/vm_block_ble_send.c"
#include "core/clock/vm_block_clock.c"
#include "core/clone/vm_block_clone.c"
#include "core/counter/vm_block_counter.c"
#include "core/edge/vm_block_edge.c"
#include "core/expr/vm_block_expr.c"
#include "core/expr_bit/vm_block_expr_bit.c"
#include "core/for/vm_block_for.c"
#include "core/if/vm_block_if.c"
#include "core/increment/vm_block_increment.c"
#include "core/iterate/vm_block_iterate.c"
#include "core/latch/vm_block_latch.c"
#include "core/map/vm_block_map.c"
#include "core/mqtt_recv/vm_block_mqtt_recv.c"
#include "core/mqtt_send/vm_block_mqtt_send.c"
#include "core/on_change/vm_block_on_change.c"
#include "core/on_event/vm_block_on_event.c"
#include "core/periodic/vm_block_periodic.c"
#include "core/ramp/vm_block_ramp.c"
#include "core/random/vm_block_random.c"
#include "core/set/vm_block_set.c"
#include "core/show_screen/vm_block_show_screen.c"
#include "core/switch/vm_block_switch.c"
#include "core/text/vm_block_text.c"
#include "core/threshold/vm_block_threshold.c"
#include "core/timer/vm_block_timer.c"
#include "core/toggle/vm_block_toggle.c"
#include "device-contract/hbridge/vm_block_hbridge.c"
#include "device-contract/vm_block_device.c"
#include "sys_device_driver.h"
#include "sys_system.h"
#include "sys_system_events.h"
#include "vm_expr_core.h"
#include "vm_host.h"
#include "vm_obj_dyn.h"
#include "vm_obj_json.h"

/* ---- a motor driver for the device blocks: it counts the drives and the coasts it gets ------------------------- */

#define BRIDGE 5u

typedef struct {
  uint8_t id;
} tbridge_t;
static uint32_t s_drives, s_coasts;
static uint32_t s_drive_ms;  // how long a DRIVE takes

SYS_DEVICE_TYPE_DECLARE(TBRIDGE, 0x7F81)
#define SYS_DEVICE_CTX tbridge_t
OP_DECLARE_WRITE(CONTRACT_HBRIDGE, OP_DRIVE) {
  s_drives++;
  if (s_drive_ms != 0) {
    vTaskDelay(pdMS_TO_TICKS(s_drive_ms));  // first-ok: the device takes this long to answer
  }
  return NULL;
}
OP_DECLARE_WRITE(CONTRACT_HBRIDGE, OP_COAST) {
  s_coasts++;
  return NULL;
}
static err_h tbridge_create(uint8_t id, tbridge_t* c, const cmd_none_t* cfg CMD_UNUSED) {
  c->id = id;
  return NULL;
}
static err_h tbridge_hook(tbridge_t* c CMD_UNUSED) {
  return NULL;
}
static const sys_device_op_t k_tbridge[] = {
    OP_ENTRY_W(CONTRACT_HBRIDGE, OP_DRIVE),
    OP_ENTRY_W(CONTRACT_HBRIDGE, OP_COAST),
};
SYS_DEVICE_TYPE_DEFINE(TBRIDGE, cmd_none_t, tbridge_create, tbridge_hook, tbridge_hook, k_tbridge)
#undef SYS_DEVICE_CTX

static void mk_bridge(void) {
  const uint8_t frame[SYS_DEVICE_CREATE_HDR] = {TBRIDGE_TYPE & 0xFFu, TBRIDGE_TYPE >> 8, 0};
  s_drives = s_coasts = s_drive_ms = 0;
  TEST_ASSERT_NULL(sys_device_write(BRIDGE, CONTRACT_SYS_DEVICE_OP_CREATE, frame, sizeof frame));
}

static void rm_bridge(void) {
  TEST_ASSERT_NULL(sys_device_write(BRIDGE, CONTRACT_SYS_DEVICE_OP_REMOVE, NULL, 0));
}

/* ---- boundary fakes for ACTION and SHOW_SCREEN ----------------------------------------------------------------- */

static uint32_t s_action, s_actions;
err_h sys_actions_request(uint32_t id, bool urgent) {
  (void)urgent;
  s_action = id;
  s_actions++;
  return NULL;
}

static uint8_t s_screen;
static uint32_t s_shows;
err_h vm_screen_adapter_show(uint8_t screen_id) {
  s_screen = screen_id;
  s_shows++;
  return NULL;
}

static uint8_t s_element;
static bool s_visible;
static uint32_t s_visible_sets;
static bool s_router_full;
err_h vm_screen_adapter_set_visible(uint8_t widget_id, bool visible) {
  ERR_CHECK(!s_router_full, ERR_NULL_PTR);
  s_element = widget_id;
  s_visible = visible;
  s_visible_sets++;
  return NULL;
}

/* Mock of sys_mqtt_link for MQTT_SEND and MQTT_RECV host tests. */
static uint8_t s_mqtt_tx_channel;
static char s_mqtt_tx_buf[SYS_MQTT_LINK_RX_MAX + 1u];
static size_t s_mqtt_tx_len;
static uint32_t s_mqtt_tx_count;
static bool s_mqtt_offline;
static bool s_mqtt_no_channel;

static uint8_t s_mqtt_rx_channel;
static uint8_t s_mqtt_rx_buf[SYS_MQTT_LINK_RX_MAX];
static size_t s_mqtt_rx_len;
static uint32_t s_mqtt_rx_seq;

err_h sys_mqtt_link_send(uint8_t id, cmd_in_t head, cmd_in_t body, cmd_send_flag_e flags, uint32_t wait_ms) {
  const uint8_t* data = head.data;
  const uint32_t len = head.len;
  (void)body;
  (void)flags;
  (void)wait_ms;
  ERR_CHECK(!s_mqtt_no_channel, ERR_MQTT_NO_CHANNEL, .id = id);
  if (s_mqtt_offline) {
    return ERR_NEW(ERR_MQTT_NOT_CONNECTED);
  }
  s_mqtt_tx_channel = id;
  s_mqtt_tx_len = len < SYS_MQTT_LINK_RX_MAX ? (size_t)len : SYS_MQTT_LINK_RX_MAX;
  memcpy(s_mqtt_tx_buf, data, s_mqtt_tx_len);
  s_mqtt_tx_buf[s_mqtt_tx_len] = '\0';
  s_mqtt_tx_count++;
  return NULL;
}

bool sys_mqtt_link_poll_rx(uint8_t id, uint32_t* seq, uint8_t* buf, size_t max_len, size_t* out_len) {
  if (id != s_mqtt_rx_channel || s_mqtt_rx_seq == 0u || *seq == s_mqtt_rx_seq) {
    return false;
  }
  size_t n = s_mqtt_rx_len < max_len ? s_mqtt_rx_len : max_len;
  memcpy(buf, s_mqtt_rx_buf, n);
  *out_len = n;
  *seq = s_mqtt_rx_seq;
  return true;
}

static void mqtt_inject_rx(uint8_t channel, const char* text) {
  s_mqtt_rx_channel = channel;
  s_mqtt_rx_len = strlen(text);
  if (s_mqtt_rx_len > SYS_MQTT_LINK_RX_MAX) {
    s_mqtt_rx_len = SYS_MQTT_LINK_RX_MAX;
  }
  memcpy(s_mqtt_rx_buf, text, s_mqtt_rx_len);
  s_mqtt_rx_seq++;
}

/* Fake of sys_ble_channel: one channel, and what the next send comes to. */
static uint8_t s_ble_channel;
static char s_ble_tx[SYS_BLE_CHANNEL_MAX + 1u];
static uint32_t s_ble_sends;
static uint32_t s_ble_mtu; /* the bytes a message may have, 0 = nobody listens */
static bool s_ble_full;
static const char* s_ble_rx;
static uint32_t s_ble_seq;

err_h sys_ble_channel_send(uint8_t id, cmd_in_t data) {
  ERR_CHECK(id == s_ble_channel, ERR_BLE_CHANNEL, .id = id);
  ERR_CHECK(s_ble_mtu != 0, ERR_BLE_NO_CLIENT, .uuid = 0xEE01);
  ERR_CHECK(data.len <= s_ble_mtu, ERR_BLE_TOO_LONG, .uuid = 0xEE01, .len = (uint16_t)data.len, .max = (uint16_t)s_ble_mtu);
  ERR_CHECK(!s_ble_full, ERR_BLE_TX_FULL, .uuid = 0xEE01, .len = (uint16_t)data.len);
  memcpy(s_ble_tx, data.data, data.len);
  s_ble_tx[data.len] = '\0';
  s_ble_sends++;
  return NULL;
}

bool sys_ble_channel_poll(uint8_t id, uint32_t* seq, uint8_t* buf, size_t max_len, size_t* out_len) {
  if (id != s_ble_channel || s_ble_rx == NULL || *seq == s_ble_seq) {
    return false;
  }
  *out_len = strlen(s_ble_rx) < max_len ? strlen(s_ble_rx) : max_len;
  memcpy(buf, s_ble_rx, *out_len);
  *seq = s_ble_seq;
  return true;
}

void setUp(void) {
  vmh_clean();
  s_ble_channel = 0x10u;
  s_ble_tx[0] = '\0';
  s_ble_sends = 0;
  s_ble_mtu = 100;
  s_ble_full = false;
  s_ble_rx = NULL;
  s_ble_seq = 0;
  s_action = 0;
  s_actions = 0;
  s_screen = 0;
  s_shows = 0;
  s_visible_sets = 0;
  s_router_full = false;
  s_mqtt_tx_channel = 0;
  s_mqtt_tx_buf[0] = '\0';
  s_mqtt_tx_len = 0;
  s_mqtt_tx_count = 0;
  s_mqtt_offline = false;
  s_mqtt_no_channel = false;
  s_mqtt_rx_channel = 0;
  s_mqtt_rx_len = 0;
  s_mqtt_rx_seq = 0;
}

void tearDown(void) {
  err_free(vmh_op(VM_OP_RESET, NULL, 0));
  host_ms(VMH_NOTICE_MS);
}

/* ---- helpers --------------------------------------------------------------------------------------------------- */

typedef struct {
  uint8_t bytes[64] __attribute__((aligned(4)));
  uint16_t len;
} expr_t;

static void expr(expr_t* e, const vm_expr_k_t* k, uint8_t nk, const uint8_t* code, uint16_t code_len) {
  const vm_expr_code_t head = {.const_cnt = nk, .code_len = code_len};
  memset(e, 0, sizeof *e);
  memcpy(e->bytes, &head, sizeof head);
  memcpy(e->bytes + sizeof head, k, (size_t)nk * sizeof *k);
  memcpy(e->bytes + sizeof head + (size_t)nk * sizeof *k, code, code_len);
  e->len = (uint16_t)vm_expr_size(nk, code_len);
}

static uint16_t expr_block(vmh_prog_t* p, uint8_t type, const expr_t* e, uint8_t nin, const uint16_t* in, uint16_t out,
                           uint16_t eno) {
  vmh_blk_t b = {.type = type,
                 .nin = nin,
                 .nout = 1,
                 .out = {out},
                 .state = e->bytes,
                 .state_len = e->len,
                 .has_eno = eno != VM_ID_NONE,
                 .eno = eno};
  memcpy(b.in, in, (size_t)nin * sizeof *in);
  return vmh_block(p, &b);
}

/* ---- EXPR, EXPR_BIT -------------------------------------------------------------------------------------------- */

void test_expr_computes_its_formula_every_pass(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t a = vmh_f(&p, 3.0f), b = vmh_f(&p, 4.0f), y = vmh_f(&p, 0.0f), eno = vmh_b(&p, false);
  const vm_expr_k_t k[] = {{.f = 2.0f}};
  const uint8_t code[] = {VM_EXPR_IN, 0, VM_EXPR_IN, 1, VM_EXPR_ADD, VM_EXPR_K, 0, VM_EXPR_MUL};
  expr_t e;
  expr(&e, k, 1, code, sizeof code);
  const uint16_t in[] = {vmh_pin(&p, a), vmh_pin(&p, b)};
  expr_block(&p, VM_BLK_EXPR, &e, 2, in, y, eno);
  vmh_start_scan(&p);

  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(14.0f, vmh_get_f(y, 0));
  TEST_ASSERT_TRUE(vmh_get_b(eno));
  TEST_ASSERT_NULL(vmh_write_f(b, -1.0f));
  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(4.0f, vmh_get_f(y, 0));
}

void test_expr_division_by_zero_reports_once_and_keeps_the_result(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t a = vmh_f(&p, 6.0f), b = vmh_f(&p, 2.0f), y = vmh_f(&p, 0.0f), eno = vmh_b(&p, false);
  const uint8_t code[] = {VM_EXPR_IN, 0, VM_EXPR_IN, 1, VM_EXPR_DIV};
  expr_t e;
  expr(&e, NULL, 0, code, sizeof code);
  const uint16_t in[] = {vmh_pin(&p, a), vmh_pin(&p, b)};
  expr_block(&p, VM_BLK_EXPR, &e, 2, in, y, eno);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(3.0f, vmh_get_f(y, 0));

  TEST_ASSERT_NULL(vmh_write_f(b, 0.0f));
  vmh_passes(3);
  TEST_ASSERT_EQUAL_FLOAT(3.0f, vmh_get_f(y, 0));
  TEST_ASSERT_FALSE(vmh_get_b(eno));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_with(ERR_VM_EXPR_MATH));

  TEST_ASSERT_NULL(vmh_write_f(b, 3.0f));
  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(2.0f, vmh_get_f(y, 0));
  TEST_ASSERT_TRUE(vmh_get_b(eno));
}

void test_expr_code_that_underflows_the_stack_rejects_the_program(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t a = vmh_f(&p, 1.0f), y = vmh_f(&p, 0.0f);
  const uint8_t code[] = {VM_EXPR_IN, 0, VM_EXPR_ADD};
  expr_t e;
  expr(&e, NULL, 0, code, sizeof code);
  const uint16_t in[] = {vmh_pin(&p, a)};
  expr_block(&p, VM_BLK_EXPR, &e, 1, in, y, VM_ID_NONE);
  TEST_ASSERT_TRUE(vmh_has(vmh_load(&p), ERR_VM_BLK_BAD_SHAPE));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_with(ERR_VM_EXPR_BAD_CODE));
}

void test_expr_bit_works_on_u32(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t a = vmh_u32(&p, 0xF0u), y = vmh_u32(&p, 0);
  const vm_expr_k_t k[] = {{.u = 0x0Fu}, {.u = 4u}};
  const uint8_t code[] = {VM_BIT_IN, 0, VM_BIT_K, 0, VM_BIT_OR, VM_BIT_K, 1, VM_BIT_SHL};
  expr_t e;
  expr(&e, k, 2, code, sizeof code);
  const uint16_t in[] = {vmh_pin(&p, a)};
  expr_block(&p, VM_BLK_EXPR_BIT, &e, 1, in, y, VM_ID_NONE);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_EQUAL_HEX32(0xFF0u, vmh_get_u32(y, 0));
}

/* ---- IF, SWITCH ------------------------------------------------------------------------------------------------ */

void test_if_drives_one_of_its_two_gates_by_its_condition(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t cond = vmh_b(&p, true), yes = vmh_b(&p, false), no = vmh_b(&p, false);
  const uint8_t code[] = {VM_EXPR_IN, 0};
  expr_t e;
  expr(&e, NULL, 0, code, sizeof code);
  const vmh_blk_t b = {.type = VM_BLK_IF,
                       .nin = 1,
                       .in = {vmh_pin(&p, cond)},
                       .nout = 2,
                       .out = {yes, no},
                       .state = e.bytes,
                       .state_len = e.len};
  vmh_block(&p, &b);
  vmh_start_scan(&p);

  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(yes));
  TEST_ASSERT_FALSE(vmh_get_b(no));
  TEST_ASSERT_NULL(vmh_write_b(cond, false));
  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(yes));
  TEST_ASSERT_TRUE(vmh_get_b(no));
}

void test_if_with_a_formula_routes_by_its_value(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t a = vmh_f(&p, 5.0f), b = vmh_f(&p, 3.0f), yes = vmh_b(&p, false), no = vmh_b(&p, false);
  const uint8_t code[] = {VM_EXPR_IN, 0, VM_EXPR_IN, 1, VM_EXPR_GT};
  expr_t e;
  expr(&e, NULL, 0, code, sizeof code);
  const vmh_blk_t blk = {.type = VM_BLK_IF,
                         .nin = 2,
                         .in = {vmh_pin(&p, a), vmh_pin(&p, b)},
                         .nout = 2,
                         .out = {yes, no},
                         .state = e.bytes,
                         .state_len = e.len};
  vmh_block(&p, &blk);
  vmh_start_scan(&p);

  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(yes));
  TEST_ASSERT_FALSE(vmh_get_b(no));
  TEST_ASSERT_NULL(vmh_write_f(b, 7.0f));
  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(yes));
  TEST_ASSERT_TRUE(vmh_get_b(no));
}

void test_if_with_a_formula_of_an_unwired_input_rejects_the_program(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t yes = vmh_b(&p, false), no = vmh_b(&p, false);
  const uint8_t code[] = {VM_EXPR_IN, 0};
  expr_t e;
  expr(&e, NULL, 0, code, sizeof code);
  const vmh_blk_t blk = {.type = VM_BLK_IF,
                         .nin = 1,
                         .in = {VM_ID_NONE},
                         .nout = 2,
                         .out = {yes, no},
                         .state = e.bytes,
                         .state_len = e.len};
  vmh_block(&p, &blk);
  TEST_ASSERT_TRUE(vmh_has(vmh_load(&p), ERR_VM_BLK_BAD_SHAPE));
}

/** A SWITCH on `sel` with `n` cases: its outputs in `out`, its ENO returned. `values`: the state after the head. */
static uint16_t switch_block(vmh_prog_t* p, uint16_t sel, vm_switch_kind_e kind, const void* values, uint16_t size,
                             uint16_t* out, uint8_t n) {
  uint8_t state[sizeof(vm_block_switch_data_t) + 32] __attribute__((aligned(4))) = {kind};
  memcpy(state + sizeof(vm_block_switch_data_t), values, size);
  vmh_blk_t b = {.type = VM_BLK_SWITCH,
                 .nin = 1,
                 .in = {vmh_pin(p, sel)},
                 .nout = n,
                 .state = state,
                 .state_len = (uint16_t)(sizeof(vm_block_switch_data_t) + size),
                 .has_eno = true,
                 .eno = vmh_b(p, false)};
  for (uint8_t i = 0; i < n; i++) b.out[i] = out[i] = vmh_b(p, false);
  vmh_block(p, &b);
  return b.eno;
}

void test_switch_drives_the_case_with_the_value_of_its_selector_and_none_without_one(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t sel = vmh_f(&p, 9.6f);
  const int32_t values[] = {-1, 10, 200};
  uint16_t c[3];
  const uint16_t eno = switch_block(&p, sel, VM_SWITCH_NUMBERS, values, sizeof values, c, 3);
  vmh_start_scan(&p);

  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(c[0]));
  TEST_ASSERT_TRUE(vmh_get_b(c[1]));
  TEST_ASSERT_FALSE(vmh_get_b(c[2]));
  TEST_ASSERT_TRUE(vmh_get_b(eno));

  TEST_ASSERT_NULL(vmh_write_f(sel, 1.0f));
  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(c[1]));
  TEST_ASSERT_FALSE(vmh_get_b(eno));

  TEST_ASSERT_NULL(vmh_write_f(sel, -1.0f));
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(c[0]));
}

void test_switch_compares_a_text_with_its_cases(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t sel = vmh_obj(&p, VM_OBJ_STR, 4, VM_OBJ_F_MUTABLE, NULL);
  vmh_data(&p, sel, 0, "stop", 4);
  uint16_t c[3];
  const uint16_t eno = switch_block(&p, sel, VM_SWITCH_TEXTS, "go\0stop\0st", 11, c, 3);
  vmh_start_scan(&p);

  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(c[0]));
  TEST_ASSERT_TRUE(vmh_get_b(c[1]));
  TEST_ASSERT_FALSE(vmh_get_b(c[2]));

  TEST_ASSERT_NULL(vmh_write(sel, 0, "go\0", 4));
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(c[0]));
  TEST_ASSERT_FALSE(vmh_get_b(c[1]));

  TEST_ASSERT_NULL(vmh_write(sel, 0, "g\0\0", 4));
  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(c[0]));
  TEST_ASSERT_FALSE(vmh_get_b(eno));
}

void test_switch_with_text_cases_reports_a_selector_that_is_no_text(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t sel = vmh_i32(&p, 1);
  uint16_t c[1];
  const uint16_t eno = switch_block(&p, sel, VM_SWITCH_TEXTS, "1", 2, c, 1);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(c[0]));
  TEST_ASSERT_FALSE(vmh_get_b(eno));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_with(ERR_VM_ACC_TYPE_MISMATCH));
}

void test_switch_without_a_value_for_each_case_rejects_the_program(void) {
  static const struct {
    uint8_t kind, n;
    uint16_t size;
    const char* values;
  } bad[] = {
      {VM_SWITCH_NUMBERS, 2, 4, "\1\0\0"}, {VM_SWITCH_TEXTS, 2, 3, "go"}, {VM_SWITCH_TEXTS, 1, 2, "go"}, {2, 1, 4, "\1\0\0"}};
  for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
    vmh_prog_t p;
    vmh_init(&p);
    uint16_t c[2];
    switch_block(&p, vmh_i32(&p, 1), bad[i].kind, bad[i].values, bad[i].size, c, bad[i].n);
    TEST_ASSERT_TRUE(vmh_has(vmh_load(&p), ERR_VM_BLK_BAD_SHAPE));
    vmh_clean();
  }
}

/* ---- SET, CLONE ------------------------------------------------------------------------------------------------ */

void test_set_copies_its_source_while_enabled(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t src = vmh_f(&p, 2.5f), dst = vmh_f(&p, 0.0f), en = vmh_b(&p, false);
  const vm_block_set_data_t d = {0};
  const vmh_blk_t b = {.type = VM_BLK_SET,
                       .nin = 2,
                       .in = {vmh_pin(&p, src), vmh_pin(&p, dst)},
                       .nen = 1,
                       .en = {vmh_pin(&p, en)},
                       .state = &d,
                       .state_len = sizeof d};
  vmh_block(&p, &b);
  vmh_start_scan(&p);

  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(0.0f, vmh_get_f(dst, 0));
  TEST_ASSERT_NULL(vmh_write_b(en, true));
  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(2.5f, vmh_get_f(dst, 0));
}

/** A SET that copies the object `src` into `dst`. */
static void set_block(vmh_prog_t* p, uint16_t src, uint16_t dst) {
  const vm_block_set_data_t d = {0};
  const vmh_blk_t b = {
      .type = VM_BLK_SET, .nin = 2, .in = {vmh_pin(p, src), vmh_pin(p, dst)}, .state = &d, .state_len = sizeof d};
  vmh_block(p, &b);
}

void test_set_copies_values_of_any_width_and_many_at_once(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t b1 = vmh_b(&p, true), b2 = vmh_b(&p, false);
  const uint16_t a1 = vmh_obj(&p, VM_OBJ_F, 3, VM_OBJ_F_MUTABLE, NULL), a2 = vmh_obj(&p, VM_OBJ_F, 3, VM_OBJ_F_MUTABLE, NULL);
  const float v[3] = {1.0f, 2.0f, 3.0f};
  vmh_data(&p, a1, 0, v, sizeof v);
  set_block(&p, b1, b2);
  set_block(&p, a1, a2);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(b2));
  TEST_ASSERT_EQUAL_FLOAT(1.0f, vmh_get_f(a2, 0));
  TEST_ASSERT_EQUAL_FLOAT(3.0f, vmh_get_f(a2, 2));
}

void test_a_refused_set_writes_nothing(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t number = vmh_i32(&p, 7), real = vmh_f(&p, 2.5f);
  const uint16_t guarded = vmh_obj(&p, VM_OBJ_F, 1, VM_OBJ_F_MUTABLE | VM_OBJ_F_USR_PROTECTED, NULL);
  // two folders of two: the second child of the target is protected, so its first one stays as it is
  const uint16_t from = vmh_obj(&p, VM_OBJ_PTR, 2, VM_OBJ_F_MUTABLE, NULL), to = vmh_obj(&p, VM_OBJ_PTR, 2, VM_OBJ_F_MUTABLE, NULL);
  const uint16_t first = vmh_f(&p, 1.0f);
  const uint16_t sources[2] = {real, real}, targets[2] = {first, guarded};
  vmh_data(&p, from, 0, sources, sizeof sources);
  vmh_data(&p, to, 0, targets, sizeof targets);
  set_block(&p, real, number);
  set_block(&p, real, guarded);
  set_block(&p, from, to);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_EQUAL_INT32(7, vmh_get_i32(number, 0));
  TEST_ASSERT_EQUAL_FLOAT(0.0f, vmh_get_f(guarded, 0));
  TEST_ASSERT_EQUAL_FLOAT(1.0f, vmh_get_f(first, 0));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_with(ERR_VM_OBJ_COPY_MISMATCH));
  TEST_ASSERT_EQUAL_UINT32(2, host_reports_with(ERR_VM_OBJ_USR_PROTECTED));
}

void test_set_without_a_source_writes_its_constant_converted(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t dst = vmh_i32(&p, 0);
  const vm_block_set_data_t d = {.value = 7.6f};
  const vmh_blk_t b = {
      .type = VM_BLK_SET, .nin = 2, .in = {VM_ID_NONE, vmh_pin(&p, dst)}, .state = &d, .state_len = sizeof d};
  vmh_block(&p, &b);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_EQUAL_INT32(8, vmh_get_i32(dst, 0));
}

void test_set_with_a_constant_that_is_not_finite_rejects_the_program(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t dst = vmh_f(&p, 0.0f);
  const vm_block_set_data_t d = {.value = NAN};
  const vmh_blk_t b = {
      .type = VM_BLK_SET, .nin = 2, .in = {VM_ID_NONE, vmh_pin(&p, dst)}, .state = &d, .state_len = sizeof d};
  vmh_block(&p, &b);
  TEST_ASSERT_TRUE(vmh_has(vmh_load(&p), ERR_VM_BLK_BAD_SHAPE));
}

/** A SET with SOURCE unwired and the text constant `text` (`size` bytes, its NUL included). */
static void set_text_block(vmh_prog_t* p, uint16_t dst, const char* text, uint16_t size) {
  uint8_t state[sizeof(vm_block_set_data_t) + 16] __attribute__((aligned(4))) = {0};
  memcpy(state + sizeof(vm_block_set_data_t), text, size);
  const vmh_blk_t b = {.type = VM_BLK_SET,
                       .nin = 2,
                       .in = {VM_ID_NONE, vmh_pin(p, dst)},
                       .state = state,
                       .state_len = (uint16_t)(sizeof(vm_block_set_data_t) + size)};
  vmh_block(p, &b);
}

void test_set_writes_its_text_constant_and_zeroes_the_rest(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t dst = vmh_obj(&p, VM_OBJ_STR, 8, VM_OBJ_F_MUTABLE, NULL);
  vmh_data(&p, dst, 0, "previous", 8);
  set_text_block(&p, dst, "on", 3);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_EQUAL_MEMORY("on\0\0\0\0\0", vmh_object(dst)->payload, 8);
}

void test_set_cuts_a_text_constant_to_the_size_of_its_destination(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t dst = vmh_obj(&p, VM_OBJ_STR, 4, VM_OBJ_F_MUTABLE, NULL);
  set_text_block(&p, dst, "running", 8);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_EQUAL_MEMORY("runn", vmh_object(dst)->payload, 4);
}

void test_set_with_an_empty_text_constant_clears_its_destination(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t dst = vmh_obj(&p, VM_OBJ_STR, 4, VM_OBJ_F_MUTABLE, NULL);
  vmh_data(&p, dst, 0, "stop", 4);
  set_text_block(&p, dst, "", 1);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_EQUAL_MEMORY("\0\0\0", vmh_object(dst)->payload, 4);
}

void test_set_refuses_a_text_constant_for_a_number_and_for_a_protected_text(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t number = vmh_i32(&p, 7);
  const uint16_t guarded = vmh_obj(&p, VM_OBJ_STR, 4, VM_OBJ_F_MUTABLE | VM_OBJ_F_USR_PROTECTED, NULL);
  set_text_block(&p, number, "on", 3);
  set_text_block(&p, guarded, "on", 3);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_EQUAL_INT32(7, vmh_get_i32(number, 0));
  TEST_ASSERT_EQUAL_UINT8(0, vmh_get_u8(guarded, 0));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_with(ERR_VM_ACC_TYPE_MISMATCH));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_with(ERR_VM_OBJ_USR_PROTECTED));
}

void test_set_with_a_text_constant_without_its_nul_rejects_the_program(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t dst = vmh_obj(&p, VM_OBJ_STR, 4, VM_OBJ_F_MUTABLE, NULL);
  set_text_block(&p, dst, "on", 2);
  TEST_ASSERT_TRUE(vmh_has(vmh_load(&p), ERR_VM_BLK_BAD_SHAPE));
}

void test_clone_builds_a_copy_once_then_refills_it_in_place(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t src = vmh_obj(&p, VM_OBJ_F, 3, VM_OBJ_F_MUTABLE, NULL);
  const float v[3] = {1.0f, 2.0f, 3.0f};
  vmh_data(&p, src, 0, v, sizeof v);
  const uint16_t cell = vmh_obj(&p, VM_OBJ_PTR, 1, VM_OBJ_F_MUTABLE, NULL);
  const vmh_blk_t b = {.type = VM_BLK_CLONE, .nin = 2, .in = {vmh_pin(&p, src), vmh_pin(&p, cell)}};
  vmh_block(&p, &b);
  vmh_start_scan(&p);

  vmh_pass();
  vm_obj_h copy;
  memcpy(&copy, vmh_object(cell)->payload, sizeof copy);
  TEST_ASSERT_NOT_NULL(copy);
  TEST_ASSERT_EQUAL_UINT16(3, vm_obj_get_items_cnt(copy));
  float got[3];
  memcpy(got, copy->payload, sizeof got);
  TEST_ASSERT_EQUAL_FLOAT_ARRAY(v, got, 3);

  const float nine = 9.0f;
  TEST_ASSERT_NULL(vmh_write(src, 1, &nine, sizeof nine));
  vmh_pass();
  vm_obj_h again;
  memcpy(&again, vmh_object(cell)->payload, sizeof again);
  TEST_ASSERT_EQUAL_PTR(copy, again);
  memcpy(got, copy->payload, sizeof got);
  TEST_ASSERT_EQUAL_FLOAT(9.0f, got[1]);
}

/* ---- INCREMENT ------------------------------------------------------------------------------------------------- */

static void increment(vmh_prog_t* p, const vm_block_increment_data_t* d, uint16_t var_acc, uint16_t by, uint16_t en,
                      uint16_t eno) {
  const vmh_blk_t b = {.type = VM_BLK_INCREMENT,
                       .nin = 2,
                       .in = {var_acc, by},
                       .nen = en != VM_ID_NONE ? 1 : 0,
                       .en = {en},
                       .state = d,
                       .state_len = sizeof *d,
                       .has_eno = eno != VM_ID_NONE,
                       .eno = eno};
  vmh_block(p, &b);
}

void test_increment_adds_its_step_on_every_enabled_pass(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t x = vmh_f(&p, 1.0f), en = vmh_b(&p, false), eno = vmh_b(&p, false);
  static const vm_block_increment_data_t d = {.step = 0.5f};
  increment(&p, &d, vmh_pin(&p, x), VM_ID_NONE, vmh_pin(&p, en), eno);
  vmh_start_scan(&p);

  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(1.0f, vmh_get_f(x, 0));
  TEST_ASSERT_FALSE(vmh_get_b(eno));
  TEST_ASSERT_NULL(vmh_write_b(en, true));
  vmh_passes(2);
  TEST_ASSERT_EQUAL_FLOAT(2.0f, vmh_get_f(x, 0));
  TEST_ASSERT_TRUE(vmh_get_b(eno));
}

void test_decrement_takes_a_wired_step_rounded_and_holds_at_the_ends(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t i = vmh_i32(&p, INT32_MIN + 3), by = vmh_f(&p, 2.4f);
  const uint16_t u = vmh_obj(&p, VM_OBJ_U8, 1, VM_OBJ_F_MUTABLE, NULL);
  const uint8_t u0 = 250;
  vmh_data(&p, u, 0, &u0, 1);
  static const vm_block_increment_data_t down = {.step = 1.0f, .dir = VM_INC_DOWN};
  static const vm_block_increment_data_t up = {.step = 4.0f};
  increment(&p, &down, vmh_pin(&p, i), vmh_pin(&p, by), VM_ID_NONE, VM_ID_NONE);
  increment(&p, &up, vmh_pin(&p, u), VM_ID_NONE, VM_ID_NONE, VM_ID_NONE);
  vmh_start_scan(&p);

  vmh_pass();
  TEST_ASSERT_EQUAL_INT32(INT32_MIN + 1, vmh_get_i32(i, 0));
  TEST_ASSERT_EQUAL_UINT8(254, vmh_get_u8(u, 0));
  vmh_pass();
  TEST_ASSERT_EQUAL_INT32(INT32_MIN, vmh_get_i32(i, 0));
  TEST_ASSERT_EQUAL_UINT8(255, vmh_get_u8(u, 0));
}

/* ---- COUNTER --------------------------------------------------------------------------------------------------- */

typedef struct {
  uint16_t up, down, reset, load, cv, qu, qd;
} counter_t;

static void counter(vmh_prog_t* p, const vm_block_counter_data_t* d, counter_t* c) {
  c->up = vmh_b(p, false);
  c->down = vmh_b(p, false);
  c->reset = vmh_b(p, false);
  c->load = vmh_b(p, false);
  c->cv = vmh_i32(p, 0);
  c->qu = vmh_b(p, false);
  c->qd = vmh_b(p, false);
  const vmh_blk_t b = {.type = VM_BLK_COUNTER,
                       .nin = 4,
                       .in = {vmh_pin(p, c->up), vmh_pin(p, c->down), vmh_pin(p, c->reset), vmh_pin(p, c->load)},
                       .nout = 3,
                       .out = {c->cv, c->qu, c->qd},
                       .state = d,
                       .state_len = sizeof *d};
  vmh_block(p, &b);
}

void test_counter_counts_rising_edges_up_and_down_to_its_preset(void) {
  vmh_prog_t p;
  vmh_init(&p);
  static vm_block_counter_data_t d;
  d = (vm_block_counter_data_t){.pv = 2, .min = 0, .max = 100};
  counter_t c;
  counter(&p, &d, &c);
  vmh_start_scan(&p);

  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(c.qd));
  TEST_ASSERT_NULL(vmh_write_b(c.up, true));
  vmh_passes(3);
  TEST_ASSERT_EQUAL_INT32(1, vmh_get_i32(c.cv, 0));
  TEST_ASSERT_FALSE(vmh_get_b(c.qd));
  TEST_ASSERT_NULL(vmh_write_b(c.up, false));
  vmh_pass();
  TEST_ASSERT_NULL(vmh_write_b(c.up, true));
  vmh_pass();
  TEST_ASSERT_EQUAL_INT32(2, vmh_get_i32(c.cv, 0));
  TEST_ASSERT_TRUE(vmh_get_b(c.qu));

  TEST_ASSERT_NULL(vmh_write_b(c.down, true));
  vmh_pass();
  TEST_ASSERT_EQUAL_INT32(1, vmh_get_i32(c.cv, 0));
  TEST_ASSERT_FALSE(vmh_get_b(c.qu));

  TEST_ASSERT_NULL(vmh_write_b(c.load, true));
  vmh_pass();
  TEST_ASSERT_EQUAL_INT32(2, vmh_get_i32(c.cv, 0));
  TEST_ASSERT_NULL(vmh_write_b(c.reset, true));
  vmh_pass();
  TEST_ASSERT_EQUAL_INT32(0, vmh_get_i32(c.cv, 0));
}

void test_counter_holds_at_its_limits_or_wraps_round(void) {
  vmh_prog_t p;
  vmh_init(&p);
  static vm_block_counter_data_t held, wrap;
  held = (vm_block_counter_data_t){.pv = 1, .min = 0, .max = 1};
  wrap = (vm_block_counter_data_t){.pv = 1, .min = 0, .max = 1, .flags = VM_CTR_F_WRAP};
  counter_t h, w;
  counter(&p, &held, &h);
  counter(&p, &wrap, &w);
  vmh_start_scan(&p);

  for (int k = 0; k < 2; k++) {
    TEST_ASSERT_NULL(vmh_write_b(h.up, true));
    TEST_ASSERT_NULL(vmh_write_b(w.up, true));
    vmh_pass();
    TEST_ASSERT_NULL(vmh_write_b(h.up, false));
    TEST_ASSERT_NULL(vmh_write_b(w.up, false));
    vmh_pass();
  }
  TEST_ASSERT_EQUAL_INT32(1, vmh_get_i32(h.cv, 0));
  TEST_ASSERT_EQUAL_INT32(0, vmh_get_i32(w.cv, 0));
}

void test_counter_with_a_range_upside_down_rejects_the_program(void) {
  vmh_prog_t p;
  vmh_init(&p);
  static const vm_block_counter_data_t d = {.min = 5, .max = 4};
  counter_t c;
  counter(&p, &d, &c);
  TEST_ASSERT_TRUE(vmh_has(vmh_load(&p), ERR_VM_BLK_BAD_SHAPE));
}

/* ---- ITERATE --------------------------------------------------------------------------------------------------- */

static vm_iterate_code_t s_iter;

static void iterate(vmh_prog_t* p, uint16_t array, uint16_t idx, uint16_t item, uint16_t var, uint16_t cap) {
  s_iter = (vm_iterate_code_t){.span = {1, 2}, .max_turns = cap};
  const uint8_t nout = idx == VM_ID_NONE ? 0 : item == VM_ID_NONE ? 1 : 2;
  const vmh_blk_t it = {.type = VM_BLK_ITERATE,
                        .nin = 1,
                        .in = {vmh_pin(p, array)},
                        .nout = nout,
                        .out = {idx, item},
                        .state = &s_iter,
                        .state_len = sizeof s_iter};
  vmh_block(p, &it);
  static const vm_block_increment_data_t one = {.step = 1.0f};
  increment(p, &one, var, VM_ID_NONE, VM_ID_NONE, VM_ID_NONE);
}

static uint16_t objects(vmh_prog_t* p, uint16_t n) {
  const uint16_t arr = vmh_obj(p, VM_OBJ_PTR, n, VM_OBJ_F_MUTABLE, NULL);
  uint16_t kids[8];
  for (uint16_t k = 0; k < n; k++) {
    kids[k] = vmh_f(p, 10.0f * (float)(k + 1));
  }
  vmh_data(p, arr, 0, kids, (uint16_t)(n * sizeof kids[0]));
  return arr;
}

static uint16_t through(vmh_prog_t* p, uint16_t item) {
  const vm_wire_idx_literal_t steps[2] = {{.kind = VM_IDX_LITERAL, .value = 0}, {.kind = VM_IDX_LITERAL, .value = 0}};
  return vmh_acc(p, item, 2, steps, sizeof steps);
}

void test_iterate_links_its_item_to_each_element_in_turn(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t arr = objects(&p, 3);
  const uint16_t idx = vmh_f(&p, -1.0f), item = vmh_obj(&p, VM_OBJ_PTR, 1, VM_OBJ_F_MUTABLE, NULL);
  iterate(&p, arr, idx, item, through(&p, item), 10);
  vmh_start_scan(&p);

  vmh_pass();
  vm_obj_h* kids = (vm_obj_h*)vmh_object(arr)->payload;
  for (int k = 0; k < 3; k++) {
    float v;
    memcpy(&v, kids[k]->payload, sizeof v);
    TEST_ASSERT_EQUAL_FLOAT(10.0f * (float)(k + 1) + 1.0f, v);
  }
  TEST_ASSERT_EQUAL_FLOAT(2.0f, vmh_get_f(idx, 0));
  vm_obj_h last;
  memcpy(&last, vmh_object(item)->payload, sizeof last);
  TEST_ASSERT_EQUAL_PTR(kids[2], last);
}

void test_iterate_over_numbers_gives_the_index_and_leaves_its_item(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t arr = vmh_obj(&p, VM_OBJ_F, 4, VM_OBJ_F_MUTABLE, NULL);
  const uint16_t idx = vmh_f(&p, -1.0f), turns = vmh_f(&p, 0.0f);
  const uint16_t item = vmh_obj(&p, VM_OBJ_PTR, 1, VM_OBJ_F_MUTABLE, NULL);
  iterate(&p, arr, idx, item, vmh_pin(&p, turns), 10);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(4.0f, vmh_get_f(turns, 0));
  TEST_ASSERT_EQUAL_FLOAT(3.0f, vmh_get_f(idx, 0));
  vm_obj_h linked;
  memcpy(&linked, vmh_object(item)->payload, sizeof linked);
  TEST_ASSERT_NULL(linked);
}

void test_iterate_over_numbers_writes_each_element_through_array_at_index(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t arr = vmh_obj(&p, VM_OBJ_F, 3, VM_OBJ_F_MUTABLE, NULL);
  const float start[3] = {10.0f, 20.0f, 30.0f};
  vmh_data(&p, arr, 0, start, sizeof start);
  const uint16_t idx = vmh_i32(&p, -1);
  const vm_wire_idx_ref_t at = {.kind = VM_IDX_REF, .acc_id = vmh_pin(&p, idx)};
  iterate(&p, arr, idx, VM_ID_NONE, vmh_acc(&p, arr, 1, &at, sizeof at), 10);
  vmh_start_scan(&p);
  vmh_pass();
  for (int k = 0; k < 3; k++) {
    TEST_ASSERT_EQUAL_FLOAT(start[k] + 1.0f, vmh_get_f(arr, k));
  }
}

void test_iterate_over_its_turn_budget_stops_and_reports_once(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t arr = vmh_obj(&p, VM_OBJ_F, 8, VM_OBJ_F_MUTABLE, NULL);
  const uint16_t turns = vmh_f(&p, 0.0f);
  iterate(&p, arr, VM_ID_NONE, VM_ID_NONE, vmh_pin(&p, turns), 3);
  vmh_start_scan(&p);
  vmh_passes(2);
  TEST_ASSERT_EQUAL_FLOAT(6.0f, vmh_get_f(turns, 0));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_with(ERR_VM_FOR_BAD_LOOP));
}

/** ITERATE over every base item of `array`: the body adds 1 to `var`. `out`: index, item, position. */
static void iterate_flat(vmh_prog_t* p, uint16_t array, const uint16_t out[3], uint16_t var, uint16_t cap) {
  static vm_iterate_code_t code;
  code = (vm_iterate_code_t){.span = {1, 2}, .max_turns = cap, .flat = 1};
  const vmh_blk_t it = {.type = VM_BLK_ITERATE,
                        .nin = 1,
                        .in = {vmh_pin(p, array)},
                        .nout = 3,
                        .out = {out[0], out[1], out[2]},
                        .state = &code,
                        .state_len = sizeof code};
  vmh_block(p, &it);
  static const vm_block_increment_data_t one = {.step = 1.0f};
  increment(p, &one, var, VM_ID_NONE, VM_ID_NONE, VM_ID_NONE);
}

static uint16_t numbers(vmh_prog_t* p, uint16_t n, float first) {
  const uint16_t arr = vmh_obj(p, VM_OBJ_F, n, VM_OBJ_F_MUTABLE, NULL);
  for (uint16_t k = 0; k < n; k++) {
    const float v = first + (float)k;
    vmh_data(p, arr, k, &v, sizeof v);
  }
  return arr;
}

static uint16_t array_of(vmh_prog_t* p, uint16_t n, const uint16_t* kids) {
  const uint16_t arr = vmh_obj(p, VM_OBJ_PTR, n, VM_OBJ_F_MUTABLE, NULL);
  vmh_data(p, arr, 0, kids, (uint16_t)(n * sizeof *kids));
  return arr;
}

void test_iterate_flat_works_on_every_number_of_uneven_nested_arrays(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t a = numbers(&p, 2, 10.0f), one = vmh_f(&p, 20.0f), c = numbers(&p, 3, 30.0f);
  const uint16_t inner = array_of(&p, 2, (uint16_t[]){one, c});
  const uint16_t arr = array_of(&p, 2, (uint16_t[]){a, inner});
  const uint16_t out[3] = {vmh_i32(&p, -1), vmh_obj(&p, VM_OBJ_PTR, 1, VM_OBJ_F_MUTABLE, NULL), vmh_i32(&p, -1)};
  struct {
    vm_wire_idx_literal_t cell;
    vm_wire_idx_ref_t at;
  } steps = {{.kind = VM_IDX_LITERAL, .value = 0}, {.kind = VM_IDX_REF, .acc_id = vmh_pin(&p, out[2])}};
  iterate_flat(&p, arr, out, vmh_acc(&p, out[1], 2, &steps, sizeof steps), 10);
  vmh_start_scan(&p);

  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(11.0f, vmh_get_f(a, 0));
  TEST_ASSERT_EQUAL_FLOAT(12.0f, vmh_get_f(a, 1));
  TEST_ASSERT_EQUAL_FLOAT(21.0f, vmh_get_f(one, 0));
  for (uint16_t k = 0; k < 3; k++) {
    TEST_ASSERT_EQUAL_FLOAT(31.0f + (float)k, vmh_get_f(c, k));
  }
  TEST_ASSERT_EQUAL_INT32(5, vmh_get_i32(out[0], 0));
  TEST_ASSERT_EQUAL_INT32(2, vmh_get_i32(out[2], 0));
}

void test_iterate_flat_takes_a_text_as_one_item_and_passes_over_an_empty_cell(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t text = vmh_obj(&p, VM_OBJ_STR, 8, VM_OBJ_F_MUTABLE, NULL);
  const uint16_t arr = vmh_obj(&p, VM_OBJ_PTR, 3, VM_OBJ_F_MUTABLE, NULL);
  vmh_data(&p, arr, 1, (uint16_t[]){text, numbers(&p, 2, 0.0f)}, 2 * sizeof(uint16_t));
  const uint16_t out[3] = {vmh_i32(&p, -1), vmh_obj(&p, VM_OBJ_PTR, 1, VM_OBJ_F_MUTABLE, NULL), vmh_i32(&p, -1)};
  const uint16_t turns = vmh_f(&p, 0.0f);
  iterate_flat(&p, arr, out, vmh_pin(&p, turns), 10);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(3.0f, vmh_get_f(turns, 0));
}

void test_iterate_flat_counts_items_against_its_turn_budget(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t arr = array_of(&p, 2, (uint16_t[]){numbers(&p, 2, 0.0f), numbers(&p, 2, 0.0f)});
  const uint16_t out[3] = {vmh_i32(&p, -1), vmh_obj(&p, VM_OBJ_PTR, 1, VM_OBJ_F_MUTABLE, NULL), vmh_i32(&p, -1)};
  const uint16_t turns = vmh_f(&p, 0.0f);
  iterate_flat(&p, arr, out, vmh_pin(&p, turns), 3);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(3.0f, vmh_get_f(turns, 0));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_with(ERR_VM_FOR_BAD_LOOP));
}

/* ---- EDGE, LATCH ----------------------------------------------------------------------------------------------- */

static uint16_t edge(vmh_prog_t* p, vm_edge_type_e type, uint16_t en, uint16_t eno) {
  static vm_block_edge_data_t d[4];
  static uint8_t n;
  vm_block_edge_data_t* s = &d[n++ % 4];
  vm_edge_init(s, type);
  const vmh_blk_t b = {.type = VM_BLK_EDGE,
                       .nen = 1,
                       .en = {vmh_pin(p, en)},
                       .state = s,
                       .state_len = sizeof *s,
                       .has_eno = true,
                       .eno = eno};
  return vmh_block(p, &b);
}

void test_edge_pulses_one_pass_on_the_change_it_watches(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t en = vmh_b(&p, false), up = vmh_b(&p, false), down = vmh_b(&p, false), both = vmh_b(&p, false);
  edge(&p, VM_EDGE_RISING, en, up);
  edge(&p, VM_EDGE_FALLING, en, down);
  edge(&p, VM_EDGE_BOTH, en, both);
  vmh_start_scan(&p);

  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(up) || vmh_get_b(down) || vmh_get_b(both));
  TEST_ASSERT_NULL(vmh_write_b(en, true));
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(up));
  TEST_ASSERT_FALSE(vmh_get_b(down));
  TEST_ASSERT_TRUE(vmh_get_b(both));
  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(up) || vmh_get_b(both));
  TEST_ASSERT_NULL(vmh_write_b(en, false));
  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(up));
  TEST_ASSERT_TRUE(vmh_get_b(down));
  TEST_ASSERT_TRUE(vmh_get_b(both));
}

static uint16_t latch(vmh_prog_t* p, vm_latch_mode_e mode, uint16_t set, uint16_t reset, uint16_t eno) {
  static vm_block_latch_data_t d[2];
  static uint8_t n;
  vm_block_latch_data_t* s = &d[n++ % 2];
  *s = (vm_block_latch_data_t){.mode = (uint8_t)mode};
  const vmh_blk_t b = {.type = VM_BLK_LATCH,
                       .nin = 1,
                       .in = {vmh_pin(p, reset)},
                       .nen = 1,
                       .en = {vmh_pin(p, set)},
                       .state = s,
                       .state_len = sizeof *s,
                       .has_eno = true,
                       .eno = eno};
  return vmh_block(p, &b);
}

void test_latch_holds_a_pulse_until_reset_and_its_mode_decides_a_tie(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t set = vmh_b(&p, false), reset = vmh_b(&p, false), sr = vmh_b(&p, false), rs = vmh_b(&p, false);
  latch(&p, VM_LATCH_SET_DOMINANT, set, reset, sr);
  latch(&p, VM_LATCH_RESET_DOMINANT, set, reset, rs);
  vmh_start_scan(&p);

  TEST_ASSERT_NULL(vmh_write_b(set, true));
  vmh_pass();
  TEST_ASSERT_NULL(vmh_write_b(set, false));
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(sr));
  TEST_ASSERT_TRUE(vmh_get_b(rs));

  TEST_ASSERT_NULL(vmh_write_b(reset, true));
  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(sr));
  TEST_ASSERT_FALSE(vmh_get_b(rs));

  TEST_ASSERT_NULL(vmh_write_b(set, true));
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(sr));
  TEST_ASSERT_FALSE(vmh_get_b(rs));
}

/* ---- TIMER, PERIODIC ------------------------------------------------------------------------------------------- */

static vm_block_timer_data_t s_timer;

static void prog_timer(vmh_prog_t* p, vm_timer_mode_e mode, uint32_t pt_ms, uint16_t* en, uint16_t* q, uint16_t* et) {
  vmh_init(p);
  *en = vmh_b(p, false);
  *q = vmh_b(p, false);
  *et = vmh_u32(p, 0);
  vm_block_timer_init_data(&s_timer, mode, pt_ms, false);
  const vmh_blk_t b = {.type = VM_BLK_TIMER,
                       .nout = 1,
                       .out = {*et},
                       .nen = 1,
                       .en = {vmh_pin(p, *en)},
                       .state = &s_timer,
                       .state_len = sizeof s_timer,
                       .has_eno = true,
                       .eno = *q};
  vmh_block(p, &b);
}

void test_timer_on_delay_turns_on_after_its_preset_and_off_with_its_input(void) {
  vmh_prog_t p;
  uint16_t en, q, et;
  prog_timer(&p, VM_TIMER_TON, 30, &en, &q, &et);
  vmh_start_scan(&p);

  TEST_ASSERT_NULL(vmh_write_b(en, true));
  vmh_passes(3);
  TEST_ASSERT_FALSE(vmh_get_b(q));
  TEST_ASSERT_EQUAL_UINT32(20, vmh_get_u32(et, 0));
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(q));
  TEST_ASSERT_EQUAL_UINT32(30, vmh_get_u32(et, 0));

  TEST_ASSERT_NULL(vmh_write_b(en, false));
  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(q));
  TEST_ASSERT_EQUAL_UINT32(0, vmh_get_u32(et, 0));
}

void test_timer_goes_on_counting_when_its_preset_is_changed(void) {
  vmh_prog_t p;
  uint16_t en, q, et;
  prog_timer(&p, VM_TIMER_TON, 60000, &en, &q, &et);
  vmh_start_scan(&p);
  TEST_ASSERT_NULL(vmh_write_b(en, true));
  vmh_passes(3);
  TEST_ASSERT_EQUAL_UINT32(20, vmh_get_u32(et, 0));

  const uint32_t pt = 40;
  TEST_ASSERT_NULL(vmh_patch(0, offsetof(vm_block_timer_data_t, pt), &pt, NULL, sizeof pt));
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(30, vmh_get_u32(et, 0));
  TEST_ASSERT_FALSE(vmh_get_b(q));
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(q));
}

void test_timer_off_delay_holds_on_for_its_preset_after_the_input_falls(void) {
  vmh_prog_t p;
  uint16_t en, q, et;
  prog_timer(&p, VM_TIMER_TOF, 20, &en, &q, &et);
  vmh_start_scan(&p);

  TEST_ASSERT_NULL(vmh_write_b(en, true));
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(q));
  TEST_ASSERT_NULL(vmh_write_b(en, false));
  vmh_passes(2);
  TEST_ASSERT_TRUE(vmh_get_b(q));
  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(q));
}

void test_timer_pulse_runs_its_preset_once_started_whatever_the_input(void) {
  vmh_prog_t p;
  uint16_t en, q, et;
  prog_timer(&p, VM_TIMER_TP, 20, &en, &q, &et);
  vmh_start_scan(&p);

  vmh_pass();
  TEST_ASSERT_NULL(vmh_write_b(en, true));
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(q));
  TEST_ASSERT_NULL(vmh_write_b(en, false));
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(q));
  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(q));
}

/** @brief A timer with its Reset wired, enabled from `en`. */
static void prog_reset_timer(vmh_prog_t* p, vm_timer_mode_e mode, uint16_t* en, uint16_t* reset, uint16_t* q, uint16_t* et) {
  vmh_init(p);
  *en = vmh_b(p, false);
  *reset = vmh_b(p, false);
  *q = vmh_b(p, false);
  *et = vmh_u32(p, 0);
  vm_block_timer_init_data(&s_timer, mode, 30, false);
  const vmh_blk_t b = {.type = VM_BLK_TIMER, .nin = 2, .in = {VM_ID_NONE, vmh_pin(p, *reset)}, .nout = 1, .out = {*et},
                       .nen = 1, .en = {vmh_pin(p, *en)}, .state = &s_timer, .state_len = sizeof s_timer, .has_eno = true, .eno = *q};
  vmh_block(p, &b);
}

void test_timer_reset_makes_an_on_delay_count_anew(void) {
  vmh_prog_t p;
  uint16_t en, reset, q, et;
  prog_reset_timer(&p, VM_TIMER_TON, &en, &reset, &q, &et);
  vmh_start_scan(&p);
  TEST_ASSERT_NULL(vmh_write_b(en, true));
  vmh_passes(4);
  TEST_ASSERT_TRUE(vmh_get_b(q));
  TEST_ASSERT_NULL(vmh_write_b(reset, true));
  vmh_passes(5);
  TEST_ASSERT_FALSE(vmh_get_b(q));
  TEST_ASSERT_EQUAL_UINT32(0, vmh_get_u32(et, 0));
  TEST_ASSERT_NULL(vmh_write_b(reset, false));
  vmh_passes(3);
  TEST_ASSERT_FALSE(vmh_get_b(q));
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(q));
}

void test_timer_reset_ends_a_running_pulse_or_off_delay(void) {
  static const vm_timer_mode_e modes[] = {VM_TIMER_TP, VM_TIMER_TOF};
  for (size_t i = 0; i < ARRAY_LEN(modes); i++) {
    vmh_prog_t p;
    uint16_t en, reset, q, et;
    prog_reset_timer(&p, modes[i], &en, &reset, &q, &et);
    vmh_start_scan(&p);
    vmh_pass();
    TEST_ASSERT_NULL(vmh_write_b(en, true));
    vmh_pass();
    TEST_ASSERT_NULL(vmh_write_b(en, false));
    vmh_pass();
    TEST_ASSERT_TRUE(vmh_get_b(q));
    TEST_ASSERT_NULL(vmh_write_b(reset, true));
    vmh_pass();
    TEST_ASSERT_FALSE(vmh_get_b(q));
    TEST_ASSERT_NULL(vmh_write_b(reset, false));
    vmh_pass();
    TEST_ASSERT_FALSE(vmh_get_b(q));
    vmh_clean();
  }
}

static vm_block_periodic_data_t s_periodic;

static uint16_t prog_periodic(vmh_prog_t* p, uint32_t period_ms) {
  vmh_init(p);
  const uint16_t tick = vmh_b(p, false);
  s_periodic = (vm_block_periodic_data_t){.period = period_ms, .time_base = VM_TIMER_UNIT_MS};
  const vmh_blk_t b = {.type = VM_BLK_PERIODIC,
                       .state = &s_periodic,
                       .state_len = sizeof s_periodic,
                       .has_eno = true,
                       .eno = tick};
  vmh_block(p, &b);
  return tick;
}

void test_periodic_ticks_at_once_then_every_period(void) {
  vmh_prog_t p;
  const uint16_t tick = prog_periodic(&p, 30);
  vmh_start_scan(&p);

  uint32_t ticks = 0;
  bool seen[7];
  for (int i = 0; i < 7; i++) {
    vmh_pass();
    seen[i] = vmh_get_b(tick);
    ticks += seen[i];
  }
  TEST_ASSERT_TRUE(seen[0]);
  TEST_ASSERT_TRUE(seen[3]);
  TEST_ASSERT_TRUE(seen[6]);
  TEST_ASSERT_EQUAL_UINT32(3, ticks);
  TEST_ASSERT_EQUAL_UINT32(0, host_reports_with(ERR_VM_PERIODIC_OVERRUN));
}

void test_periodic_with_a_shorter_period_does_not_wait_for_the_rest_of_the_old_one(void) {
  vmh_prog_t p;
  const uint16_t tick = prog_periodic(&p, 60000);
  vmh_start_scan(&p);
  vmh_passes(2);

  const uint32_t period = 20;
  TEST_ASSERT_NULL(vmh_patch(0, offsetof(vm_block_periodic_data_t, period), &period, NULL, sizeof period));
  vmh_passes(2);
  TEST_ASSERT_FALSE(vmh_get_b(tick));
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(tick));
  vmh_passes(2);
  TEST_ASSERT_TRUE(vmh_get_b(tick));
}

void test_periodic_shorter_than_a_pass_drops_ticks_and_reports_once(void) {
  vmh_prog_t p;
  const uint16_t tick = prog_periodic(&p, 20);
  const vm_wire_speed_t step = {.factor = 1, .step_ms = 50};
  TEST_ASSERT_NULL(vmh_op(VM_OP_SPEED, &step, sizeof step));
  vmh_start_scan(&p);

  vmh_passes(4);
  TEST_ASSERT_TRUE(vmh_get_b(tick));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_with(ERR_VM_PERIODIC_OVERRUN));
}

/* ---- FOR ------------------------------------------------------------------------------------------------------- */

static vm_for_code_t s_for;

static void prog_for(vmh_prog_t* p, float end, uint16_t cap, uint16_t* acc, uint16_t* idx) {
  vmh_init(p);
  *acc = vmh_f(p, 0.0f);
  *idx = vmh_f(p, -1.0f);
  s_for = (vm_for_code_t){.span = {1, 2},
                          .k_start = 0.0f,
                          .k_end = end,
                          .k_step = 1.0f,
                          .max_turns = cap,
                          .op = VM_FOR_OP_ADD,
                          .cmp = VM_FOR_CMP_LT};
  const vmh_blk_t f = {.type = VM_BLK_FOR, .nout = 1, .out = {*idx}, .state = &s_for, .state_len = sizeof s_for};
  vmh_block(p, &f);
  static expr_t inc;
  const vm_expr_k_t one[] = {{.f = 1.0f}};
  const uint8_t code[] = {VM_EXPR_IN, 0, VM_EXPR_K, 0, VM_EXPR_ADD};
  expr(&inc, one, 1, code, sizeof code);
  const uint16_t in[] = {vmh_pin(p, *acc)};
  expr_block(p, VM_BLK_EXPR, &inc, 1, in, *acc, VM_ID_NONE);
}

void test_for_runs_its_span_once_a_turn_inside_the_pass(void) {
  vmh_prog_t p;
  uint16_t acc, idx;
  prog_for(&p, 3.0f, 10, &acc, &idx);
  vmh_start_scan(&p);

  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(3.0f, vmh_get_f(acc, 0));
  TEST_ASSERT_EQUAL_FLOAT(2.0f, vmh_get_f(idx, 0));
  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(6.0f, vmh_get_f(acc, 0));
}

void test_for_over_its_turn_budget_stops_and_reports_once(void) {
  vmh_prog_t p;
  uint16_t acc, idx;
  prog_for(&p, 100.0f, 5, &acc, &idx);
  vmh_start_scan(&p);

  vmh_passes(2);
  TEST_ASSERT_EQUAL_FLOAT(10.0f, vmh_get_f(acc, 0));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_with(ERR_VM_FOR_BAD_LOOP));
}

/* ---- MAP ------------------------------------------------------------------------------------------------------- */

static uint16_t map(vmh_prog_t* p, const vm_block_map_data_t* d, uint16_t x, uint16_t y) {
  const vmh_blk_t b = {
      .type = VM_BLK_MAP, .nin = 1, .in = {vmh_pin(p, x)}, .nout = 1, .out = {y}, .state = d, .state_len = sizeof *d};
  return vmh_block(p, &b);
}

void test_map_scales_along_its_curve_and_clamps_when_asked(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t x = vmh_f(&p, 5.0f), lin = vmh_f(&p, 0.0f), held = vmh_f(&p, 0.0f), sq = vmh_f(&p, 0.0f);
  static const vm_block_map_data_t d_lin = {.in_min = 0, .in_max = 10, .out_min = 0, .out_max = 100};
  static const vm_block_map_data_t d_held = {.in_min = 0, .in_max = 10, .out_min = 0, .out_max = 100, .clamp = 1};
  static const vm_block_map_data_t d_sq = {
      .in_min = 0, .in_max = 10, .out_min = 0, .out_max = 100, .curve = VM_MAP_SQUARE};
  map(&p, &d_lin, x, lin);
  map(&p, &d_held, x, held);
  map(&p, &d_sq, x, sq);
  vmh_start_scan(&p);

  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(50.0f, vmh_get_f(lin, 0));
  TEST_ASSERT_EQUAL_FLOAT(50.0f, vmh_get_f(held, 0));
  TEST_ASSERT_EQUAL_FLOAT(25.0f, vmh_get_f(sq, 0));

  TEST_ASSERT_NULL(vmh_write_f(x, 20.0f));
  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(200.0f, vmh_get_f(lin, 0));
  TEST_ASSERT_EQUAL_FLOAT(100.0f, vmh_get_f(held, 0));
  TEST_ASSERT_EQUAL_FLOAT(100.0f, vmh_get_f(sq, 0));
}

void test_map_with_an_empty_input_range_rejects_the_program(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t x = vmh_f(&p, 0.0f), y = vmh_f(&p, 0.0f);
  static const vm_block_map_data_t d = {.in_min = 1, .in_max = 1, .out_min = 0, .out_max = 1};
  map(&p, &d, x, y);
  TEST_ASSERT_TRUE(vmh_has(vmh_load(&p), ERR_VM_BLK_BAD_SHAPE));
}

/* ---- RAMP, THRESHOLD ------------------------------------------------------------------------------------------- */

typedef struct {
  uint16_t target, en, value, reached, eno;
} ramp_t;

/** A RAMP of `up` and `down` per second onto `value`; a pass is 10 ms. */
static void ramp(vmh_prog_t* p, float up, float down, uint16_t value, ramp_t* r) {
  const vm_block_ramp_data_t d = {.up = up, .down = down};
  *r = (ramp_t){vmh_f(p, 0.0f), vmh_b(p, true), value, vmh_b(p, false), vmh_b(p, false)};
  const vmh_blk_t b = {.type = VM_BLK_RAMP,
                       .nin = 1,
                       .in = {vmh_pin(p, r->target)},
                       .nout = 2,
                       .out = {r->value, r->reached},
                       .nen = 1,
                       .en = {vmh_pin(p, r->en)},
                       .state = &d,
                       .state_len = sizeof d,
                       .has_eno = true,
                       .eno = r->eno};
  vmh_block(p, &b);
}

void test_ramp_rises_and_falls_at_its_two_rates_and_stops_on_the_target(void) {
  vmh_prog_t p;
  vmh_init(&p);
  ramp_t r;
  ramp(&p, 100.0f, 200.0f, vmh_f(&p, 0.0f), &r);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(r.reached));

  TEST_ASSERT_NULL(vmh_write_f(r.target, 2.5f));
  vmh_passes(2);
  TEST_ASSERT_FLOAT_WITHIN(1e-4f, 2.0f, vmh_get_f(r.value, 0));
  TEST_ASSERT_FALSE(vmh_get_b(r.reached));
  TEST_ASSERT_TRUE(vmh_get_b(r.eno));
  vmh_passes(3);
  TEST_ASSERT_EQUAL_FLOAT(2.5f, vmh_get_f(r.value, 0));
  TEST_ASSERT_TRUE(vmh_get_b(r.reached));

  TEST_ASSERT_NULL(vmh_write_f(r.target, -10.0f));
  vmh_pass();
  TEST_ASSERT_FLOAT_WITHIN(1e-4f, 0.5f, vmh_get_f(r.value, 0));
  vmh_pass();
  TEST_ASSERT_FLOAT_WITHIN(1e-4f, -1.5f, vmh_get_f(r.value, 0));
}

void test_ramp_holds_its_value_while_disabled_and_does_not_jump_after(void) {
  vmh_prog_t p;
  vmh_init(&p);
  ramp_t r;
  ramp(&p, 100.0f, 100.0f, vmh_f(&p, 0.0f), &r);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_NULL(vmh_write_f(r.target, 50.0f));
  vmh_passes(3);
  TEST_ASSERT_NULL(vmh_write_b(r.en, false));
  vmh_passes(10);
  TEST_ASSERT_FLOAT_WITHIN(1e-4f, 3.0f, vmh_get_f(r.value, 0));
  TEST_ASSERT_FALSE(vmh_get_b(r.eno));
  TEST_ASSERT_NULL(vmh_write_b(r.en, true));
  vmh_pass();
  TEST_ASSERT_FLOAT_WITHIN(1e-4f, 4.0f, vmh_get_f(r.value, 0));
}

void test_ramp_goes_on_from_what_its_output_holds(void) {
  vmh_prog_t p;
  vmh_init(&p);
  ramp_t r;
  ramp(&p, 100.0f, 100.0f, vmh_f(&p, 20.0f), &r);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_FLOAT_WITHIN(1e-4f, 20.0f, vmh_get_f(r.value, 0));
  vmh_pass();
  TEST_ASSERT_FLOAT_WITHIN(1e-4f, 19.0f, vmh_get_f(r.value, 0));
  TEST_ASSERT_NULL(vmh_write_f(r.value, 5.0f));
  vmh_pass();
  TEST_ASSERT_FLOAT_WITHIN(1e-4f, 4.0f, vmh_get_f(r.value, 0));
}

void test_ramp_slower_than_its_output_can_show_still_arrives(void) {
  vmh_prog_t p;
  vmh_init(&p);
  ramp_t whole, big;
  ramp(&p, 10.0f, 10.0f, vmh_i32(&p, 0), &whole);
  ramp(&p, 1.0f, 1.0f, vmh_f(&p, 1e6f), &big);  // 0.01 a pass is below the precision of 1e6
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_NULL(vmh_write_f(whole.target, 3.0f));
  TEST_ASSERT_NULL(vmh_write_f(big.target, 1e6f + 1.0f));
  vmh_passes(20);
  TEST_ASSERT_EQUAL_INT32(2, vmh_get_i32(whole.value, 0));
  vmh_passes(10);
  TEST_ASSERT_EQUAL_INT32(3, vmh_get_i32(whole.value, 0));
  vmh_passes(80);
  TEST_ASSERT_EQUAL_FLOAT(1e6f + 1.0f, vmh_get_f(big.value, 0));
}

void test_ramp_with_a_rate_of_0_or_a_target_that_is_no_number_stays(void) {
  vmh_prog_t p;
  vmh_init(&p);
  ramp_t r;
  ramp(&p, 0.0f, 100.0f, vmh_f(&p, 5.0f), &r);
  vmh_start_scan(&p);
  TEST_ASSERT_NULL(vmh_write_f(r.target, 50.0f));
  vmh_passes(5);
  TEST_ASSERT_EQUAL_FLOAT(5.0f, vmh_get_f(r.value, 0));
  TEST_ASSERT_NULL(vmh_write_f(r.target, NAN));
  vmh_passes(5);
  TEST_ASSERT_EQUAL_FLOAT(5.0f, vmh_get_f(r.value, 0));
  TEST_ASSERT_FALSE(vmh_get_b(r.eno));
  TEST_ASSERT_NULL(vmh_write_f(r.target, 0.0f));
  vmh_pass();
  TEST_ASSERT_FLOAT_WITHIN(1e-4f, 4.0f, vmh_get_f(r.value, 0));
}

typedef struct {
  uint16_t signal, en, on;
} threshold_t;

static void threshold(vmh_prog_t* p, float on_at, float off_at, float signal, threshold_t* t) {
  const vm_block_threshold_data_t d = {.on_at = on_at, .off_at = off_at};
  *t = (threshold_t){vmh_f(p, signal), vmh_b(p, true), vmh_b(p, false)};
  const vmh_blk_t b = {.type = VM_BLK_THRESHOLD,
                       .nin = 1,
                       .in = {vmh_pin(p, t->signal)},
                       .nen = 1,
                       .en = {vmh_pin(p, t->en)},
                       .state = &d,
                       .state_len = sizeof d,
                       .has_eno = true,
                       .eno = t->on};
  vmh_block(p, &b);
}

void test_threshold_holds_its_level_between_its_two_values_in_both_directions(void) {
  static const struct {
    float on_at, off_at;
    struct {
      float signal;
      bool on;
    } at[7];
  } k[] = {
      {30.0f, 25.0f, {{27, false}, {29.9f, false}, {30, true}, {27, true}, {25, true}, {24.9f, false}, {27, false}}},
      {3.3f, 3.6f, {{3.5f, false}, {3.4f, false}, {3.3f, true}, {3.5f, true}, {3.6f, true}, {3.7f, false}, {3.5f, false}}},
      {10.0f, 10.0f, {{9, false}, {10, true}, {11, true}, {10, true}, {9, false}, {9, false}, {10, true}}},
  };
  for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) {
    vmh_prog_t p;
    vmh_init(&p);
    threshold_t t;
    threshold(&p, k[i].on_at, k[i].off_at, k[i].at[0].signal, &t);
    vmh_start_scan(&p);
    for (size_t n = 0; n < 7; n++) {
      TEST_ASSERT_NULL(vmh_write_f(t.signal, k[i].at[n].signal));
      vmh_pass();
      TEST_ASSERT_EQUAL(k[i].at[n].on, vmh_get_b(t.on));
    }
    vmh_clean();
  }
}

void test_threshold_is_off_and_starts_anew_when_disabled_or_without_a_number(void) {
  vmh_prog_t p;
  vmh_init(&p);
  threshold_t t;
  threshold(&p, 30.0f, 25.0f, 31.0f, &t);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(t.on));
  TEST_ASSERT_NULL(vmh_write_b(t.en, false));
  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(t.on));
  TEST_ASSERT_NULL(vmh_write_b(t.en, true));
  TEST_ASSERT_NULL(vmh_write_f(t.signal, 27.0f));
  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(t.on));

  TEST_ASSERT_NULL(vmh_write_f(t.signal, 31.0f));
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(t.on));
  TEST_ASSERT_NULL(vmh_write_f(t.signal, NAN));
  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(t.on));
}

void test_ramp_and_threshold_with_a_constant_that_is_not_finite_reject_the_program(void) {
  vmh_prog_t p;
  vmh_init(&p);
  ramp_t r;
  ramp(&p, INFINITY, 1.0f, vmh_f(&p, 0.0f), &r);
  TEST_ASSERT_TRUE(vmh_has(vmh_load(&p), ERR_VM_BLK_BAD_SHAPE));
  vmh_clean();
  vmh_init(&p);
  threshold_t t;
  threshold(&p, NAN, 1.0f, 0.0f, &t);
  TEST_ASSERT_TRUE(vmh_has(vmh_load(&p), ERR_VM_BLK_BAD_SHAPE));
}

/* ---- RANDOM ---------------------------------------------------------------------------------------------------- */

static uint16_t random_block(vmh_prog_t* p, const vm_block_random_data_t* d, uint16_t y) {
  const vmh_blk_t b = {.type = VM_BLK_RANDOM, .nout = 1, .out = {y}, .state = d, .state_len = sizeof *d};
  return vmh_block(p, &b);
}

void test_random_spreads_the_generator_word_over_its_range(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t num = vmh_f(&p, 0.0f), die = vmh_f(&p, 0.0f);
  static const vm_block_random_data_t d_num = {.min = -1.0f, .max = 1.0f};
  static const vm_block_random_data_t d_die = {.min = 0.5f, .max = 6.0f, .whole = 1};
  random_block(&p, &d_num, num);
  random_block(&p, &d_die, die);
  vmh_start_scan(&p);

  host_random_push(0);
  host_random_push(0);
  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(-1.0f, vmh_get_f(num, 0));
  TEST_ASSERT_EQUAL_FLOAT(1.0f, vmh_get_f(die, 0));

  host_random_push(0x80000000u);
  host_random_push(0x80000000u);
  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(0.0f, vmh_get_f(num, 0));
  TEST_ASSERT_EQUAL_FLOAT(3.0f, vmh_get_f(die, 0));

  host_random_push(0xFFFFFFFFu);
  host_random_push(0xFFFFFFFFu);
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_f(num, 0) < 1.0f);
  TEST_ASSERT_EQUAL_FLOAT(4.0f, vmh_get_f(die, 0));

  host_random_push(5);
  host_random_push(5);
  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(6.0f, vmh_get_f(die, 0));
}

void test_random_once_draws_on_each_rising_enable_only(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t en = vmh_b(&p, false), y = vmh_f(&p, -1.0f), done = vmh_b(&p, false);
  static const vm_block_random_data_t d = {.min = 0.0f, .max = 9.0f, .whole = 1, .once = 1};
  const vmh_blk_t b = {.type = VM_BLK_RANDOM, .nout = 1, .out = {y}, .nen = 1, .en = {vmh_pin(&p, en)},
                       .state = &d, .state_len = sizeof d, .has_eno = true, .eno = done};
  vmh_block(&p, &b);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_EQUAL_FLOAT(-1.0f, vmh_get_f(y, 0));
  for (uint32_t n = 3; n <= 4; n++) {
    host_random_push(n);
    TEST_ASSERT_NULL(vmh_write_b(en, true));
    vmh_pass();
    TEST_ASSERT_EQUAL_FLOAT((float)n, vmh_get_f(y, 0));
    TEST_ASSERT_TRUE(vmh_get_b(done));
    host_random_push(8);
    vmh_pass();
    TEST_ASSERT_EQUAL_FLOAT((float)n, vmh_get_f(y, 0));
    TEST_ASSERT_FALSE(vmh_get_b(done));
    (void)esp_random(); /* takes the word the block left */
    TEST_ASSERT_NULL(vmh_write_b(en, false));
    vmh_pass();
  }
}

void test_random_with_no_value_in_its_range_rejects_the_program(void) {
  static const vm_block_random_data_t bad[] = {
      {.min = 2.0f, .max = 1.0f},
      {.min = 0.2f, .max = 0.8f, .whole = 1},
      {.min = 0.0f, .max = 1e9f, .whole = 1},
  };
  for (size_t i = 0; i < ARRAY_LEN(bad); i++) {
    vmh_prog_t p;
    vmh_init(&p);
    random_block(&p, &bad[i], vmh_f(&p, 0.0f));
    TEST_ASSERT_TRUE(vmh_has(vmh_load(&p), ERR_VM_BLK_BAD_SHAPE));
    vmh_clean();
  }
}

/* ---- CLOCK ----------------------------------------------------------------------------------------------------- */

static uint16_t clock_block(vmh_prog_t* p, const vm_block_clock_data_t* d, uint16_t time, uint16_t uptime,
                            uint16_t eno) {
  const vmh_blk_t b = {.type = VM_BLK_CLOCK,
                       .nout = 2,
                       .out = {time, uptime},
                       .state = d,
                       .state_len = sizeof *d,
                       .has_eno = eno != VM_ID_NONE,
                       .eno = eno};
  return vmh_block(p, &b);
}

void test_clock_gives_the_zoned_time_once_set_and_the_uptime_in_its_unit(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t time = vmh_i32(&p, -1), uptime = vmh_i32(&p, -1), set = vmh_b(&p, true);
  static const vm_block_clock_data_t d = {.offset_min = 120, .unit = VM_TIMER_UNIT_MIN};
  clock_block(&p, &d, time, uptime, set);
  vmh_start_scan(&p);

  host_ms(150000u);
  vmh_pass();
  const int32_t want_min = (int32_t)(board_time_uptime_ms() / 60000u);
  TEST_ASSERT_EQUAL_INT32(0, vmh_get_i32(time, 0));
  TEST_ASSERT_EQUAL_INT32(want_min, vmh_get_i32(uptime, 0));
  TEST_ASSERT_FALSE(vmh_get_b(set));

  TEST_ASSERT_TRUE(board_time_set(1700000000500ull));
  vmh_pass();
  TEST_ASSERT_EQUAL_INT32(1700000000 + 7200, vmh_get_i32(time, 0));
  TEST_ASSERT_TRUE(vmh_get_b(set));
}

void test_clock_gives_the_hour_minute_and_weekday_of_its_time_zone(void) {
  vmh_prog_t p;
  vmh_init(&p);
  uint16_t out[VM_OUT_CLOCK_CNT];
  for (size_t i = 0; i < ARRAY_LEN(out); i++) {
    out[i] = vmh_i32(&p, -1);
  }
  static const vm_block_clock_data_t d = {.offset_min = 120};
  vmh_blk_t b = {.type = VM_BLK_CLOCK, .nout = VM_OUT_CLOCK_CNT, .state = &d, .state_len = sizeof d};
  memcpy(b.out, out, sizeof out);
  vmh_block(&p, &b);
  vmh_start_scan(&p);
  const struct {
    uint64_t unix_s;
    int32_t hour, minute, weekday;
  } want[] = {{1700000000u, 0, 13, 3}, /* Tuesday 22:13 UTC is Wednesday here */
              {1700344800u, 0, 0, 7},  /* Sunday 19 November 2023, midnight */
              {1700431199u, 23, 59, 7}};
  for (size_t i = 0; i < ARRAY_LEN(want); i++) {
    TEST_ASSERT_TRUE(board_time_set(want[i].unix_s * 1000u));
    vmh_pass();
    TEST_ASSERT_EQUAL_INT32(want[i].hour, vmh_get_i32(out[VM_OUT_CLOCK_HOUR], 0));
    TEST_ASSERT_EQUAL_INT32(want[i].minute, vmh_get_i32(out[VM_OUT_CLOCK_MINUTE], 0));
    TEST_ASSERT_EQUAL_INT32(want[i].weekday, vmh_get_i32(out[VM_OUT_CLOCK_WEEKDAY], 0));
  }
}

void test_clock_with_no_time_zone_or_unit_rejects_the_program(void) {
  static const vm_block_clock_data_t bad[] = {
      {.offset_min = 841},
      {.offset_min = -721},
      {.unit = VM_TIMER_UNIT_CNT},
  };
  for (size_t i = 0; i < ARRAY_LEN(bad); i++) {
    vmh_prog_t p;
    vmh_init(&p);
    clock_block(&p, &bad[i], vmh_i32(&p, 0), vmh_i32(&p, 0), VM_ID_NONE);
    TEST_ASSERT_TRUE(vmh_has(vmh_load(&p), ERR_VM_BLK_BAD_SHAPE));
    vmh_clean();
  }
}

/* ---- ACTION, SHOW_SCREEN, ON_EVENT ----------------------------------------------------------------------------- */

void test_action_runs_its_record_once_per_rising_enable(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t en = vmh_b(&p, false);
  static const vm_block_action_data_t d = {.action_id = 77};
  const vmh_blk_t b = {
      .type = VM_BLK_ACTION, .nen = 1, .en = {vmh_pin(&p, en)}, .state = &d, .state_len = sizeof d};
  vmh_block(&p, &b);
  vmh_start_scan(&p);

  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(0, s_actions);
  TEST_ASSERT_NULL(vmh_write_b(en, true));
  vmh_passes(3);
  TEST_ASSERT_EQUAL_UINT32(1, s_actions);
  TEST_ASSERT_EQUAL_UINT32(77, s_action);
  TEST_ASSERT_NULL(vmh_write_b(en, false));
  vmh_pass();
  TEST_ASSERT_NULL(vmh_write_b(en, true));
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(2, s_actions);
}

void test_action_with_no_enable_runs_once_at_the_start(void) {
  vmh_prog_t p;
  vmh_init(&p);
  static const vm_block_action_data_t d = {.action_id = 5};
  const vmh_blk_t b = {.type = VM_BLK_ACTION, .state = &d, .state_len = sizeof d};
  vmh_block(&p, &b);
  vmh_start_scan(&p);
  vmh_passes(3);
  TEST_ASSERT_EQUAL_UINT32(1, s_actions);
  TEST_ASSERT_EQUAL_UINT32(5, s_action);
}

void test_action_with_no_record_rejects_the_program(void) {
  vmh_prog_t p;
  vmh_init(&p);
  static const vm_block_action_data_t d = {.action_id = 0};
  const vmh_blk_t b = {.type = VM_BLK_ACTION, .state = &d, .state_len = sizeof d};
  vmh_block(&p, &b);
  TEST_ASSERT_TRUE(vmh_has(vmh_load(&p), ERR_VM_BLK_BAD_SHAPE));
}

void test_show_screen_shows_its_screen_once_per_rising_enable(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t en = vmh_b(&p, false);
  static const vm_block_show_screen_data_t d = {.id = 3};
  const vmh_blk_t b = {
      .type = VM_BLK_SHOW_SCREEN, .nen = 1, .en = {vmh_pin(&p, en)}, .state = &d, .state_len = sizeof d};
  vmh_block(&p, &b);
  vmh_start_scan(&p);

  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(0, s_shows);
  TEST_ASSERT_NULL(vmh_write_b(en, true));
  vmh_passes(3);
  TEST_ASSERT_EQUAL_UINT32(1, s_shows);
  TEST_ASSERT_EQUAL_UINT8(3, s_screen);
  TEST_ASSERT_NULL(vmh_write_b(en, false));
  vmh_pass();
  TEST_ASSERT_NULL(vmh_write_b(en, true));
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(2, s_shows);
}

/** A block that keeps element 9 shown or hidden while `en` is on. */
static uint16_t element_block(vmh_prog_t* p, vm_show_mode_e mode, uint16_t en) {
  const vm_block_show_screen_data_t d = {.id = 9, .mode = (uint8_t)mode};
  const uint16_t eno = vmh_b(p, false);
  const vmh_blk_t b = {.type = VM_BLK_SHOW_SCREEN,
                       .nen = 1,
                       .en = {vmh_pin(p, en)},
                       .state = &d,
                       .state_len = sizeof d,
                       .has_eno = true,
                       .eno = eno};
  vmh_block(p, &b);
  return eno;
}

void test_show_keeps_an_element_shown_or_hidden_while_enabled(void) {
  static const vm_show_mode_e modes[] = {VM_SHOW_WHILE_ON, VM_HIDE_WHILE_ON};
  for (size_t i = 0; i < sizeof modes / sizeof modes[0]; i++) {
    const bool shown_on = modes[i] == VM_SHOW_WHILE_ON;
    s_visible_sets = 0;
    vmh_prog_t p;
    vmh_init(&p);
    const uint16_t en = vmh_b(&p, false);
    const uint16_t eno = element_block(&p, modes[i], en);
    vmh_start_scan(&p);

    vmh_pass();
    TEST_ASSERT_EQUAL_UINT8(9, s_element);
    TEST_ASSERT_EQUAL(!shown_on, s_visible);
    TEST_ASSERT_TRUE(vmh_get_b(eno));
    vmh_passes(2);
    TEST_ASSERT_EQUAL_UINT32(1, s_visible_sets);
    TEST_ASSERT_FALSE(vmh_get_b(eno));

    TEST_ASSERT_NULL(vmh_write_b(en, true));
    vmh_passes(2);
    TEST_ASSERT_EQUAL_UINT32(2, s_visible_sets);
    TEST_ASSERT_EQUAL(shown_on, s_visible);
    TEST_ASSERT_EQUAL_UINT32(0, s_shows);
    vmh_clean();
  }
}

void test_show_says_an_elements_state_again_when_the_queue_was_full_and_at_a_new_start(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t en = vmh_b(&p, true);
  const uint16_t eno = element_block(&p, VM_SHOW_WHILE_ON, en);
  s_router_full = true;
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(eno));
  s_router_full = false;
  vmh_passes(2);
  TEST_ASSERT_EQUAL_UINT32(1, s_visible_sets);
  TEST_ASSERT_TRUE(s_visible);

  vm_exec_request_stop();
  host_ms(50);
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_SCAN_MODE));
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(2, s_visible_sets);
}

void test_show_with_no_id_or_an_unknown_mode_rejects_the_program(void) {
  static const vm_block_show_screen_data_t bad[] = {{.id = 0}, {.id = 3, .mode = VM_HIDE_WHILE_ON + 1}};
  for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
    vmh_prog_t p;
    vmh_init(&p);
    const vmh_blk_t b = {.type = VM_BLK_SHOW_SCREEN, .state = &bad[i], .state_len = sizeof bad[i]};
    vmh_block(&p, &b);
    TEST_ASSERT_TRUE(vmh_has(vmh_load(&p), ERR_VM_BLK_BAD_SHAPE));
    vmh_clean();
  }
}

#define T_EV_MODULE 0x7Eu

static void publish(uint8_t code, uint16_t source, int32_t value) {
  const sys_event_key_t key = {.tag = EVT_TAG(T_EV_MODULE, code), .source = source, .channel = 1};
  TEST_ASSERT_NULL(sys_event_publish(key, 0, &value, sizeof value));
}

void test_on_event_pulses_on_the_pass_of_a_matching_event_with_its_value(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t value = vmh_i32(&p, 0), eno = vmh_b(&p, false);
  static const vm_block_on_event_data_t filter = {
      .tag = EVT_TAG(T_EV_MODULE, 3), .source = SYS_EVENT_ANY_SOURCE, .channel = SYS_EVENT_ANY_CHANNEL};
  const vmh_blk_t b = {.type = VM_BLK_ON_EVENT,
                       .nout = 1,
                       .out = {value},
                       .state = &filter,
                       .state_len = sizeof filter,
                       .has_eno = true,
                       .eno = eno};
  vmh_block(&p, &b);
  vmh_start_scan(&p);

  publish(4, 9, 11);
  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(eno));

  publish(3, 9, 22);
  publish(3, 8, 33);
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(eno));
  TEST_ASSERT_EQUAL_INT32(33, vmh_get_i32(value, 0));

  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(eno));
  TEST_ASSERT_EQUAL_INT32(33, vmh_get_i32(value, 0));
}

/* ---- MQTT_SEND, MQTT_RECV ---- */

void test_mqtt_send_publishes_on_rising_edge_and_ignores_offline(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t en = vmh_b(&p, false), val = vmh_f(&p, 23.5f), eno = vmh_b(&p, false);
  static const vm_message_send_data_t cfg = {.channel = 0x10u};
  const vmh_blk_t b = {.type = VM_BLK_MQTT_SEND, .nin = 1, .in = {vmh_pin(&p, val)}, .nen = 1, .en = {vmh_pin(&p, en)},
                       .state = &cfg, .state_len = sizeof(cfg), .has_eno = true, .eno = eno};
  vmh_block(&p, &b);
  vmh_start_scan(&p);

  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(0, s_mqtt_tx_count);
  TEST_ASSERT_FALSE(vmh_get_b(eno));

  TEST_ASSERT_NULL(vmh_write_b(en, true));
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(1, s_mqtt_tx_count);
  TEST_ASSERT_EQUAL_UINT8(0x10u, s_mqtt_tx_channel);
  TEST_ASSERT_EQUAL_STRING("23.5", s_mqtt_tx_buf);
  TEST_ASSERT_TRUE(vmh_get_b(eno));

  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(1, s_mqtt_tx_count);
  TEST_ASSERT_FALSE(vmh_get_b(eno));

  s_mqtt_offline = true;
  TEST_ASSERT_NULL(vmh_write_b(en, false));
  vmh_pass();
  TEST_ASSERT_NULL(vmh_write_b(en, true));
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(1, s_mqtt_tx_count);
  TEST_ASSERT_FALSE(vmh_get_b(eno));
}

void test_mqtt_send_with_no_channel_rejects_the_program(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t val = vmh_i32(&p, 1);
  static const vm_message_send_data_t cfg = {.channel = 0u};
  const vmh_blk_t b = {.type = VM_BLK_MQTT_SEND, .nin = 1, .in = {vmh_pin(&p, val)},
                       .state = &cfg, .state_len = sizeof(cfg)};
  vmh_block(&p, &b);
  TEST_ASSERT_TRUE(vmh_has(vmh_load(&p), ERR_VM_BLK_BAD_SHAPE));
}

/* ---- a send on a change ---- */

static const vm_message_send_data_t k_each_change = {.channel = 0x10u, .mode = VM_SEND_ON_CHANGE};

/** @brief A SEND of `type` with the value on `acc`; its enable is `en`, or none (VM_ID_NONE). */
static void send_block(vmh_prog_t* p, uint8_t type, uint16_t acc, uint16_t en, uint16_t eno, const vm_message_send_data_t* cfg) {
  vmh_blk_t b = {.type = type, .nin = 1, .in = {acc}, .on_error = VM_BLK_ERR_CONTINUE,
                 .state = cfg, .state_len = sizeof(*cfg), .has_eno = true, .eno = eno};
  if (en != VM_ID_NONE) {
    b.nen = 1;
    b.en[0] = vmh_pin(p, en);
  }
  vmh_block(p, &b);
}

void test_mqtt_send_on_a_channel_the_board_lacks_is_an_error_of_the_block(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t val = vmh_i32(&p, 1), eno = vmh_b(&p, false);
  static const vm_message_send_data_t cfg = {.channel = 0x10u};
  s_mqtt_no_channel = true;
  send_block(&p, VM_BLK_MQTT_SEND, vmh_pin(&p, val), VM_ID_NONE, eno, &cfg);
  vmh_start_scan(&p);

  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(eno));
  TEST_ASSERT_EQUAL_UINT32(0, s_mqtt_tx_count);
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_with(ERR_MQTT_NO_CHANNEL));
}

/** @brief One pass sent `text` and pulsed ENO; the message before it was number `n - 1`. */
static void pass_sends(uint32_t n, const char* text, uint16_t eno) {
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(n, s_mqtt_tx_count);
  TEST_ASSERT_EQUAL_STRING(text, s_mqtt_tx_buf);
  TEST_ASSERT_TRUE(vmh_get_b(eno));
}

/** @brief A pass that sends nothing: `n` messages went so far. */
static void pass_is_quiet(uint32_t n, uint16_t eno) {
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(n, s_mqtt_tx_count);
  TEST_ASSERT_FALSE(vmh_get_b(eno));
}

void test_send_on_change_sends_at_once_and_then_each_new_value(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t val = vmh_f(&p, 1.5f), eno = vmh_b(&p, false);
  send_block(&p, VM_BLK_MQTT_SEND, vmh_pin(&p, val), VM_ID_NONE, eno, &k_each_change);
  vmh_start_scan(&p);
  pass_sends(1, "1.5", eno);
  pass_is_quiet(1, eno);
  TEST_ASSERT_NULL(vmh_write_f(val, 1.5f)); /* the same value again */
  pass_is_quiet(1, eno);
  TEST_ASSERT_NULL(vmh_write_f(val, 2.0f));
  pass_sends(2, "2", eno);
  TEST_ASSERT_NULL(vmh_write_f(val, 9.0f)); /* there and back between two passes */
  TEST_ASSERT_NULL(vmh_write_f(val, 2.0f));
  pass_is_quiet(2, eno);
}

void test_send_writes_a_boolean_as_json_does(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t val = vmh_b(&p, true), eno = vmh_b(&p, false);
  send_block(&p, VM_BLK_MQTT_SEND, vmh_pin(&p, val), VM_ID_NONE, eno, &k_each_change);
  vmh_start_scan(&p);
  pass_sends(1, "true", eno);
  TEST_ASSERT_NULL(vmh_write_b(val, false));
  pass_sends(2, "false", eno);
}

void test_send_on_change_sends_nothing_while_disabled_and_the_value_when_enabled_again(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t en = vmh_b(&p, false), val = vmh_f(&p, 1.0f), eno = vmh_b(&p, false);
  send_block(&p, VM_BLK_MQTT_SEND, vmh_pin(&p, val), en, eno, &k_each_change);
  vmh_start_scan(&p);
  pass_is_quiet(0, eno);
  TEST_ASSERT_NULL(vmh_write_b(en, true));
  pass_sends(1, "1", eno);
  TEST_ASSERT_NULL(vmh_write_b(en, false));
  TEST_ASSERT_NULL(vmh_write_f(val, 2.0f));
  pass_is_quiet(1, eno);
  TEST_ASSERT_NULL(vmh_write_f(val, 1.0f));
  TEST_ASSERT_NULL(vmh_write_b(en, true));
  pass_sends(2, "1", eno); /* the one sent last, but the enable turned on */
}

void test_send_on_change_sends_the_newest_value_once_its_gap_is_over(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t val = vmh_f(&p, 0.0f), eno = vmh_b(&p, false);
  static const vm_message_send_data_t cfg = {.channel = 0x10u, .mode = VM_SEND_ON_CHANGE, .gap_ms = 50};
  send_block(&p, VM_BLK_MQTT_SEND, vmh_pin(&p, val), VM_ID_NONE, eno, &cfg);
  vmh_start_scan(&p);
  pass_sends(1, "0", eno);
  for (uint32_t i = 1; i <= 4; i++) { /* a pass is 10 ms */
    TEST_ASSERT_NULL(vmh_write_f(val, (float)i));
    pass_is_quiet(1, eno);
  }
  pass_sends(2, "4", eno);
  vmh_passes(10);
  TEST_ASSERT_NULL(vmh_write_f(val, 7.0f)); /* the gap is long over: at once */
  pass_sends(3, "7", eno);
}

void test_send_on_change_sees_a_value_inside_a_folder(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t root = vmh_obj(&p, VM_OBJ_PTR, 2, VM_OBJ_F_MUTABLE, "root");
  const uint16_t motor = vmh_obj(&p, VM_OBJ_PTR, 1, VM_OBJ_F_MUTABLE, "motor");
  const uint16_t speed = vmh_obj(&p, VM_OBJ_I32, 1, VM_OBJ_F_MUTABLE, "speed");
  const uint16_t ok = vmh_obj(&p, VM_OBJ_B, 1, VM_OBJ_F_MUTABLE, "ok");
  const uint16_t in_root[2] = {motor, ok}, in_motor[1] = {speed};
  vmh_data(&p, root, 0, in_root, sizeof in_root);
  vmh_data(&p, motor, 0, in_motor, sizeof in_motor);
  const uint16_t eno = vmh_b(&p, false), eno_slot = vmh_b(&p, false);
  static const vm_message_send_data_t slot_cfg = {.channel = 0x10u, .mode = VM_SEND_ON_CHANGE};
  send_block(&p, VM_BLK_MQTT_SEND, vmh_pin(&p, root), VM_ID_NONE, eno, &k_each_change);
  send_block(&p, VM_BLK_BLE_SEND, vmh_at(&p, root, 0), VM_ID_NONE, eno_slot, &slot_cfg);
  vmh_start_scan(&p);
  pass_sends(1, "{\"motor\":{\"speed\":0},\"ok\":false}", eno);
  TEST_ASSERT_EQUAL_UINT32(1, s_ble_sends);
  pass_is_quiet(1, eno);

  const int32_t v = 80;
  TEST_ASSERT_NULL(vmh_write(speed, 0, &v, sizeof v));
  pass_sends(2, "{\"motor\":{\"speed\":80},\"ok\":false}", eno);
  TEST_ASSERT_TRUE(vmh_get_b(eno_slot));
  TEST_ASSERT_EQUAL_STRING("{\"speed\":80}", s_ble_tx);

  TEST_ASSERT_NULL(vmh_write_b(ok, true)); /* beside the folder the other block sends */
  pass_sends(3, "{\"motor\":{\"speed\":80},\"ok\":true}", eno);
  TEST_ASSERT_EQUAL_UINT32(2, s_ble_sends);
}

void test_send_on_change_follows_an_index_to_another_element(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t list = vmh_obj(&p, VM_OBJ_I32, 3, VM_OBJ_F_MUTABLE, NULL), at = vmh_u32(&p, 0), eno = vmh_b(&p, false);
  const int32_t items[3] = {5, 6, 5};
  vmh_data(&p, list, 0, items, sizeof items);
  const vm_wire_idx_ref_t step = {.kind = VM_IDX_REF, .acc_id = vmh_pin(&p, at)};
  send_block(&p, VM_BLK_MQTT_SEND, vmh_acc(&p, list, 1, &step, sizeof step), VM_ID_NONE, eno, &k_each_change);
  vmh_start_scan(&p);
  pass_sends(1, "5", eno);
  TEST_ASSERT_NULL(vmh_write_u32(at, 1));
  pass_sends(2, "6", eno);
  const int32_t other = 9;
  TEST_ASSERT_NULL(vmh_write(list, 0, &other, sizeof other)); /* another element of the same array */
  pass_is_quiet(2, eno);
  TEST_ASSERT_NULL(vmh_write_u32(at, 2));
  pass_sends(3, "5", eno);
}

void test_send_on_change_that_cannot_go_now_goes_later_with_the_newest_value(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t val = vmh_f(&p, 1.0f), eno = vmh_b(&p, false);
  static const vm_message_send_data_t cfg = {.channel = 0x10u, .mode = VM_SEND_ON_CHANGE, .gap_ms = 30};
  send_block(&p, VM_BLK_MQTT_SEND, vmh_pin(&p, val), VM_ID_NONE, eno, &cfg);
  vmh_start_scan(&p);
  s_mqtt_offline = true;
  pass_is_quiet(0, eno);
  vmh_passes(5);
  s_mqtt_offline = false;
  vmh_passes(3);
  TEST_ASSERT_EQUAL_UINT32(1, s_mqtt_tx_count); /* the first one, still due */
  TEST_ASSERT_EQUAL_STRING("1", s_mqtt_tx_buf);

  s_mqtt_offline = true;
  TEST_ASSERT_NULL(vmh_write_f(val, 2.0f));
  vmh_passes(5);
  TEST_ASSERT_NULL(vmh_write_f(val, 3.0f));
  vmh_passes(5);
  s_mqtt_offline = false;
  vmh_passes(3);
  TEST_ASSERT_EQUAL_UINT32(2, s_mqtt_tx_count);
  TEST_ASSERT_EQUAL_STRING("3", s_mqtt_tx_buf);
  vmh_passes(5);
  TEST_ASSERT_EQUAL_UINT32(2, s_mqtt_tx_count);
}

void test_send_on_change_starts_again_with_the_program(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t val = vmh_f(&p, 1.0f), eno = vmh_b(&p, false);
  send_block(&p, VM_BLK_MQTT_SEND, vmh_pin(&p, val), VM_ID_NONE, eno, &k_each_change);
  vmh_start_scan(&p);
  pass_sends(1, "1", eno);
  pass_is_quiet(1, eno);
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_RESET_TO_START));
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_SCAN_MODE));
  host_ms(VMH_NOTICE_MS);
  pass_sends(2, "1", eno);
}

void test_send_with_an_unknown_mode_rejects_the_program(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t val = vmh_f(&p, 1.0f), eno = vmh_b(&p, false);
  static const vm_message_send_data_t cfg = {.channel = 0x10u, .mode = VM_SEND_ON_CHANGE + 1};
  send_block(&p, VM_BLK_MQTT_SEND, vmh_pin(&p, val), VM_ID_NONE, eno, &cfg);
  TEST_ASSERT_TRUE(vmh_has(vmh_load(&p), ERR_VM_BLK_BAD_SHAPE));
}

void test_mqtt_recv_pulses_and_parses_numbers_and_keywords(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t out = vmh_f(&p, 0.0f), eno = vmh_b(&p, false);
  static const vm_message_recv_data_t cfg = {.channel = 0x11u};
  const vmh_blk_t b = {.type = VM_BLK_MQTT_RECV, .nout = 1, .out = {out},
                       .state = &cfg, .state_len = sizeof(cfg), .has_eno = true, .eno = eno};
  vmh_block(&p, &b);
  vmh_start_scan(&p);

  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(eno));

  mqtt_inject_rx(0x11u, "42.25");
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(eno));
  TEST_ASSERT_EQUAL_FLOAT(42.25f, vmh_get_f(out, 0));

  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(eno));
  TEST_ASSERT_EQUAL_FLOAT(42.25f, vmh_get_f(out, 0));

  mqtt_inject_rx(0x11u, "true");
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(eno));
  TEST_ASSERT_EQUAL_FLOAT(1.0f, vmh_get_f(out, 0));
}

void test_mqtt_recv_keeps_an_integer_exact(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t out = vmh_i32(&p, 0), eno = vmh_b(&p, false);
  static const vm_message_recv_data_t cfg = {.channel = 0x11u};
  const vmh_blk_t b = {.type = VM_BLK_MQTT_RECV, .nout = 1, .out = {out},
                       .state = &cfg, .state_len = sizeof(cfg), .has_eno = true, .eno = eno};
  vmh_block(&p, &b);
  vmh_start_scan(&p);
  mqtt_inject_rx(0x11u, "123456789");
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(eno));
  TEST_ASSERT_EQUAL_INT32(123456789, vmh_get_i32(out, 0));
  mqtt_inject_rx(0x11u, " -2147483648 ");
  vmh_pass();
  TEST_ASSERT_EQUAL_INT32(INT32_MIN, vmh_get_i32(out, 0));
}

void test_mqtt_recv_text_that_is_no_number_does_not_pulse(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t out = vmh_f(&p, 7.0f), eno = vmh_b(&p, false);
  static const vm_message_recv_data_t cfg = {.channel = 0x11u};
  const vmh_blk_t b = {.type = VM_BLK_MQTT_RECV, .nout = 1, .out = {out},
                       .state = &cfg, .state_len = sizeof(cfg), .has_eno = true, .eno = eno};
  vmh_block(&p, &b);
  vmh_start_scan(&p);
  static const char* const k_text[] = {"offline", "12abc", ""};
  for (uint32_t i = 0; i < 3; i++) {
    mqtt_inject_rx(0x11u, k_text[i]);
    vmh_pass();
    TEST_ASSERT_FALSE(vmh_get_b(eno));
    TEST_ASSERT_EQUAL_FLOAT(7.0f, vmh_get_f(out, 0));
  }
}

void test_mqtt_json_folder_send_and_recv_pointer_roundtrip(void) {
  vmh_prog_t p;
  vmh_init(&p);

  const uint16_t temp = vmh_obj(&p, VM_OBJ_F, 1, VM_OBJ_F_MUTABLE, "temp");
  const float tv = 23.5f;
  vmh_data(&p, temp, 0, &tv, sizeof(tv));
  const uint16_t ok = vmh_obj(&p, VM_OBJ_B, 1, VM_OBJ_F_MUTABLE, "ok");
  const uint8_t ov = 1u;
  vmh_data(&p, ok, 0, &ov, sizeof(ov));
  const uint16_t folder = vmh_obj(&p, VM_OBJ_PTR, 2, VM_OBJ_F_MUTABLE, "telemetry");
  const uint16_t kids[2] = {temp, ok};
  vmh_data(&p, folder, 0, kids, sizeof(kids));

  const uint16_t rx_ptr = vmh_obj(&p, VM_OBJ_PTR, 1, VM_OBJ_F_MUTABLE, "rx");
  const uint16_t send_eno = vmh_b(&p, false);
  const uint16_t recv_eno = vmh_b(&p, false);
  const uint16_t echo_en = vmh_b(&p, false);
  const uint16_t echo_eno = vmh_b(&p, false);
  const uint16_t step_val = vmh_i32(&p, 5);

  /* Accessor `rx[0].motor.speed` (VM_IDX_LITERAL 0, VM_IDX_NAME "motor", VM_IDX_NAME "speed"). */
  uint8_t speed_steps[32];
  size_t pos = 0;
  const vm_wire_idx_literal_t s0 = {.kind = VM_IDX_LITERAL, .value = 0};
  memcpy(speed_steps + pos, &s0, sizeof s0);
  pos += sizeof s0;
  const vm_wire_idx_name_t s1 = {.kind = VM_IDX_NAME, .name_len = 5};
  memcpy(speed_steps + pos, &s1, sizeof s1);
  pos += sizeof s1;
  memcpy(speed_steps + pos, "motor", 5);
  pos += 5;
  const vm_wire_idx_name_t s2 = {.kind = VM_IDX_NAME, .name_len = 5};
  memcpy(speed_steps + pos, &s2, sizeof s2);
  pos += sizeof s2;
  memcpy(speed_steps + pos, "speed", 5);
  pos += 5;
  const uint16_t speed_acc = vmh_acc(&p, rx_ptr, 3, speed_steps, (uint8_t)pos);

  static const vm_message_send_data_t send_cfg = {.channel = 0x12u};
  static const vm_message_recv_data_t recv_cfg = {.channel = 0x12u};
  static const vm_block_increment_data_t inc_cfg = {.step = 5.0f, .dir = VM_INC_UP};
  static const vm_message_send_data_t echo_cfg = {.channel = 0x13u};
  const vmh_blk_t b_send = {.type = VM_BLK_MQTT_SEND, .nin = 1, .in = {vmh_pin(&p, folder)},
                            .state = &send_cfg, .state_len = sizeof(send_cfg), .has_eno = true, .eno = send_eno};
  const vmh_blk_t b_recv = {.type = VM_BLK_MQTT_RECV, .nout = 1, .out = {rx_ptr},
                            .state = &recv_cfg, .state_len = sizeof(recv_cfg), .has_eno = true, .eno = recv_eno};
  const vmh_blk_t b_inc = {.type = VM_BLK_INCREMENT, .nin = 2, .in = {speed_acc, vmh_pin(&p, step_val)},
                           .nen = 1, .en = {vmh_pin(&p, recv_eno)},
                           .state = &inc_cfg, .state_len = sizeof(inc_cfg)};
  const vmh_blk_t b_echo = {.type = VM_BLK_MQTT_SEND, .nin = 1, .in = {vmh_pin(&p, rx_ptr)},
                            .nen = 1, .en = {vmh_pin(&p, echo_en)},
                            .state = &echo_cfg, .state_len = sizeof(echo_cfg), .has_eno = true, .eno = echo_eno};
  vmh_block(&p, &b_send);
  vmh_block(&p, &b_recv);
  vmh_block(&p, &b_inc);
  vmh_block(&p, &b_echo);
  vmh_start_scan(&p);

  /* Pass 1: MQTT_SEND serializes static folder as JSON. */
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(send_eno));
  TEST_ASSERT_EQUAL_STRING("{\"temp\":23.5,\"ok\":true}", s_mqtt_tx_buf);

  /* Pass 2: Inject nested JSON -> MQTT_RECV links dynamic tree into rx_ptr[0] -> INCREMENT mutates rx[0].motor.speed (+5). */
  mqtt_inject_rx(0x12u, "{\"motor\":{\"speed\":120},\"ok\":false}");
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(recv_eno));

  /* Pass 3: MQTT_SEND wired directly to named Reference `rx_ptr` publishes unwrapped modified JSON. */
  TEST_ASSERT_NULL(vmh_write_b(echo_en, true));
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(echo_eno));
  TEST_ASSERT_EQUAL_UINT8(0x13u, s_mqtt_tx_channel);
  TEST_ASSERT_EQUAL_STRING("{\"motor\":{\"speed\":125},\"ok\":false}", s_mqtt_tx_buf);
}

/* A pin reads a field of the message by name; a message without that field fails only the read, until one has it again. */
void test_mqtt_recv_field_is_read_by_name_when_the_message_has_it(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t message = vmh_obj(&p, VM_OBJ_PTR, 1, VM_OBJ_F_MUTABLE, "");
  const uint16_t received = vmh_b(&p, false), step = vmh_f(&p, 5.0f), eno = vmh_b(&p, false);
  uint8_t steps[16];
  const vm_wire_idx_literal_t slot = {.kind = VM_IDX_LITERAL, .value = 0};
  const vm_wire_idx_name_t name = {.kind = VM_IDX_NAME, .name_len = 4};
  memcpy(steps, &slot, sizeof slot);
  memcpy(steps + sizeof slot, &name, sizeof name);
  memcpy(steps + sizeof slot + sizeof name, "temp", 4);
  const uint16_t temp = vmh_acc(&p, message, 2, steps, sizeof slot + sizeof name + 4);

  static const vm_message_recv_data_t recv_cfg = {.channel = 0x15u};
  static const vm_block_increment_data_t inc_cfg = {.step = 5.0f, .dir = VM_INC_UP};
  const vmh_blk_t b_recv = {.type = VM_BLK_MQTT_RECV, .nout = 1, .out = {message},
                            .state = &recv_cfg, .state_len = sizeof(recv_cfg), .has_eno = true, .eno = received};
  const vmh_blk_t b_inc = {.type = VM_BLK_INCREMENT, .nin = 2, .in = {temp, vmh_pin(&p, step)}, .nen = 1, .en = {vmh_pin(&p, received)},
                           .on_error = VM_BLK_ERR_CONTINUE, .state = &inc_cfg, .state_len = sizeof(inc_cfg), .has_eno = true, .eno = eno};
  vmh_block(&p, &b_recv);
  vmh_block(&p, &b_inc);
  vmh_start_scan(&p);

  mqtt_inject_rx(0x15u, "{\"hum\":40}");
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(received));
  TEST_ASSERT_FALSE(vmh_get_b(eno));

  mqtt_inject_rx(0x15u, "{\"hum\":40,\"temp\":20}");
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(eno));
  const vm_obj_h root = ((vm_obj_h*)vmh_object(message)->payload)[0];
  TEST_ASSERT_EQUAL_INT32(25, *(const int32_t*)((vm_obj_h*)root->payload)[1]->payload);
}

void test_json_text_past_the_basic_plane_is_one_utf8_character(void) {
  static const char k_json[] = "\"a\\uD83D\\uDE00\\u20AC\"";  // a, U+1F600 as two escapes, U+20AC
  vm_obj_h parsed = NULL;
  TEST_ASSERT_NULL(vm_obj_from_json(&parsed, k_json, sizeof k_json - 1));
  static const uint8_t k_utf8[] = {'a', 0xF0, 0x9F, 0x98, 0x80, 0xE2, 0x82, 0xAC};
  TEST_ASSERT_EQUAL_MEMORY(k_utf8, parsed->payload, sizeof k_utf8);
  vm_obj_dyn_release(parsed);
}

void test_json_half_a_character_is_refused(void) {
  static const char* const k_bad[] = {"\"\\uD83D\"", "\"\\uDE00\"", "\"\\uD83D\\u0041\"", "\"\\uD83Dxxxxxx\""};
  for (uint32_t i = 0; i < 4; i++) {
    vm_obj_h parsed = NULL;
    TEST_ASSERT_TRUE(vmh_has(vm_obj_from_json(&parsed, k_bad[i], strlen(k_bad[i])), ERR_BAD_ARG));
    TEST_ASSERT_NULL(parsed);
  }
}

void test_json_malformed_text_is_refused_and_frees_what_it_built(void) {
  static const char* const k_bad[] = {
      // cut short
      "", "  ", "{", "{\"a\"", "{\"a\":", "{\"a\":1", "{\"a\":1,", "{\"a\":\"x\",\"b\":[1,2", "[", "[1", "[1,", "[\"x\",[true", "\"abc", "\"\\",
      "\"\\u00", "-", "1.", "1e", "1e+", "tru", "[fals", "[nul",
      // a separator missing or wrong
      "{\"a\" 1}", "{\"a\",1}", "{\"a\":1 \"b\":2}", "{\"a\":1]", "{\"a\":\"x\"]", "[1 2]", "[true false]", "[\"x\" \"y\"]", "[1}", "[\"x\"}",
      // a separator too many
      "{\"a\":1,}", "{,}", "{,\"a\":1}", "[1,]", "[,1]", "[true,]", "[\"x\",]", "[\"x\",,1]",
      // text after the value
      "1 2", "{} {}", "{\"a\":\"x\"}x", "[1,2]]", "\"a\"\"b\"", "true1", "null null",
      // no value, no key
      "null", " null ", "{a:1}", "{1:1}", "{null:1}", "nil", "True", "+1", ".5", "01", "[01]", "--1", "1e999", "'a'", "\"\\x\"", "\"\n\"",
  };
  const size_t blocks = host_heap_blocks();
  for (uint32_t i = 0; i < sizeof k_bad / sizeof k_bad[0]; i++) {
    vm_obj_h parsed = (vm_obj_h)&blocks;  // anything but NULL: the call clears it
    TEST_ASSERT_TRUE_MESSAGE(vmh_has(vm_obj_from_json(&parsed, k_bad[i], strlen(k_bad[i])), ERR_BAD_ARG), k_bad[i]);
    TEST_ASSERT_NULL_MESSAGE(parsed, k_bad[i]);
    TEST_ASSERT_EQUAL_size_t_MESSAGE(blocks, host_heap_blocks(), k_bad[i]);
  }
}

void test_json_past_a_limit_is_refused_and_frees_what_it_built(void) {
  const size_t blocks = host_heap_blocks();
  vm_obj_h parsed = NULL;
  static const char k_long_key[] = "{\"a\":[\"x\",1],\"b\":{\"abcdefghijklmnop\":1}}";  // 16 bytes, one past VM_OBJ_NAME_MAX
  TEST_ASSERT_TRUE(vmh_has(vm_obj_from_json(&parsed, k_long_key, sizeof k_long_key - 1), ERR_VM_OBJ_NAME_TOO_LONG));
  TEST_ASSERT_NULL(parsed);

  char deep[2 * CONFIG_VM_DYN_MAX_DEPTH + 2];
  for (uint32_t levels = CONFIG_VM_DYN_MAX_DEPTH; levels <= CONFIG_VM_DYN_MAX_DEPTH + 1; levels++) {
    memset(deep, '[', levels);
    memset(deep + levels, ']', levels);
    err_h e = vm_obj_from_json(&parsed, deep, 2 * levels);
    if (levels == CONFIG_VM_DYN_MAX_DEPTH) {
      TEST_ASSERT_NULL(e);
      vm_obj_dyn_release(parsed);
    } else {
      TEST_ASSERT_TRUE(vmh_has(e, ERR_VM_OBJ_OWNERSHIP));
      TEST_ASSERT_NULL(parsed);
    }
  }

  static char s_long[UINT16_MAX + 3];  // a text of UINT16_MAX bytes has no room for its NUL
  memset(s_long, 'x', sizeof s_long);
  s_long[0] = s_long[UINT16_MAX + 1] = '"';
  TEST_ASSERT_TRUE(vmh_has(vm_obj_from_json(&parsed, s_long, UINT16_MAX + 2), ERR_RANGE));
  TEST_ASSERT_NULL(parsed);
  TEST_ASSERT_EQUAL_size_t(blocks, host_heap_blocks());
}

void test_json_text_comes_back_from_the_tree_it_made(void) {
  static const struct {
    const char* in;
    const char* out;
    vm_obj_t_e type;
  } k_good[] = {
      {"7", "7", VM_OBJ_I32},
      {" -2147483648 ", "-2147483648", VM_OBJ_I32},
      {"2147483648", "2.14748e+09", VM_OBJ_F},
      {"1.5e1", "15", VM_OBJ_F},
      {"true", "true", VM_OBJ_B},
      {"\"\"", "\"\"", VM_OBJ_STR},
      {"\"a\\/\\n\\u0041\"", "\"a/\\nA\"", VM_OBJ_STR},
      {"{}", "{}", VM_OBJ_PTR},
      {" [ ] ", "[]", VM_OBJ_PTR},
      {"[null]", "[]", VM_OBJ_PTR},
      {"[null,null]", "[null,null]", VM_OBJ_PTR},
      {"[5]", "[5]", VM_OBJ_I32},
      {"[5.5]", "[5.5]", VM_OBJ_F},
      {"[true]", "[true]", VM_OBJ_B},
      {"[\"x\"]", "[\"x\"]", VM_OBJ_PTR},
      {"[[5]]", "[[5]]", VM_OBJ_PTR},
      {"[{}]", "[{}]", VM_OBJ_PTR},
      {"{\"a\":[5],\"b\":[]}", "{\"a\":[5],\"b\":[]}", VM_OBJ_PTR},
      {"[ 1 , 2 ,3]", "[1,2,3]", VM_OBJ_I32},
      {"[1,2.5]", "[1,2.5]", VM_OBJ_F},
      {"[ true , false ]", "[true,false]", VM_OBJ_B},
      {"[1,true]", "[1,true]", VM_OBJ_PTR},
      {"[null,1]", "[null,1]", VM_OBJ_PTR},
      {"[\"x\", {\"a\":[1,2]} ,[], null]", "[\"x\",{\"a\":[1,2]},[],null]", VM_OBJ_PTR},
      {"{ \"a\" : 1 , \"b\" : null , \"abcdefghijklmno\" : { \"c\" : [ false , \"y\" ] } }",
       "{\"a\":1,\"abcdefghijklmno\":{\"c\":[false,\"y\"]}}", VM_OBJ_PTR},
  };
  const size_t blocks = host_heap_blocks();
  for (uint32_t i = 0; i < sizeof k_good / sizeof k_good[0]; i++) {
    vm_obj_h parsed = NULL;
    TEST_ASSERT_NULL_MESSAGE(vm_obj_from_json(&parsed, k_good[i].in, strlen(k_good[i].in)), k_good[i].in);
    TEST_ASSERT_EQUAL_MESSAGE(k_good[i].type, parsed->head.d.obj_t, k_good[i].in);
    char text[96];
    TEST_ASSERT_NULL(vm_obj_to_json(parsed, text, sizeof text, NULL));
    TEST_ASSERT_EQUAL_STRING(k_good[i].out, text);
    vm_obj_dyn_release(parsed);
    TEST_ASSERT_EQUAL_size_t_MESSAGE(blocks, host_heap_blocks(), k_good[i].in);
  }
}

/* The message of 0x16 goes on as it is, and so does a copy of it that a Clone made. */
void test_mqtt_list_of_one_value_goes_on_as_a_list(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t rx = vmh_obj(&p, VM_OBJ_PTR, 1, VM_OBJ_F_MUTABLE, "rx"), received = vmh_b(&p, false);
  const uint16_t copy = vmh_obj(&p, VM_OBJ_PTR, 1, VM_OBJ_F_MUTABLE, "copy"), eno = vmh_b(&p, false);
  static const vm_message_recv_data_t recv_cfg = {.channel = 0x16u};
  const vmh_blk_t b_recv = {.type = VM_BLK_MQTT_RECV, .nout = 1, .out = {rx},
                            .state = &recv_cfg, .state_len = sizeof(recv_cfg), .has_eno = true, .eno = received};
  const vmh_blk_t b_clone = {.type = VM_BLK_CLONE, .nin = 2, .in = {vmh_at(&p, rx, 0), vmh_pin(&p, copy)},
                             .nen = 1, .en = {vmh_pin(&p, received)}};
  vmh_block(&p, &b_recv);
  vmh_block(&p, &b_clone);
  send_block(&p, VM_BLK_MQTT_SEND, vmh_pin(&p, copy), received, eno, &k_each_change);
  vmh_start_scan(&p);

  static const char* const k_text[] = {"[5]", "5", "[7]", "[]", "[\"x\"]", "{\"a\":[5]}", "{\"a\":5}"};
  for (uint32_t i = 0; i < sizeof k_text / sizeof k_text[0]; i++) {
    mqtt_inject_rx(0x16u, k_text[i]);
    pass_sends(i + 1u, k_text[i], eno);
    vmh_pass();
  }
}

void test_mqtt_json_string_field_copies_into_fixed_text_var(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t rx_ptr = vmh_obj(&p, VM_OBJ_PTR, 1, VM_OBJ_F_MUTABLE, "rx");
  const uint16_t recv_eno = vmh_b(&p, false);
  const uint16_t msg_buf = vmh_obj(&p, VM_OBJ_STR, 32, VM_OBJ_F_MUTABLE, "msg");

  uint8_t msg_steps[24];
  size_t pos = 0;
  const vm_wire_idx_literal_t s0 = {.kind = VM_IDX_LITERAL, .value = 0};
  memcpy(msg_steps + pos, &s0, sizeof s0);
  pos += sizeof s0;
  const vm_wire_idx_name_t s1 = {.kind = VM_IDX_NAME, .name_len = 3};
  memcpy(msg_steps + pos, &s1, sizeof s1);
  pos += sizeof s1;
  memcpy(msg_steps + pos, "msg", 3);
  pos += 3;
  const uint16_t msg_acc = vmh_acc(&p, rx_ptr, 2, msg_steps, (uint8_t)pos);

  static const vm_message_recv_data_t recv_cfg = {.channel = 0x14u};
  static const vm_block_set_data_t set_cfg = {.value = 0.0f};
  const vmh_blk_t b_recv = {.type = VM_BLK_MQTT_RECV, .nout = 1, .out = {rx_ptr},
                            .state = &recv_cfg, .state_len = sizeof(recv_cfg), .has_eno = true, .eno = recv_eno};
  const vmh_blk_t b_set = {.type = VM_BLK_SET, .nin = 2, .in = {msg_acc, vmh_pin(&p, msg_buf)},
                           .nen = 1, .en = {vmh_pin(&p, recv_eno)},
                           .state = &set_cfg, .state_len = sizeof(set_cfg)};
  vmh_block(&p, &b_recv);
  vmh_block(&p, &b_set);
  vmh_start_scan(&p);

  mqtt_inject_rx(0x14u, "{\"msg\":\"Hello ESP32!\"}");
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(recv_eno));
  vm_obj_h out = vm_obj_get_by_id(msg_buf);
  TEST_ASSERT_NOT_NULL(out);
  TEST_ASSERT_EQUAL_STRING("Hello ESP32!", (const char*)out->payload);

  /* Shorter string overwrites and NUL-pads the remaining bytes cleanly. */
  mqtt_inject_rx(0x14u, "{\"msg\":\"OK\"}");
  vmh_pass();
  TEST_ASSERT_EQUAL_STRING("OK", (const char*)out->payload);
  TEST_ASSERT_EQUAL_UINT8(0u, out->payload[3]);
}

void test_on_event_does_not_pulse_for_an_event_from_before_the_start(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t value = vmh_i32(&p, 0), eno = vmh_b(&p, false);
  static const vm_block_on_event_data_t filter = {
      .tag = EVT_TAG(T_EV_MODULE, 3), .source = SYS_EVENT_ANY_SOURCE, .channel = SYS_EVENT_ANY_CHANNEL};
  const vmh_blk_t b = {.type = VM_BLK_ON_EVENT, .nout = 1, .out = {value}, .state = &filter,
                       .state_len = sizeof filter, .has_eno = true, .eno = eno};
  vmh_block(&p, &b);
  TEST_ASSERT_NULL(vmh_load(&p));
  publish(3, 9, 22);
  host_ms(10000);
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_SCAN_MODE));
  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(eno));
  publish(3, 9, 23);
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(eno));
}

void test_action_with_no_enable_runs_at_every_start(void) {
  vmh_prog_t p;
  vmh_init(&p);
  static const vm_block_action_data_t d = {.action_id = 5};
  const vmh_blk_t b = {.type = VM_BLK_ACTION, .state = &d, .state_len = sizeof d};
  vmh_block(&p, &b);
  vmh_start_scan(&p);
  vmh_passes(2);
  TEST_ASSERT_EQUAL_UINT32(1, s_actions);
  vm_exec_request_stop();
  host_ms(50);
  TEST_ASSERT_EQUAL_INT(VM_RUN_STOPPED, vm_exec_mode());
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_SCAN_MODE));
  vmh_passes(2);
  TEST_ASSERT_EQUAL_UINT32(2, s_actions);
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_NORMAL_MODE));  // another mode of the program that runs is no start
  host_ms(100);
  TEST_ASSERT_EQUAL_UINT32(2, s_actions);
}

/** @brief A HBRIDGE block that drives channel 0 at 50 %, and coasts it when `en` (0xFFFF: no enable) turns off. */
static void drive_block(vmh_prog_t* p, uint16_t en, uint16_t eno) {
  const float half = 50.0f;
  static vm_block_device_data_t d;
  d = (vm_block_device_data_t){.device_id = BRIDGE, .op = CONTRACT_HBRIDGE_OP_DRIVE, .dir = CMD_DIR_WRITE,
                               .idle_op = en != 0xFFFFu ? CONTRACT_HBRIDGE_OP_COAST : 0};
  memcpy(&d.k[1], &half, sizeof half);
  vmh_blk_t b = {.type = VM_BLK_HBRIDGE, .state = &d, .state_len = sizeof d, .has_eno = true, .eno = eno};
  if (en != 0xFFFFu) {
    b.nen = 1;
    b.en[0] = vmh_pin(p, en);
  }
  vmh_block(p, &b);
}

/** @brief The board's safe state stops the program; then it is started again, with no new load. */
static void stop_and_start(void) {
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(SYS_EV_SAFE, 0, SYS_SYSTEM_SAFE_STOP));
  host_ms(50);
  TEST_ASSERT_EQUAL_INT(VM_RUN_STOPPED, vm_exec_mode());
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_SCAN_MODE));
}

void test_a_device_setting_is_sent_again_at_every_start(void) {
  vmh_prog_t p;
  vmh_init(&p);
  mk_bridge();
  const uint16_t eno = vmh_b(&p, false);
  drive_block(&p, 0xFFFFu, eno);
  vmh_start_scan(&p);
  vmh_passes(3);
  TEST_ASSERT_EQUAL_UINT32(1, s_drives);
  stop_and_start();
  vmh_passes(3);
  TEST_ASSERT_EQUAL_UINT32(2, s_drives);
  TEST_ASSERT_TRUE(vmh_get_b(eno));
  rm_bridge();
}

void test_a_device_block_enabled_after_a_second_start_sends_its_setting(void) {
  vmh_prog_t p;
  vmh_init(&p);
  mk_bridge();
  const uint16_t en = vmh_b(&p, true), eno = vmh_b(&p, false);
  drive_block(&p, en, eno);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_EQUAL_UINT32(1, s_drives);
  stop_and_start();
  TEST_ASSERT_NULL(vmh_write_b(en, false));
  vmh_passes(2);
  TEST_ASSERT_EQUAL_UINT32(1, s_coasts);  // what it does when it is not enabled, for what it sent before the stop
  TEST_ASSERT_NULL(vmh_write_b(en, true));
  vmh_passes(2);
  TEST_ASSERT_EQUAL_UINT32(2, s_drives);
  rm_bridge();
}

void test_a_command_does_not_wait_for_ever_for_a_block_that_hangs(void) {
  vmh_prog_t p;
  vmh_init(&p);
  mk_bridge();
  const uint16_t eno = vmh_b(&p, false);
  drive_block(&p, 0xFFFFu, eno);
  TEST_ASSERT_NULL(vmh_load(&p));
  s_drive_ms = CONFIG_VM_EXEC_LOCK_TIMEOUT_MS + 2000;
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_NORMAL_MODE));
  host_ms(100);
  TEST_ASSERT_EQUAL_UINT32(1, s_drives);

  const uint32_t before = host_now_ms();
  err_h e = vmh_exec(VM_EXEC_RESET_TO_START);
  TEST_ASSERT_UINT32_WITHIN(5, CONFIG_VM_EXEC_LOCK_TIMEOUT_MS, host_now_ms() - before);
  const err_h busy = err_find(e, ERR_VM_EXEC_BUSY);
  TEST_ASSERT_NOT_NULL(busy);
  TEST_ASSERT_EQUAL_UINT16(0, ERR_DATA(busy, ERR_VM_EXEC_BUSY)->block_idx);
  err_free(e);
  TEST_ASSERT_EQUAL_INT(VM_RUN_RUNNING, vm_exec_mode());

  host_ms(3000);  // the device answered: the program runs on, and the command works
  s_drive_ms = 0;
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_RESET_TO_START));
  TEST_ASSERT_EQUAL_INT(VM_RUN_FROZEN, vm_exec_mode());
  rm_bridge();
}

/* ---- ON_CHANGE, TOGGLE, TEXT ----------------------------------------------------------------------------------- */

static void on_change_block(vmh_prog_t* p, uint16_t acc, uint16_t en, uint16_t eno) {
  static const vm_block_on_change_data_t d = {0};
  vmh_blk_t b = {.type = VM_BLK_ON_CHANGE, .nin = 1, .in = {acc}, .state = &d, .state_len = sizeof d, .has_eno = true, .eno = eno};
  if (en != VM_ID_NONE) {
    b.nen = 1;
    b.en[0] = vmh_pin(p, en);
  }
  vmh_block(p, &b);
}

/** @brief One pass; whether the block with this ENO pulsed in it. */
static bool pass_pulses(uint16_t eno) {
  vmh_pass();
  return vmh_get_b(eno);
}

void test_on_change_pulses_once_per_new_value_and_not_for_the_first(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t val = vmh_f(&p, 1.0f), eno = vmh_b(&p, false);
  on_change_block(&p, vmh_pin(&p, val), VM_ID_NONE, eno);
  vmh_start_scan(&p);
  TEST_ASSERT_FALSE(pass_pulses(eno));
  TEST_ASSERT_FALSE(pass_pulses(eno));
  TEST_ASSERT_NULL(vmh_write_f(val, 2.0f));
  TEST_ASSERT_TRUE(pass_pulses(eno));
  TEST_ASSERT_FALSE(pass_pulses(eno));
  TEST_ASSERT_NULL(vmh_write_f(val, 9.0f)); /* there and back between two looks */
  TEST_ASSERT_NULL(vmh_write_f(val, 2.0f));
  TEST_ASSERT_FALSE(pass_pulses(eno));
}

void test_on_change_counts_a_change_made_while_it_was_not_enabled(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t en = vmh_b(&p, true), val = vmh_f(&p, 1.0f), eno = vmh_b(&p, false);
  on_change_block(&p, vmh_pin(&p, val), en, eno);
  vmh_start_scan(&p);
  TEST_ASSERT_FALSE(pass_pulses(eno));
  TEST_ASSERT_NULL(vmh_write_b(en, false));
  TEST_ASSERT_NULL(vmh_write_f(val, 2.0f));
  TEST_ASSERT_FALSE(pass_pulses(eno));
  TEST_ASSERT_NULL(vmh_write_b(en, true));
  TEST_ASSERT_TRUE(pass_pulses(eno));
}

void test_on_change_takes_the_value_anew_at_a_new_start(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t val = vmh_f(&p, 1.0f), eno = vmh_b(&p, false);
  on_change_block(&p, vmh_pin(&p, val), VM_ID_NONE, eno);
  vmh_start_scan(&p);
  TEST_ASSERT_FALSE(pass_pulses(eno));
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_RESET_TO_START));
  TEST_ASSERT_NULL(vmh_write_f(val, 2.0f));
  TEST_ASSERT_NULL(vmh_exec(VM_EXEC_SCAN_MODE));
  host_ms(VMH_NOTICE_MS);
  TEST_ASSERT_FALSE(pass_pulses(eno));
}

void test_on_change_watches_all_inside_a_folder_and_the_element_an_index_picks(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t root = vmh_obj(&p, VM_OBJ_PTR, 1, VM_OBJ_F_MUTABLE, "root"), motor = vmh_obj(&p, VM_OBJ_PTR, 1, VM_OBJ_F_MUTABLE, "motor");
  const uint16_t speed = vmh_obj(&p, VM_OBJ_U32, 1, VM_OBJ_F_MUTABLE, "speed");
  vmh_data(&p, root, 0, &motor, sizeof motor);
  vmh_data(&p, motor, 0, &speed, sizeof speed);
  const uint16_t list = vmh_obj(&p, VM_OBJ_I32, 3, VM_OBJ_F_MUTABLE, NULL), at = vmh_u32(&p, 0);
  const int32_t items[3] = {5, 6, 6};
  vmh_data(&p, list, 0, items, sizeof items);
  const vm_wire_idx_ref_t step = {.kind = VM_IDX_REF, .acc_id = vmh_pin(&p, at)};
  const uint16_t folder = vmh_b(&p, false), element = vmh_b(&p, false);
  on_change_block(&p, vmh_pin(&p, root), VM_ID_NONE, folder);
  on_change_block(&p, vmh_acc(&p, list, 1, &step, sizeof step), VM_ID_NONE, element);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_NULL(vmh_write_u32(speed, 80));
  TEST_ASSERT_TRUE(pass_pulses(folder));
  TEST_ASSERT_FALSE(vmh_get_b(element));
  TEST_ASSERT_NULL(vmh_write_u32(at, 1));
  TEST_ASSERT_FALSE(pass_pulses(folder));
  TEST_ASSERT_TRUE(vmh_get_b(element));
  TEST_ASSERT_NULL(vmh_write_u32(at, 2)); /* another element with the same number */
  TEST_ASSERT_FALSE(pass_pulses(element));
}

void test_on_change_tells_messages_apart_by_a_name_too(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t rx = vmh_obj(&p, VM_OBJ_PTR, 1, VM_OBJ_F_MUTABLE, "rx"), got = vmh_b(&p, false), eno = vmh_b(&p, false);
  static const vm_message_recv_data_t cfg = {.channel = 0x11u};
  const vmh_blk_t recv = {.type = VM_BLK_MQTT_RECV, .nout = 1, .out = {rx}, .state = &cfg, .state_len = sizeof cfg, .has_eno = true, .eno = got};
  vmh_block(&p, &recv);
  on_change_block(&p, vmh_pin(&p, rx), got, eno); /* enabled by each message's pulse */
  vmh_start_scan(&p);
  mqtt_inject_rx(0x11u, "{\"a\":1}");
  TEST_ASSERT_FALSE(pass_pulses(eno));
  mqtt_inject_rx(0x11u, "{\"a\":1}");
  TEST_ASSERT_FALSE(pass_pulses(eno));
  mqtt_inject_rx(0x11u, "{\"b\":1}");
  TEST_ASSERT_TRUE(pass_pulses(eno));
}

void test_toggle_turns_with_each_press_and_reset_keeps_it_off(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t en = vmh_b(&p, true), reset = vmh_b(&p, false), on = vmh_b(&p, false);
  static const vm_block_toggle_data_t d = {0};
  const vmh_blk_t b = {.type = VM_BLK_TOGGLE, .nin = 1, .in = {vmh_pin(&p, reset)}, .nen = 1, .en = {vmh_pin(&p, en)},
                       .state = &d, .state_len = sizeof d, .has_eno = true, .eno = on};
  vmh_block(&p, &b);
  vmh_start_scan(&p);
  TEST_ASSERT_FALSE(pass_pulses(on)); /* on from the start: no press */
  static const bool want[] = {true, false, true};
  for (size_t i = 0; i < ARRAY_LEN(want); i++) {
    TEST_ASSERT_NULL(vmh_write_b(en, false));
    TEST_ASSERT_EQUAL(i > 0 && want[i - 1], pass_pulses(on));
    TEST_ASSERT_NULL(vmh_write_b(en, true));
    TEST_ASSERT_EQUAL(want[i], pass_pulses(on));
    TEST_ASSERT_EQUAL(want[i], pass_pulses(on));
  }
  TEST_ASSERT_NULL(vmh_write_b(reset, true));
  TEST_ASSERT_FALSE(pass_pulses(on));
  TEST_ASSERT_NULL(vmh_write_b(en, false));
  vmh_pass();
  TEST_ASSERT_NULL(vmh_write_b(en, true));
  TEST_ASSERT_FALSE(pass_pulses(on)); /* a press under reset is lost */
  TEST_ASSERT_NULL(vmh_write_b(reset, false));
  TEST_ASSERT_FALSE(pass_pulses(on));
}

/** @brief A TEXT block with `n` slots; returns its state's length in `state`. */
static uint16_t text_state(uint8_t* state, const vm_block_text_slot_t* slots, uint8_t n, const char* text) {
  const vm_block_text_data_t head = {.slot_n = n, .text_len = (uint8_t)strlen(text)};
  memcpy(state, &head, sizeof head);
  if (n > 0) {
    memcpy(state + sizeof head, slots, n * sizeof *slots);
  }
  memcpy(state + sizeof head + n * sizeof *slots, text, head.text_len);
  return (uint16_t)(sizeof head + n * sizeof *slots + head.text_len);
}

void test_text_puts_its_values_in_their_places(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t name = vmh_obj(&p, VM_OBJ_STR, 8, VM_OBJ_F_MUTABLE, NULL);
  vmh_data(&p, name, 0, "Oven", 4);
  const uint16_t temp = vmh_f(&p, 21.456f), secs = vmh_u32(&p, 3661), en = vmh_b(&p, true), eno = vmh_b(&p, false);
  const uint16_t out = vmh_obj(&p, VM_OBJ_STR, 40, VM_OBJ_F_MUTABLE, NULL);
  static const vm_block_text_slot_t slots[4] = {{0}, {.decimals = 1}, {.format = VM_TEXT_TIME}, {0}};
  uint8_t state[64];
  const uint16_t len = text_state(state, slots, 4, "\xFF: \xFF \xC2\xB0" "C at \xFF, \xFF");
  const vmh_blk_t b = {.type = VM_BLK_TEXT, .nin = 4, .in = {vmh_pin(&p, name), vmh_pin(&p, temp), vmh_pin(&p, secs), VM_ID_NONE},
                       .nout = 1, .out = {out}, .nen = 1, .en = {vmh_pin(&p, en)}, .state = state, .state_len = len, .has_eno = true, .eno = eno};
  vmh_block(&p, &b);
  vmh_start_scan(&p);
  TEST_ASSERT_TRUE(pass_pulses(eno));
  TEST_ASSERT_EQUAL_STRING("Oven: 21.5 \xC2\xB0" "C at 01:01:01, --", (const char*)vmh_object(out)->payload);

  TEST_ASSERT_NULL(vmh_write_b(en, false));
  TEST_ASSERT_NULL(vmh_write_f(temp, 5.0f));
  TEST_ASSERT_FALSE(pass_pulses(eno));
  TEST_ASSERT_EQUAL_STRING("Oven: 21.5 \xC2\xB0" "C at 01:01:01, --", (const char*)vmh_object(out)->payload);
}

void test_text_too_long_is_cut_between_two_characters(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t out = vmh_obj(&p, VM_OBJ_STR, 4, VM_OBJ_F_MUTABLE, NULL);
  uint8_t state[32];
  const uint16_t len = text_state(state, NULL, 0, "abc\xC2\xB0" "C");
  const vmh_blk_t b = {.type = VM_BLK_TEXT, .nout = 1, .out = {out}, .state = state, .state_len = len};
  vmh_block(&p, &b);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_EQUAL_MEMORY("abc\0", vmh_object(out)->payload, 4);
}

void test_text_with_a_bad_state_or_output_rejects_the_program(void) {
  static const vm_block_text_slot_t good = {0}, decimals = {.decimals = VM_TEXT_DECIMALS_MAX + 1u}, format = {.format = VM_TEXT_FORMAT_CNT};
  const struct {
    const vm_block_text_slot_t* slot;
    const char* text;
    int extra;
    vm_obj_t_e out;
  } bad[] = {{&good, "none", 0, VM_OBJ_STR}, {&good, "\xFF\xFF", 0, VM_OBJ_STR}, {&decimals, "\xFF", 0, VM_OBJ_STR},
             {&format, "\xFF", 0, VM_OBJ_STR}, {&good, "\xFF", 1, VM_OBJ_STR}, {&good, "\xFF", 0, VM_OBJ_U8}};
  for (size_t i = 0; i < ARRAY_LEN(bad); i++) {
    vmh_prog_t p;
    vmh_init(&p);
    uint8_t state[32] = {0};
    const uint16_t len = (uint16_t)(text_state(state, bad[i].slot, 1, bad[i].text) + bad[i].extra);
    const vmh_blk_t b = {.type = VM_BLK_TEXT, .nin = 1, .in = {vmh_pin(&p, vmh_i32(&p, 1))}, .nout = 1,
                         .out = {vmh_obj(&p, bad[i].out, 8, VM_OBJ_F_MUTABLE, NULL)}, .state = state, .state_len = len};
    vmh_block(&p, &b);
    TEST_ASSERT_TRUE(vmh_has(vmh_load(&p), ERR_VM_BLK_BAD_SHAPE));
    vmh_clean();
  }
}

/* ---- BLE_SEND, BLE_RECV ---- */

/** @brief Turns the enable off and on: one more message. */
static void send_again(uint16_t en) {
  TEST_ASSERT_NULL(vmh_write_b(en, false));
  vmh_pass();
  TEST_ASSERT_NULL(vmh_write_b(en, true));
  vmh_pass();
}

void test_ble_send_and_recv_carry_a_folder_as_json(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t rx = vmh_obj(&p, VM_OBJ_PTR, 1, VM_OBJ_F_MUTABLE, "rx");
  const uint16_t received = vmh_b(&p, false), sent = vmh_b(&p, false);
  static const vm_message_recv_data_t recv_cfg = {.channel = 0x10u};
  static const vm_message_send_data_t send_cfg = {.channel = 0x10u};
  const vmh_blk_t b_recv = {.type = VM_BLK_BLE_RECV, .nout = 1, .out = {rx},
                            .state = &recv_cfg, .state_len = sizeof(recv_cfg), .has_eno = true, .eno = received};
  const vmh_blk_t b_send = {.type = VM_BLK_BLE_SEND, .nin = 1, .in = {vmh_pin(&p, rx)}, .nen = 1, .en = {vmh_pin(&p, received)},
                            .state = &send_cfg, .state_len = sizeof(send_cfg), .has_eno = true, .eno = sent};
  vmh_block(&p, &b_recv);
  vmh_block(&p, &b_send);
  vmh_start_scan(&p);
  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(received));

  s_ble_rx = "{\"temp\":21.5,\"motor\":{\"speed\":80}}";
  s_ble_seq = 7;
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(received));
  TEST_ASSERT_TRUE(vmh_get_b(sent));
  TEST_ASSERT_EQUAL_STRING(s_ble_rx, s_ble_tx);

  vmh_pass();
  TEST_ASSERT_FALSE(vmh_get_b(received));
  TEST_ASSERT_EQUAL_UINT32(1, s_ble_sends);
}

void test_ble_send_that_cannot_go_now_is_no_error(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t en = vmh_b(&p, false), val = vmh_i32(&p, 5), eno = vmh_b(&p, false);
  static const vm_message_send_data_t cfg = {.channel = 0x10u};
  const vmh_blk_t b = {.type = VM_BLK_BLE_SEND, .nin = 1, .in = {vmh_pin(&p, val)}, .nen = 1, .en = {vmh_pin(&p, en)},
                       .state = &cfg, .state_len = sizeof(cfg), .has_eno = true, .eno = eno};
  vmh_block(&p, &b);
  vmh_start_scan(&p);
  s_ble_mtu = 0;
  send_again(en);
  TEST_ASSERT_FALSE(vmh_get_b(eno));
  s_ble_mtu = 100;
  s_ble_full = true;
  send_again(en);
  TEST_ASSERT_FALSE(vmh_get_b(eno));
  s_ble_full = false;
  send_again(en); /* the program still runs */
  TEST_ASSERT_TRUE(vmh_get_b(eno));
  TEST_ASSERT_EQUAL_STRING("5", s_ble_tx);
}

void test_ble_send_over_the_mtu_fails_the_block_and_sends_nothing(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t en = vmh_b(&p, false), val = vmh_i32(&p, 123456), eno = vmh_b(&p, false);
  static const vm_message_send_data_t cfg = {.channel = 0x10u};
  const vmh_blk_t b = {.type = VM_BLK_BLE_SEND, .nin = 1, .in = {vmh_pin(&p, val)}, .nen = 1, .en = {vmh_pin(&p, en)},
                       .on_error = VM_BLK_ERR_CONTINUE, .state = &cfg, .state_len = sizeof(cfg), .has_eno = true, .eno = eno};
  vmh_block(&p, &b);
  vmh_start_scan(&p);
  s_ble_mtu = 5;
  send_again(en);
  TEST_ASSERT_FALSE(vmh_get_b(eno));
  TEST_ASSERT_EQUAL_UINT32(0, s_ble_sends);
  s_ble_mtu = 6;
  send_again(en);
  TEST_ASSERT_TRUE(vmh_get_b(eno));
  TEST_ASSERT_EQUAL_STRING("123456", s_ble_tx);
}

void test_send_on_change_over_the_mtu_fails_once_and_waits_for_the_next_change(void) {
  vmh_prog_t p;
  vmh_init(&p);
  const uint16_t val = vmh_f(&p, 123456.0f), eno = vmh_b(&p, false);
  send_block(&p, VM_BLK_BLE_SEND, vmh_pin(&p, val), VM_ID_NONE, eno, &k_each_change);
  vmh_start_scan(&p);
  s_ble_mtu = 3;
  vmh_pass();
  s_ble_mtu = 100; /* it would fit now, but it is not tried again */
  vmh_passes(3);
  TEST_ASSERT_EQUAL_UINT32(0, s_ble_sends);
  TEST_ASSERT_NULL(vmh_write_f(val, 7.0f));
  vmh_pass();
  TEST_ASSERT_TRUE(vmh_get_b(eno));
  TEST_ASSERT_EQUAL_UINT32(1, s_ble_sends);
  TEST_ASSERT_EQUAL_STRING("7", s_ble_tx);
}
