/**
 * @file test_power_manager.c
 * @brief Host tests of sys_power_manager (sys_power_manager.c, pwrm_rails.c, pwrm_faults.c, router/sys_power_manager_router.c) with real
 *        sys_device, sys_system, sys_io_contract, sys_power_contract, sys_event and router.
 */
#include <stdatomic.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kconfig/sys_power_manager.h"
#include "router.h"
#include "sys_device.h"
#include "sys_device_driver.h"
#include "sys_io_contract.h"
#include "sys_power_manager.h"
#include "sys_power_manager_router.h"
#include "sys_power_monitor_contract.h"
#include "sys_power_usb_pd_contract.h"
#include "sys_power_vreg_contract.h"
#include "sys_system.h"

#include "host_freertos.h"
#include "host_err.h"
#include "host_events.h"
#include "host_test.h"

extern SemaphoreHandle_t sys_pwrm_mutex;

#define DEV_BUS   1u
#define DEV_RAIL1 2u
#define DEV_RAIL2 3u

SYS_DEVICE_TYPE_DECLARE(PMMOCK, 0x7F21)

typedef struct __attribute__((packed)) {
  uint8_t dummy;
} pmmock_cfg_t;

typedef struct {
  uint8_t id;
  uint8_t pin_level[4];
  int32_t ch_mV[2];
  int32_t ch_mA[2];
  uint8_t vreg_en;
  uint32_t vreg_mV;
  uint32_t vreg_mA;
  pd_settings_args_t pd;
  int resets;
  atomic_int alerts;
  atomic_int requests;
  bool pd_ignored;
  bool fail_voltage;         /**< The VOLTAGE write fails */
  SemaphoreHandle_t gate;    /**< The VOLTAGE write waits for it first; NULL: no wait */
} pmmock_t;

#define SYS_DEVICE_CTX pmmock_t

static pmmock_t* s_mock[SYS_DEVICE_COUNT];

static const sys_power_usb_pd_option_t k_pd_opts[] = {
    {.slot = 1, .type = SYS_POWER_USB_PD_OPTION_FIXED, .min_mV = 5000, .max_mV = 5000, .max_mA = 3000},
    {.slot = 2, .type = SYS_POWER_USB_PD_OPTION_FIXED, .min_mV = 9000, .max_mV = 9000, .max_mA = 3000},
    {.slot = 3, .type = SYS_POWER_USB_PD_OPTION_FIXED, .min_mV = 15000, .max_mV = 15000, .max_mA = 3000},
};

OP_DECLARE_READ(CONTRACT_IO, OP_LEVEL) {
  return CMD_REPLY(CONTRACT_IO, OP_LEVEL, .pin = args->pin, .level = c->pin_level[args->pin & 3u]);
}

OP_DECLARE_READ(CONTRACT_PMON, OP_VOLTAGE) {
  return CMD_REPLY(CONTRACT_PMON, OP_VOLTAGE, c->ch_mV[args->channel & 1u]);
}

OP_DECLARE_READ(CONTRACT_PMON, OP_CURRENT) {
  return CMD_REPLY(CONTRACT_PMON, OP_CURRENT, c->ch_mA[args->channel & 1u]);
}

OP_DECLARE_WRITE(CONTRACT_PMON, OP_ALERT) {
  atomic_fetch_add(&c->alerts, 1);
  (void)args;
  return NULL;
}

OP_DECLARE_WRITE(CONTRACT_VREG, OP_ENABLE) {
  c->vreg_en = args->enable;
  return NULL;
}

OP_DECLARE_WRITE(CONTRACT_VREG, OP_VOLTAGE) {
  if (c->gate != NULL) {
    (void)xSemaphoreTake(c->gate, portMAX_DELAY);
  }
  ERR_CHECK(!c->fail_voltage, ERR_BAD_ARG);
  c->vreg_mV = args->voltage_mV;
  return NULL;
}

OP_DECLARE_WRITE(CONTRACT_VREG, OP_CURRENT) {
  c->vreg_mA = args->current_mA;
  return NULL;
}

OP_DECLARE_READ(CONTRACT_PD, OP_OPTIONS) {
  return cmd_reply(out, k_pd_opts, sizeof k_pd_opts);
}

OP_DECLARE_WRITE(CONTRACT_PD, OP_SETTINGS) {
  c->pd = *args;
  atomic_fetch_add(&c->requests, 1);
  if (!c->pd_ignored) {
    c->ch_mV[0] = (int32_t)args->voltage_mV;
  }
  return NULL;
}

