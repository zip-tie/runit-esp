/**
 * @file sys_power_manager.c
 * @brief Optional runtime power manager (sys_power_manager.md): its lifecycle (started by LAYOUT, stopped by STOP), its
 * settings, and the tick that measures the input, finds the source, asks the USB-PD charger and keeps the budget. The
 * rails and their interceptor are in pwrm_rails.c, the fault responses in pwrm_faults.c, the arithmetic in
 * pwrm_budget.c and pwrm_source.c.
 */
#include "sys_power_manager.h"

#include <string.h>

#include "pwrm_internal.h"
#include "pwrm_source.h"
#include "sys_device_events.h"
#include "sys_power_monitor_contract.h"
#include "sys_power_vreg_contract.h"

ERR_MODULE_DEFINE(MODULE_ID_PWRM, ERR_SYS_POWER_MANAGER_MAP)

#define LIPO_FULL_CELL_MV 4200
// INPUT_OVP only this far above max_mV: a source at the board's limit reads a step of the monitor over it.
#define INPUT_OVP_MARGIN_MV 500u
#define LIPO_CELLS_MIN 2  // the board does not run from one cell
// A USB-PD request the measured input has not reached this long after it was sent is sent again (a charger that took
// none, a sink back on another profile).
#define PD_SETTLE_MS 2000u

/** @brief The budget settings before LAYOUT starts the manager (what get_config answers while stopped). */
static const sys_power_manager_cfg_t k_default_cfg = {
    .mode = SYS_POWER_BUDGET_STRICT, .soft_margin_pct = 20, .source = SYS_POWER_SOURCE_UNKNOWN};
/**
 * @brief The USB-PD setting before one is given: OFF, so nothing is asked of the charger. A start's records give it
 * right after LAYOUT, so the charger is never asked for another profile before the project's.
 */
static const sys_power_pd_t k_default_pd = {.mode = SYS_POWER_PD_OFF, .voltage_mV = 0};

pwrm_state_t g_pwrm U_PSRAM_BSS;  // stopped it is zeroed: the getters answer the defaults

U_RECURSIVE_MUTEX_DEFINE(sys_pwrm_mutex);

/** @brief The periodic tick's timer (board_timer), made at the first start. */
static board_timer_t s_timer;

void pwrm_wake(void) {
  U_RMUTEX_GUARD(sys_pwrm_mutex);
  if (!g_pwrm.running) return;
  g_pwrm.recompute = true;
  board_timer_once(&s_timer, 0);
}

/* ---- Source, USB-PD & LiPo battery ---- */

static sys_power_source_e detect_source(void) {
  if (!sys_io_pin_valid(g_pwrm.layout.usb_ok)) return (sys_power_source_e)g_pwrm.cfg.source;
  bool ext = false, usb = false;
  err_free(sys_io_get_level(g_pwrm.layout.ext_ok, &ext));
  err_free(sys_io_get_level(g_pwrm.layout.usb_ok, &usb));
  if (ext) return g_pwrm.battery.chemistry != SYS_POWER_BATTERY_NONE ? SYS_POWER_SOURCE_BATTERY : SYS_POWER_SOURCE_PSU;
  return usb ? SYS_POWER_SOURCE_USB : SYS_POWER_SOURCE_UNKNOWN;
}

/**
 * @brief The USB-PD sink has new offers (a charger attached or swapped): the profile is asked of it again at once, also
 * when the new offer looks like the old one.
 * @param[in] ev  The event: its source is the sink
 * @param[in] ctx Unused
 * @return NULL
 */
static err_h on_pd_options(const sys_event_t* ev, void* ctx) {
  (void)ctx;
  U_RMUTEX_GUARD(sys_pwrm_mutex);
  if (g_pwrm.running && pwrm_is_pd_sink(ev->key.source)) {
    g_pwrm.pd_req.mV = g_pwrm.pd_req.mA = 0;
    pwrm_wake();
  }
  return NULL;
}

