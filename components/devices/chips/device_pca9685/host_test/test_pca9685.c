/**
 * @file test_pca9685.c
 * @brief Host tests of the PCA9685 (device_pca9685.md): create switches every channel off before the outputs go on, a
 *        sleep and a wake follow the datasheet's restart sequence (7.3.1.1), and a failed frequency leaves the chip
 *        awake.
 */
#include "host_err.h"
#include "iotest.h"
#include "ti2c_bus.h"

#define BUS  1u
#define GPIO 2u
#define PCA  5u
#define OE   3u

/** @brief The chip's registers and bits the tests look at. */
#define REG_MODE1     0x00u
#define REG_LED3      0x12u /**< ON_L, ON_H, OFF_L, OFF_H of channel 3 */
#define REG_ALL_LED   0xFAu
#define REG_PRE_SCALE 0xFEu
#define MODE1_SLEEP   0x10u
#define MODE1_AI      0x20u
#define MODE1_RESTART 0x80u
#define FULL_OFF      0x10u /**< Bit 4 of an OFF_H */

/** @brief The type and the create struct, as on the wire (device_pca9685.json). */
#define PCA9685_TYPE_ID 0x0041u
typedef struct __attribute__((packed)) {
  uint8_t i2c_bus;
  uint8_t i2c_addr;
  sys_io_pin_t oe_pin;
} pca9685_wire_t;

static bool s_asleep, s_restart, s_restarted;  // restart_logic's

void setUp(void) {
  dev_setup();
  io_reset();
  ti2c_reset();
  s_asleep = s_restart = s_restarted = false;
  TEST_ASSERT_NULL(create_raw(BUS, TI2C_BUS_TYPE_ID, 0, NULL, 0));
  mk_gpio(GPIO, TGPIO_TYPE_ID, (tgpio_cfg_t){.count = 8});
}

void tearDown(void) {
  ti2c_reset();
  dev_teardown();
}

static err_h create_pca(void) {
  const pca9685_wire_t cfg = {.i2c_bus = BUS, .i2c_addr = 0x40, .oe_pin = pin_of(GPIO, OE)};
  return create_raw(PCA, PCA9685_TYPE_ID, 0, &cfg, sizeof cfg);
}

static err_h duty(uint8_t channel, uint32_t steps) {
  return SYS_DEVICE_SET(PCA, CONTRACT_IO, OP_PWM_DUTY, .pin = channel, .duty = steps);
}

/** @brief The place of the first write of `reg` in ti2c_written; it fails the test when there is none. */
static uint32_t written_at(uint8_t reg) {
  for (uint32_t i = 0; i < ti2c_writes && i < sizeof ti2c_written; i++) {
    if (ti2c_written[i] == reg) {
      return i;
    }
  }
  TEST_FAIL_MESSAGE("register not written");
  return 0;
}

/** @brief RESTART as the chip has it while a channel runs: a sleep sets it, a 0 written leaves it, a 1 written while
 *         awake clears it and starts the channels. A 1 in the write that ends the sleep comes too early and does nothing. */
static void restart_logic(uint8_t reg) {
  if (reg != REG_MODE1) {
    return;
  }
  const bool sleep = (ti2c_regs[REG_MODE1] & MODE1_SLEEP) != 0;
  const bool one = (ti2c_regs[REG_MODE1] & MODE1_RESTART) != 0;
  if (sleep) {
    s_restart = true;
  } else if (!s_asleep && one && s_restart) {
    s_restart = false;
    s_restarted = true;
  }
  s_asleep = sleep;
  ti2c_regs[REG_MODE1] = (uint8_t)((ti2c_regs[REG_MODE1] & ~MODE1_RESTART) | (s_restart ? MODE1_RESTART : 0));
}

void test_create_switches_every_channel_off_before_the_chip_wakes(void) {
  ti2c_regs[REG_MODE1] = MODE1_SLEEP;
  TEST_ASSERT_NULL(create_pca());
  const uint8_t off[4] = {0, 0, 0, FULL_OFF};
  TEST_ASSERT_EQUAL_MEMORY(off, &ti2c_regs[REG_ALL_LED], sizeof off);
  // MODE1 (auto-increment), ALL_LED, MODE1 (wake)
  TEST_ASSERT_EQUAL_UINT32(1, written_at(REG_ALL_LED));
  TEST_ASSERT_EQUAL_HEX8(MODE1_AI, ti2c_regs[REG_MODE1]);
  TEST_ASSERT_EQUAL_UINT8(0, tgpio_pins[GPIO][OE].level);
}