OP_DECLARE_WRITE(CONTRACT_SYS_DEVICE, OP_RESET) {
  c->resets++;
  c->vreg_en = 0;
  c->vreg_mV = 5000;
  c->vreg_mA = 1000;
  return NULL;
}

static err_h pmmock_create(uint8_t id, pmmock_t* c, const pmmock_cfg_t* cfg) {
  (void)cfg;
  c->id = id;
  c->ch_mV[0] = 12000;
  c->vreg_mV = 5000;
  c->vreg_mA = 1000;
  s_mock[id] = c;
  return NULL;
}

static err_h pmmock_suspend(pmmock_t* c) {
  c->vreg_en = 0;
  return NULL;
}

static err_h pmmock_resume(pmmock_t* c) {
  (void)c;
  return NULL;
}

static const sys_device_op_t k_pmmock_ops[] = {
    OP_ENTRY_W(CONTRACT_SYS_DEVICE, OP_RESET),
    OP_ENTRY_R(CONTRACT_IO, OP_LEVEL),
    OP_ENTRY_R(CONTRACT_PMON, OP_VOLTAGE),
    OP_ENTRY_R(CONTRACT_PMON, OP_CURRENT),
    OP_ENTRY_W(CONTRACT_PMON, OP_ALERT),
    OP_ENTRY_W(CONTRACT_VREG, OP_ENABLE),
    OP_ENTRY_W(CONTRACT_VREG, OP_VOLTAGE),
    OP_ENTRY_W(CONTRACT_VREG, OP_CURRENT),
    OP_ENTRY_R(CONTRACT_PD, OP_OPTIONS),
    OP_ENTRY_W(CONTRACT_PD, OP_SETTINGS),
};

SYS_DEVICE_TYPE_DEFINE(PMMOCK, pmmock_cfg_t, pmmock_create, pmmock_suspend, pmmock_resume, k_pmmock_ops)

/** @brief The manager's events since setUp. */
static host_events_t s_events;

/** @brief How many events of `tag` came. */
static uint32_t events_of(uint32_t tag) {
  return host_events_of(&s_events, SYS_EVENT_FILTER(tag));
}

static void create_mock(uint8_t id) {
  uint8_t frame[SYS_DEVICE_CREATE_HDR + sizeof(pmmock_cfg_t)] = {0};
  const uint16_t type = PMMOCK_TYPE;
  memcpy(frame, &type, sizeof type);
  TEST_ASSERT_NULL(sys_device_write(id, CONTRACT_SYS_DEVICE_OP_CREATE, frame, sizeof frame));
}

static bool is_suspended(uint8_t id) {
  sys_device_info_t info = {0};
  TEST_ASSERT_NULL(SYS_DEVICE_GET(id, CONTRACT_SYS_DEVICE, OP_INFO, &info));
  return info.suspended != 0;
}

static sys_power_layout_t base_layout(void) {
  return (sys_power_layout_t){
      .max_mV = 10000,
      .max_mA = 5000,
      .reserve_mW = 2000,
      .unknown_source_mA = 1000,
      .vreg_efficiency_pct = 100,
      .input_device = SYS_DEVICE_ID_NONE,
      .input_channel = 0,
      .usb_pd = SYS_DEVICE_ID_NONE,
      .usb_ok = SYS_IO_PIN_NONE,
      .ext_ok = SYS_IO_PIN_NONE,
  };
}

void setUp(void) {
  host_events_listen(&s_events, SYS_EVENT_FILTER(EVT_TAG(MODULE_ID_PWRM, SYS_EVENT_ANY_CODE)));
  memset(s_mock, 0, sizeof s_mock);
  err_free(sys_system_leave_safe_state());
}

void tearDown(void) {
  TEST_ASSERT_NULL(sys_power_manager_stop());
  err_free(sys_system_leave_safe_state());
  err_free(sys_device_sweep(CONTRACT_SYS_DEVICE_OP_REMOVE));
  host_idle();
  host_events_stop(&s_events);
}

void test_stopped_until_layout_auto_start_and_stop(void) {
  sys_power_status_t st;
  TEST_ASSERT_ERR_IS(ERR_PWRM_NOT_READY, sys_power_manager_get_status(&st));

  const sys_power_layout_t lay = base_layout();
  TEST_ASSERT_NULL(sys_power_manager_set_layout(&lay));
  TEST_ASSERT_NULL(sys_power_manager_get_status(&st));
  TEST_ASSERT_EQUAL_UINT32(10000, st.budget_mW);
  TEST_ASSERT_EQUAL_UINT32(10000, st.limit_mW);

  TEST_ASSERT_NULL(sys_power_manager_stop());
  TEST_ASSERT_ERR_IS(ERR_PWRM_NOT_READY, sys_power_manager_get_status(&st));
}

