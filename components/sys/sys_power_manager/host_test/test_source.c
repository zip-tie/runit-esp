/**
 * @file test_source.c
 * @brief Host tests of what the board's source gives (pwrm_source.c): the USB-PD offer picked, the source's current, the
 *        battery's charge and its thresholds. Only values.
 */
#include "kconfig/sys_power_manager.h"
#include "pwrm_source.h"

#include "host_test.h"

#define FIXED(mV_, mA_) {.type = SYS_POWER_USB_PD_OPTION_FIXED, .min_mV = (mV_), .max_mV = (mV_), .max_mA = (mA_)}

static const sys_power_usb_pd_option_t k_offers[] = {
    FIXED(5000, 3000), FIXED(9000, 3000), FIXED(20000, 5000),
    {.type = SYS_POWER_USB_PD_OPTION_FIXED + 1, .min_mV = 5000, .max_mV = 11000, .max_mA = 2000}};

static sys_power_layout_t s_layout;

void setUp(void) {
  s_layout = (sys_power_layout_t){.max_mV = 20000, .max_mA = 4000, .unknown_source_mA = 500};
}

void tearDown(void) {}

void test_an_adjustable_offer_gives_the_voltage_itself(void) {
  pwrm_offer_t o;
  TEST_ASSERT_TRUE(pwrm_pick_offer(k_offers, 4, 10000, &s_layout, &o));
  TEST_ASSERT_EQUAL_UINT32(10000, o.mV);
  TEST_ASSERT_EQUAL_UINT32(2000, o.mA);
}

void test_else_the_highest_fixed_offer_below(void) {
  pwrm_offer_t o;
  TEST_ASSERT_TRUE(pwrm_pick_offer(k_offers, 3, 12000, &s_layout, &o));
  TEST_ASSERT_EQUAL_UINT32(9000, o.mV);
  TEST_ASSERT_EQUAL_UINT8(SYS_POWER_USB_PD_OPTION_FIXED, o.type);
}

void test_the_highest_offer_stays_within_the_board(void) {
  pwrm_offer_t o;
  TEST_ASSERT_TRUE(pwrm_pick_offer(k_offers, 3, 0, &s_layout, &o));
  TEST_ASSERT_EQUAL_UINT32(20000, o.mV);
  TEST_ASSERT_EQUAL_UINT32(4000, o.mA);
  s_layout.max_mV = 15000;
  TEST_ASSERT_TRUE(pwrm_pick_offer(k_offers, 3, 0, &s_layout, &o));
  TEST_ASSERT_EQUAL_UINT32(9000, o.mV);
}

void test_no_offer_fits(void) {
  pwrm_offer_t o;
  TEST_ASSERT_FALSE(pwrm_pick_offer(k_offers, 0, 0, &s_layout, &o));
  TEST_ASSERT_FALSE(pwrm_pick_offer(k_offers, 3, 4000, &s_layout, &o));
}

void test_the_input_matches_within_a_tenth_and_half_a_volt(void) {
  TEST_ASSERT_FALSE(pwrm_input_off(4500, 5000));
  TEST_ASSERT_TRUE(pwrm_input_off(4499, 5000));
  TEST_ASSERT_FALSE(pwrm_input_off(13500, 15000));
  TEST_ASSERT_TRUE(pwrm_input_off(16501, 15000));
}

void test_each_source_has_its_current_within_the_board(void) {
  sys_power_psu_t psu = {0};
  TEST_ASSERT_EQUAL_UINT32(500, pwrm_source_mA(SYS_POWER_SOURCE_UNKNOWN, &s_layout, &psu, 3000));
  TEST_ASSERT_EQUAL_UINT32(500, pwrm_source_mA(SYS_POWER_SOURCE_USB, &s_layout, &psu, 0));
  TEST_ASSERT_EQUAL_UINT32(3000, pwrm_source_mA(SYS_POWER_SOURCE_USB, &s_layout, &psu, 3000));
  TEST_ASSERT_EQUAL_UINT32(4000, pwrm_source_mA(SYS_POWER_SOURCE_BATTERY, &s_layout, &psu, 0));
  TEST_ASSERT_EQUAL_UINT32(4000, pwrm_source_mA(SYS_POWER_SOURCE_PSU, &s_layout, &psu, 0));
  psu.max_mA = 1500;
  TEST_ASSERT_EQUAL_UINT32(1500, pwrm_source_mA(SYS_POWER_SOURCE_PSU, &s_layout, &psu, 0));
  psu.max_mA = 9000;
  TEST_ASSERT_EQUAL_UINT32(4000, pwrm_source_mA(SYS_POWER_SOURCE_PSU, &s_layout, &psu, 0));
}

void test_the_charge_follows_the_curve_between_its_points(void) {
  TEST_ASSERT_EQUAL_UINT8(100, pwrm_lipo_pct(4300));
  TEST_ASSERT_EQUAL_UINT8(50, pwrm_lipo_pct(3840));
  TEST_ASSERT_EQUAL_UINT8(97, pwrm_lipo_pct(4175));
  TEST_ASSERT_EQUAL_UINT8(0, pwrm_lipo_pct(3270));
  TEST_ASSERT_EQUAL_UINT8(0, pwrm_lipo_pct(0));
}

void test_a_threshold_is_told_once_until_the_charge_is_well_above_it(void) {
  bool latched = false;
  TEST_ASSERT_FALSE(pwrm_battery_crossed(&latched, 21, 20));
  TEST_ASSERT_TRUE(pwrm_battery_crossed(&latched, 20, 20));
  TEST_ASSERT_FALSE(pwrm_battery_crossed(&latched, 19, 20));
  TEST_ASSERT_FALSE(pwrm_battery_crossed(&latched, 20 + CONFIG_SYS_POWER_MANAGER_BATTERY_HYSTERESIS_PCT - 1, 20));
  TEST_ASSERT_FALSE(pwrm_battery_crossed(&latched, 20, 20));
  TEST_ASSERT_FALSE(pwrm_battery_crossed(&latched, 20 + CONFIG_SYS_POWER_MANAGER_BATTERY_HYSTERESIS_PCT, 20));
  TEST_ASSERT_TRUE(pwrm_battery_crossed(&latched, 20, 20));
}
