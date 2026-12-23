/**
 * @file pwrm_rails.c
 * @brief The power manager's rails (pwrm_internal.h): registered and dropped at runtime, their share of the budget, and
 * the interceptor of the regulator contract, which carries out what pwrm_decide says of each write.
 */

#include <string.h>

#include "pwrm_internal.h"
#include "sys_device_hooks.h"
#include "sys_power_vreg_contract.h"

int pwrm_rail_index(uint16_t id) {
  for (uint8_t i = 0; i < g_pwrm.rail_count; i++) {
    if (g_pwrm.rails[i].cfg.vreg == id) {
      return i;
    }
  }
  return -1;
}

/* ---- Registered and dropped ---- */

err_h sys_power_manager_add_rail(const sys_power_rail_t* rail) {
  U_RMUTEX_GUARD(sys_pwrm_mutex);
  ERR_CHECK(g_pwrm.running, ERR_PWRM_NOT_READY);
  ERR_CHECK(pwrm_rail_index(rail->vreg) < 0, ERR_PWRM_RAIL_TAKEN, .id = rail->vreg);
  ERR_CHECK(g_pwrm.rail_count < CONFIG_SYS_POWER_MANAGER_MAX_CONSUMERS, ERR_FULL,
            .max = CONFIG_SYS_POWER_MANAGER_MAX_CONSUMERS);
  pwrm_rail_t* slot = &g_pwrm.rails[g_pwrm.rail_count++];
  *slot = (pwrm_rail_t){.cfg = *rail};
  memcpy(slot->responses, g_pwrm.board_responses, SYS_POWER_KIND_COUNT);
  pwrm_wake();
  return NULL;
}

/**
 * @brief Drops the rail at `idx`, keeping the others in order, and asks for a budget recompute.
 * @param[in] idx Index of the rail (pwrm_rail_index)
 */
static void remove_rail_at(int idx) {
  g_pwrm.rail_count--;
  memmove(&g_pwrm.rails[idx], &g_pwrm.rails[idx + 1], (size_t)(g_pwrm.rail_count - idx) * sizeof(g_pwrm.rails[0]));
  pwrm_wake();
}

err_h sys_power_manager_remove_rail(const sys_power_rail_ref_t* ref) {
  U_RMUTEX_GUARD(sys_pwrm_mutex);
  ERR_CHECK(g_pwrm.running, ERR_PWRM_NOT_READY);
  const int idx = pwrm_rail_index(ref->vreg);
  ERR_CHECK(idx >= 0, ERR_PWRM_NOT_RAIL, .id = ref->vreg);
  remove_rail_at(idx);
  return NULL;
}

err_h pwrm_on_device_removed(const sys_event_t* ev, void* ctx) {
  (void)ctx;
  U_RMUTEX_GUARD(sys_pwrm_mutex);
  const int idx = g_pwrm.running ? pwrm_rail_index(ev->key.source) : -1;
  if (idx >= 0) {
    remove_rail_at(idx);
  }
  return NULL;
}

err_h pwrm_on_device_reset(const sys_event_t* ev, void* ctx) {
  (void)ctx;
  U_RMUTEX_GUARD(sys_pwrm_mutex);
  if (!g_pwrm.running) {
    return NULL;
  }
  const bool all = ev->key.source == SYS_DEVICE_ID_NONE;
  if (pwrm_has_device(g_pwrm.layout.input_device) && (all || ev->key.source == g_pwrm.layout.input_device)) {
    g_pwrm.alert_mA = 0;
    pwrm_wake();
  }
  bool forgot = false;
  for (uint8_t i = 0; i < g_pwrm.rail_count; i++) {
    if (all || ev->key.source == g_pwrm.rails[i].cfg.vreg) {
      g_pwrm.rails[i].st = (pwrm_rail_state_t){0};
      forgot = true;
    }
  }
  return forgot ? pwrm_rebalance() : NULL;
}

/* ---- The share of the automatic rails ---- */

/**
 * @brief Writes a rail's current limit: the interceptor passes the manager's own writes on (is_own_call).
 * @param[in] id Regulator device ID
 * @param[in] mA The limit
 * @return The error of the device write
 */
static err_h write_current(uint8_t id, uint32_t mA) {
  return SYS_DEVICE_SET(id, CONTRACT_VREG, OP_CURRENT, .current_mA = mA);
}

/**
 * @brief Programs an automatic rail's limit when it changed. A regulator that is suspended, held by the safe state or
 * gone keeps the limit it has, with no error.
 * @param[in] rail The rail
 * @param[in] mA   Its new limit
 * @return The error of the device write
 */