void test_stopped_reads_the_default_config(void) {
  const sys_power_layout_t lay = base_layout();
  TEST_ASSERT_NULL(sys_power_manager_set_layout(&lay));
  const sys_power_manager_cfg_t cfg = {.mode = SYS_POWER_BUDGET_DISABLED, .soft_margin_pct = 5};
  TEST_ASSERT_NULL(sys_power_manager_set_config(&cfg));
  const sys_power_pd_t pd9 = {.mode = SYS_POWER_PD_VOLTAGE, .voltage_mV = 9000};
  TEST_ASSERT_NULL(sys_power_manager_set_pd(&pd9));
  TEST_ASSERT_NULL(sys_power_manager_stop());

  sys_power_manager_cfg_t got;
  TEST_ASSERT_NULL(sys_power_manager_get_config(&got));
  TEST_ASSERT_EQUAL_UINT8(SYS_POWER_BUDGET_STRICT, got.mode);
  TEST_ASSERT_EQUAL_UINT8(20, got.soft_margin_pct);
  sys_power_pd_t pd;
  TEST_ASSERT_NULL(sys_power_manager_get_pd(&pd));
  TEST_ASSERT_EQUAL_UINT8(SYS_POWER_PD_OFF, pd.mode);
  TEST_ASSERT_EQUAL_UINT32(0, pd.voltage_mV);
}

void test_runtime_rail_add_remove_and_auto_remove(void) {
  create_mock(DEV_RAIL1);
  const sys_power_layout_t lay = base_layout();
  TEST_ASSERT_NULL(sys_power_manager_set_layout(&lay));

  sys_power_response_row_t rows[4];
  uint8_t count = 0;
  TEST_ASSERT_NULL(sys_power_manager_get_matrix(rows, 4, &count));
  TEST_ASSERT_EQUAL_UINT8(1, count);

  const sys_power_rail_t r = {.vreg = DEV_RAIL1, .monitor_device = SYS_DEVICE_ID_NONE, .min_mA = 200};
  TEST_ASSERT_NULL(sys_power_manager_add_rail(&r));
  err_h dup = sys_power_manager_add_rail(&r);
  TEST_ASSERT_EQUAL_HEX32(ERR_PWRM_RAIL_TAKEN, err_tag(dup));
  TEST_ASSERT_EQUAL_UINT8(DEV_RAIL1, ERR_DATA(dup, ERR_PWRM_RAIL_TAKEN)->id);
  err_free(dup);

  TEST_ASSERT_NULL(sys_power_manager_get_matrix(rows, 4, &count));
  TEST_ASSERT_EQUAL_UINT8(2, count);

  const sys_power_rail_ref_t ref = {.vreg = DEV_RAIL1};
  TEST_ASSERT_NULL(sys_power_manager_remove_rail(&ref));
  TEST_ASSERT_NULL(sys_power_manager_get_matrix(rows, 4, &count));
  TEST_ASSERT_EQUAL_UINT8(1, count);

  TEST_ASSERT_NULL(sys_power_manager_add_rail(&r));
  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_SYS_DEVICE, OP_REMOVE));
  host_ms(30);
  TEST_ASSERT_NULL(sys_power_manager_get_matrix(rows, 4, &count));
  TEST_ASSERT_EQUAL_UINT8(1, count);
}

void test_three_budget_modes_and_interceptor_clamping(void) {
  create_mock(DEV_RAIL1);
  const sys_power_layout_t lay = base_layout();
  TEST_ASSERT_NULL(sys_power_manager_set_layout(&lay));
  const sys_power_rail_t r = {.vreg = DEV_RAIL1, .monitor_device = SYS_DEVICE_ID_NONE, .min_mA = 200};
  TEST_ASSERT_NULL(sys_power_manager_add_rail(&r));

  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_VREG, OP_VOLTAGE, .voltage_mV = 5000));
  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_VREG, OP_ENABLE, .enable = 1));

  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_VREG, OP_CURRENT, .current_mA = 3000));
  TEST_ASSERT_EQUAL_UINT32(1600, s_mock[DEV_RAIL1]->vreg_mA);
  host_ms(20);
  TEST_ASSERT_EQUAL_UINT32(1, events_of(PWRM_EV_LIMIT_REACHED));

  const sys_power_manager_cfg_t cfg_m = {.mode = SYS_POWER_BUDGET_MARGIN, .soft_margin_pct = 25};
  TEST_ASSERT_NULL(sys_power_manager_set_config(&cfg_m));
  host_ms(30);
  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_VREG, OP_CURRENT, .current_mA = 3000));
  TEST_ASSERT_EQUAL_UINT32(2100, s_mock[DEV_RAIL1]->vreg_mA);

  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_VREG, OP_VOLTAGE, .voltage_mV = 10000));
  TEST_ASSERT_EQUAL_UINT32(10000, s_mock[DEV_RAIL1]->vreg_mV);
  TEST_ASSERT_EQUAL_UINT32(1050, s_mock[DEV_RAIL1]->vreg_mA);

  const sys_power_manager_cfg_t cfg_d = {.mode = SYS_POWER_BUDGET_DISABLED, .soft_margin_pct = 25};
  TEST_ASSERT_NULL(sys_power_manager_set_config(&cfg_d));
  host_ms(30);
  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_VREG, OP_CURRENT, .current_mA = 4000));
  TEST_ASSERT_EQUAL_UINT32(4000, s_mock[DEV_RAIL1]->vreg_mA);
}

