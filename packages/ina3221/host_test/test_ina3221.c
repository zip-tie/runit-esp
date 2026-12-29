/**
 * @file test_ina3221.c
 * @brief Host tests of the INA3221 (device_ina3221.md): its readings, the limit registers of a normal and of a
 *        reversed shunt, the pin a reversed channel takes for itself, and the alerts latched while suspended.
 */
#include "host_err.h"
#include "iotest.h"
#include "sys_power_monitor_contract.h"
#include "ti2c_bus.h"

#define BUS       1u
#define GPIO      2u
#define INA       5u
#define PIN_CRIT  1u
#define PIN_WARN  2u

/** @brief The chip's registers the tests look at (16 bits, big-endian). */
#define REG_CONFIG    0x00u
#define REG_SHUNT_1   0x01u
#define REG_BUS_1     0x02u
#define REG_SHUNT_2   0x03u
#define REG_WARNING_1 0x08u
#define REG_WARNING_2 0x0Au
#define REG_MASK      0x0Fu

/** @brief The type and the create struct, as on the wire (device_ina3221.json). */
#define INA3221_TYPE_ID 0x0044u
typedef struct __attribute__((packed)) {
  uint8_t i2c_bus;
  uint8_t i2c_addr;
  sys_io_pin_t crit_pin;
  sys_io_pin_t warn_pin;
  uint8_t inverted_mask;
  uint16_t shunt_mohm;
} ina3221_wire_t;

static host_events_t s_alerts;
static uint32_t s_mask_reads;

void setUp(void) {
  dev_setup();
  io_reset();
  ti2c_reset();
  ti2c_reg_size = 2;
  host_events_listen(&s_alerts, SYS_EVENT_FILTER(EVT_TAG(EVT_MODULE(PMON_EV_OCP_WARNING), SYS_EVENT_ANY_CODE)));
  TEST_ASSERT_NULL(create_raw(BUS, TI2C_BUS_TYPE_ID, 0, NULL, 0));
  mk_gpio(GPIO, TGPIO_TYPE_ID, (tgpio_cfg_t){.count = 8});
}

void tearDown(void) {
  ti2c_reset();
  dev_teardown();
  host_events_stop(&s_alerts);
}

/** @brief Creates the monitor with shunts of 10 mOhm, both pins wired: full scale 4095 * 40 uV / 10 mOhm = 16380 mA. */
static void mk_ina(uint8_t inverted_mask) {
  const ina3221_wire_t cfg = {.i2c_bus = BUS,
                              .i2c_addr = 0x40,
                              .crit_pin = pin_of(GPIO, PIN_CRIT),
                              .warn_pin = pin_of(GPIO, PIN_WARN),
                              .inverted_mask = inverted_mask,
                              .shunt_mohm = 10};
  TEST_ASSERT_NULL(create_raw(INA, INA3221_TYPE_ID, 0, &cfg, sizeof cfg));
}

static err_h warn_at(uint8_t channel, int32_t mA) {
  return SYS_DEVICE_SET(INA, CONTRACT_PMON, OP_ALERT, .channel = channel, .alert = SYS_POWER_ALERT_OCP_WARNING,
                        .threshold_mA = mA);
}

static uint16_t reg(uint8_t r) {
  return (uint16_t)(ti2c_regs[r * 2] << 8 | ti2c_regs[r * 2 + 1]);
}

static void set_reg(uint8_t r, uint16_t v) {
  ti2c_regs[r * 2] = (uint8_t)(v >> 8);
  ti2c_regs[r * 2 + 1] = (uint8_t)v;
}

void test_a_channel_reads_its_voltage_current_and_power(void) {
  mk_ina(0x02);
  set_reg(REG_BUS_1, 1500u << 3);    // 1500 steps of 8 mV
  set_reg(REG_SHUNT_1, 1250u << 3);  // 1250 steps of 40 uV over 10 mOhm
  set_reg(REG_SHUNT_2, 1250u << 3);
  int32_t mV, mA, mW, reversed_mA;
  TEST_ASSERT_NULL(SYS_DEVICE_GET(INA, CONTRACT_PMON, OP_VOLTAGE, &mV, .channel = 0));
  TEST_ASSERT_NULL(SYS_DEVICE_GET(INA, CONTRACT_PMON, OP_CURRENT, &mA, .channel = 0));
  TEST_ASSERT_NULL(SYS_DEVICE_GET(INA, CONTRACT_PMON, OP_POWER, &mW, .channel = 0));
  TEST_ASSERT_NULL(SYS_DEVICE_GET(INA, CONTRACT_PMON, OP_CURRENT, &reversed_mA, .channel = 1));
  TEST_ASSERT_EQUAL_INT32(12000, mV);
  TEST_ASSERT_EQUAL_INT32(5000, mA);
  TEST_ASSERT_EQUAL_INT32(60000, mW);
  TEST_ASSERT_EQUAL_INT32(-5000, reversed_mA);
}

