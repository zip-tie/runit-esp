/**
 * @file test_dht11.c
 * @brief Host tests of the DHT11 (device_dht11.md): the frame of its datasheet, tenths and a sign, a damaged one, none,
 * a late interrupt, and how long the wire is low.
 */
#include "host_err.h"
#include "iotest.h"
#include "sys_sensor_contract.h"

#define GPIO    2u
#define SENSOR  5u
#define PIN     3u
#define PERIOD  2000u
#define TYPE_ID 0x0056u

typedef struct __attribute__((packed)) {
  sys_io_pin_t pin;
  uint16_t period_ms;
} wire_t;

enum { TEMPERATURE, HUMIDITY };

static uint8_t s_frame[5];  // what the sensor answers
static uint32_t s_falls;    // how many of the frame's falls come
static bool s_own_fall;     // letting the wire go makes one too
static uint32_t s_asked;    // how often the wire was let go
static uint32_t s_late_us;  // how late the interrupt of the 10th is

/** @brief The sensor: the board lets the wire go, which was low, and the falls come. */
static bool answer(uint8_t pin, const io_pulse_args_t* p) {
  sys_io_edges_t* e = tgpio_edges[pin];
  TEST_ASSERT_NOT_NULL(e);
  TEST_ASSERT_EQUAL_UINT8(SYS_IO_INTR_MODE_FALLING_EDGE, e->mode);
  TEST_ASSERT_EQUAL_UINT8(0, p->level);
  TEST_ASSERT_EQUAL_UINT8(0, tgpio_pins[GPIO][pin].level);
  s_asked++;
  uint32_t at = 0xFFFFFF00u;  // the clock's low half turns over in the frame
  if (s_own_fall) {
    e->us[e->count] = at - 13u;
    e->count = (uint16_t)(e->count + 1u);
  }
  for (uint32_t i = 0; i < s_falls && e->count < e->max; i++) {
    e->us[e->count] = at + (i == 10u ? s_late_us : 0u);
    e->count = (uint16_t)(e->count + 1u);
    if (i == 0) {
      at += 170u;
    } else if (i < 41u) {
      const uint32_t bit = i - 1u;
      at += s_frame[bit / 8u] << (bit % 8u) & 0x80 ? 125u : 78u;
    }
  }
  return true;
}

void setUp(void) {
  dev_setup();
  io_reset();
  tgpio_pulse = answer;
  s_falls = 42;
  s_late_us = 0;
  s_own_fall = false;
  s_asked = 0;
  mk_gpio(GPIO, TGPIO_TYPE_ID, (tgpio_cfg_t){.count = 8});
  const wire_t cfg = {.pin = pin_of(GPIO, PIN), .period_ms = PERIOD};
  TEST_ASSERT_NULL(create_raw(SENSOR, TYPE_ID, 0, &cfg, sizeof cfg));
}

void tearDown(void) {
  dev_teardown();
  io_reset();
}

static void set_frame(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
  const uint8_t frame[5] = {a, b, c, d, (uint8_t)(a + b + c + d)};
  memcpy(s_frame, frame, sizeof frame);
}

static err_h value(uint8_t channel, int32_t* out) {
  return SYS_DEVICE_GET(SENSOR, CONTRACT_SENSOR, OP_VALUE, out, .channel = channel);
}

static void assert_values(int32_t temperature, int32_t humidity) {
  int32_t t, h;
  host_ms(PERIOD);
  TEST_ASSERT_NULL(value(TEMPERATURE, &t));
  TEST_ASSERT_NULL(value(HUMIDITY, &h));
  TEST_ASSERT_EQUAL_INT32(temperature, t);
  TEST_ASSERT_EQUAL_INT32(humidity, h);
}

void test_the_datasheet_s_frame(void) {
  int32_t v;
  TEST_ASSERT_ERR_HAS(ERR_SENSOR_NO_VALUE, value(TEMPERATURE, &v));
  set_frame(0x35, 0x00, 0x18, 0x00);
  assert_values(24000, 53000);
}