void test_voltage_clamps_when_below_min_mA_and_auto_rails_split_pool(void) {
  create_mock(DEV_RAIL1);
  create_mock(DEV_RAIL2);
  sys_power_layout_t lay = base_layout();
  lay.unknown_source_mA = 500;
  lay.reserve_mW = 3000;
  TEST_ASSERT_NULL(sys_power_manager_set_layout(&lay));

  const sys_power_rail_t r1 = {.vreg = DEV_RAIL1, .monitor_device = SYS_DEVICE_ID_NONE, .min_mA = 500};
  const sys_power_rail_t r2 = {.vreg = DEV_RAIL2, .monitor_device = SYS_DEVICE_ID_NONE, .min_mA = 100};
  TEST_ASSERT_NULL(sys_power_manager_add_rail(&r1));
  TEST_ASSERT_NULL(sys_power_manager_add_rail(&r2));

  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_VREG, OP_VOLTAGE, .voltage_mV = 2000));
  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_VREG, OP_CURRENT, .current_mA = 500));
  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_VREG, OP_ENABLE, .enable = 1));
  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_VREG, OP_VOLTAGE, .voltage_mV = 8000));
  TEST_ASSERT_EQUAL_UINT32(4000, s_mock[DEV_RAIL1]->vreg_mV);
  TEST_ASSERT_EQUAL_UINT32(500, s_mock[DEV_RAIL1]->vreg_mA);

  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL2, CONTRACT_VREG, OP_VOLTAGE, .voltage_mV = 5000));
  err_h e = SYS_DEVICE_SET(DEV_RAIL2, CONTRACT_VREG, OP_ENABLE, .enable = 1);
  TEST_ASSERT_EQUAL_HEX32(ERR_PWRM_BUDGET_EXCEEDED, err_root_tag(e));
  err_free(e);
}

void test_source_detection_pd_and_lipo_curve(void) {
  create_mock(DEV_BUS);
  s_mock[DEV_BUS]->pin_level[0] = 1;
  s_mock[DEV_BUS]->ch_mV[0] = 15000;

  sys_power_layout_t lay = {
      .max_mV = 20000, .max_mA = 5000, .reserve_mW = 1000, .unknown_source_mA = 500, .vreg_efficiency_pct = 100,
      .input_device = DEV_BUS, .input_channel = 0, .usb_pd = DEV_BUS,
      .usb_ok = {.device = DEV_BUS, .pin = 0}, .ext_ok = {.device = DEV_BUS, .pin = 1},
  };
  TEST_ASSERT_NULL(sys_power_manager_set_layout(&lay));
  const sys_power_pd_t max = {.mode = SYS_POWER_PD_MAX};
  TEST_ASSERT_NULL(sys_power_manager_set_pd(&max));
  host_ms(40);

  sys_power_status_t st;
  TEST_ASSERT_NULL(sys_power_manager_get_status(&st));
  TEST_ASSERT_EQUAL_UINT8(SYS_POWER_SOURCE_USB, st.source);
  TEST_ASSERT_EQUAL_UINT32(15000, st.pd_mV);
  TEST_ASSERT_EQUAL_UINT32(3000, st.pd_mA);
  TEST_ASSERT_EQUAL_UINT32(45000, st.budget_mW);

  const sys_power_pd_t pd12 = {.mode = SYS_POWER_PD_VOLTAGE, .voltage_mV = 12000};
  TEST_ASSERT_NULL(sys_power_manager_set_pd(&pd12));
  host_ms(40);
  TEST_ASSERT_EQUAL_UINT32(9000, s_mock[DEV_BUS]->pd.voltage_mV);
  TEST_ASSERT_EQUAL_UINT32(1, events_of(PWRM_EV_PD_FIXED));

  const sys_power_battery_t bat = {.chemistry = SYS_POWER_BATTERY_LIPO, .cells = 3, .low_pct = 25, .critical_pct = 12};
  TEST_ASSERT_NULL(sys_power_manager_set_battery(&bat));
  s_mock[DEV_BUS]->pin_level[1] = 1;
  s_mock[DEV_BUS]->ch_mV[0] = 3 * 3840;
  host_ms(80);
  TEST_ASSERT_NULL(sys_power_manager_get_status(&st));
  TEST_ASSERT_EQUAL_UINT8(SYS_POWER_SOURCE_BATTERY, st.source);
  TEST_ASSERT_EQUAL_UINT8(50, st.battery_pct);

  s_mock[DEV_BUS]->ch_mV[0] = 3 * 3690;
  host_ms(CONFIG_SYS_POWER_MANAGER_PERIOD_MS + 20u);
  TEST_ASSERT_EQUAL_UINT32(1, events_of(PWRM_EV_BATTERY_LOW));
  TEST_ASSERT_EQUAL_UINT32(1, events_of(PWRM_EV_BATTERY_CRITICAL));
}

