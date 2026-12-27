/**
 * @file device_lm75.c
 * @brief LM75: a temperature sensor on I2C. It answers the temperature, and tells when it gets too hot.
 *
 * It is a sensor (the contract SENSOR), so the app and the block "Sensor" show its temperature without knowing it. Only the alarm is
 * its own.
 *
 * A driver is one type of device. It reaches the hardware through the contracts only (sys_i2c_*, sys_io_*, ...), and
 * everything it remembers is in its struct: a board can have several devices of the type. Registers: TI, LM75B, 7.6.
 */
#include "runit_package.h"

/* The type ID comes from the package's name (`package.py new` writes it, `package.py build` checks it). */
SYS_DEVICE_TYPE_DECLARE(LM75, 0x4445)

/* What the device can be told and asked: X(P, OP_NAME, number, key of a read, value, flags). LOCAL: not from outside. */
#define OWN_LM75_OPERATIONS(X, P)                         \
  X(P, OP_ALARM, 0x00, cmd_none_t, int32_t,    0)         \
  X(P, OP_TICK,  0x01, cmd_none_t, cmd_none_t, SYS_DEVICE_OP_LOCAL)
SYS_DEVICE_OWN_DECLARE(OWN_LM75)

/* What it tells by itself. NOTIFY: the app shows it. */
#define LM75_EVENTS(X, P) X(P, HOT, 0x01, SYS_EVENT_NOTIFY, { int32_t mC; })
SYS_DEVICE_OWN_EVENTS(LM75)

/** @brief The settings, byte by byte as the descriptor lists them (config.fields). */
typedef struct __attribute__((packed)) {
  uint8_t i2c_bus;     /**< The bus: a device with the I2C contract */
  uint8_t i2c_addr;    /**< 0x48 to 0x4F, by the pins A0 to A2 */
  int16_t alarm_C;     /**< Too hot from here */
  uint16_t period_ms;  /**< How often it looks */
} lm75_cfg_t;

/** @brief A device. */
typedef struct {
  uint8_t id;
  sys_i2c_dev_t i2c;
  sys_device_timer_t timer;
  int32_t alarm_mC;
  uint16_t period_ms;
  sys_sensor_reading_t temperature;  /**< The last one, in thousandths of a degree */
  bool hot;  /**< Told already: the next HOT comes after it has cooled down */
} lm75_t;
#define SYS_DEVICE_CTX lm75_t  // what `c` is in the functions below

#define I2C_SPEED_HZ    100000u
#define REG_TEMPERATURE 0x00u
#define REG_CONFIG      0x01u
#define CONFIG_SHUTDOWN 0x01u
#define COOLED_BY_mC    1000
#define COLDEST_mC      (-55000)
#define HOTTEST_mC      125000

/** @brief Reads the temperature: 9 bits, two's complement, 0.5 degrees each, at the top of the register. */
static err_h measure(lm75_t* c) {
  uint16_t raw = 0;
  c->temperature.state = SYS_SENSOR_NO_ANSWER;  // unless it does
  ERR_TRY(sys_i2c_reg_read_u16(&c->i2c, REG_TEMPERATURE, &raw, SYS_I2C_BE));
  c->temperature = (sys_sensor_reading_t){.value = ((int16_t)raw >> 7) * 500, .state = SYS_SENSOR_OK};
  return NULL;
}

static err_h set_config(lm75_t* c, uint8_t config) {
  return sys_i2c_reg_write(&c->i2c, REG_CONFIG, &config, sizeof(config));
}

/** @brief The contract's op: the last reading, or the error that says why there is none. */
OP_DECLARE_READ(CONTRACT_SENSOR, OP_VALUE) {
  return sys_sensor_answer(&c->temperature, 1, c->id, args->channel, out);
}

OP_DECLARE_READ(OWN_LM75, OP_ALARM) {
  return CMD_REPLY(OWN_LM75, OP_ALARM, c->alarm_mC);
}

OP_DECLARE_WRITE(OWN_LM75, OP_ALARM) {
  ERR_CHECK_RANGE(*args, COLDEST_mC, HOTTEST_mC);
  c->alarm_mC = *args;
  return NULL;
}

/** @brief The timer's step: never while the device is suspended or busy. */
OP_DECLARE_WRITE(OWN_LM75, OP_TICK) {
  ERR_TRY(measure(c));
  const int32_t mC = c->temperature.value;
  if (!c->hot && mC >= c->alarm_mC) {
    c->hot = true;
    return SYS_EVENT_PUBLISH_DEFER(LM75_EV_HOT, c->id, 0, .mC = mC);
  }
  c->hot = c->hot && mC > c->alarm_mC - COOLED_BY_mC;
  return NULL;
}

/** @brief Forgets what it measured. */
OP_DECLARE_WRITE(CONTRACT_SYS_DEVICE, OP_RESET) {
  c->hot = false;
  c->temperature.state = SYS_SENSOR_NOT_YET;
  return set_config(c, 0);
}

/** @brief The safe state, and the last one before the device is removed. */
static err_h suspend(lm75_t* c) {
  return set_config(c, CONFIG_SHUTDOWN);
}

static err_h resume(lm75_t* c) {
  return set_config(c, 0);
}

/** @brief Makes the device. What it takes (its place on the bus, the timer) the board gives back when it goes. */
static err_h create(uint8_t id, lm75_t* c, const lm75_cfg_t* cfg) {
  ERR_CHECK_RANGE(cfg->i2c_addr, 0x48, 0x4F);
  ERR_CHECK_RANGE(cfg->alarm_C, COLDEST_mC / 1000, HOTTEST_mC / 1000);
  ERR_CHECK_RANGE(cfg->period_ms, 100, 60000);
  c->id = id;
  c->alarm_mC = cfg->alarm_C * 1000;
  c->period_ms = cfg->period_ms;
  ERR_TRY(sys_i2c_dev_attach(id, &c->i2c, cfg->i2c_bus, cfg->i2c_addr, I2C_SPEED_HZ));
  ERR_TRY(set_config(c, 0));
  ERR_TRY(measure(c));  // so there is a value from the start
  ERR_TRY(sys_device_timer_init(id, &c->timer, OWN_LM75_OP_TICK));
  sys_device_timer_start(&c->timer, c->period_ms);
  return NULL;
}

static const sys_device_op_t k_ops[] = {
    OP_ENTRY_W(CONTRACT_SYS_DEVICE, OP_RESET),
    OP_ENTRY_R(CONTRACT_SENSOR, OP_VALUE),
    OP_ENTRY(OWN_LM75, OP_ALARM),
    OP_ENTRY_W(OWN_LM75, OP_TICK),
};

SYS_DEVICE_TYPE_DEFINE(LM75, lm75_cfg_t, create, suspend, resume, k_ops)