/** @brief Picks the charger's offer for `want_mV` (0: the highest). false: no sink, no answer or none fits. */
static bool pick_offer(uint32_t want_mV, pwrm_offer_t* out) {
  if (!pwrm_has_device(g_pwrm.layout.usb_pd)) return false;
  sys_power_usb_pd_option_t opt[SYS_POWER_USB_PD_OPTIONS_MAX];
  uint8_t count = 0;
  err_h err = sys_power_usb_pd_list_options(g_pwrm.layout.usb_pd, opt, ARRAY_LEN(opt), &count);
  if (err != NULL) {
    err_free(err);
    return false;
  }
  return pwrm_pick_offer(opt, count, want_mV, &g_pwrm.layout, out);
}

/**
 * @brief Whether the measured input missed the last USB-PD request: it had PD_SETTLE_MS to get there and is still off
 *        (pwrm_input_off). Without an input monitor nothing is missed.
 * @param have_input The input was read this tick (read_input).
 * @return True when the request is to be sent again.
 */
static bool pd_missed(bool have_input) {
  if (!pwrm_has_device(g_pwrm.layout.input_device) || !have_input) return false;
  if (xTaskGetTickCount() - g_pwrm.pd_req.at < pdMS_TO_TICKS(PD_SETTLE_MS)) return false;
  return pwrm_input_off((uint32_t)g_pwrm.status.input_mV, g_pwrm.pd_req.mV);
}

/**
 * @brief Asks the USB-PD sink for the profile the PD setting picks on a USB source; the same profile again while the
 *        measured input has not reached it (pd_missed). OFF, the setting until one is given, asks nothing.
 *        PWRM_EV_PD_FIXED only for a new request.
 * @param source The source detected this tick.
 * @param have_input The input was read this tick (read_input).
 */
static void update_pd(sys_power_source_e source, bool have_input) {
  const uint32_t want_mV =
      g_pwrm.pd.mode == SYS_POWER_PD_VOLTAGE ? g_pwrm.pd.voltage_mV : g_pwrm.pd.mode == SYS_POWER_PD_MAX ? 0 : 5000;
  pwrm_offer_t o = {0};
  const bool usb = source == SYS_POWER_SOURCE_USB && pick_offer(want_mV, &o);
  g_pwrm.status.pd_mV = usb ? o.mV : 0;
  g_pwrm.status.pd_mA = usb ? o.mA : 0;
  g_pwrm.status.pd_type = usb ? o.type : SYS_POWER_PD_TYPE_NONE;
  if (!usb || g_pwrm.pd.mode == SYS_POWER_PD_OFF) {
    g_pwrm.pd_req.mV = g_pwrm.pd_req.mA = 0;
    return;
  }
  const bool same = o.mV == g_pwrm.pd_req.mV && o.mA == g_pwrm.pd_req.mA;
  if (same && !pd_missed(have_input)) return;
  g_pwrm.pd_req.mV = o.mV;
  g_pwrm.pd_req.mA = o.mA;
  g_pwrm.pd_req.at = xTaskGetTickCount();
  err_report(SYS_DEVICE_SET(g_pwrm.layout.usb_pd, CONTRACT_PD, OP_SETTINGS, .voltage_mV = o.mV, .current_mA = o.mA));
  if (!same && g_pwrm.pd.mode == SYS_POWER_PD_VOLTAGE && o.mV != g_pwrm.pd.voltage_mV) {
    err_report(SYS_EVENT_PUBLISH(PWRM_EV_PD_FIXED, SYS_DEVICE_ID_NONE, 0, .mV = (int32_t)o.mV));
  }
}

