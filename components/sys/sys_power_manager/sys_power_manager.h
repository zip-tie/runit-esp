/**
 * @file sys_power_manager.h
 * @brief Optional runtime power manager (sys_power_manager.md): source tracking, USB-PD negotiation, LiPo charge
 * estimation, rail power budgeting/clamping and fault responses.
 */

#pragma once

#include "errors.h"
#include "sys_io_contract.h"
#include "sys_power_contract.h"
#include "sys_power_manager_errors.h"
#include "sys_power_manager_events.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Optional runtime power manager (sys_power_manager.md).
 * Auto-starts (on board_timer) on the first LAYOUT write and stops cleanly on STOP. Tracks runtime loads (RAIL /
 * RAIL_REMOVE / SYS_DEVICE_EV_REMOVED), detects the active source, negotiates USB-PD, estimates LiPo charge, clamps
 * POWER_VREG writes to the power limit (emitting PWRM_EV_LIMIT_REACHED), and runs the fault response matrix.
 */

/* ----------------------------------------------------------------------------
 * Enums
 * ------------------------------------------------------------------------- */

/** @brief Active board input power source. */
//#ref-enum @alias Power Source
typedef enum sys_power_source_e : uint8_t {
  SYS_POWER_SOURCE_UNKNOWN = 0,  //@alias Unknown @description Source unknown
  SYS_POWER_SOURCE_USB = 1,      //@alias USB @description USB source
  SYS_POWER_SOURCE_PSU = 2,      //@alias Power Supply @description External power supply
  SYS_POWER_SOURCE_BATTERY = 3,  //@alias Battery @description Battery source
} sys_power_source_e;

/** @brief Power budget enforcement mode. */
//#ref-enum @alias Power Budget Mode
typedef enum sys_power_budget_mode_e : uint8_t {
  SYS_POWER_BUDGET_DISABLED = 0,  //@alias Disable all limits @description Measure only; no budget limits enforced
  SYS_POWER_BUDGET_STRICT = 1,    //@alias Limit to total system power @description Hold device draw strictly within total system power
  SYS_POWER_BUDGET_MARGIN = 2,    //@alias Limit to total system power + margin @description Hold device draw within total system power plus soft margin
} sys_power_budget_mode_e;

/** @brief Fault response action for a power event. */
//#ref-enum @alias Power Event Response
typedef enum sys_power_response_e : uint8_t {
  SYS_POWER_RESPONSE_NOTIFY = 0,      //@alias Notify @description Raise event only
  SYS_POWER_RESPONSE_DISABLE = 1,     //@alias Disable @description Suspend affected output
  SYS_POWER_RESPONSE_RESET = 2,       //@alias Reset @description Reset affected device
  SYS_POWER_RESPONSE_SAFE_STATE = 3,  //@alias Safe State @description Stop program and enter safe state
} sys_power_response_e;

/** @brief Configured battery chemistry. */
//#ref-enum @alias Battery Chemistry
typedef enum sys_power_battery_e : uint8_t {
  SYS_POWER_BATTERY_NONE = 0,  //@alias None @description No battery configured
  SYS_POWER_BATTERY_LIPO = 1,  //@alias LiPo @description Lithium polymer, 4.2V/cell
} sys_power_battery_e;

/** @brief USB-PD sink negotiation policy. */
//#ref-enum @alias USB-PD Request
typedef enum sys_power_pd_mode_e : uint8_t {
  SYS_POWER_PD_OFF = 0,      //@alias Off @description Nothing asked: the charger's default 5 V
  SYS_POWER_PD_MAX = 1,      //@alias Highest offer @description The highest voltage offered, at the most current there
  SYS_POWER_PD_VOLTAGE = 2,  //@alias Set voltage @description The set voltage, at the most current offered there
} sys_power_pd_mode_e;

/* ----------------------------------------------------------------------------
 * Wire structs
 * ------------------------------------------------------------------------- */

/** @brief Target ID in a fault response matrix row representing the whole board. */
#define SYS_POWER_TARGET_BOARD SYS_DEVICE_ID_NONE

/** @brief LAYOUT: board limits, input monitor, USB-PD sink, and eFuse source pins (SYS_DEVICE_ID_NONE / SYS_IO_PIN_NONE = none). */
typedef struct __attribute__((packed)) {
  uint32_t max_mV;               /**< Maximum allowed input voltage (mV) */
  uint32_t max_mA;               /**< Maximum allowed input current (mA) */
  uint32_t reserve_mW;           /**< Reserved system baseline power (mW) */
  uint32_t unknown_source_mA;    /**< Fallback current limit when source is unknown (mA) */
  uint8_t vreg_efficiency_pct;   /**< Assumed regulator efficiency (1..100%) */
  uint8_t input_device;          /**< Input power monitor device ID, or SYS_DEVICE_ID_NONE */
  uint8_t input_channel;         /**< Input monitor channel */
  uint8_t usb_pd;                /**< USB-PD sink device ID, or SYS_DEVICE_ID_NONE */
  sys_io_pin_t usb_ok;           /**< USB source-good pin, or SYS_IO_PIN_NONE */
  sys_io_pin_t ext_ok;           /**< External PSU source-good pin, or SYS_IO_PIN_NONE */
} sys_power_layout_t;