void test_unified_fault_event_codes_and_response_matrix(void) {
  create_mock(DEV_RAIL1);
  const sys_power_layout_t lay = base_layout();
  TEST_ASSERT_NULL(sys_power_manager_set_layout(&lay));
  const sys_power_rail_t r = {.vreg = DEV_RAIL1, .monitor_device = DEV_RAIL1, .monitor_channel = 0, .min_mA = 200};
  TEST_ASSERT_NULL(sys_power_manager_add_rail(&r));

  sys_power_response_row_t row = {.target = DEV_RAIL1};
  row.responses[SYS_POWER_KIND_OVP] = SYS_POWER_RESPONSE_RESET;
  row.responses[SYS_POWER_KIND_OCP_CRITICAL] = SYS_POWER_RESPONSE_DISABLE;
  row.responses[SYS_POWER_KIND_SPC] = SYS_POWER_RESPONSE_SAFE_STATE;
  TEST_ASSERT_NULL(sys_power_manager_set_matrix(&row, 1));

  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(VREG_EV_OVP, DEV_RAIL1, 0, .mV = 21000));
  host_ms(30);
  TEST_ASSERT_EQUAL_INT(1, s_mock[DEV_RAIL1]->resets);
  TEST_ASSERT_FALSE(is_suspended(DEV_RAIL1));

  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(PMON_EV_OCP_CRITICAL, DEV_RAIL1, 0, .mA = 4500));
  host_ms(30);
  TEST_ASSERT_TRUE(is_suspended(DEV_RAIL1));

  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(VREG_EV_SCP, DEV_RAIL1, 0));
  host_ms(30);
  uint8_t reason = 0;
  uint32_t for_ms = 0;
  sys_system_safe_state_get(&reason, &for_ms);
  TEST_ASSERT_EQUAL_UINT8(SYS_SAFE_POWER, reason);
}

void test_efficiency_rebalance_return_to_auto_and_settle_rollback(void) {
  create_mock(DEV_RAIL1);
  create_mock(DEV_RAIL2);
  sys_power_layout_t lay = base_layout();
  lay.vreg_efficiency_pct = 90;
  TEST_ASSERT_NULL(sys_power_manager_set_layout(&lay));

  const sys_power_rail_t r1 = {.vreg = DEV_RAIL1, .monitor_device = SYS_DEVICE_ID_NONE, .min_mA = 100};
  const sys_power_rail_t r2 = {.vreg = DEV_RAIL2, .monitor_device = SYS_DEVICE_ID_NONE, .min_mA = 100};
  TEST_ASSERT_NULL(sys_power_manager_add_rail(&r1));
  TEST_ASSERT_NULL(sys_power_manager_add_rail(&r2));

  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_VREG, OP_VOLTAGE, .voltage_mV = 5000));
  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_VREG, OP_ENABLE, .enable = 1));
  TEST_ASSERT_EQUAL_UINT32(1440, s_mock[DEV_RAIL1]->vreg_mA);

  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL2, CONTRACT_VREG, OP_VOLTAGE, .voltage_mV = 5000));
  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL2, CONTRACT_VREG, OP_ENABLE, .enable = 1));
  TEST_ASSERT_EQUAL_UINT32(720, s_mock[DEV_RAIL1]->vreg_mA);
  TEST_ASSERT_EQUAL_UINT32(720, s_mock[DEV_RAIL2]->vreg_mA);

  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_VREG, OP_CURRENT, .current_mA = 1000));
  TEST_ASSERT_EQUAL_UINT32(1000, s_mock[DEV_RAIL1]->vreg_mA);
  TEST_ASSERT_EQUAL_UINT32(440, s_mock[DEV_RAIL2]->vreg_mA);

  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_VREG, OP_CURRENT, .current_mA = 0));
  TEST_ASSERT_EQUAL_UINT32(720, s_mock[DEV_RAIL1]->vreg_mA);
  TEST_ASSERT_EQUAL_UINT32(720, s_mock[DEV_RAIL2]->vreg_mA);

  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_SYS_DEVICE, OP_SUSPEND));
  err_h e = SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_VREG, OP_CURRENT, .current_mA = 1000);
  TEST_ASSERT_EQUAL_HEX32(ERR_DEV_SUSPENDED, err_root_tag(e));
  err_free(e);
  TEST_ASSERT_EQUAL_UINT32(720, s_mock[DEV_RAIL2]->vreg_mA);
}

