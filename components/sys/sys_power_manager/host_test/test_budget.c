/**
 * @file test_budget.c
 * @brief Host tests of the budget's arithmetic (pwrm_budget.c): what the rails draw and share, and what a write to a
 *        rail becomes in every way it can go. No device and no manager: only values.
 */
#include "pwrm_budget.h"
#include "sys_power_vreg_contract.h"

#include "host_test.h"

#define ENABLE  CONTRACT_VREG_OP_ENABLE
#define VOLTAGE CONTRACT_VREG_OP_VOLTAGE
#define CURRENT CONTRACT_VREG_OP_CURRENT

static sys_power_layout_t s_layout;
static sys_power_manager_cfg_t s_cfg;
static pwrm_budget_t s_b;
static pwrm_rail_t s_rails[3];

/** @brief A budget of 10 W with a reserve of 2 W: 8 W for the rails. */
void setUp(void) {
  s_layout = (sys_power_layout_t){.max_mV = 20000, .max_mA = 5000, .reserve_mW = 2000, .vreg_efficiency_pct = 100};
  s_cfg = (sys_power_manager_cfg_t){.mode = SYS_POWER_BUDGET_STRICT};
  s_b = (pwrm_budget_t){.layout = &s_layout, .cfg = &s_cfg, .budget_mW = 10000};
  for (uint32_t i = 0; i < 3; i++) {
    s_rails[i] = (pwrm_rail_t){0};
  }
}

void tearDown(void) {}

static void rail(uint32_t i, bool on, uint32_t mV, uint32_t user_mA, uint32_t min_mA) {
  s_rails[i].cfg.min_mA = min_mA;
  s_rails[i].st = (pwrm_rail_state_t){.set_mV = mV, .user_mA = user_mA, .applied_mA = user_mA, .enabled = on};
}

static pwrm_decision_t decide(uint16_t op, uint32_t value) {
  return pwrm_decide(&s_b, s_rails, 3, 0, op, value);
}

/* ---- arithmetic -------------------------------------------------------------------------------------------------- */

void test_efficiency_counts_on_the_source_side(void) {
  s_layout.vreg_efficiency_pct = 80;
  TEST_ASSERT_EQUAL_UINT32(6250, pwrm_input_mW(&s_b, 5000, 1000));
  TEST_ASSERT_EQUAL_UINT32(1000, pwrm_mA_for_mW(&s_b, 6250, 5000));
}

void test_current_is_at_most_the_boards(void) {
  TEST_ASSERT_EQUAL_UINT32(5000, pwrm_mA_for_mW(&s_b, 1000000, 5000));
  TEST_ASSERT_EQUAL_UINT32(5000, pwrm_mA_for_mW(&s_b, 0, 0));
}

void test_power_past_32_bits_does_not_wrap(void) {
  TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, pwrm_input_mW(&s_b, UINT32_MAX, UINT32_MAX));
}

void test_only_the_margin_mode_goes_past_the_budget(void) {
  s_cfg.soft_margin_pct = 25;
  TEST_ASSERT_EQUAL_UINT32(1000, pwrm_limit_of(&s_cfg, 1000));
  s_cfg.mode = SYS_POWER_BUDGET_MARGIN;
  TEST_ASSERT_EQUAL_UINT32(1250, pwrm_limit_of(&s_cfg, 1000));
}

void test_automatic_rails_share_what_the_reserve_and_the_fixed_ones_leave(void) {
  rail(0, true, 5000, 400, 0);  // fixed: 2 W
  rail(1, true, 5000, 0, 0);
  rail(2, true, 12000, 0, 0);
  TEST_ASSERT_EQUAL_UINT32(4000, pwrm_committed_mW(&s_b, s_rails, 3));
  TEST_ASSERT_EQUAL_UINT32(3000, pwrm_share_mW(&s_b, s_rails, 3));
}

void test_a_rail_that_is_off_or_has_no_voltage_takes_no_share(void) {
  rail(0, false, 5000, 400, 0);
  rail(1, true, 0, 0, 0);
  TEST_ASSERT_EQUAL_UINT32(2000, pwrm_committed_mW(&s_b, s_rails, 3));
  TEST_ASSERT_EQUAL_UINT32(0, pwrm_share_mW(&s_b, s_rails, 3));
}

void test_nothing_is_left_when_the_reserve_is_past_the_budget(void) {
  s_layout.reserve_mW = 11000;
  rail(0, true, 5000, 0, 0);
  TEST_ASSERT_EQUAL_UINT32(0, pwrm_share_mW(&s_b, s_rails, 3));
}

/* ---- ENABLE ------------------------------------------------------------------------------------------------------ */

void test_enable_that_fits_grows_the_rail_and_changes_nothing_else(void) {
  rail(0, false, 5000, 1000, 100);
  const pwrm_decision_t d = decide(ENABLE, 1);
  TEST_ASSERT_FALSE(d.refused || d.limited || d.rewrite);
  TEST_ASSERT_TRUE(d.grows && d.next.enabled);
  TEST_ASSERT_EQUAL_UINT32(0, d.first_mA);
}

