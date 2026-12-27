/**
 * @file test_ads7128.c
 * @brief Host tests of the ADS7128 (device_ads7128.md) against a model of the chip: a window's crossings, and an I2C
 *        error halfway through a change or an alert, after which the channels are watched again and nothing false is
 *        told.
 */
#include "host_err.h"
#include "iotest.h"
#include "ti2c_bus.h"
#include "utils.h"

#define GPIO  0u
#define BUS   1u
#define ADC   5u
#define ALERT 3u

/** @brief The type and the create struct, as on the wire (device_ads7128.json). */
#define ADS7128_TYPE_ID 0x0047u
typedef struct __attribute__((packed)) {
  uint8_t i2c_bus;
  uint8_t i2c_addr;
  sys_io_pin_t intr_pin;
  uint16_t full_scale_mV;
} ads7128_wire_t;

/* ---- The chip --------------------------------------------------------------------------------------------------- */

#define CHANNELS      8u
#define REG_GENERAL   0x01u
#define REG_OPMODE    0x04u
#define REG_SEQUENCE  0x10u
#define REG_MANUAL_CH 0x11u
#define REG_ALERT_CH  0x14u
#define REG_FLAG      0x18u
#define REG_HIGH_FLAG 0x1Au
#define REG_LOW_FLAG  0x1Cu
#define REG_REGION    0x1Eu
#define REG_WINDOW    0x20u
#define REG_RECENT    0xA0u

static uint8_t s_r[256];
static uint16_t s_mV[CHANNELS];  // the inputs; the full scale is 4095 mV, so a code is its mV
static bool s_alert_low;
static int32_t s_fail_reg;   // transfers of this register fail, -1: none
static uint32_t s_fail_left;  // so many of them
static uint32_t s_failed;

static bool alert_low(void) {
  s_r[REG_FLAG] = s_r[REG_HIGH_FLAG] | s_r[REG_LOW_FLAG];
  return (s_r[REG_FLAG] & s_r[REG_ALERT_CH]) != 0;
}

/** @brief One frame: [08][reg][value] (with a read: the channel it selects, converted), [28][reg][data], [30][reg]. */
static err_h chip(const uint8_t* tx, size_t n, uint8_t* rx, size_t rn) {
  TEST_ASSERT_GREATER_OR_EQUAL_size_t(2, n);
  const uint8_t reg = tx[1];
  if (reg == s_fail_reg && s_fail_left > 0) {
    s_fail_left--;
    s_failed++;
    return ERR_NEW(ERR_I2C_NO_ACK, .bus = BUS, .addr = 0x10);
  }
  if (tx[0] == 0x30u) {
    alert_low();
    memcpy(rx, &s_r[reg], rn);
  } else if (reg == REG_HIGH_FLAG || reg == REG_LOW_FLAG) {
    s_r[reg] &= (uint8_t)~tx[2];
  } else {
    memcpy(&s_r[reg], tx + 2, n - 2u);
  }
  if (tx[0] == 0x08u && rn == 2u) {
    const uint8_t ch = s_r[REG_MANUAL_CH];
    rx[0] = (uint8_t)(s_mV[ch] >> 4);
    rx[1] = (uint8_t)((s_mV[ch] << 4) | ch);
  }
  s_alert_low = alert_low();
  return NULL;
}

/** @brief The sequencer converts every channel once, when it runs; a fall of ALERT reaches the driver. */
static void sample(void) {
  if ((s_r[REG_SEQUENCE] & 0x10u) == 0 || (s_r[REG_OPMODE] & 0x20u) == 0) {
    return;
  }
  for (uint8_t ch = 0; ch < CHANNELS; ch++) {
    const uint8_t* w = &s_r[REG_WINDOW + ch * 4u];
    const uint16_t high = (uint16_t)((w[1] << 4) | (w[0] >> 4));
    const uint16_t low = (uint16_t)((w[3] << 4) | (w[2] >> 4));
    const uint16_t code = s_mV[ch];
    s_r[REG_RECENT + ch * 2u] = (uint8_t)(code << 4);
    s_r[REG_RECENT + ch * 2u + 1u] = (uint8_t)(code >> 4);
    if ((s_r[REG_REGION] >> ch) & 1u) {
      s_r[REG_HIGH_FLAG] |= (uint8_t)((code > high && code < low) << ch);
    } else {
      s_r[REG_HIGH_FLAG] |= (uint8_t)((code > high) << ch);
      s_r[REG_LOW_FLAG] |= (uint8_t)((code < low) << ch);
    }
  }
  const bool fell = alert_low() && !s_alert_low;
  s_alert_low = alert_low();
  if (fell) {
    TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(IO_EV_FALLING, GPIO, ALERT, .level = 0));
  }
}