void test_a_refused_return_to_auto_changes_neither_the_rail_nor_the_others(void) {
  create_mock(DEV_RAIL1);
  create_mock(DEV_RAIL2);
  const sys_power_layout_t lay = base_layout();  // 8 W for the rails
  TEST_ASSERT_NULL(sys_power_manager_set_layout(&lay));
  const sys_power_rail_t r1 = {.vreg = DEV_RAIL1, .monitor_device = SYS_DEVICE_ID_NONE, .min_mA = 100};
  const sys_power_rail_t r2 = {.vreg = DEV_RAIL2, .monitor_device = SYS_DEVICE_ID_NONE, .min_mA = 1000};
  TEST_ASSERT_NULL(sys_power_manager_add_rail(&r1));
  TEST_ASSERT_NULL(sys_power_manager_add_rail(&r2));
  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_VREG, OP_VOLTAGE, .voltage_mV = 5000));
  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_VREG, OP_CURRENT, .current_mA = 200));
  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_VREG, OP_ENABLE, .enable = 1));
  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL2, CONTRACT_VREG, OP_VOLTAGE, .voltage_mV = 5000));
  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL2, CONTRACT_VREG, OP_ENABLE, .enable = 1));
  TEST_ASSERT_EQUAL_UINT32(1400, s_mock[DEV_RAIL2]->vreg_mA);

  /* Two equal shares are 800 mA: below the least of the second rail. */
  err_h e = SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_VREG, OP_CURRENT, .current_mA = 0);
  TEST_ASSERT_EQUAL_HEX32(ERR_PWRM_BUDGET_EXCEEDED, err_root_tag(e));
  err_free(e);

  sys_power_status_t st;
  TEST_ASSERT_NULL(sys_power_manager_get_status(&st));
  TEST_ASSERT_EQUAL_UINT32(200, s_mock[DEV_RAIL1]->vreg_mA);
  TEST_ASSERT_EQUAL_UINT32(1400, s_mock[DEV_RAIL2]->vreg_mA);
  TEST_ASSERT_EQUAL_UINT32(10000, st.allocated_mW);
}

/** @brief The manager with DEV_RAIL1 on at 5 V and 1.5 A, a user current: 7.5 W of the 8 W the rails have. */
static void one_fixed_rail(void) {
  create_mock(DEV_RAIL1);
  const sys_power_layout_t lay = base_layout();
  TEST_ASSERT_NULL(sys_power_manager_set_layout(&lay));
  const sys_power_rail_t r1 = {.vreg = DEV_RAIL1, .monitor_device = SYS_DEVICE_ID_NONE, .min_mA = 100};
  TEST_ASSERT_NULL(sys_power_manager_add_rail(&r1));
  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_VREG, OP_VOLTAGE, .voltage_mV = 5000));
  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_VREG, OP_CURRENT, .current_mA = 1500));
  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_VREG, OP_ENABLE, .enable = 1));
}

/** @brief What the manager says the rails take, the reserve included, after it counted again. */
static uint32_t allocated_mW(void) {
  const sys_power_manager_cfg_t cfg = {.mode = SYS_POWER_BUDGET_STRICT};
  TEST_ASSERT_NULL(sys_power_manager_set_config(&cfg));
  host_ms(30);
  sys_power_status_t st;
  TEST_ASSERT_NULL(sys_power_manager_get_status(&st));
  return st.allocated_mW;
}

