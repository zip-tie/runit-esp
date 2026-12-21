/**
 * @file pwrm_budget.c
 * @brief The budget's arithmetic (pwrm_budget.h).
 */

#include "pwrm_budget.h"

#include "sys_power_vreg_contract.h"

/** @brief Whether a rail's share is fixed by a user current limit: on, with a voltage and a limit. */
static bool is_fixed(const pwrm_rail_state_t* r) {
  return r->enabled && r->set_mV > 0 && r->user_mA > 0;
}

/** @brief `value`, at most `max`. */
static uint32_t at_most(uint64_t value, uint32_t max) {
  return value > max ? max : (uint32_t)value;
}

/** @brief The output power, in uW, that `avail_mW` of source power gives through a regulator. */
static uint64_t output_uW(const pwrm_budget_t* b, uint32_t avail_mW) {
  return (uint64_t)avail_mW * b->layout->vreg_efficiency_pct / 100u * 1000u;
}

/** @brief The output voltage (mV) at `mA` (not 0) that `avail_mW` of source power allows, at most the board's. */
static uint32_t mV_for_mW(const pwrm_budget_t* b, uint32_t avail_mW, uint32_t mA) {
  return at_most(output_uW(b, avail_mW) / mA, b->layout->max_mV);
}

bool pwrm_limits_active(const sys_power_manager_cfg_t* cfg) {
  return cfg->mode != SYS_POWER_BUDGET_DISABLED;
}

bool pwrm_is_auto(const pwrm_rail_state_t* r) {
  return r->enabled && r->set_mV > 0 && r->user_mA == 0;
}

uint32_t pwrm_input_mW(const pwrm_budget_t* b, uint32_t mV, uint32_t mA) {
  return at_most((uint64_t)mV * mA / 1000u * 100u / b->layout->vreg_efficiency_pct, UINT32_MAX);
}

uint32_t pwrm_mA_for_mW(const pwrm_budget_t* b, uint32_t avail_mW, uint32_t mV) {
  return mV == 0 ? b->layout->max_mA : at_most(output_uW(b, avail_mW) / mV, b->layout->max_mA);
}

uint32_t pwrm_limit_of(const sys_power_manager_cfg_t* cfg, uint32_t value) {
  if (cfg->mode != SYS_POWER_BUDGET_MARGIN) {
    return value;
  }
  return at_most((uint64_t)value * (100u + cfg->soft_margin_pct) / 100u, UINT32_MAX);
}

uint32_t pwrm_committed_mW(const pwrm_budget_t* b, const pwrm_rail_t* rails, uint8_t count) {
  uint64_t sum = b->layout->reserve_mW;
  for (uint8_t i = 0; i < count; i++) {
    if (is_fixed(&rails[i].st)) {
      sum += pwrm_input_mW(b, rails[i].st.set_mV, rails[i].st.user_mA);
    }
  }
  return at_most(sum, UINT32_MAX);
}

/** @brief What the limit leaves after `committed_mW`. */
static uint32_t left_mW(const pwrm_budget_t* b, uint32_t committed_mW) {
  const uint32_t limit_mW = pwrm_limit_of(b->cfg, b->budget_mW);
  return limit_mW > committed_mW ? limit_mW - committed_mW : 0;
}

uint32_t pwrm_share_mW(const pwrm_budget_t* b, const pwrm_rail_t* rails, uint8_t count) {
  uint32_t autos = 0;
  for (uint8_t i = 0; i < count; i++) {
    autos += pwrm_is_auto(&rails[i].st) ? 1u : 0u;
  }
  return autos > 0 ? left_mW(b, pwrm_committed_mW(b, rails, count)) / autos : 0;
}

/** @brief Gives the rail a fixed current of `mA`, programmed before the write itself. */
static void cut_current(pwrm_decision_t* d, uint32_t mA) {
  d->first_mA = d->next.user_mA = d->next.applied_mA = mA;
}

/**
 * @brief ENABLE: a rail that goes on needs its user current, or else its least, to fit. A user current that does not
 * is cut.
 */
static void decide_enable(const pwrm_budget_t* b, const pwrm_rail_t* r, bool on, pwrm_decision_t* d) {
  const pwrm_rail_state_t* prev = &r->st;
  d->next.enabled = on;
  d->grows = on && !prev->enabled;
  if (!on || prev->set_mV == 0) {
    return;
  }
  const uint32_t least_mA = r->cfg.min_mA > 0 ? r->cfg.min_mA : 1u;
  d->req_mW = pwrm_input_mW(b, prev->set_mV, prev->user_mA > 0 ? prev->user_mA : least_mA);
  if (d->avail_mW > 0 && d->req_mW <= d->avail_mW) {
    return;
  }
  const uint32_t fit_mA = prev->user_mA > 0 ? pwrm_mA_for_mW(b, d->avail_mW, prev->set_mV) : 0;
  d->refused = fit_mA < r->cfg.min_mA || fit_mA == 0;
  d->limited = true;
  cut_current(d, fit_mA);
}