void test_a_read_of_a_channel_the_chip_does_not_have_is_refused(void) {
  mk_ina(0);
  int32_t mA;
  TEST_ASSERT_ERR_ROOT(ERR_POWER_BAD_CHANNEL, SYS_DEVICE_GET(INA, CONTRACT_PMON, OP_CURRENT, &mA, .channel = 3));
}

void test_the_limit_of_a_normal_and_of_a_reversed_shunt(void) {
  mk_ina(0x02);
  TEST_ASSERT_NULL(warn_at(0, 4000));
  TEST_ASSERT_EQUAL_HEX16(1000u << 3, reg(REG_WARNING_1));  // 4 A * 10 mOhm = 40 mV = 1000 steps of 40 uV
  TEST_ASSERT_NULL(op_write(INA, CONTRACT_SYS_DEVICE_OP_RESET));
  TEST_ASSERT_NULL(warn_at(1, 4000));
  TEST_ASSERT_EQUAL_HEX16((uint16_t)(-1000 * 8), reg(REG_WARNING_2));
}

void test_a_threshold_over_the_full_scale_is_refused_on_both(void) {
  mk_ina(0x02);
  TEST_ASSERT_ERR_ROOT(ERR_RANGE, warn_at(0, 16381));
  TEST_ASSERT_ERR_ROOT(ERR_RANGE, warn_at(1, 16381));
  TEST_ASSERT_ERR_ROOT(ERR_RANGE, warn_at(1, 20000));  // its register would wrap to a limit of +12.8 A
  TEST_ASSERT_ERR_ROOT(ERR_RANGE, warn_at(1, 0));
  TEST_ASSERT_NULL(warn_at(1, 16380));
  TEST_ASSERT_EQUAL_HEX16((uint16_t)(-4095 * 8), reg(REG_WARNING_2));
}

void test_a_pin_a_reversed_channel_took_takes_no_other_alert(void) {
  mk_ina(0x06);
  TEST_ASSERT_NULL(warn_at(1, 4000));
  TEST_ASSERT_ERR_ROOT(ERR_POWER_ALERT_UNSUPPORTED, warn_at(0, 4000));
  TEST_ASSERT_ERR_ROOT(ERR_POWER_ALERT_UNSUPPORTED, warn_at(2, 4000));
  TEST_ASSERT_NULL(warn_at(1, 5000));  // its own again
  TEST_ASSERT_NULL(SYS_DEVICE_SET(INA, CONTRACT_PMON, OP_ALERT, .channel = 0, .alert = SYS_POWER_ALERT_OCP_CRITICAL,
                                  .threshold_mA = 4000));  // the other pin is free
}

void test_a_flagged_channel_is_published_with_its_current(void) {
  mk_ina(0);
  TEST_ASSERT_NULL(warn_at(0, 4000));
  set_reg(REG_MASK, 1u << 5);  // WF1
  set_reg(REG_SHUNT_1, 1250u << 3);
  TEST_ASSERT_NULL(SYS_EVENT_PUBLISH(IO_EV_FALLING, GPIO, PIN_WARN, .level = 0));
  TEST_ASSERT_EQUAL_UINT32(1, s_alerts.count);
  TEST_ASSERT_EQUAL_HEX32(PMON_EV_OCP_WARNING, host_event(&s_alerts, 0)->key.tag);
  int32_t mA;
  memcpy(&mA, host_event(&s_alerts, 0)->data, sizeof mA);
  TEST_ASSERT_EQUAL_INT32(5000, mA);
}

/** @brief Counts the reads of MASK: a read of it is what lets a latched pin go. */
static void count_mask_reads(uint8_t r) {
  s_mask_reads += r == REG_MASK;
}

void test_resume_clears_the_latched_alerts_before_it_measures(void) {
  mk_ina(0);
  TEST_ASSERT_NULL(warn_at(0, 4000));
  TEST_ASSERT_NULL(op_write(INA, CONTRACT_SYS_DEVICE_OP_SUSPEND));
  TEST_ASSERT_EQUAL_HEX16(0x7120, reg(REG_CONFIG));
  s_mask_reads = 0;
  ti2c_after_read = count_mask_reads;
  TEST_ASSERT_NULL(op_write(INA, CONTRACT_SYS_DEVICE_OP_RESUME));
  TEST_ASSERT_EQUAL_UINT32(1, s_mask_reads);
  TEST_ASSERT_EQUAL_HEX16(0x7127, reg(REG_CONFIG));
  TEST_ASSERT_EQUAL_UINT32(0, s_alerts.count);
}
