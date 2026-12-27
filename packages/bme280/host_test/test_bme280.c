/**
 * @file test_bme280.c
 * @brief Host tests of the BME280 (device_bme280.md): its integer calculations against the datasheet's own in floating point
 *        (appendix 8.1), a chip that is another one, a sensor that is gone and comes back.
 */
#include "host_err.h"
#include "iotest.h"
#include "sys_sensor_contract.h"
#include "ti2c_bus.h"

#define BUS     1u
#define SENSOR  5u
#define PERIOD  1000u
#define TYPE_ID 0x0055u

typedef struct __attribute__((packed)) {
  uint8_t i2c_bus;
  uint8_t i2c_addr;
  uint16_t period_ms;
} wire_t;

enum { TEMPERATURE, HUMIDITY, PRESSURE };

/** @brief The numbers of one chip, none of them 0, so that every term counts. */
enum { T1 = 27504, T2 = 26435, T3 = -1000, P1 = 36477, P2 = -10685, P3 = 3024, P4 = 2855, P5 = 140, P6 = -7, P7 = 15500,
       P8 = -14600, P9 = 6000, H1 = 75, H2 = 361, H3 = 1, H4 = 341, H5 = -50, H6 = 30 };

static void put(uint8_t reg, int value) {
  ti2c_regs[reg] = (uint8_t)value;
  ti2c_regs[reg + 1u] = (uint8_t)((unsigned)value >> 8);
}

void setUp(void) {
  dev_setup();
  ti2c_reset();
  static const int k_t_p[] = {T1, T2, T3, P1, P2, P3, P4, P5, P6, P7, P8, P9};
  for (uint8_t i = 0; i < 12u; i++) {
    put((uint8_t)(0x88u + 2u * i), k_t_p[i]);
  }
  ti2c_regs[0xA1] = H1;
  put(0xE1, H2);
  ti2c_regs[0xE3] = H3;
  ti2c_regs[0xE4] = (uint8_t)(H4 >> 4);
  ti2c_regs[0xE5] = (uint8_t)((H4 & 0x0F) | ((unsigned)H5 & 0x0Fu) << 4);
  ti2c_regs[0xE6] = (uint8_t)((unsigned)H5 >> 4);
  ti2c_regs[0xE7] = H6;
  ti2c_regs[0xD0] = 0x60;
  TEST_ASSERT_NULL(create_raw(BUS, TI2C_BUS_TYPE_ID, 0, NULL, 0));
}

void tearDown(void) {
  ti2c_reset();
  dev_teardown();
}

static err_h make(void) {
  const wire_t cfg = {.i2c_bus = BUS, .i2c_addr = 0x76, .period_ms = PERIOD};
  return create_raw(SENSOR, TYPE_ID, 0, &cfg, sizeof cfg);
}

/** @brief What the chip has measured. */
static void set_raw(int32_t t, int32_t p, int32_t h) {
  const uint8_t data[] = {(uint8_t)(p >> 12), (uint8_t)(p >> 4), (uint8_t)(p << 4), (uint8_t)(t >> 12),
                          (uint8_t)(t >> 4),  (uint8_t)(t << 4), (uint8_t)(h >> 8), (uint8_t)h};
  memcpy(&ti2c_regs[0xF7], data, sizeof data);
}

static err_h value(uint8_t channel, int32_t* out) {
  return SYS_DEVICE_GET(SENSOR, CONTRACT_SENSOR, OP_VALUE, out, .channel = channel);
}