/** @brief RAIL: a regulator load added under the budget at runtime. */
typedef struct __attribute__((packed)) {
  uint8_t vreg;             /**< Regulator device ID */
  uint8_t monitor_device;   /**< Optional output monitor device ID, or SYS_DEVICE_ID_NONE */
  uint8_t monitor_channel;  /**< Monitor channel */
  uint32_t min_mA;          /**< Minimum current below which enabling/clamping fails (mA) */
} sys_power_rail_t;

/** @brief RAIL_REMOVE: removes a regulator load at runtime. */
typedef struct __attribute__((packed)) {
  uint8_t vreg;  /**< Regulator device ID to remove */
} sys_power_rail_ref_t;

/** @brief CONFIG: budget mode, soft margin %, and fallback source (when no source pins). */
typedef struct __attribute__((packed)) {
  sys_power_budget_mode_e mode;
  uint8_t soft_margin_pct;    /**< Margin above budget in MARGIN mode (0..100%) */
  sys_power_source_e source;  /**< The source when there are no source pins */
} sys_power_manager_cfg_t;

/** @brief PD: what to ask the USB-PD charger for. */
typedef struct __attribute__((packed)) {
  sys_power_pd_mode_e mode;
  uint32_t voltage_mV;  /**< Requested voltage in SYS_POWER_PD_VOLTAGE mode */
} sys_power_pd_t;

/** @brief PSU: external power supply limits (0 / 0 removes it). */
typedef struct __attribute__((packed)) {
  uint32_t max_mV;  /**< Nominal/max PSU voltage (mV) */
  uint32_t max_mA;  /**< Maximum PSU current (mA) */
} sys_power_psu_t;

/** @brief BATTERY: battery chemistry, series cell count, and alert thresholds. */
typedef struct __attribute__((packed)) {
  sys_power_battery_e chemistry;
  uint8_t cells;         /**< Series cell count */
  uint8_t low_pct;       /**< Low threshold % */
  uint8_t critical_pct;  /**< Critical threshold % */
} sys_power_battery_t;

/** @brief MATRIX row: target (SYS_POWER_TARGET_BOARD or rail ID) + response per sys_power_kind_e. */
typedef struct __attribute__((packed)) {
  uint8_t target;                                        /**< SYS_POWER_TARGET_BOARD or rail device ID */
  sys_power_response_e responses[SYS_POWER_KIND_COUNT];  /**< One per sys_power_kind_e */
} sys_power_response_row_t;

/** @brief Status flags reported in sys_power_status_t::flags. */
typedef enum sys_power_flag_e : uint8_t {
  SYS_POWER_FLAG_ENABLED     = 0x01u,  /**< Manager is running */
  SYS_POWER_FLAG_STRICT      = 0x02u,  /**< Budget mode is STRICT */
  SYS_POWER_FLAG_OVER_BUDGET = 0x04u,  /**< Total draw exceeds budget */
  SYS_POWER_FLAG_INPUT_SEEN  = 0x08u,  /**< Input monitor has produced a reading */
} sys_power_flag_e;

/** @brief STATUS answer (40 B). */
typedef struct __attribute__((packed)) {
  sys_power_source_e source;  /**< The detected one */
  int32_t input_mV;           /**< Measured input voltage (mV) */
  int32_t input_mA;           /**< Measured input current (mA) */
  uint32_t source_mV;         /**< Effective source voltage limit (mV) */
  uint32_t source_mA;         /**< Effective source current limit (mA) */
  uint32_t budget_mW;         /**< Total power budget (mW) */
  uint32_t limit_mW;          /**< Enforced power limit including margin (mW) */
  uint32_t allocated_mW;      /**< Sum of power currently allocated to rails (mW) */
  uint8_t battery_pct;        /**< Estimated state of charge %, or SYS_POWER_PCT_UNKNOWN */
  sys_power_flag_e flags;
  uint32_t pd_mV;             /**< Negotiated USB-PD voltage (mV) */
  uint32_t pd_mA;             /**< Negotiated USB-PD current (mA) */
  uint8_t pd_type;            /**< sys_power_usb_pd_option_type_e or SYS_POWER_PD_TYPE_NONE */
} sys_power_status_t;

/** @brief Sentinel values in sys_power_status_t when battery charge or USB-PD offer is unavailable. */
#define SYS_POWER_PCT_UNKNOWN  0xFFu
#define SYS_POWER_PD_TYPE_NONE 0xFFu

/* ----------------------------------------------------------------------------
 * API
 * ------------------------------------------------------------------------- */

