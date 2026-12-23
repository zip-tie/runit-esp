/**
 * @file test_drv8962.c
 * @brief Host tests of the DRV8962 (device_drv8962.md): a fault is latched and published once, a channel it turned off
 *        stays off until the fault is cleared, and without that setting the channel goes on.
 */
#include "drv8962_wire.h"

#include "device_drv8962_ops.h"
#include "host_err.h"

static host_events_t s_faults;

void setUp(void) {
  dev_setup();
  io_reset();
  host_events_listen(&s_faults, SYS_EVENT_FILTER(EVT_TAG(MODULE_ID_HBRIDGE, SYS_EVENT_ANY_CODE)));
}

void tearDown(void) {
  tgpio_fail_level = false;
  dev_teardown();
  host_events_stop(&s_faults);
}

static int32_t current_mA(uint8_t channel) {
  int32_t mA = 0;
  TEST_ASSERT_NULL(SYS_DEVICE_GET(DRV_ID, CONTRACT_HBRIDGE, OP_CURRENT, &mA, .channel = channel));
  return mA;
}

static drv8962_fault_t fault_of(uint8_t channel) {
  drv8962_fault_t f = {0};
  TEST_ASSERT_NULL(SYS_DEVICE_GET(DRV_ID, OWN_DRV8962, OP_FAULT, &f, .channel = channel));
  return f;
}

/** @brief Channel 0 forward at 3000 of 4095 steps, then over its limit: the reading trips it. */
static void trip_channel_0(void) {
  TEST_ASSERT_NULL(drive(0, 3000));
  TEST_ASSERT_EQUAL_UINT32(4095, in_duty(0));
  TEST_ASSERT_EQUAL_UINT32(1095, in_duty(1));
  ipropi_mV(0, IPROPI_3A_MV);
  TEST_ASSERT_EQUAL_INT32(3053, current_mA(0));
}

static void assert_braked(uint8_t in) {
  TEST_ASSERT_EQUAL_UINT32(0, in_duty(in));
  TEST_ASSERT_EQUAL_UINT8(1, tgpio_pins[DRV_GPIO][4 + in].level);  // EN high, IN low: the brake
}

void test_overcurrent_brakes_latches_and_is_published_once(void) {
  mk_drv8962(0, 1);
  trip_channel_0();
  (void)current_mA(0);
  assert_braked(0);
  assert_braked(1);
  TEST_ASSERT_EQUAL_UINT8(1, fault_of(0).fault);
  TEST_ASSERT_EQUAL_UINT8(SYS_HBRIDGE_FAULT_OVERCURRENT, fault_of(0).reason);
  TEST_ASSERT_EQUAL_UINT32(1, s_faults.count);
  TEST_ASSERT_EQUAL_HEX32(HBRIDGE_EV_OVERCURRENT, host_event(&s_faults, 0)->key.tag);
  TEST_ASSERT_EQUAL_UINT8(0, fault_of(1).fault);
}

void test_a_drive_of_a_channel_its_fault_turned_off_is_refused(void) {
  mk_drv8962(0, 1);
  trip_channel_0();
  err_h e = drive(0, 3000);
  const err_h cause = unwrap(e, DRV_ID, CONTRACT_HBRIDGE_OP_DRIVE, CMD_DIR_WRITE);
  TEST_ASSERT_EQUAL_HEX32(ERR_HBRIDGE_FAULTED, err_tag(cause));
  TEST_ASSERT_EQUAL_UINT8(0, ERR_DATA(cause, ERR_HBRIDGE_FAULTED)->channel);
  TEST_ASSERT_EQUAL_UINT8(SYS_HBRIDGE_FAULT_OVERCURRENT, ERR_DATA(cause, ERR_HBRIDGE_FAULTED)->reason);
  err_free(e);
  assert_braked(0);
  TEST_ASSERT_NULL(drive(1, 1000));  // the other channel works
  TEST_ASSERT_EQUAL_UINT32(4095, in_duty(2));
}

void test_brake_and_coast_of_a_faulted_channel_work(void) {
  mk_drv8962(0, 1);
  trip_channel_0();
  TEST_ASSERT_NULL(SYS_DEVICE_SET(DRV_ID, CONTRACT_HBRIDGE, OP_COAST, .channel = 0));
  TEST_ASSERT_EQUAL_UINT8(0, tgpio_pins[DRV_GPIO][4].level);
  TEST_ASSERT_NULL(SYS_DEVICE_SET(DRV_ID, CONTRACT_HBRIDGE, OP_BRAKE, .channel = 0));
  assert_braked(0);
}