/** @brief Time passes with the inputs as they are: the chip converts, the driver does what it has to. */
static void run(void) {
  for (uint32_t i = 0; i < 20; i++) {
    sample();
    host_ms(50);
  }
}

static void fail(uint8_t reg, uint32_t times) {
  s_fail_reg = reg;
  s_fail_left = times;
}

/* ---- The device ------------------------------------------------------------------------------------------------- */

static host_events_t s_events;

void setUp(void) {
  dev_setup();
  io_reset();
  ti2c_reset();
  memset(s_r, 0, sizeof s_r);
  memset(s_mV, 0, sizeof s_mV);
  s_alert_low = false;
  s_fail_reg = -1;
  s_fail_left = s_failed = 0;
  ti2c_chip = chip;
  mk_gpio(GPIO, TGPIO_TYPE_ID, (tgpio_cfg_t){.count = 8});
  TEST_ASSERT_NULL(create_raw(BUS, TI2C_BUS_TYPE_ID, 0, NULL, 0));
  const ads7128_wire_t cfg = {
      .i2c_bus = BUS, .i2c_addr = 0x10, .intr_pin = pin_of(GPIO, ALERT), .full_scale_mV = 4095};
  TEST_ASSERT_NULL(create_raw(ADC, ADS7128_TYPE_ID, 0, &cfg, sizeof cfg));
  host_events_listen(&s_events, (sys_event_key_t){.tag = SYS_EVENT_ANY_TAG, .source = ADC,
                                                  .channel = SYS_EVENT_ANY_CHANNEL});
  host_reports_clear();
}

void tearDown(void) {
  host_events_stop(&s_events);
  s_fail_reg = -1;
  dev_teardown();
  ti2c_reset();
}

/** @brief A channel as a digital input: high from 2000 mV up, low again under 1900 mV. */
static err_h watch(uint8_t ch) {
  return SYS_DEVICE_SET(ADC, CONTRACT_IO, OP_INTR, .pin = ch,
                        .cfg = {.mode = SYS_IO_INTR_MODE_BOTH_EDGES,
                                .adc = {.threshold_up_mV = 2000, .hysteresis_mV = 100}});
}

static err_h unwatch(uint8_t ch) {
  return SYS_DEVICE_SET(ADC, CONTRACT_IO, OP_INTR, .pin = ch, .cfg = {.mode = SYS_IO_INTR_DISABLE});
}

static err_h voltage(uint8_t ch, int32_t* mV) {
  io_voltage_args_t v = {0};
  err_h err = SYS_DEVICE_GET(ADC, CONTRACT_IO, OP_VOLTAGE, &v, .pin = ch);
  *mV = v.voltage_mV;
  return err;
}

/** @brief The input goes there; asserts the one event it makes. */
static void check_edge(uint8_t ch, uint16_t mV, uint32_t tag) {
  host_events_clear(&s_events);
  s_mV[ch] = mV;
  run();
  TEST_ASSERT_EQUAL_UINT32(1, s_events.count);
  TEST_ASSERT_EQUAL_HEX32(tag, s_events.kept[0].key.tag);
  TEST_ASSERT_EQUAL_UINT16(ch, s_events.kept[0].key.channel);
}

static void check_edges(uint8_t ch) {
  check_edge(ch, 2500, IO_EV_RISING);
  check_edge(ch, 100, IO_EV_FALLING);
}

void test_a_watched_channel_tells_each_edge_once(void) {
  TEST_ASSERT_NULL(watch(2));

  check_edges(2);
  check_edges(2);
}

/** @brief The registers a change of channel 6's window writes. */
static const uint8_t k_change[] = {REG_SEQUENCE, REG_WINDOW + 4u * 6u, REG_HIGH_FLAG, REG_LOW_FLAG, REG_REGION,
                                   REG_ALERT_CH, 0x12u, REG_OPMODE, REG_GENERAL};

void test_a_change_that_failed_halfway_leaves_the_other_channels_watched(void) {
  TEST_ASSERT_NULL(watch(2));
  for (uint32_t i = 0; i < ARRAY_LEN(k_change); i++) {
    fail(k_change[i], 1);

    TEST_ASSERT_ERR_ROOT(ERR_I2C_NO_ACK, watch(6));

    check_edges(2);
  }
}

void test_a_window_that_failed_is_not_watched_later(void) {
  TEST_ASSERT_NULL(watch(2));
  for (uint32_t i = 0; i < ARRAY_LEN(k_change); i++) {
    fail(k_change[i], 1);
    TEST_ASSERT_ERR_ROOT(ERR_I2C_NO_ACK, watch(6));
    TEST_ASSERT_NULL(watch(2));

    s_mV[6] = 2500;
    host_events_clear(&s_events);
    run();
    s_mV[6] = 0;
    run();

    TEST_ASSERT_EQUAL_UINT32(0, s_events.count);
  }
}

