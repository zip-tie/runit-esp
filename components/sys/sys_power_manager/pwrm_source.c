/**
 * @file pwrm_source.c
 * @brief What the board's source gives (pwrm_source.h).
 */

#include "pwrm_source.h"

#include <stddef.h>

#include "kconfig/sys_power_manager.h"
#include "utils.h"

/** @brief The input matches a request within a tenth of it, never closer than this. */
#define MATCH_MIN_MV 500u

/** @brief `value`, at most `max`. */
static uint32_t at_most(uint32_t value, uint32_t max) {
  return value > max ? max : value;
}

bool pwrm_pick_offer(const sys_power_usb_pd_option_t* opt, uint8_t count, uint32_t want_mV,
                     const sys_power_layout_t* layout, pwrm_offer_t* out) {
  if (want_mV == 0) {
    for (uint8_t i = 0; i < count; i++) {
      want_mV = opt[i].max_mV > want_mV ? opt[i].max_mV : want_mV;
    }
  }
  want_mV = at_most(want_mV, layout->max_mV);
  const sys_power_usb_pd_option_t* fixed = NULL;
  for (uint8_t i = 0; i < count; i++) {
    if (opt[i].type == SYS_POWER_USB_PD_OPTION_FIXED) {
      if (opt[i].max_mV <= want_mV && (fixed == NULL || opt[i].max_mV > fixed->max_mV)) {
        fixed = &opt[i];
      }
    } else if (want_mV > 0 && opt[i].min_mV <= want_mV && want_mV <= opt[i].max_mV) {
      *out = (pwrm_offer_t){.mV = want_mV, .mA = at_most(opt[i].max_mA, layout->max_mA), .type = opt[i].type};
      return true;
    }
  }
  if (fixed == NULL) {
    return false;
  }
  *out = (pwrm_offer_t){.mV = fixed->max_mV, .mA = at_most(fixed->max_mA, layout->max_mA), .type = fixed->type};
  return true;
}

bool pwrm_input_off(uint32_t input_mV, uint32_t asked_mV) {
  const uint32_t off_mV = input_mV > asked_mV ? input_mV - asked_mV : asked_mV - input_mV;
  const uint32_t tenth_mV = asked_mV / 10u;
  return off_mV > (tenth_mV > MATCH_MIN_MV ? tenth_mV : MATCH_MIN_MV);
}

uint32_t pwrm_source_mA(sys_power_source_e source, const sys_power_layout_t* layout, const sys_power_psu_t* psu,
                        uint32_t pd_mA) {
  uint32_t mA = layout->unknown_source_mA;
  if (source == SYS_POWER_SOURCE_BATTERY) {
    mA = layout->max_mA;
  } else if (source == SYS_POWER_SOURCE_PSU) {
    mA = psu->max_mA > 0 ? psu->max_mA : layout->max_mA;
  } else if (source == SYS_POWER_SOURCE_USB && pd_mA > 0) {
    mA = pd_mA;
  }
  return at_most(mA, layout->max_mA);
}

/** @brief The discharge curve of a LiPo cell at rest, from full to empty. */
static const struct {
  uint16_t mV;
  uint8_t pct;
} k_lipo_curve[] = {
    {4200, 100}, {4150, 95}, {4110, 90}, {4080, 85}, {4020, 80}, {3980, 75}, {3950, 70},
    {3910, 65},  {3870, 60}, {3850, 55}, {3840, 50}, {3820, 45}, {3800, 40}, {3790, 35},
    {3770, 30},  {3750, 25}, {3730, 20}, {3710, 15}, {3690, 10}, {3610, 5},  {3270, 0},
};

uint8_t pwrm_lipo_pct(int32_t cell_mV) {
  if (cell_mV >= k_lipo_curve[0].mV) {
    return 100;
  }
  for (uint32_t i = 1; i < ARRAY_LEN(k_lipo_curve); i++) {
    if (cell_mV >= k_lipo_curve[i].mV) {
      const int32_t span_mV = k_lipo_curve[i - 1].mV - k_lipo_curve[i].mV;
      const int32_t span_pct = k_lipo_curve[i - 1].pct - k_lipo_curve[i].pct;
      return (uint8_t)(k_lipo_curve[i].pct + (cell_mV - k_lipo_curve[i].mV) * span_pct / span_mV);
    }
  }
  return 0;
}

bool pwrm_battery_crossed(bool* latched, uint8_t pct, uint8_t threshold) {
  if (!*latched && pct <= threshold) {
    *latched = true;
    return true;
  }
  if (pct >= threshold + CONFIG_SYS_POWER_MANAGER_BATTERY_HYSTERESIS_PCT) {
    *latched = false;
  }
  return false;
}
