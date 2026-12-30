/**
 * @file pwrm_internal.h
 * @brief What the files of the power manager share: its state and the calls between its rails (pwrm_rails.c), its fault
 * responses (pwrm_faults.c) and its lifecycle, settings and tick (sys_power_manager.c).
 */

#pragma once

#include "board_deadline.h"
#include "board_timer.h"
#include "kconfig/sys_power_manager.h"
#include "pwrm_budget.h"
#include "sys_event.h"
#include "utils.h"

/** @brief The events the manager listens to (start_manager). */
#define PWRM_SUBS 5

/** @brief The target of a fault or a response that is the whole board, not the index of a rail. */
#define PWRM_BOARD (-1)

/** @brief All the manager's state, guarded by sys_pwrm_mutex. */
typedef struct {
  bool running;                                              /**< Between the first LAYOUT and STOP */
  sys_power_layout_t layout;                                 /**< LAYOUT */
  sys_power_manager_cfg_t cfg;                               /**< CONFIG */
  sys_power_pd_t pd;                                         /**< PD */
  sys_power_psu_t psu;                                       /**< PSU */
  sys_power_battery_t battery;                               /**< BATTERY */
  sys_power_status_t status;                                 /**< STATUS, filled by the tick and the rails */
  uint8_t board_responses[SYS_POWER_KIND_COUNT];             /**< The matrix's board row */
  pwrm_rail_t rails[CONFIG_SYS_POWER_MANAGER_MAX_CONSUMERS]; /**< The rails, in the order they came */
  uint8_t rail_count;                                        /**< Used entries of rails */
  uint32_t alert_mA;                                         /**< The input alerts' limit as programmed; 0: not yet */
  uint16_t subs[PWRM_SUBS];                                  /**< Event subscriptions */
  bool recompute;                                            /**< The next tick rebalances whatever the budget did */
  bool starved;                                              /**< An automatic rail has no share */
  bool input_seen;                                           /**< The input monitor has answered */
  bool input_error_reported;                                 /**< Its error was reported, once until it answers */
  struct {
    uint32_t mV, mA;
    board_deadline_t settle;
  } pd_req;                                                  /**< The last USB-PD request sent, and its time to get there */
  struct {
    bool open;                                               /**< From the interceptor's first stage to its second */
    uint8_t rail;                                            /**< The index of the rail it is for */
    pwrm_rail_state_t undo;                                  /**< The rail before it, with the limit the regulator has now */
  } write;                                                   /**< A client's write on its way to a regulator */
  struct {
    bool ovp, low, critical, over;
  } latched;                                                 /**< The faults told, until they are over */
} pwrm_state_t;

/** @brief The state: set by the start, zeroed by the stop. */
extern pwrm_state_t g_pwrm;

/**
 * @brief Guards g_pwrm. Recursive: the manager's own write to a rail comes back through its interceptor. Held while a
 * client's write of a rail is on its way to the regulator too (vreg_take, vreg_settle).
 */
extern SemaphoreHandle_t sys_pwrm_mutex;

/** @brief Whether `id` names a device: SYS_DEVICE_ID_NONE does not. */
static inline bool pwrm_has_device(uint16_t id) {
  return id < SYS_DEVICE_COUNT;
}

/** @brief The budget as it is now. Under sys_pwrm_mutex, as long as the result is used. */
static inline pwrm_budget_t pwrm_budget_now(void) {
  return (pwrm_budget_t){.layout = &g_pwrm.layout, .cfg = &g_pwrm.cfg, .budget_mW = g_pwrm.status.budget_mW};
}

/* ---- sys_power_manager.c ---- */

/** @brief Asks for a budget recompute: the tick runs at once, when the manager is running. */
void pwrm_wake(void);

/* ---- pwrm_rails.c ---- */

/**
 * @brief The index of the rail whose regulator is `id`.
 * @param[in] id Regulator device ID
 * @return The index, or -1 when no rail has it
 */
int pwrm_rail_index(uint16_t id);

/**
 * @brief Shares the budget: each automatic rail gets an equal part of what the reserve and the fixed rails leave. A rail
 * whose share is zero is starved. Sets status.allocated_mW.
 * @return The first error: ERR_PWRM_BUDGET_EXCEEDED for a rail whose share is below its least current (it keeps the
 *         limit it has), or the first failed device write; NULL otherwise
 */
MUST_USE err_h pwrm_rebalance(void);

/** @brief Sets the interceptor of the regulator contract, the first time only: it stays after a stop, passing calls on. */
MUST_USE err_h pwrm_rails_intercept(void);

/** @brief Queued listener of SYS_DEVICE_EV_REMOVED: a rail goes with its regulator. */
err_h pwrm_on_device_removed(const sys_event_t* ev, void* ctx);

/**
 * @brief Inline listener of SYS_DEVICE_EV_RESET, so that no write after the reset's call meets the old state. The device
 * is back at its create state: a rail is forgotten (off, nothing set) and its share goes to the others at once; the
 * input monitor has lost its alerts, which the next tick programs again. A sweep's reset (source SYS_DEVICE_ID_NONE) is
 * every device's.
 */
err_h pwrm_on_device_reset(const sys_event_t* ev, void* ctx);

/* ---- pwrm_faults.c ---- */

/** @brief The board's response to each fault kind before a matrix is set, indexed by sys_power_kind_e. */
extern const uint8_t k_pwrm_default_responses[SYS_POWER_KIND_COUNT];

/**
 * @brief Applies a fault's response to its target. SAFE_STATE requests the safe state (for the rail's regulator, or the
 * board); DISABLE suspends and RESET resets the target's rails (every rail for the board). NOTIFY does nothing here.
 * @param[in] kind   sys_power_kind_e
 * @param[in] target PWRM_BOARD, or the index of a rail
 */
void pwrm_apply_response(sys_power_kind_e kind, int target);

/** @brief Queued listener of the regulators' and monitors' events: answers a fault for the rail or board it is of. */
err_h pwrm_on_fault(const sys_event_t* ev, void* ctx);

/** @brief Whether `source` is the USB-PD sink the layout names. */
bool pwrm_is_pd_sink(uint16_t source);

/** @brief Applies the board's response to fault KIND, then publishes PWRM_EV_<NAME> from SYS_DEVICE_ID_NONE. */
#define PWRM_EMIT(KIND, NAME, ...)                                                     \
  do {                                                                                 \
    pwrm_apply_response(SYS_POWER_KIND_##KIND, PWRM_BOARD);                            \
    err_report(SYS_EVENT_PUBLISH(PWRM_EV_##NAME, SYS_DEVICE_ID_NONE, 0, __VA_ARGS__)); \
  } while (0)