void test_a_voltage_the_regulator_refuses_gives_its_current_back(void) {
  one_fixed_rail();
  s_mock[DEV_RAIL1]->fail_voltage = true;

  err_free(SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_VREG, OP_VOLTAGE, .voltage_mV = 10000));  // room for 800 mA of its 1500

  TEST_ASSERT_EQUAL_UINT32(1500, s_mock[DEV_RAIL1]->vreg_mA);
  TEST_ASSERT_EQUAL_UINT32(9500, allocated_mW());
}

void test_a_voltage_another_rail_has_no_room_for_gives_the_current_back(void) {
  one_fixed_rail();
  create_mock(DEV_RAIL2);
  const sys_power_rail_t r2 = {.vreg = DEV_RAIL2, .monitor_device = SYS_DEVICE_ID_NONE, .min_mA = 100};
  TEST_ASSERT_NULL(sys_power_manager_add_rail(&r2));
  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL2, CONTRACT_VREG, OP_VOLTAGE, .voltage_mV = 5000));
  TEST_ASSERT_NULL(SYS_DEVICE_SET(DEV_RAIL2, CONTRACT_VREG, OP_ENABLE, .enable = 1));
  TEST_ASSERT_EQUAL_UINT32(100, s_mock[DEV_RAIL2]->vreg_mA);

  /* 7 V leaves 1142 mA for the first rail and 6 mW for the second, below its least. */
  err_h e = SYS_DEVICE_SET(DEV_RAIL1, CONTRACT_VREG, OP_VOLTAGE, .voltage_mV = 7000);
  TEST_ASSERT_EQUAL_HEX32(ERR_PWRM_BUDGET_EXCEEDED, err_root_tag(e));
  err_free(e);

  TEST_ASSERT_EQUAL_UINT32(5000, s_mock[DEV_RAIL1]->vreg_mV);
  TEST_ASSERT_EQUAL_UINT32(1500, s_mock[DEV_RAIL1]->vreg_mA);
  TEST_ASSERT_EQUAL_UINT32(100, s_mock[DEV_RAIL2]->vreg_mA);
}

/** @brief A VREG write of DEV_RAIL1 made on a task of its own. */
typedef struct {
  uint16_t op;
  uint32_t value;
  err_h err;
  bool done;
} rail_write_t;

static void rail_write_task(void* arg) {
  rail_write_t* w = arg;
  w->err = sys_device_write(DEV_RAIL1, w->op, &w->value, sizeof w->value);
  w->done = true;
  vTaskDelete(NULL);
}

void test_two_writes_of_a_rail_at_once_leave_the_state_of_the_one_that_worked(void) {
  one_fixed_rail();
  static StaticSemaphore_t buf;
  pmmock_t* m = s_mock[DEV_RAIL1];
  m->gate = xSemaphoreCreateBinaryStatic(&buf);
  m->fail_voltage = true;
  rail_write_t volts = {.op = CONTRACT_VREG_OP_VOLTAGE, .value = 10000};
  rail_write_t amps = {.op = CONTRACT_VREG_OP_CURRENT, .value = 500};
  TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(rail_write_task, "volts", 4096, &volts, 5, NULL));
  host_idle();
  TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(rail_write_task, "amps", 4096, &amps, 5, NULL));
  host_idle();

  (void)xSemaphoreGive(m->gate);
  host_idle();
  m->gate = NULL;

  TEST_ASSERT_TRUE(volts.done && amps.done);
  TEST_ASSERT_NOT_NULL(volts.err);
  err_free(volts.err);
  TEST_ASSERT_NULL(amps.err);
  TEST_ASSERT_EQUAL_UINT32(500, m->vreg_mA);
  TEST_ASSERT_EQUAL_UINT32(4500, allocated_mW());  // 5 V at 500 mA, and the reserve
}

static void psu_task(void* arg) {
  const sys_power_psu_t psu = {.max_mV = 12000, .max_mA = 3000};
  *(err_h*)arg = sys_power_manager_set_psu(&psu);
  vTaskDelete(NULL);
}

void test_a_setting_that_waits_while_the_manager_stops_is_refused(void) {
  const sys_power_layout_t lay = base_layout();
  TEST_ASSERT_NULL(sys_power_manager_set_layout(&lay));
  err_h err = NULL;
  (void)xSemaphoreTakeRecursive(sys_pwrm_mutex, portMAX_DELAY);
  TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(psu_task, "psu", 4096, &err, 5, NULL));
  host_idle();
  TEST_ASSERT_NULL(sys_power_manager_stop());
  (void)xSemaphoreGiveRecursive(sys_pwrm_mutex);

  host_idle();

  TEST_ASSERT_ERR_IS(ERR_PWRM_NOT_READY, err);
  sys_power_psu_t psu;
  TEST_ASSERT_NULL(sys_power_manager_get_psu(&psu));
  TEST_ASSERT_EQUAL_UINT32(0, psu.max_mA);
}