void test_clear_fault_lets_the_channel_run_again_and_trip_again(void) {
  mk_drv8962(0, 1);
  trip_channel_0();
  ipropi_mV(0, 0);
  TEST_ASSERT_NULL(SYS_DEVICE_SET(DRV_ID, OWN_DRV8962, OP_CLEAR_FAULT, .channel = 0));
  assert_braked(0);
  trip_channel_0();
  assert_braked(0);
  TEST_ASSERT_EQUAL_UINT32(2, s_faults.count);
}

void test_reset_clears_every_fault_and_brakes(void) {
  mk_drv8962(0, 1);
  trip_channel_0();
  ipropi_mV(0, 0);
  TEST_ASSERT_NULL(drive(1, 2000));
  TEST_ASSERT_NULL(op_write(DRV_ID, CONTRACT_SYS_DEVICE_OP_RESET));
  assert_braked(0);
  assert_braked(2);
  TEST_ASSERT_EQUAL_UINT8(0, fault_of(0).fault);
  TEST_ASSERT_NULL(drive(0, 3000));
}

void test_a_brake_that_failed_is_tried_again_while_over_the_limit(void) {
  mk_drv8962(0, 1);
  TEST_ASSERT_NULL(drive(0, 3000));
  ipropi_mV(0, IPROPI_3A_MV);
  // EN of the channel is written with LEVEL: the trip's brake fails
  tgpio_fail_level = true;
  int32_t mA = 0;
  TEST_ASSERT_ERR_ROOT(ERR_T_LOW, SYS_DEVICE_GET(DRV_ID, CONTRACT_HBRIDGE, OP_CURRENT, &mA, .channel = 0));
  tgpio_fail_level = false;
  tgpio_pins[DRV_GPIO][4].level = tgpio_pins[DRV_GPIO][5].level = 0;
  (void)current_mA(0);
  assert_braked(0);
  assert_braked(1);
  TEST_ASSERT_EQUAL_UINT32(1, s_faults.count);
}

void test_nfault_publishes_no_fault_a_channel_has_already(void) {
  mk_drv8962(0, 1);
  trip_channel_0();
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(IO_EV_FALLING, DRV_GPIO2, 5, .level = 0));
  TEST_ASSERT_EQUAL_UINT32(1, s_faults.count);
  // nothing over the limit and nothing driving: thermal or low supply, on the channel that has no fault yet
  ipropi_mV(0, 0);
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(IO_EV_FALLING, DRV_GPIO2, 5, .level = 0));
  TEST_ASSERT_EQUAL_UINT32(2, s_faults.count);
  TEST_ASSERT_EQUAL_HEX32(HBRIDGE_EV_THERMAL_OR_UVLO, host_event(&s_faults, 1)->key.tag);
  TEST_ASSERT_EQUAL_UINT16(1, host_event(&s_faults, 1)->key.channel);
  TEST_ASSERT_EQUAL_UINT8(SYS_HBRIDGE_FAULT_OVERCURRENT, fault_of(0).reason);
}

void test_without_turn_off_a_faulted_channel_goes_on(void) {
  mk_drv8962(0, 0);
  trip_channel_0();
  TEST_ASSERT_EQUAL_UINT8(1, fault_of(0).fault);
  TEST_ASSERT_EQUAL_UINT32(4095, in_duty(0));
  TEST_ASSERT_NULL(drive(0, -3000));
  TEST_ASSERT_EQUAL_UINT32(1095, in_duty(0));
  TEST_ASSERT_EQUAL_UINT32(1, s_faults.count);
}

void test_turn_off_switched_on_brakes_a_channel_that_ran_on(void) {
  mk_drv8962(0, 0);
  trip_channel_0();
  TEST_ASSERT_NULL(drive(1, 2000));
  TEST_ASSERT_NULL(SYS_DEVICE_SET(DRV_ID, OWN_DRV8962, OP_SETTINGS, .topology = 0, .current_limit_mA = 1000,
                                  .turn_off_at_ocp = 1));
  assert_braked(0);
  assert_braked(1);
  TEST_ASSERT_EQUAL_UINT32(4095, in_duty(2));
  TEST_ASSERT_ERR_ROOT(ERR_HBRIDGE_FAULTED, drive(0, 3000));
}