void test_create_enables_no_output_when_the_channels_could_not_be_switched_off(void) {
  ti2c_fail_reg = REG_ALL_LED;
  TEST_ASSERT_ERR_ROOT(ERR_I2C_NO_ACK, create_pca());
  TEST_ASSERT_EQUAL_UINT8(TGPIO_UNSET, tgpio_pins[GPIO][OE].mode);
}

void test_reset_switches_every_channel_off(void) {
  TEST_ASSERT_NULL(create_pca());
  TEST_ASSERT_NULL(duty(3, 2048));
  memset(&ti2c_regs[REG_ALL_LED], 0, 4);
  TEST_ASSERT_NULL(op_write(PCA, CONTRACT_SYS_DEVICE_OP_RESET));
  TEST_ASSERT_EQUAL_HEX8(FULL_OFF, ti2c_regs[REG_ALL_LED + 3]);
  io_level_args_t level = {.level = 1};
  TEST_ASSERT_NULL(SYS_DEVICE_GET(PCA, CONTRACT_IO, OP_LEVEL, &level, .pin = 3));
  TEST_ASSERT_EQUAL_UINT8(0, level.level);
}

void test_resume_restarts_the_channels_the_sleep_stopped(void) {
  TEST_ASSERT_NULL(create_pca());
  TEST_ASSERT_NULL(duty(3, 2048));
  ti2c_after_write = restart_logic;
  TEST_ASSERT_NULL(op_write(PCA, CONTRACT_SYS_DEVICE_OP_SUSPEND));
  TEST_ASSERT_EQUAL_HEX8(MODE1_RESTART | MODE1_AI | MODE1_SLEEP, ti2c_regs[REG_MODE1]);
  TEST_ASSERT_EQUAL_UINT8(1, tgpio_pins[GPIO][OE].level);
  TEST_ASSERT_NULL(op_write(PCA, CONTRACT_SYS_DEVICE_OP_RESUME));
  TEST_ASSERT_TRUE(s_restarted);
  TEST_ASSERT_EQUAL_HEX8(MODE1_AI, ti2c_regs[REG_MODE1]);
  TEST_ASSERT_EQUAL_UINT8(0, tgpio_pins[GPIO][OE].level);
}

void test_a_new_frequency_restarts_the_channels(void) {
  TEST_ASSERT_NULL(create_pca());
  TEST_ASSERT_NULL(duty(3, 2048));
  ti2c_after_write = restart_logic;
  TEST_ASSERT_NULL(SYS_DEVICE_SET(PCA, CONTRACT_IO, OP_PWM_FREQ, .pin = 0, .frequency_Hz = 50));
  TEST_ASSERT_TRUE(s_restarted);
  TEST_ASSERT_EQUAL_HEX8(MODE1_AI, ti2c_regs[REG_MODE1]);
}

void test_a_frequency_that_fails_leaves_the_chip_awake(void) {
  TEST_ASSERT_NULL(create_pca());
  ti2c_fail_reg = REG_PRE_SCALE;
  TEST_ASSERT_ERR_ROOT(ERR_I2C_NO_ACK, SYS_DEVICE_SET(PCA, CONTRACT_IO, OP_PWM_FREQ, .pin = 0, .frequency_Hz = 50));
  TEST_ASSERT_EQUAL_HEX8(MODE1_AI, ti2c_regs[REG_MODE1]);
  ti2c_fail_reg = -1;
  TEST_ASSERT_NULL(SYS_DEVICE_SET(PCA, CONTRACT_IO, OP_PWM_FREQ, .pin = 0, .frequency_Hz = 50));
  TEST_ASSERT_EQUAL_HEX8(121, ti2c_regs[REG_PRE_SCALE]);  // 25 MHz / (4096 * 50 Hz) - 1
  TEST_ASSERT_EQUAL_HEX8(MODE1_AI, ti2c_regs[REG_MODE1]);
}

void test_a_duty_writes_the_four_registers_of_its_channel(void) {
  TEST_ASSERT_NULL(create_pca());
  TEST_ASSERT_NULL(duty(3, 0x0ABC));
  const uint8_t part[4] = {0, 0, 0xBC, 0x0A};
  TEST_ASSERT_EQUAL_MEMORY(part, &ti2c_regs[REG_LED3], sizeof part);
  TEST_ASSERT_NULL(duty(3, 0));
  TEST_ASSERT_EQUAL_HEX8(FULL_OFF, ti2c_regs[REG_LED3 + 3]);
}
