/**
 * @file pwrm_faults.c
 * @brief The power manager's answer to faults (pwrm_internal.h): the response matrix, and the events of the regulators,
 * the monitors and the USB-PD sink mapped to a rail or to the board.
 */

#include <string.h>

#include "pwrm_internal.h"
#include "sys_system.h"

/** @brief The target of an event that is neither a rail's nor the board's. */
#define NO_TARGET (-2)

const uint8_t k_pwrm_default_responses[SYS_POWER_KIND_COUNT] = {
    [SYS_POWER_KIND_OVP] = SYS_POWER_RESPONSE_DISABLE,
    [SYS_POWER_KIND_UVP] = SYS_POWER_RESPONSE_NOTIFY,
    [SYS_POWER_KIND_SPC] = SYS_POWER_RESPONSE_DISABLE,
    [SYS_POWER_KIND_OCP_WARNING] = SYS_POWER_RESPONSE_NOTIFY,
    [SYS_POWER_KIND_OCP_CRITICAL] = SYS_POWER_RESPONSE_NOTIFY,
    [SYS_POWER_KIND_OTP] = SYS_POWER_RESPONSE_SAFE_STATE,
    [SYS_POWER_KIND_BATTERY_LOW] = SYS_POWER_RESPONSE_NOTIFY,
    [SYS_POWER_KIND_BATTERY_CRITICAL] = SYS_POWER_RESPONSE_SAFE_STATE,
    [SYS_POWER_KIND_BUDGET_EXCEEDED] = SYS_POWER_RESPONSE_DISABLE,
    [SYS_POWER_KIND_SOURCE_CHANGED] = SYS_POWER_RESPONSE_NOTIFY,
};

bool pwrm_is_pd_sink(uint16_t source) {
  return pwrm_has_device(g_pwrm.layout.usb_pd) && g_pwrm.layout.usb_pd == source;
}

/**
 * @brief Whether a device and channel are the given event source and channel.
 * @param[in] dev     Device ID to compare (a real device)
 * @param[in] ch      Channel to compare
 * @param[in] source  Event source
 * @param[in] channel Event channel
 * @return true when both match
 */
static bool same_ch(uint8_t dev, uint8_t ch, uint16_t source, uint16_t channel) {
  return pwrm_has_device(dev) && dev == source && ch == channel;
}

/**
 * @brief The response to a fault kind for a target: the board's, or a rail's. NOTIFY while the limits are off.
 * @param[in] kind   sys_power_kind_e
 * @param[in] target PWRM_BOARD, or the index of a rail
 * @return The sys_power_response_e
 */
static sys_power_response_e response_of(sys_power_kind_e kind, int target) {
  if (!pwrm_limits_active(&g_pwrm.cfg)) return SYS_POWER_RESPONSE_NOTIFY;
  return target == PWRM_BOARD ? g_pwrm.board_responses[kind] : g_pwrm.rails[target].responses[kind];
}

void pwrm_apply_response(sys_power_kind_e kind, int target) {
  const uint8_t resp = response_of(kind, target);
  if (resp == SYS_POWER_RESPONSE_SAFE_STATE) {
    const uint8_t device = target == PWRM_BOARD ? SYS_DEVICE_ID_NONE : g_pwrm.rails[target].cfg.vreg;
    // g_pwrm is locked here: the sweep is the urgent task's
    sys_system_request_safe_state(SYS_SYSTEM_SAFE_POWER, device);
    return;
  }
  if (resp != SYS_POWER_RESPONSE_DISABLE && resp != SYS_POWER_RESPONSE_RESET) return;
  const uint16_t op = resp == SYS_POWER_RESPONSE_DISABLE ? CONTRACT_SYS_DEVICE_OP_SUSPEND : CONTRACT_SYS_DEVICE_OP_RESET;
  for (uint8_t i = 0; i < g_pwrm.rail_count; i++) {
    if (target != PWRM_BOARD && target != i) continue;
    err_h err = sys_device_write(g_pwrm.rails[i].cfg.vreg, op, NULL, 0);
    (void)err_drop(&err, ERR_DEV_NOT_FOUND);
    err_report(err);
  }
}

