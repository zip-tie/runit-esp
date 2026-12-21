/**
 * @file pwrm_budget.h
 * @brief The budget's arithmetic (sys_power_manager.md "Rail writes"): what a rail draws, what is left for it and what a
 * write to its regulator becomes. Pure: no state of its own, no device, no lock and no event; pwrm_rails.c carries out
 * what it decides.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "sys_power_manager.h"

/** @brief A rail's state as the manager has programmed it: its voltage, its current limits and whether it is on. */
typedef struct {
  uint32_t set_mV;      /**< 0 until a voltage is set */
  uint32_t user_mA;     /**< The user's current limit; 0: an automatic share */
  uint32_t applied_mA;  /**< The limit programmed now */
  bool enabled;         /**< Its output is on */
} pwrm_rail_state_t;

/** @brief A registered rail: its configuration, its state, the state before the last change and its responses. */
typedef struct {
  sys_power_rail_t cfg;                     /**< As RAIL gave it */
  pwrm_rail_state_t st;                     /**< Now */
  pwrm_rail_state_t undo;                   /**< Before the last write, put back when the device refuses it */
  uint8_t responses[SYS_POWER_KIND_COUNT];  /**< sys_power_response_e per sys_power_kind_e */
} pwrm_rail_t;

/** @brief What the rails must fit in: the board's limits, the budget and how strictly it is held. */
typedef struct {
  const sys_power_layout_t* layout;    /**< The board's limits, its reserve and the regulators' efficiency */
  const sys_power_manager_cfg_t* cfg;  /**< The mode and the margin */
  uint32_t budget_mW;                  /**< The source's power */
} pwrm_budget_t;

/** @brief What a write to a rail's regulator becomes (pwrm_decide). */
typedef struct {
  bool refused;            /**< It does not fit even at the rail's least: nothing below but req_mW and avail_mW holds */
  bool limited;            /**< It was cut down to what fits */
  bool grows;              /**< The rail may take more: the automatic rails are shared again before the write */
  bool to_auto;            /**< The rail goes back to an automatic share: the device gets the share, not `value` */
  bool rewrite;            /**< The device gets another value than the caller's: `value`, or the share */
  uint32_t value;          /**< The value for the device */
  uint32_t first_mA;       /**< The current limit the regulator gets before the write; 0: none */
  uint32_t req_mW;         /**< The power asked for */
  uint32_t avail_mW;       /**< The power there is for this rail */
  pwrm_rail_state_t next;  /**< The rail's state once the write is done */
} pwrm_decision_t;

/**
 * @brief Whether the limits apply: any mode but SYS_POWER_BUDGET_DISABLED (measure only).
 * @param[in] cfg The budget settings
 * @return true when they apply
 */
bool pwrm_limits_active(const sys_power_manager_cfg_t* cfg);

/**
 * @brief Whether a rail takes an automatic share of the budget: on, with a voltage and no user current limit.
 * @param[in] r The rail's state
 * @return true for an automatic rail
 */
bool pwrm_is_auto(const pwrm_rail_state_t* r);

/**
 * @brief The source power a load draws through its regulator, at the layout's efficiency.
 * @param[in] b  The budget
 * @param[in] mV Output voltage in mV
 * @param[in] mA Output current in mA
 * @return Input power in mW
 */
uint32_t pwrm_input_mW(const pwrm_budget_t* b, uint32_t mV, uint32_t mA);

/**
 * @brief The output current at `mV` that `avail_mW` of source power allows, capped at the board's.
 * @param[in] b        The budget
 * @param[in] avail_mW Source power available in mW
 * @param[in] mV       Output voltage in mV (0: the board's most current)
 * @return Current in mA
 */
uint32_t pwrm_mA_for_mW(const pwrm_budget_t* b, uint32_t avail_mW, uint32_t mV);

/**
 * @brief A budget's limit, or that of its current: the value itself, or with the margin on top in MARGIN mode.
 * @param[in] cfg   The budget settings
 * @param[in] value mW or mA
 * @return The limit, in the same unit
 */
uint32_t pwrm_limit_of(const sys_power_manager_cfg_t* cfg, uint32_t value);

/**
 * @brief What is taken before the automatic rails: the reserve and the rails with a user current limit.
 * @param[in] b     The budget
 * @param[in] rails The rails
 * @param[in] count Their number
 * @return Power in mW
 */
uint32_t pwrm_committed_mW(const pwrm_budget_t* b, const pwrm_rail_t* rails, uint8_t count);

/**
 * @brief The share of each automatic rail: what the limit leaves after the committed power, in equal parts.
 * @param[in] b     The budget
 * @param[in] rails The rails
 * @param[in] count Their number
 * @return Power in mW, 0 with no automatic rail
 */
uint32_t pwrm_share_mW(const pwrm_budget_t* b, const pwrm_rail_t* rails, uint8_t count);

/**
 * @brief What a write to a rail's regulator becomes: passed on, cut down to what fits (a lower current, or else a lower
 * voltage), or refused. With the limits off it passes unchanged and only the rail's next state is told.
 * @param[in] b     The budget
 * @param[in] rails The rails
 * @param[in] count Their number
 * @param[in] i     The written rail's index
 * @param[in] op    CONTRACT_VREG_OP_ENABLE, _VOLTAGE or _CURRENT
 * @param[in] value The value written (ENABLE: 0 is off)
 * @return The decision
 */
pwrm_decision_t pwrm_decide(const pwrm_budget_t* b, const pwrm_rail_t* rails, uint8_t count, uint8_t i, uint16_t op,
                            uint32_t value);
