/**
 * @file pwrm_source.h
 * @brief What the board's source gives (sys_power_manager.md "USB-PD", "Battery"): the USB-PD offer for a wanted voltage,
 * the source's current limit and the battery's charge. Pure: no state of its own, no device, no lock and no event.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "sys_power_manager.h"
#include "sys_power_usb_pd_contract.h"

/** @brief A USB-PD offer picked for a request. */
typedef struct {
  uint32_t mV;   /**< Voltage to ask for */
  uint32_t mA;   /**< The most current there, within the board's */
  sys_power_usb_pd_option_type_e type;
} pwrm_offer_t;

/**
 * @brief Picks an offer: an adjustable one that covers the voltage, else the highest fixed one at or below it.
 * @param[in]  opt     The charger's offers
 * @param[in]  count   Their number
 * @param[in]  want_mV The voltage; 0: the highest offered. At most the board's either way
 * @param[in]  layout  The board's limits
 * @param[out] out     The offer
 * @return false when none fits
 */
bool pwrm_pick_offer(const sys_power_usb_pd_option_t* opt, uint8_t count, uint32_t want_mV,
                     const sys_power_layout_t* layout, pwrm_offer_t* out);

/**
 * @brief Whether the measured input is not at the voltage asked for: off by more than a tenth of it, 500 mV at least.
 * @param[in] input_mV The measured input
 * @param[in] asked_mV The voltage asked for
 * @return true when it is off
 */
bool pwrm_input_off(uint32_t input_mV, uint32_t asked_mV);

/**
 * @brief The most current a source gives.
 * @param[in] source sys_power_source_e
 * @param[in] layout The board's limits, and its default for an unknown source
 * @param[in] psu    The power supply's limits as entered
 * @param[in] pd_mA  The current of the USB-PD profile in use; 0: none
 * @return Current in mA, at most the board's
 */
uint32_t pwrm_source_mA(sys_power_source_e source, const sys_power_layout_t* layout, const sys_power_psu_t* psu,
                        uint32_t pd_mA);

/**
 * @brief The charge of a LiPo cell from its voltage, along its discharge curve.
 * @param[in] cell_mV The cell's voltage
 * @return 0..100 %
 */
uint8_t pwrm_lipo_pct(int32_t cell_mV);

/**
 * @brief Whether the charge falls to a threshold now: told once, again only after it was a hysteresis above it.
 * @param[in,out] latched   Whether it was told; the caller's, one per threshold
 * @param[in]     pct       The charge
 * @param[in]     threshold The threshold
 * @return true the first time
 */
bool pwrm_battery_crossed(bool* latched, uint8_t pct, uint8_t threshold);