static void update_battery(bool have_input) {
  if (g_pwrm.status.source != SYS_POWER_SOURCE_BATTERY || g_pwrm.battery.chemistry == SYS_POWER_BATTERY_NONE ||
      g_pwrm.battery.cells == 0 || !have_input) {
    g_pwrm.status.battery_pct = SYS_POWER_PCT_UNKNOWN;
    return;
  }
  const uint8_t pct = pwrm_lipo_pct(g_pwrm.status.input_mV / g_pwrm.battery.cells);
  g_pwrm.status.battery_pct = pct;
  if (pwrm_battery_crossed(&g_pwrm.latched.critical, pct, g_pwrm.battery.critical_pct)) PWRM_EMIT(BATTERY_CRITICAL, BATTERY_CRITICAL, .pct = pct);
  if (pwrm_battery_crossed(&g_pwrm.latched.low, pct, g_pwrm.battery.low_pct)) PWRM_EMIT(BATTERY_LOW, BATTERY_LOW, .pct = pct);
}

/* ---- Periodic tick on board_timer ---- */

static void program_input_alerts(uint32_t limit_mA) {
  if (!pwrm_limits_active(&g_pwrm.cfg) || !pwrm_has_device(g_pwrm.layout.input_device) || limit_mA == 0 || limit_mA == g_pwrm.alert_mA) return;
  const uint32_t warn_mA = limit_mA * CONFIG_SYS_POWER_MANAGER_INPUT_WARNING_PCT / 100u;
  err_h err = SYS_DEVICE_SET(g_pwrm.layout.input_device, CONTRACT_PMON, OP_ALERT, .channel = g_pwrm.layout.input_channel,
                             .alert = SYS_POWER_ALERT_OCP_CRITICAL, .threshold_mA = (int32_t)limit_mA);
  ERR_KEEP_FIRST(err, SYS_DEVICE_SET(g_pwrm.layout.input_device, CONTRACT_PMON, OP_ALERT,
                                     .channel = g_pwrm.layout.input_channel, .alert = SYS_POWER_ALERT_OCP_WARNING,
                                     .threshold_mA = (int32_t)warn_mA));
  if (err == NULL) g_pwrm.alert_mA = limit_mA;
  else if (g_pwrm.alert_mA != 0 || !err_drop(&err, ERR_DEV_NOT_FOUND)) err_report(err);
}

static bool read_input(bool* have_input) {
  *have_input = false;
  if (!pwrm_has_device(g_pwrm.layout.input_device)) return true;
  int32_t mV = 0, mA = 0;
  err_h err = SYS_DEVICE_GET(g_pwrm.layout.input_device, CONTRACT_PMON, OP_VOLTAGE, &mV, .channel = g_pwrm.layout.input_channel);
  if (err == NULL) err = SYS_DEVICE_GET(g_pwrm.layout.input_device, CONTRACT_PMON, OP_CURRENT, &mA, .channel = g_pwrm.layout.input_channel);
  if (err_drop(&err, ERR_DEV_SUSPENDED) || (!g_pwrm.input_seen && err_drop(&err, ERR_DEV_NOT_FOUND))) return false;
  if (err == NULL) {
    g_pwrm.input_seen = true;
    g_pwrm.input_error_reported = false;
  } else if (!g_pwrm.input_error_reported) {
    g_pwrm.input_error_reported = true;
    err_report(err);
  } else {
    err_free(err);
  }
  *have_input = err == NULL && mV > 0;
  g_pwrm.status.input_mV = *have_input ? mV : 0;
  g_pwrm.status.input_mA = *have_input ? mA : 0;
  return true;
}

