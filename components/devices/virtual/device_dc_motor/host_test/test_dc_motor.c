/**
 * @file test_dc_motor.c
 * @brief Host tests of the DC motor (device_dc_motor.md) on a DRV8962: every command reaches the bridge, a step the
 *        bridge does not take stops the motor, and a failed current reading does not end the stall watch.
 */
#include "drv8962_wire.h"

#include "device_dc_motor_ops.h"
#include "device_drv8962_ops.h"
#include "host_err.h"

#define MOTOR 9u

/** @brief The type and the create struct, as on the wire (device_dc_motor.json). */
#define DC_MOTOR_TYPE_ID 0x004Bu
typedef struct __attribute__((packed)) {
  uint8_t bridge;
  uint8_t channel;
  uint8_t one_way;
  dc_motor_settings_t settings;
} dc_motor_wire_t;

/** @brief The motor's own events: module SYS_EVENT_MODULE_TYPE(DC_MOTOR_TYPE), STALL 1 and REACHED 2. */
#define EV_STALL   EVT_TAG(SYS_EVENT_MODULE_TYPE(DC_MOTOR_TYPE_ID), 0x01)
#define EV_REACHED EVT_TAG(SYS_EVENT_MODULE_TYPE(DC_MOTOR_TYPE_ID), 0x02)

static host_events_t s_events;

void setUp(void) {
  dev_setup();
  io_reset();
  host_events_listen(&s_events, SYS_EVENT_FILTER(EV_STALL));
  host_events_listen(&s_events, SYS_EVENT_FILTER(EV_REACHED));
}

void tearDown(void) {
  tgpio_fail_voltage = false;
  dev_teardown();
  host_events_stop(&s_events);
}

/** @brief A motor on channel 0 of a DRV8962 that turns a channel off at 1 A; a stall is 200 mA for 100 ms. */
static void mk_motor(uint16_t ramp_ms) {
  mk_drv8962(0, 1);
  const dc_motor_wire_t cfg = {
      .bridge = DRV_ID,
      .settings = {.max_pct = 100, .ramp_up_ms = ramp_ms, .ramp_down_ms = ramp_ms, .stall_mA = 200, .stall_ms = 100}};
  TEST_ASSERT_NULL(create_raw(MOTOR, DC_MOTOR_TYPE_ID, 0, &cfg, sizeof cfg));
}

static err_h speed(int16_t x10) {
  return SYS_DEVICE_SET(MOTOR, OWN_DC_MOTOR, OP_SPEED, .speed_x10 = x10);
}

static int32_t output_x10(void) {
  int32_t out = -1;
  TEST_ASSERT_NULL(SYS_DEVICE_GET(MOTOR, OWN_DC_MOTOR, OP_OUTPUT, &out));
  return out;
}

static uint8_t stalled(void) {
  uint8_t s = 0xFF;
  TEST_ASSERT_NULL(SYS_DEVICE_GET(MOTOR, OWN_DC_MOTOR, OP_STALLED, &s));
  return s;
}

void test_a_speed_is_reached_along_the_ramp_and_says_so_once(void) {
  mk_motor(400);
  TEST_ASSERT_NULL(speed(1000));
  host_ms(200);
  TEST_ASSERT_INT32_WITHIN(60, 500, output_x10());
  TEST_ASSERT_EQUAL_UINT32(0, s_events.count);
  host_ms(300);
  TEST_ASSERT_EQUAL_INT32(1000, output_x10());
  TEST_ASSERT_EQUAL_UINT32(1, host_events_of(&s_events, SYS_EVENT_FILTER(EV_REACHED)));
}

void test_the_same_speed_drives_a_bridge_that_stopped_by_itself(void) {
  mk_motor(0);
  TEST_ASSERT_NULL(speed(500));
  const uint32_t duty = in_duty(1);
  TEST_ASSERT_EQUAL_UINT32(4095, in_duty(0));
  TEST_ASSERT_NULL(op_write(DRV_ID, CONTRACT_SYS_DEVICE_OP_RESET));  // the bridge brakes, the motor is not told
  TEST_ASSERT_EQUAL_UINT32(0, in_duty(0));
  TEST_ASSERT_NULL(speed(500));
  TEST_ASSERT_EQUAL_UINT32(4095, in_duty(0));
  TEST_ASSERT_EQUAL_UINT32(duty, in_duty(1));
}

void test_the_same_stop_reaches_the_bridge(void) {
  mk_motor(0);
  TEST_ASSERT_NULL(op_write(MOTOR, OWN_DC_MOTOR_OP_BRAKE));
  TEST_ASSERT_NULL(drive(0, 3000));  // someone else drives the channel
  TEST_ASSERT_NULL(op_write(MOTOR, OWN_DC_MOTOR_OP_BRAKE));
  TEST_ASSERT_EQUAL_UINT32(0, in_duty(0));
}

void test_a_step_the_bridge_refuses_stops_the_motor(void) {
  mk_motor(1000);
  TEST_ASSERT_NULL(speed(1000));
  host_ms(200);
  TEST_ASSERT_GREATER_THAN_INT32(0, output_x10());
  ipropi_mV(0, IPROPI_3A_MV);  // over the bridge's limit: it turns the channel off
  int32_t mA = 0;
  TEST_ASSERT_NULL(SYS_DEVICE_GET(DRV_ID, CONTRACT_HBRIDGE, OP_CURRENT, &mA, .channel = 0));
  ipropi_mV(0, 0);
  host_ms(100);
  TEST_ASSERT_EQUAL_INT32(0, output_x10());
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());  // one refused step, no more
  TEST_ASSERT_EQUAL_HEX32(ERR_HBRIDGE_FAULTED, err_root_tag(host_report(0)));
  TEST_ASSERT_NULL(speed(1000));  // the ramp starts at 0; its first step is refused again
  host_ms(100);
  TEST_ASSERT_EQUAL_INT32(0, output_x10());
  TEST_ASSERT_EQUAL_UINT32(2, host_reports_count());
  TEST_ASSERT_NULL(SYS_DEVICE_SET(DRV_ID, OWN_DRV8962, OP_CLEAR_FAULT, .channel = 0));
  host_ms(100);
  TEST_ASSERT_EQUAL_UINT32(0, in_duty(0));  // clearing the fault starts nothing
  TEST_ASSERT_NULL(speed(1000));
  host_ms(200);
  TEST_ASSERT_GREATER_THAN_INT32(0, output_x10());
}

void test_a_stall_stops_the_motor_after_failed_readings(void) {
  mk_motor(0);
  TEST_ASSERT_NULL(speed(1000));
  tgpio_fail_voltage = true;
  host_ms(200);
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());  // one report however many readings fail
  TEST_ASSERT_EQUAL_UINT8(0, stalled());
  tgpio_fail_voltage = false;
  ipropi_mV(0, IPROPI_0A3_MV);
  host_ms(250);
  TEST_ASSERT_EQUAL_UINT8(1, stalled());
  TEST_ASSERT_EQUAL_INT32(0, output_x10());
  TEST_ASSERT_EQUAL_UINT32(0, in_duty(0));
  TEST_ASSERT_EQUAL_UINT32(1, host_events_of(&s_events, SYS_EVENT_FILTER(EV_STALL)));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
}

void test_a_current_under_the_limit_is_no_stall(void) {
  mk_motor(0);
  TEST_ASSERT_NULL(speed(1000));
  ipropi_mV(0, 100);  // 153 mA
  host_ms(500);
  TEST_ASSERT_EQUAL_UINT8(0, stalled());
  TEST_ASSERT_EQUAL_INT32(1000, output_x10());
}