static err_h apply_limit(pwrm_rail_t* rail, uint32_t mA) {
  if (mA == rail->st.applied_mA) {
    return NULL;
  }
  err_h err = write_current(rail->cfg.vreg, mA);
  if (err == NULL) {
    rail->st.applied_mA = mA;
    return NULL;
  }
  const uint32_t root = err_root_tag(err);
  if (root == ERR_DEV_SUSPENDED || root == ERR_DEV_SAFE_STATE || root == ERR_DEV_NOT_FOUND) {
    err_free(err);
    return NULL;
  }
  return err;
}

err_h pwrm_rebalance(void) {
  const pwrm_budget_t b = pwrm_budget_now();
  const bool limited = pwrm_limits_active(b.cfg);
  const uint32_t share_mW = pwrm_share_mW(&b, g_pwrm.rails, g_pwrm.rail_count);
  uint32_t allocated_mW = pwrm_committed_mW(&b, g_pwrm.rails, g_pwrm.rail_count);
  err_h err = NULL;
  g_pwrm.starved = false;
  for (uint8_t i = 0; i < g_pwrm.rail_count; i++) {
    pwrm_rail_t* rail = &g_pwrm.rails[i];
    if (!pwrm_is_auto(&rail->st)) {
      continue;
    }
    const uint32_t cap_mA = limited ? pwrm_mA_for_mW(&b, share_mW, rail->st.set_mV) : b.layout->max_mA;
    if (cap_mA == 0) {
      g_pwrm.starved = true;
      continue;
    }
    if (limited && cap_mA < rail->cfg.min_mA) {
      ERR_KEEP_FIRST(err, ERR_NEW(ERR_PWRM_BUDGET_EXCEEDED, .id = rail->cfg.vreg,
                                  .requested_mW = pwrm_input_mW(&b, rail->st.set_mV, rail->cfg.min_mA),
                                  .available_mW = share_mW));
    } else {
      ERR_KEEP_FIRST(err, apply_limit(rail, cap_mA));
    }
    allocated_mW += pwrm_input_mW(&b, rail->st.set_mV, rail->st.applied_mA);
  }
  g_pwrm.status.allocated_mW = allocated_mW;
  return err;
}

/* ---- The interceptor ---- */

/**
 * @brief Whether the calling task holds sys_pwrm_mutex: the manager's own writes to a rail are not clamped again.
 * @return true when the caller is the mutex's holder
 */
static bool is_own_call(void) {
  return xSemaphoreGetMutexHolder(sys_pwrm_mutex) == xTaskGetCurrentTaskHandle();
}

/**
 * @brief Whether a call is one the budget is about: a client's write of a regulator's output.
 * @param[in] dir cmd_dir_e
 * @param[in] op  The VREG op
 * @return true for ENABLE, VOLTAGE and CURRENT writes
 */
static bool is_budgeted(uint8_t dir, uint16_t op) {
  const bool sets = op == CONTRACT_VREG_OP_ENABLE || op == CONTRACT_VREG_OP_VOLTAGE || op == CONTRACT_VREG_OP_CURRENT;
  return dir == CMD_DIR_WRITE && sets && !is_own_call();
}

/**
 * @brief Puts the rail a client's write was for back to its state before it (write.undo): the shares, then its user
 * current, when the regulator has another one by now.
 * @param[in] rail The rail
 * @return The first error of the device writes
 */
static err_h roll_back(pwrm_rail_t* rail) {
  rail->st = g_pwrm.write.undo;
  err_h err = pwrm_limits_active(&g_pwrm.cfg) ? pwrm_rebalance() : NULL;
  if (rail->st.user_mA != 0) {
    ERR_KEEP_FIRST(err, apply_limit(rail, rail->st.user_mA));
  }
  return err;
}

/**
 * @brief Takes a decision's state for the rail, shares the budget again when the rail grows and gives the device its
 * value. On an error the rail and the shares are put back.
 * @param[in]  rail The rail
 * @param[in]  d    The decision, not a refusal
 * @param[out] out  The value for the device, when it is not the caller's
 * @return NULL, or the first error
 */