static void update_budget(sys_power_source_e source, bool have_input) {
  if (have_input && (uint32_t)g_pwrm.status.input_mV > g_pwrm.layout.max_mV + INPUT_OVP_MARGIN_MV) {
    if (!g_pwrm.latched.ovp) {
      g_pwrm.latched.ovp = true;
      PWRM_EMIT(OVP, INPUT_OVP, .mV = g_pwrm.status.input_mV);
    }
  } else {
    g_pwrm.latched.ovp = false;
  }

  const bool measured = pwrm_has_device(g_pwrm.layout.input_device);
  uint32_t mV = have_input ? (uint32_t)g_pwrm.status.input_mV : measured ? 0 : g_pwrm.layout.max_mV;
  if (mV > g_pwrm.layout.max_mV) mV = g_pwrm.layout.max_mV;
  const uint32_t mA = pwrm_source_mA(source, &g_pwrm.layout, &g_pwrm.psu, g_pwrm.status.pd_mA);
  const uint32_t budget = (uint32_t)((uint64_t)mV * mA / 1000u);
  g_pwrm.status.source_mV = mV;
  g_pwrm.status.source_mA = mA;
  const uint32_t lim_mA = pwrm_limit_of(&g_pwrm.cfg, mA);
  program_input_alerts(lim_mA > g_pwrm.layout.max_mA ? g_pwrm.layout.max_mA : lim_mA);

  const uint32_t old = g_pwrm.status.budget_mW;
  const uint32_t delta = budget > old ? budget - old : old - budget;
  if (!g_pwrm.recompute && delta < CONFIG_SYS_POWER_MANAGER_BUDGET_STEP_MW && (budget == 0) == (old == 0)) return;
  g_pwrm.recompute = false;
  g_pwrm.status.budget_mW = budget;
  g_pwrm.status.limit_mW = pwrm_limit_of(&g_pwrm.cfg, budget);
  err_report(pwrm_rebalance());
  const pwrm_budget_t b = pwrm_budget_now();
  const uint32_t committed = pwrm_committed_mW(&b, g_pwrm.rails, g_pwrm.rail_count);
  const bool over = pwrm_limits_active(&g_pwrm.cfg) && (committed > g_pwrm.status.limit_mW || g_pwrm.starved);
  if (over && !g_pwrm.latched.over) {
    g_pwrm.latched.over = true;
    err_report(ERR_NEW(ERR_PWRM_BELOW_ALLOCATION, .allocated_mW = committed, .limit_mW = g_pwrm.status.limit_mW));
    PWRM_EMIT(BUDGET_EXCEEDED, BUDGET_EXCEEDED, .limit_mW = (int32_t)g_pwrm.status.limit_mW);
  } else if (!over) {
    g_pwrm.latched.over = false;
  }
}

static void tick(void) {
  U_RMUTEX_GUARD(sys_pwrm_mutex);
  if (!g_pwrm.running) return;
  bool have_input;
  const bool readable = read_input(&have_input);
  const sys_power_source_e source = detect_source();
  if (source != (sys_power_source_e)g_pwrm.status.source) {
    g_pwrm.status.source = (uint8_t)source;
    PWRM_EMIT(SOURCE_CHANGED, SOURCE_CHANGED, .source = source);
  }
  update_pd(source, readable && have_input);
  if (readable) {
    update_budget(source, have_input);
    update_battery(have_input);
  }
  g_pwrm.status.flags = (uint8_t)((pwrm_limits_active(&g_pwrm.cfg) ? SYS_POWER_FLAG_ENABLED : 0) |
                                (g_pwrm.cfg.mode == SYS_POWER_BUDGET_STRICT ? SYS_POWER_FLAG_STRICT : 0) |
                                (g_pwrm.latched.over ? SYS_POWER_FLAG_OVER_BUDGET : 0) |
                                (g_pwrm.input_seen ? SYS_POWER_FLAG_INPUT_SEEN : 0));
}

static void on_tick(void* arg) {
  (void)arg;
  U_RMUTEX_GUARD(sys_pwrm_mutex);
  if (!g_pwrm.running) return;
  tick();
  if (g_pwrm.running) board_timer_start(&s_timer, CONFIG_SYS_POWER_MANAGER_PERIOD_MS);
}

/* ---- Settings ---- */

static err_h check_range(int32_t value, int32_t min, int32_t max) {
  ERR_CHECK_RANGE(value, min, max);
  return NULL;
}