/** @brief The datasheet's compensation in floating point, 8.1. */
static void datasheet(double t, double p, double h, double* celsius, double* pascal, double* percent) {
  const double a = (t / 16384.0 - T1 / 1024.0) * T2;
  const double d = t / 131072.0 - T1 / 8192.0;
  const double fine = a + d * d * T3;
  *celsius = fine / 5120.0;
  double v1 = fine / 2.0 - 64000.0;
  double v2 = v1 * v1 * P6 / 32768.0 + v1 * P5 * 2.0;
  v2 = v2 / 4.0 + P4 * 65536.0;
  v1 = (P3 * v1 * v1 / 524288.0 + P2 * v1) / 524288.0;
  v1 = (1.0 + v1 / 32768.0) * P1;
  double q = (1048576.0 - p - v2 / 4096.0) * 6250.0 / v1;
  v1 = P9 * q * q / 2147483648.0;
  v2 = q * P8 / 32768.0;
  *pascal = q + (v1 + v2 + P7) / 16.0;
  double w = fine - 76800.0;
  w = (h - (H4 * 64.0 + H5 / 16384.0 * w)) * (H2 / 65536.0 * (1.0 + H6 / 67108864.0 * w * (1.0 + H3 / 67108864.0 * w)));
  w *= 1.0 - H1 * w / 524288.0;
  *percent = w > 100.0 ? 100.0 : w < 0.0 ? 0.0 : w;
}

void test_the_values_are_those_of_the_datasheet(void) {
  static const int32_t k_raw[][3] = {{519888, 415148, 30000}, {450000, 300000, 26000}, {600000, 500000, 38000}, {519888, 415148, 60000}};
  TEST_ASSERT_NULL(make());
  for (size_t i = 0; i < sizeof k_raw / sizeof k_raw[0]; i++) {
    double celsius, pascal, percent;
    int32_t got[3];
    set_raw(k_raw[i][0], k_raw[i][1], k_raw[i][2]);
    host_ms(2u * PERIOD);
    for (uint8_t ch = 0; ch < 3u; ch++) {
      TEST_ASSERT_NULL(value(ch, &got[ch]));
    }
    datasheet(k_raw[i][0], k_raw[i][1], k_raw[i][2], &celsius, &pascal, &percent);
    TEST_ASSERT_INT32_WITHIN(10, (int32_t)(celsius * 1000.0), got[TEMPERATURE]);
    TEST_ASSERT_INT32_WITHIN(30, (int32_t)(pascal * 10.0), got[PRESSURE]);
    TEST_ASSERT_INT32_WITHIN(30, (int32_t)(percent * 1000.0), got[HUMIDITY]);
  }
}

void test_there_is_no_value_before_the_first_measurement(void) {
  int32_t v;
  TEST_ASSERT_NULL(make());
  TEST_ASSERT_ERR_HAS(ERR_SENSOR_NO_VALUE, value(TEMPERATURE, &v));
  TEST_ASSERT_ERR_HAS(ERR_SENSOR_BAD_CHANNEL, value(3, &v));
}

void test_another_chip_is_refused(void) {
  ti2c_regs[0xD0] = 0x58;
  TEST_ASSERT_ERR_HAS(ERR_SENSOR_WRONG_CHIP, make());
}

void test_a_sensor_that_is_gone_is_told_of_once_and_comes_back(void) {
  int32_t v;
  set_raw(519888, 415148, 30000);
  TEST_ASSERT_NULL(make());
  host_ms(PERIOD);
  TEST_ASSERT_NULL(value(TEMPERATURE, &v));
  ti2c_xfer_fail = true;
  host_ms(5u * PERIOD);
  TEST_ASSERT_ERR_HAS(ERR_SENSOR_NO_ANSWER, value(TEMPERATURE, &v));
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
  host_reports_clear();
  ti2c_xfer_fail = false;
  host_ms(3u * PERIOD);
  TEST_ASSERT_NULL(value(TEMPERATURE, &v));
}

void test_suspended_it_keeps_its_last_values(void) {
  int32_t before, after;
  set_raw(519888, 415148, 30000);
  TEST_ASSERT_NULL(make());
  host_ms(PERIOD);
  TEST_ASSERT_NULL(value(TEMPERATURE, &before));
  TEST_ASSERT_NULL(op_write(SENSOR, CONTRACT_SYS_DEVICE_OP_SUSPEND));
  set_raw(600000, 415148, 30000);
  host_ms(3u * PERIOD);
  TEST_ASSERT_NULL(value(TEMPERATURE, &after));
  TEST_ASSERT_EQUAL_INT32(before, after);
}