/**
 * @brief Stops the power manager, unhooks the POWER_VREG interceptor and clears all runtime state.
 * @return NULL on success.
 */
MUST_USE err_h sys_power_manager_stop(void);

/**
 * @brief Configures the board power layout and starts the power manager if stopped (on board_timer).
 * @param[in] layout Board limits, monitor/USB-PD device IDs and source-good pins.
 * @return NULL on success, or validation/startup error.
 */
MUST_USE err_h sys_power_manager_set_layout(const sys_power_layout_t* layout);

/**
 * @brief Adds a regulator rail under the power manager's budget.
 * @param[in] rail Rail configuration (vreg, optional monitor, minimum current).
 * @return NULL on success, ERR_PWRM_NOT_READY when stopped, or registration error.
 */
MUST_USE err_h sys_power_manager_add_rail(const sys_power_rail_t* rail);

/**
 * @brief Removes a regulator rail from the power manager's budget.
 * @param[in] ref Reference naming the regulator device ID.
 * @return NULL on success, ERR_PWRM_NOT_READY when stopped, or ERR_PWRM_NOT_FOUND.
 */
MUST_USE err_h sys_power_manager_remove_rail(const sys_power_rail_ref_t* ref);

/**
 * @brief Updates the budget enforcement mode, soft margin and fallback source.
 * @param[in] cfg Budget configuration.
 * @return NULL on success, ERR_PWRM_NOT_READY when stopped, or validation error.
 */
MUST_USE err_h sys_power_manager_set_config(const sys_power_manager_cfg_t* cfg);

/**
 * @brief Reads the active budget configuration.
 * @param[out] out Destination for the current configuration.
 * @return NULL on success, ERR_PWRM_NOT_READY when stopped.
 */
MUST_USE err_h sys_power_manager_get_config(sys_power_manager_cfg_t* out);

/**
 * @brief Configures the external PSU limits (0/0 removes the PSU configuration).
 * @param[in] psu PSU voltage and current limits.
 * @return NULL on success, ERR_PWRM_NOT_READY when stopped, or validation error.
 */
MUST_USE err_h sys_power_manager_set_psu(const sys_power_psu_t* psu);

/**
 * @brief Reads the configured external PSU limits.
 * @param[out] out Destination for the PSU limits.
 * @return NULL on success, ERR_PWRM_NOT_READY when stopped.
 */
MUST_USE err_h sys_power_manager_get_psu(sys_power_psu_t* out);

/**
 * @brief Configures battery chemistry, cell count and low/critical thresholds.
 * @param[in] battery Battery configuration.
 * @return NULL on success, ERR_PWRM_NOT_READY when stopped, or validation error.
 */
MUST_USE err_h sys_power_manager_set_battery(const sys_power_battery_t* battery);

/**
 * @brief Reads the configured battery parameters.
 * @param[out] out Destination for the battery configuration.
 * @return NULL on success, ERR_PWRM_NOT_READY when stopped.
 */
MUST_USE err_h sys_power_manager_get_battery(sys_power_battery_t* out);

/**
 * @brief Sets the USB-PD sink negotiation policy and applies it if a USB-PD device is configured.
 * @param[in] pd Requested USB-PD mode and target voltage.
 * @return NULL on success, ERR_PWRM_NOT_READY when stopped, or validation/device error.
 */
MUST_USE err_h sys_power_manager_set_pd(const sys_power_pd_t* pd);

/**
 * @brief Reads the configured USB-PD request policy.
 * @param[out] out Destination for the USB-PD configuration.
 * @return NULL on success, ERR_PWRM_NOT_READY when stopped.
 */
MUST_USE err_h sys_power_manager_get_pd(sys_power_pd_t* out);

/**
 * @brief Replaces the fault response matrix for the board and rails.
 * @param[in] rows  Array of response rows.
 * @param[in] count Number of rows in @p rows.
 * @return NULL on success, ERR_PWRM_NOT_READY when stopped, or validation error.
 */
MUST_USE err_h sys_power_manager_set_matrix(const sys_power_response_row_t* rows, uint8_t count);

/**
 * @brief Reads the current fault response matrix.
 * @param[out] rows  Destination array.
 * @param[in]  cap   Capacity of @p rows in entries.
 * @param[out] count Number of rows written.
 * @return NULL on success, ERR_PWRM_NOT_READY when stopped, or ERR_CMD_OUT_FULL if @p cap is too small.
 */
MUST_USE err_h sys_power_manager_get_matrix(sys_power_response_row_t* rows, uint8_t cap, uint8_t* count);

/**
 * @brief Reads a snapshot of the live power manager status.
 * @param[out] out Destination for the status snapshot.
 * @return NULL on success, ERR_PWRM_NOT_READY when stopped.
 */
MUST_USE err_h sys_power_manager_get_status(sys_power_status_t* out);

#ifdef __cplusplus
}
#endif