err_h sys_power_manager_set_config(const sys_power_manager_cfg_t* cfg) {
  ERR_CHECK(g_pwrm.running, ERR_PWRM_NOT_READY);
  ERR_TRY(check_range(cfg->mode, SYS_POWER_BUDGET_DISABLED, SYS_POWER_BUDGET_MARGIN));
  ERR_TRY(check_range(cfg->soft_margin_pct, 0, 100));
  ERR_TRY(check_range(cfg->source, SYS_POWER_SOURCE_UNKNOWN, SYS_POWER_SOURCE_BATTERY));
  {
    U_RMUTEX_GUARD(sys_pwrm_mutex);
    g_pwrm.cfg = *cfg;
    g_pwrm.alert_mA = 0;
  }
  pwrm_wake();
  return NULL;
}

err_h sys_power_manager_get_config(sys_power_manager_cfg_t* out) {
  U_RMUTEX_GUARD(sys_pwrm_mutex);
  *out = g_pwrm.running ? g_pwrm.cfg : k_default_cfg;
  return NULL;
}

err_h sys_power_manager_set_pd(const sys_power_pd_t* pd) {
  ERR_CHECK(g_pwrm.running, ERR_PWRM_NOT_READY);
  ERR_TRY(check_range(pd->mode, SYS_POWER_PD_OFF, SYS_POWER_PD_VOLTAGE));
  if (pd->mode == SYS_POWER_PD_VOLTAGE) ERR_TRY(check_range((int32_t)pd->voltage_mV, 1, (int32_t)g_pwrm.layout.max_mV));
  {
    U_RMUTEX_GUARD(sys_pwrm_mutex);
    g_pwrm.pd = *pd;
    if (pd->mode != SYS_POWER_PD_VOLTAGE) g_pwrm.pd.voltage_mV = 0;
    g_pwrm.pd_req.mV = g_pwrm.pd_req.mA = 0;
  }
  pwrm_wake();
  return NULL;
}

err_h sys_power_manager_get_pd(sys_power_pd_t* out) {
  U_RMUTEX_GUARD(sys_pwrm_mutex);
  *out = g_pwrm.running ? g_pwrm.pd : k_default_pd;
  return NULL;
}

err_h sys_power_manager_set_psu(const sys_power_psu_t* psu) {
  ERR_CHECK(g_pwrm.running, ERR_PWRM_NOT_READY);
  if (psu->max_mV != 0 || psu->max_mA != 0) {
    ERR_TRY(check_range((int32_t)psu->max_mV, 1, INT32_MAX));
    ERR_TRY(check_range((int32_t)psu->max_mA, 1, INT32_MAX));
  }
  {
    U_RMUTEX_GUARD(sys_pwrm_mutex);
    g_pwrm.psu = *psu;
  }
  pwrm_wake();
  return NULL;
}

err_h sys_power_manager_get_psu(sys_power_psu_t* out) {
  U_RMUTEX_GUARD(sys_pwrm_mutex);
  *out = g_pwrm.psu;
  return NULL;
}

err_h sys_power_manager_set_battery(const sys_power_battery_t* battery) {
  ERR_CHECK(g_pwrm.running, ERR_PWRM_NOT_READY);
  ERR_TRY(check_range(battery->chemistry, SYS_POWER_BATTERY_NONE, SYS_POWER_BATTERY_LIPO));
  sys_power_battery_t b = {0};
  if (battery->chemistry != SYS_POWER_BATTERY_NONE) {
    ERR_TRY(check_range(battery->cells, LIPO_CELLS_MIN, (int32_t)(g_pwrm.layout.max_mV / LIPO_FULL_CELL_MV)));
    ERR_TRY(check_range(battery->low_pct, 2, 100));
    ERR_TRY(check_range(battery->critical_pct, 1, battery->low_pct - 1));
    b = *battery;
  }
  {
    U_RMUTEX_GUARD(sys_pwrm_mutex);
    g_pwrm.battery = b;
    g_pwrm.latched.low = g_pwrm.latched.critical = false;
  }
  pwrm_wake();
  return NULL;
}

err_h sys_power_manager_get_battery(sys_power_battery_t* out) {
  U_RMUTEX_GUARD(sys_pwrm_mutex);
  *out = g_pwrm.battery;
  return NULL;
}