void test_a_channel_whose_disarm_failed_is_still_watched(void) {
  TEST_ASSERT_NULL(watch(6));
  fail(REG_ALERT_CH, 1);

  TEST_ASSERT_ERR_ROOT(ERR_I2C_NO_ACK, unwatch(6));

  check_edges(6);
}

void test_an_alert_whose_answer_failed_halfway_tells_its_edge_once(void) {
  static const uint8_t k_answer[] = {REG_SEQUENCE, REG_WINDOW + 4u * 2u, REG_HIGH_FLAG, REG_LOW_FLAG, REG_REGION,
                                     REG_ALERT_CH, REG_OPMODE, REG_GENERAL};
  TEST_ASSERT_NULL(watch(2));
  for (uint32_t i = 0; i < ARRAY_LEN(k_answer); i++) {
    fail(k_answer[i], 1);
    check_edge(2, 2500, IO_EV_RISING);
    TEST_ASSERT_EQUAL_UINT32(i + 1u, s_failed);

    check_edge(2, 100, IO_EV_FALLING);
  }
}

void test_an_alert_whose_flags_could_not_be_read_is_told_later(void) {
  TEST_ASSERT_NULL(watch(2));
  fail(REG_FLAG, 2);

  check_edge(2, 2500, IO_EV_RISING);
  check_edge(2, 100, IO_EV_FALLING);
}

void test_a_short_edge_is_told_though_its_flags_could_not_be_read_at_first(void) {
  TEST_ASSERT_NULL(watch(2));
  fail(REG_FLAG, 1);
  s_mV[2] = 2500;
  sample();
  s_mV[2] = 100;

  run();

  TEST_ASSERT_EQUAL_UINT32(2, s_events.count);
  TEST_ASSERT_EQUAL_HEX32(IO_EV_RISING, s_events.kept[0].key.tag);
  TEST_ASSERT_EQUAL_HEX32(IO_EV_FALLING, s_events.kept[1].key.tag);
}

void test_a_voltage_after_a_change_that_failed_is_not_an_old_one(void) {
  int32_t mV = 0;
  TEST_ASSERT_NULL(watch(2));
  s_mV[4] = 1000;
  run();
  fail(REG_REGION, UINT32_MAX);
  TEST_ASSERT_ERR_ROOT(ERR_I2C_NO_ACK, watch(6));
  s_mV[4] = 1500;
  sample();

  TEST_ASSERT_ERR_ROOT(ERR_I2C_NO_ACK, voltage(4, &mV));

  fail(REG_REGION, 0);
  run();
  TEST_ASSERT_NULL(voltage(4, &mV));
  TEST_ASSERT_EQUAL_INT32(1500, mV);
}

void test_a_chip_that_stays_away_is_reported_once_and_watched_when_it_is_back(void) {
  TEST_ASSERT_NULL(watch(2));
  s_fail_reg = REG_SEQUENCE;
  s_fail_left = UINT32_MAX;
  s_mV[2] = 2500;
  run();
  run();
  host_idle();
  TEST_ASSERT_GREATER_THAN_UINT32(2, s_failed);
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());

  s_fail_left = 0;
  run();
  check_edge(2, 100, IO_EV_FALLING);
}

void test_flags_that_stay_unreadable_are_reported_once(void) {
  TEST_ASSERT_NULL(watch(2));
  fail(REG_FLAG, UINT32_MAX);
  s_mV[2] = 2500;

  run();
  run();
  host_idle();

  TEST_ASSERT_GREATER_THAN_UINT32(2, s_failed);
  TEST_ASSERT_EQUAL_UINT32(1, host_reports_count());
}

void test_a_suspended_chip_is_left_alone_and_resume_watches_again(void) {
  TEST_ASSERT_NULL(watch(2));
  fail(REG_REGION, UINT32_MAX);
  TEST_ASSERT_ERR_ROOT(ERR_I2C_NO_ACK, watch(6));
  TEST_ASSERT_NULL(op_write(ADC, CONTRACT_SYS_DEVICE_OP_SUSPEND));
  const uint32_t before = ti2c_xfer_calls;

  run();

  TEST_ASSERT_EQUAL_UINT32(before, ti2c_xfer_calls);
  fail(REG_REGION, 0);
  int32_t mV = 0;
  TEST_ASSERT_NULL(voltage(4, &mV));
  TEST_ASSERT_EQUAL_HEX8(0, s_r[REG_SEQUENCE]);  // a read does not start it
  TEST_ASSERT_NULL(op_write(ADC, CONTRACT_SYS_DEVICE_OP_RESUME));
  check_edges(2);
}