static err_h commit(pwrm_rail_t* rail, const pwrm_decision_t* d, cmd_out_t* out) {
  rail->st = d->next;
  err_h err = d->grows ? pwrm_rebalance() : NULL;
  if (d->to_auto) {
    g_pwrm.write.undo.applied_mA = rail->st.applied_mA;  // the regulator has its share by now
  }
  if (err == NULL && d->rewrite) {
    const uint32_t share_mA = rail->st.applied_mA != 0 ? rail->st.applied_mA : g_pwrm.layout.max_mA;
    const uint32_t value = d->to_auto ? share_mA : d->value;
    err = cmd_reply(out, &value, sizeof(value));
  }
  if (err != NULL) {
    ERR_KEEP_FIRST(err, roll_back(rail));
  }
  return err;
}

/**
 * @brief The interceptor's first stage for the regulator writes (sys_device_interceptor_f): holds a rail's ENABLE /
 * VOLTAGE / CURRENT to the budget. A write that is cut down or refused is told by LIMIT_REACHED. One that goes on to the
 * regulator keeps sys_pwrm_mutex until vreg_settle, on the same task: no other write is decided on a state that this one
 * may still take back.
 * @param[in]  id  The regulator's device ID
 * @param[in]  dir cmd_dir_e: only a write is held to it
 * @param[in]  op  The VREG op
 * @param[in]  in  The caller's payload
 * @param[out] out The value the device gets, when it is not the caller's; left empty to pass `in` on
 * @return NULL to run the write, or the refusal
 */
static err_h vreg_take(uint8_t id, uint8_t dir, uint16_t op, cmd_in_t in, cmd_out_t* out) {
  if (!is_budgeted(dir, op)) {
    return NULL;
  }
  U_RMUTEX_GUARD(sys_pwrm_mutex);
  const int i = pwrm_rail_index(id);
  if (i < 0) {
    return NULL;
  }
  const uint32_t need = op == CONTRACT_VREG_OP_ENABLE ? sizeof(vreg_enable_args_t) : sizeof(uint32_t);
  ERR_CHECK(in.len == need, ERR_CMD_BAD_LEN, .got = (uint16_t)in.len, .need = (uint16_t)need);
  uint32_t value = 0;
  memcpy(&value, in.data, need);

  const pwrm_budget_t b = pwrm_budget_now();
  const pwrm_decision_t d = pwrm_decide(&b, g_pwrm.rails, g_pwrm.rail_count, (uint8_t)i, op, value);
  g_pwrm.write.undo = g_pwrm.rails[i].st;
  if (!d.refused && d.first_mA != 0) {
    ERR_TRY(write_current(id, d.first_mA));
    g_pwrm.write.undo.applied_mA = d.first_mA;
  }
  if (d.refused || d.limited) {
    err_report(SYS_EVENT_PUBLISH(PWRM_EV_LIMIT_REACHED, id, 0, .device = id, .requested_mW = d.req_mW,
                                 .limit_mW = d.avail_mW));
  }
  ERR_CHECK(!d.refused, ERR_PWRM_BUDGET_EXCEEDED, .id = id, .requested_mW = d.req_mW, .available_mW = d.avail_mW);
  ERR_TRY(commit(&g_pwrm.rails[i], &d, out));
  g_pwrm.write.rail = (uint8_t)i;
  g_pwrm.write.open = true;
  (void)xSemaphoreTakeRecursive(sys_pwrm_mutex, portMAX_DELAY);  // held already: vreg_settle gives it back
  return NULL;
}

/**
 * @brief The interceptor's second stage for the regulator writes: when the device refused the write that vreg_take let
 * through, the rail goes back to its state before it. Then the mutex vreg_take kept is given back.
 * @param[in] id     The regulator's device ID (unused: one write is on its way at a time)
 * @param[in] dir    cmd_dir_e (unused)
 * @param[in] op     The VREG op (unused)
 * @param[in] passed The payload the device got (unused)
 * @param[in] err    The device's error; NULL: nothing to undo
 */
static void vreg_settle(uint8_t id, uint8_t dir, uint16_t op, cmd_in_t passed, err_h err) {
  (void)id, (void)dir, (void)op, (void)passed;
  if (!is_own_call() || !g_pwrm.write.open) {
    return;  // not a client's write of a rail
  }
  g_pwrm.write.open = false;
  if (err != NULL) {
    err_report(roll_back(&g_pwrm.rails[g_pwrm.write.rail]));
  }
  (void)xSemaphoreGiveRecursive(sys_pwrm_mutex);
}

err_h pwrm_rails_intercept(void) {
  static bool s_installed;
  if (!s_installed) {
    ERR_TRY(sys_device_set_interceptor(MODULE_ID_VREG, vreg_take, vreg_settle));
    s_installed = true;
  }
  return NULL;
}