err_h pwrm_on_fault(const sys_event_t* ev, void* ctx) {
  (void)ctx;
  const uint16_t kind = EVT_CODE(ev->key.tag);
  if (kind == SYS_POWER_KIND_NONE || kind >= SYS_POWER_KIND_COUNT) return NULL;
  int32_t value = 0;
  if (ev->len >= sizeof(value)) memcpy(&value, ev->data, sizeof(value));

  U_RMUTEX_GUARD(sys_pwrm_mutex);
  if (!g_pwrm.running) return NULL;
  int target = pwrm_rail_index(ev->key.source);
  if (target < 0) {
    const bool board = pwrm_is_pd_sink(ev->key.source) || same_ch(g_pwrm.layout.input_device, g_pwrm.layout.input_channel,
                                                             ev->key.source, ev->key.channel);
    target = board ? PWRM_BOARD : NO_TARGET;
  }
  for (uint8_t i = 0; i < g_pwrm.rail_count && target == NO_TARGET; i++) {
    if (same_ch(g_pwrm.rails[i].cfg.monitor_device, g_pwrm.rails[i].cfg.monitor_channel, ev->key.source, ev->key.channel)) {
      target = i;
    }
  }
  if (target != NO_TARGET) {
    err_report(ERR_NEW(ERR_PWRM_FAULT, .source = ev->key.source, .channel = (uint8_t)ev->key.channel,
                       .kind = kind, .response = response_of(kind, target), .value = value));
    pwrm_apply_response(kind, target);
  }
  return NULL;
}

/* ---- The matrix ---- */

static err_h matrix_row_ptr(uint8_t target, uint8_t** out) {
  if (target == SYS_POWER_TARGET_BOARD) {
    *out = g_pwrm.board_responses;
    return NULL;
  }
  const int idx = pwrm_rail_index(target);
  ERR_CHECK(idx >= 0, ERR_PWRM_NOT_RAIL, .id = target);
  *out = g_pwrm.rails[idx].responses;
  return NULL;
}

err_h sys_power_manager_set_matrix(const sys_power_response_row_t* rows, uint8_t count) {
  U_RMUTEX_GUARD(sys_pwrm_mutex);
  ERR_CHECK(g_pwrm.running, ERR_PWRM_NOT_READY);
  uint8_t* dst[1 + CONFIG_SYS_POWER_MANAGER_MAX_CONSUMERS];
  ERR_CHECK(count <= ARRAY_LEN(dst), ERR_CMD_BAD_LEN, .got = count, .need = (uint16_t)ARRAY_LEN(dst));
  for (uint8_t i = 0; i < count; i++) {
    ERR_TRY(matrix_row_ptr(rows[i].target, &dst[i]));
    for (uint8_t k = 0; k < SYS_POWER_KIND_COUNT; k++) {
      ERR_CHECK_RANGE(rows[i].responses[k], SYS_POWER_RESPONSE_NOTIFY, SYS_POWER_RESPONSE_SAFE_STATE);
    }
  }
  for (uint8_t i = 0; i < count; i++) memcpy(dst[i], rows[i].responses, SYS_POWER_KIND_COUNT);
  return NULL;
}

err_h sys_power_manager_get_matrix(sys_power_response_row_t* rows, uint8_t cap, uint8_t* count) {
  U_RMUTEX_GUARD(sys_pwrm_mutex);
  ERR_CHECK(g_pwrm.running, ERR_PWRM_NOT_READY);
  const uint8_t n = (uint8_t)(1 + g_pwrm.rail_count);
  ERR_CHECK(cap >= n, ERR_CMD_BAD_LEN, .got = cap, .need = n);
  rows[0].target = SYS_POWER_TARGET_BOARD;
  memcpy(rows[0].responses, g_pwrm.board_responses, SYS_POWER_KIND_COUNT);
  for (uint8_t i = 0; i < g_pwrm.rail_count; i++) {
    rows[1 + i].target = g_pwrm.rails[i].cfg.vreg;
    memcpy(rows[1 + i].responses, g_pwrm.rails[i].responses, SYS_POWER_KIND_COUNT);
  }
  *count = n;
  return NULL;
}