void test_enable_cuts_a_user_current_that_does_not_fit(void) {
  rail(0, false, 5000, 3000, 100);
  const pwrm_decision_t d = decide(ENABLE, 1);
  TEST_ASSERT_TRUE(d.limited && !d.refused);
  TEST_ASSERT_EQUAL_UINT32(1600, d.first_mA);
  TEST_ASSERT_EQUAL_UINT32(1600, d.next.user_mA);
  TEST_ASSERT_EQUAL_UINT32(15000, d.req_mW);
  TEST_ASSERT_EQUAL_UINT32(8000, d.avail_mW);
}

void test_enable_is_refused_when_the_least_current_does_not_fit(void) {
  rail(0, false, 5000, 0, 2000);
  TEST_ASSERT_TRUE(decide(ENABLE, 1).refused);
  rail(0, false, 5000, 3000, 1601);
  TEST_ASSERT_TRUE(decide(ENABLE, 1).refused);
}

void test_disable_always_passes(void) {
  s_b.budget_mW = 0;
  rail(0, true, 5000, 3000, 100);
  const pwrm_decision_t d = decide(ENABLE, 0);
  TEST_ASSERT_FALSE(d.refused || d.limited || d.grows || d.next.enabled);
}

/* ---- VOLTAGE ----------------------------------------------------------------------------------------------------- */

void test_voltage_is_at_most_the_boards(void) {
  const pwrm_decision_t d = decide(VOLTAGE, 25000);
  TEST_ASSERT_TRUE(d.limited && d.rewrite);
  TEST_ASSERT_EQUAL_UINT32(20000, d.value);
}

void test_voltage_cuts_the_user_current_first(void) {
  rail(0, true, 5000, 1000, 100);
  const pwrm_decision_t d = decide(VOLTAGE, 16000);
  TEST_ASSERT_TRUE(d.limited && !d.rewrite);
  TEST_ASSERT_EQUAL_UINT32(500, d.first_mA);
  TEST_ASSERT_EQUAL_UINT32(16000, d.next.set_mV);
}

void test_voltage_is_cut_where_the_least_current_ends(void) {
  rail(0, true, 5000, 1000, 800);
  const pwrm_decision_t d = decide(VOLTAGE, 16000);
  TEST_ASSERT_TRUE(d.limited && d.rewrite && !d.refused);
  TEST_ASSERT_EQUAL_UINT32(800, d.first_mA);
  TEST_ASSERT_EQUAL_UINT32(10000, d.value);
}

void test_voltage_is_refused_with_no_power_left(void) {
  s_b.budget_mW = 2000;
  rail(0, true, 5000, 1000, 800);
  TEST_ASSERT_TRUE(decide(VOLTAGE, 6000).refused);
}

void test_voltage_of_a_rail_that_is_off_is_not_held_to_the_budget(void) {
  rail(0, false, 5000, 5000, 800);
  const pwrm_decision_t d = decide(VOLTAGE, 20000);
  TEST_ASSERT_FALSE(d.limited || d.rewrite || d.refused);
}

/* ---- CURRENT ----------------------------------------------------------------------------------------------------- */

void test_current_is_cut_to_what_the_other_fixed_rails_leave(void) {
  rail(0, true, 5000, 1000, 0);  // its own 5 W are free for it
  rail(1, true, 5000, 800, 0);   // 4 W
  const pwrm_decision_t d = decide(CURRENT, 3000);
  TEST_ASSERT_TRUE(d.limited && d.rewrite);
  TEST_ASSERT_EQUAL_UINT32(4000, d.avail_mW);
  TEST_ASSERT_EQUAL_UINT32(800, d.value);
  TEST_ASSERT_FALSE(d.grows);
}

void test_current_below_the_least_that_fits_is_refused(void) {
  rail(0, true, 5000, 0, 1601);
  TEST_ASSERT_TRUE(decide(CURRENT, 3000).refused);
}

void test_current_zero_gives_the_rail_back_to_the_automatic_share(void) {
  rail(0, true, 5000, 1000, 0);
  const pwrm_decision_t d = decide(CURRENT, 0);
  TEST_ASSERT_TRUE(d.to_auto && d.grows && d.rewrite);
  TEST_ASSERT_EQUAL_UINT32(0, d.next.user_mA);
}

/* ---- no limits --------------------------------------------------------------------------------------------------- */

void test_with_the_limits_off_every_write_passes_and_is_tracked(void) {
  s_cfg.mode = SYS_POWER_BUDGET_DISABLED;
  s_b.budget_mW = 0;
  rail(0, true, 5000, 1000, 2000);
  pwrm_decision_t d = decide(VOLTAGE, 30000);
  TEST_ASSERT_FALSE(d.refused || d.limited || d.rewrite || d.grows);
  TEST_ASSERT_EQUAL_UINT32(30000, d.next.set_mV);
  d = decide(CURRENT, 9000);
  TEST_ASSERT_EQUAL_UINT32(9000, d.next.user_mA);
  d = decide(CURRENT, 0);
  TEST_ASSERT_FALSE(d.rewrite);
  TEST_ASSERT_EQUAL_UINT32(5000, d.next.applied_mA);
}