void test_reset_pd_offers_missed_pd_ovp_hysteresis_and_router(void) {
  create_mock(DEV_BUS);
  create_mock(DEV_RAIL1);
  s_mock[DEV_BUS]->ch_mV[0] = 15000;
  sys_power_layout_t lay = base_layout();
  lay.max_mV = 15000;
  lay.input_device = DEV_BUS;
  lay.usb_pd = DEV_BUS;
  TEST_ASSERT_NULL(sys_power_manager_set_layout(&lay));

  /* Router MATRIX read/write and bad-length rejection. */
  uint8_t ans[256];
  cmd_out_t out = {.data = ans, .cap = sizeof ans};
  const uint8_t rd_mat[] = {MODULE_ID_PWRM, CMD_DIR_READ, PWRM_OP_MATRIX};
  TEST_ASSERT_NULL(router_route((cmd_in_t){rd_mat, sizeof rd_mat}, &out));
  TEST_ASSERT_EQUAL_UINT32(sizeof(sys_power_response_row_t), out.len);

  const uint8_t bad_mat[] = {MODULE_ID_PWRM, CMD_DIR_WRITE, PWRM_OP_MATRIX, 1, 2, 3};
  out.len = 0;
  err_h e = router_route((cmd_in_t){bad_mat, sizeof bad_mat}, &out);
  TEST_ASSERT_NOT_NULL(e);
  TEST_ASSERT_EQUAL_HEX32(ERR_CMD_BAD_LEN, err_root_tag(e));
  err_free(e);

  /* PD OFF asks nothing; setting PD_MAX asks once; PD_EV_OPTIONS_CHANGED asks again; a missed PD request is sent again. */
  const sys_power_manager_cfg_t cfg = {.mode = SYS_POWER_BUDGET_STRICT, .source = SYS_POWER_SOURCE_USB};
  TEST_ASSERT_NULL(sys_power_manager_set_config(&cfg));
  host_ms(200);
  TEST_ASSERT_EQUAL_INT(0, atomic_load(&s_mock[DEV_BUS]->requests));

  const sys_power_pd_t max = {.mode = SYS_POWER_PD_MAX};
  TEST_ASSERT_NULL(sys_power_manager_set_pd(&max));
  host_ms(40);
  TEST_ASSERT_EQUAL_INT(1, atomic_load(&s_mock[DEV_BUS]->requests));
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(PD_EV_OPTIONS_CHANGED, DEV_BUS, 0));
  host_ms(40);
  TEST_ASSERT_EQUAL_INT(2, atomic_load(&s_mock[DEV_BUS]->requests));

  s_mock[DEV_BUS]->pd_ignored = true;
  const sys_power_pd_t pd9 = {.mode = SYS_POWER_PD_VOLTAGE, .voltage_mV = 9000};
  TEST_ASSERT_NULL(sys_power_manager_set_pd(&pd9));
  host_ms(40);
  TEST_ASSERT_EQUAL_INT(3, atomic_load(&s_mock[DEV_BUS]->requests));
  s_mock[DEV_BUS]->pd_ignored = false;
  host_ms(CONFIG_SYS_POWER_MANAGER_PD_SETTLE_MS + CONFIG_SYS_POWER_MANAGER_PERIOD_MS + 20u);
  TEST_ASSERT_EQUAL_INT(4, atomic_load(&s_mock[DEV_BUS]->requests));

  /* INPUT_OVP above max_mV + 500 mV. */
  s_mock[DEV_BUS]->ch_mV[0] = 15500;
  host_ms(CONFIG_SYS_POWER_MANAGER_PERIOD_MS + 20u);
  TEST_ASSERT_EQUAL_UINT32(0, events_of(PWRM_EV_INPUT_OVP));
  s_mock[DEV_BUS]->ch_mV[0] = 15600;
  host_ms(CONFIG_SYS_POWER_MANAGER_PERIOD_MS + 20u);
  TEST_ASSERT_EQUAL_UINT32(1, events_of(PWRM_EV_INPUT_OVP));

  /* Router STOP stops manager. */
  const uint8_t stop_req[] = {MODULE_ID_PWRM, CMD_DIR_WRITE, PWRM_OP_STOP};
  out.len = 0;
  TEST_ASSERT_NULL(router_route((cmd_in_t){stop_req, sizeof stop_req}, &out));
  sys_power_status_t st;
  TEST_ASSERT_ERR_IS(ERR_PWRM_NOT_READY, sys_power_manager_get_status(&st));
}