/**
 * @brief VOLTAGE: at most the board's. On a rail that is on, a user current that does not fit at the new voltage is cut,
 * down to the rail's least; past that the voltage is.
 */
static void decide_voltage(const pwrm_budget_t* b, const pwrm_rail_t* r, uint32_t value, pwrm_decision_t* d) {
  const pwrm_rail_state_t* prev = &r->st;
  const uint32_t min_mA = r->cfg.min_mA;
  const uint32_t least_mA = min_mA > 0 ? min_mA : 1u;
  uint32_t mV = at_most(value, b->layout->max_mV);
  d->limited = mV < value;
  d->req_mW = pwrm_input_mW(b, value, prev->user_mA > 0 ? prev->user_mA : least_mA);
  const uint32_t check_mA = prev->user_mA > 0 ? prev->user_mA : min_mA;
  if (prev->enabled && mV > 0 && check_mA > 0 && pwrm_input_mW(b, mV, check_mA) > d->avail_mW) {
    d->limited = true;
    const uint32_t fit_mA = prev->user_mA > 0 ? pwrm_mA_for_mW(b, d->avail_mW, mV) : 0;
    if (fit_mA >= min_mA && fit_mA > 0) {
      cut_current(d, fit_mA);
    } else {
      mV = mV_for_mW(b, d->avail_mW, least_mA);
      d->refused = mV == 0;
      if (prev->user_mA > 0 && min_mA > 0 && min_mA != prev->applied_mA) {
        cut_current(d, min_mA);
      }
    }
  }
  d->next.set_mV = mV;
  d->grows = mV > prev->set_mV;
  d->value = mV;
  d->rewrite = mV != value;
}

/** @brief CURRENT: 0 is an automatic share again; else at most the board's and, on a rail that is on, what fits. */
static void decide_current(const pwrm_budget_t* b, const pwrm_rail_t* r, uint32_t value, pwrm_decision_t* d) {
  const pwrm_rail_state_t* prev = &r->st;
  if (value == 0) {
    d->next.user_mA = 0;
    d->grows = d->to_auto = d->rewrite = true;
    return;
  }
  uint32_t mA = at_most(value, b->layout->max_mA);
  d->req_mW = pwrm_input_mW(b, prev->set_mV, value);
  if (prev->enabled && prev->set_mV > 0) {
    const uint32_t fit_mA = pwrm_mA_for_mW(b, d->avail_mW, prev->set_mV);
    if (fit_mA < mA) {
      d->refused = fit_mA < r->cfg.min_mA || fit_mA == 0;
      mA = fit_mA;
    }
  }
  d->limited = mA < value;
  d->next.user_mA = d->next.applied_mA = mA;
  d->grows = mA > prev->applied_mA;
  d->value = mA;
  d->rewrite = mA != value;
}

/** @brief The rail's state after a write that nothing limits. */
static pwrm_rail_state_t unlimited(const pwrm_budget_t* b, pwrm_rail_state_t st, uint16_t op, uint32_t value) {
  if (op == CONTRACT_VREG_OP_ENABLE) {
    st.enabled = value != 0;
  } else if (op == CONTRACT_VREG_OP_VOLTAGE) {
    st.set_mV = value;
  } else {
    st.user_mA = value;
    st.applied_mA = value != 0 ? value : b->layout->max_mA;
  }
  return st;
}

pwrm_decision_t pwrm_decide(const pwrm_budget_t* b, const pwrm_rail_t* rails, uint8_t count, uint8_t i, uint16_t op,
                            uint32_t value) {
  const pwrm_rail_t* r = &rails[i];
  pwrm_decision_t d = {.next = r->st, .value = value};
  if (!pwrm_limits_active(b->cfg)) {
    d.next = unlimited(b, r->st, op, value);
    return d;
  }
  const uint32_t own_mW = is_fixed(&r->st) ? pwrm_input_mW(b, r->st.set_mV, r->st.user_mA) : 0;
  d.avail_mW = left_mW(b, pwrm_committed_mW(b, rails, count) - own_mW);
  if (op == CONTRACT_VREG_OP_ENABLE) {
    decide_enable(b, r, value != 0, &d);
  } else if (op == CONTRACT_VREG_OP_VOLTAGE) {
    decide_voltage(b, r, value, &d);
  } else {
    decide_current(b, r, value, &d);
  }
  return d;
}