err_h sys_power_manager_get_status(sys_power_status_t* out) {
  ERR_CHECK(g_pwrm.running, ERR_PWRM_NOT_READY);
  U_RMUTEX_GUARD(sys_pwrm_mutex);
  *out = g_pwrm.status;
  return NULL;
}

/* ---- Lifecycle ---- */

static err_h start_manager(const sys_power_layout_t* layout) {
  memset(&g_pwrm, 0, sizeof(g_pwrm));
  g_pwrm.layout = *layout;
  g_pwrm.cfg = k_default_cfg;
  g_pwrm.pd = k_default_pd;
  g_pwrm.status.battery_pct = SYS_POWER_PCT_UNKNOWN;
  g_pwrm.status.pd_type = SYS_POWER_PD_TYPE_NONE;
  memcpy(g_pwrm.board_responses, k_pwrm_default_responses, SYS_POWER_KIND_COUNT);
  g_pwrm.running = true;

  err_h err = pwrm_rails_intercept();
  if (err != NULL) {
    g_pwrm.running = false;
    return err;
  }

  static const struct { uint32_t tag; sys_event_handler_f fn; sys_event_run_e run; } k_subs[PWRM_SUBS] = {
      {EVT_TAG(MODULE_ID_VREG, SYS_EVENT_ANY_CODE), pwrm_on_fault, SYS_EVENT_RUN_QUEUED_DEVICE},
      {EVT_TAG(MODULE_ID_PMON, SYS_EVENT_ANY_CODE), pwrm_on_fault, SYS_EVENT_RUN_QUEUED_DEVICE},
      {SYS_DEVICE_EV_REMOVED, pwrm_on_device_removed, SYS_EVENT_RUN_QUEUED_DEVICE},
      {SYS_DEVICE_EV_RESET, pwrm_on_device_reset, SYS_EVENT_RUN_INLINE},
      {PD_EV_OPTIONS_CHANGED, on_pd_options, SYS_EVENT_RUN_QUEUED_DEVICE},
  };
  for (uint32_t i = 0; i < ARRAY_LEN(k_subs); i++) {
    err = sys_event_subscribe(
        (sys_event_key_t){.tag = k_subs[i].tag, .source = SYS_EVENT_ANY_SOURCE, .channel = SYS_EVENT_ANY_CHANNEL},
        k_subs[i].fn, NULL, k_subs[i].run, &g_pwrm.subs[i]);
    if (err != NULL) {
      err_free(sys_power_manager_stop());
      return err;
    }
  }

  if (s_timer.fn == NULL) board_timer_init(&s_timer, on_tick, NULL);
  g_pwrm.recompute = true;
  tick();
  board_timer_start(&s_timer, CONFIG_SYS_POWER_MANAGER_PERIOD_MS);
  return NULL;
}

err_h sys_power_manager_stop(void) {
  U_RMUTEX_GUARD(sys_pwrm_mutex);
  if (!g_pwrm.running) return NULL;
  g_pwrm.running = false;
  board_timer_stop(&s_timer);
  for (uint32_t i = 0; i < ARRAY_LEN(g_pwrm.subs); i++) {
    if (g_pwrm.subs[i] != 0) err_free(sys_event_unsubscribe(g_pwrm.subs[i]));
  }
  memset(&g_pwrm, 0, sizeof(g_pwrm));
  return NULL;
}

err_h sys_power_manager_set_layout(const sys_power_layout_t* layout) {
  ERR_TRY(check_range(layout->vreg_efficiency_pct, 1, 100));
  U_RMUTEX_GUARD(sys_pwrm_mutex);
  if (!g_pwrm.running) return start_manager(layout);
  g_pwrm.layout = *layout;
  g_pwrm.alert_mA = 0;
  g_pwrm.input_seen = g_pwrm.input_error_reported = false;
  g_pwrm.recompute = true;
  tick();
  return NULL;
}