void test_tenths_and_the_sign_in_them(void) {
  set_frame(0x35, 0x00, 0x18, 0x04);
  assert_values(24400, 53000);
  set_frame(0x35, 0x00, 0x0A, 0x81);
  assert_values(-10100, 53000);
}

void test_a_late_interrupt_does_no_harm(void) {
  set_frame(0x35, 0x00, 0x18, 0x04);
  s_late_us = 15;
  assert_values(24400, 53000);
}

void test_a_fall_of_letting_go_does_no_harm(void) {
  set_frame(0x35, 0x00, 0x18, 0x04);
  s_own_fall = true;
  assert_values(24400, 53000);
}

void test_the_wire_is_low_for_twenty_ms(void) {
  host_ms(999);
  TEST_ASSERT_EQUAL_UINT8(1, tgpio_pins[GPIO][PIN].level);
  host_ms(1);
  TEST_ASSERT_EQUAL_UINT8(0, tgpio_pins[GPIO][PIN].level);
  host_ms(19);
  TEST_ASSERT_EQUAL_UINT32(0, s_asked);
  host_ms(1);
  TEST_ASSERT_EQUAL_UINT32(1, s_asked);
  host_ms(PERIOD - 1u);
  TEST_ASSERT_EQUAL_UINT32(1, s_asked);
  host_ms(1);
  TEST_ASSERT_EQUAL_UINT32(2, s_asked);
}

void test_a_damaged_frame_is_no_value_and_the_next_one_is(void) {
  int32_t v;
  set_frame(0x35, 0x00, 0x18, 0x04);
  s_frame[0] ^= 1u;
  host_ms(PERIOD);
  TEST_ASSERT_ERR_HAS(ERR_SENSOR_BAD_DATA, value(TEMPERATURE, &v));
  s_frame[0] ^= 1u;
  s_falls = 30;
  host_ms(PERIOD);
  TEST_ASSERT_ERR_HAS(ERR_SENSOR_BAD_DATA, value(HUMIDITY, &v));
  s_falls = 42;
  assert_values(24400, 53000);
}

void test_no_fall_or_only_our_own_is_no_answer(void) {
  int32_t v;
  s_falls = 0;
  host_ms(PERIOD);
  TEST_ASSERT_ERR_HAS(ERR_SENSOR_NO_ANSWER, value(TEMPERATURE, &v));
  s_own_fall = true;
  host_ms(PERIOD);
  TEST_ASSERT_ERR_HAS(ERR_SENSOR_NO_ANSWER, value(TEMPERATURE, &v));
}

void test_suspend_lets_the_wire_go_and_resume_waits_a_period(void) {
  set_frame(0x35, 0x00, 0x18, 0x04);
  host_ms(1010);  // the wire is low
  TEST_ASSERT_NULL(op_write(SENSOR, CONTRACT_SYS_DEVICE_OP_SUSPEND));
  TEST_ASSERT_EQUAL_UINT8(1, tgpio_pins[GPIO][PIN].level);
  host_ms(PERIOD);
  TEST_ASSERT_EQUAL_UINT8(1, tgpio_pins[GPIO][PIN].level);
  TEST_ASSERT_NULL(op_write(SENSOR, CONTRACT_SYS_DEVICE_OP_RESUME));
  host_ms(PERIOD - 1u);
  TEST_ASSERT_EQUAL_UINT8(1, tgpio_pins[GPIO][PIN].level);
  assert_values(24400, 53000);
}

void test_the_edges_are_let_go_when_the_sensor_goes(void) {
  host_ms(1020);  // asked, not taken yet
  TEST_ASSERT_NOT_NULL(tgpio_edges[PIN]);
  TEST_ASSERT_NULL(op_write(SENSOR, CONTRACT_SYS_DEVICE_OP_REMOVE));
  TEST_ASSERT_NULL(tgpio_edges[PIN]);
}
