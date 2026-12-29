/**
 * @file device_bme280.c
 * @brief BME280: temperature, humidity and air pressure on I2C (device_bme280.md). Registers: Bosch, BST-BME280-DS001, 5.4; the
 * calculations: 4.2.3, "Compensation formulas", as given there.
 */
#include "runit_package.h"

SYS_DEVICE_TYPE_DECLARE(BME280, 0x0055)

/* LOCAL: the timer's step. */
#define OWN_BME280_OPERATIONS(X, P) \
  X(P, OP_TICK, 0x00, cmd_none_t, cmd_none_t, SYS_DEVICE_OP_LOCAL)
SYS_DEVICE_OWN_DECLARE(OWN_BME280)

/** @brief CREATE's struct (wire format), as in the descriptor. */
typedef struct __attribute__((packed)) {
  uint8_t i2c_bus;
  uint8_t i2c_addr;
  uint16_t period_ms;  /**< How often it measures */
} bme280_cfg_t;

enum { CH_TEMPERATURE, CH_HUMIDITY, CH_PRESSURE, CHANNELS };

/** @brief What the maker measured of this one chip (4.2.2). */
typedef struct {
  uint16_t t1;
  int16_t t2, t3;
  uint16_t p1;
  int16_t p[8];  /**< P2 to P9 */
  uint8_t h1, h3;
  int16_t h2, h4, h5;
  int8_t h6;
} calibration_t;

typedef struct {
  uint8_t id;
  sys_i2c_dev_t i2c;
  sys_device_timer_t timer;
  uint16_t period_ms;
  bool asked;  /**< A measurement was started: the next step takes it */
  calibration_t cal;
  sys_sensor_reading_t reading[CHANNELS];
} bme280_t;
#define SYS_DEVICE_CTX bme280_t

#define I2C_SPEED_HZ   400000u
#define REG_CAL_T_P    0x88u  // T1 to P9, a byte that is reserved, H1
#define REG_ID         0xD0u
#define REG_RESET      0xE0u
#define REG_CAL_H      0xE1u  // H2 to H6
#define REG_CTRL_HUM   0xF2u
#define REG_CTRL_MEAS  0xF4u
#define REG_DATA       0xF7u  // pressure, temperature, humidity
#define CHIP_ID        0x60u
#define RESET_WORD     0xB6u
#define HUMIDITY_X1    0x01u
#define ONE_SHOT       0x25u  // temperature x1, pressure x1, forced mode: one measurement, then sleep
#define SLEEP          0x24u
#define STARTUP_MS     3u     // 2 after a reset
#define MEASURE_MS     15u    // at most 9.3 with all three at x1 (9.1)

static int16_t s16(const uint8_t* low_first) {
  return (int16_t)(low_first[0] | low_first[1] << 8);
}

static err_h read_calibration(bme280_t* c) {
  uint8_t a[26], h[7];
  ERR_TRY(sys_i2c_reg_read(&c->i2c, REG_CAL_T_P, a, sizeof(a)));
  ERR_TRY(sys_i2c_reg_read(&c->i2c, REG_CAL_H, h, sizeof(h)));
  calibration_t* k = &c->cal;
  k->t1 = (uint16_t)s16(a);
  k->t2 = s16(a + 2);
  k->t3 = s16(a + 4);
  k->p1 = (uint16_t)s16(a + 6);
  for (size_t i = 0; i < 8; i++) {
    k->p[i] = s16(a + 8 + 2 * i);
  }
  k->h1 = a[25];
  k->h2 = s16(h);
  k->h3 = h[2];
  k->h4 = (int16_t)((int8_t)h[3] * 16 | (h[4] & 0x0F));  // 12 bits: 0xE4 is the high part
  k->h5 = (int16_t)((int8_t)h[5] * 16 | h[4] >> 4);
  k->h6 = (int8_t)h[6];
  return NULL;
}

/** @brief The fine temperature, which the other two need: 5120 of it are a degree. */
static int32_t fine(const calibration_t* k, int32_t raw) {
  const int32_t a = ((raw >> 3) - ((int32_t)k->t1 << 1)) * k->t2 >> 11;
  const int32_t d = (raw >> 4) - k->t1;
  return a + ((d * d >> 12) * k->t3 >> 14);
}

/** @brief In 1/256 Pa. */
static int64_t pressure(const calibration_t* k, int32_t t_fine, int32_t raw) {
  int64_t a = (int64_t)t_fine - 128000;
  int64_t b = a * a * k->p[4] + a * k->p[3] * 131072 + (int64_t)k->p[2] * 34359738368;
  a = (a * a * k->p[1] >> 8) + a * k->p[0] * 4096;
  a = (((int64_t)1 << 47) + a) * k->p1 >> 33;
  if (a == 0) {
    return 0;
  }
  int64_t p = 1048576 - raw;
  p = ((p << 31) - b) * 3125 / a;
  a = (int64_t)k->p[7] * (p >> 13) * (p >> 13) >> 25;
  b = (int64_t)k->p[6] * p >> 19;
  return ((p + a + b) >> 8) + (int64_t)k->p[5] * 16;
}

/** @brief In 1/1024 %. */
static int32_t humidity(const calibration_t* k, int32_t t_fine, int32_t raw) {
  int32_t v = t_fine - 76800;
  v = (((raw << 14) - k->h4 * 1048576 - k->h5 * v + 16384) >> 15) *
      (((((((v * k->h6 >> 10) * ((v * k->h3 >> 11) + 32768)) >> 10) + 2097152) * k->h2) + 8192) >> 14);
  v -= ((v >> 15) * (v >> 15) >> 7) * k->h1 >> 4;
  v = v < 0 ? 0 : v > 419430400 ? 419430400 : v;
  return v >> 12;
}

static err_h take(bme280_t* c) {
  uint8_t d[8];
  ERR_TRY(sys_i2c_reg_read(&c->i2c, REG_DATA, d, sizeof(d)));
  const int32_t raw_p = d[0] << 12 | d[1] << 4 | d[2] >> 4;
  const int32_t raw_t = d[3] << 12 | d[4] << 4 | d[5] >> 4;
  const int32_t raw_h = d[6] << 8 | d[7];
  const int32_t t_fine = fine(&c->cal, raw_t);
  const int32_t values[CHANNELS] = {
      [CH_TEMPERATURE] = ((t_fine * 5 + 128) >> 8) * 10,                              // hundredths of a degree
      [CH_HUMIDITY] = (int32_t)((int64_t)humidity(&c->cal, t_fine, raw_h) * 1000 / 1024),
      [CH_PRESSURE] = (int32_t)(pressure(&c->cal, t_fine, raw_p) * 10 / 256),         // a hPa is 100 Pa
  };
  for (size_t i = 0; i < CHANNELS; i++) {
    c->reading[i] = (sys_sensor_reading_t){.value = values[i], .state = SYS_SENSOR_OK};
  }
  return NULL;
}

/** @brief Starts one measurement. The humidity's setting counts from the write of ctrl_meas on. */
static err_h start(bme280_t* c) {
  const uint8_t hum = HUMIDITY_X1, meas = ONE_SHOT;
  ERR_TRY(sys_i2c_reg_write(&c->i2c, REG_CTRL_HUM, &hum, 1));
  return sys_i2c_reg_write(&c->i2c, REG_CTRL_MEAS, &meas, 1);
}

/** @brief The timer's step: starts a measurement, and a moment later takes it. A sensor that is gone is told of once. */
OP_DECLARE_WRITE(OWN_BME280, OP_TICK) {
  err_h err = c->asked ? take(c) : start(c);
  c->asked = !c->asked && err == NULL;
  sys_device_timer_start(&c->timer, c->asked ? MEASURE_MS : c->period_ms - MEASURE_MS);
  if (err != NULL) {
    const bool told = c->reading[0].state == SYS_SENSOR_NO_ANSWER;
    for (size_t i = 0; i < CHANNELS; i++) {
      c->reading[i].state = SYS_SENSOR_NO_ANSWER;
    }
    if (told) {
      err_free(err);
      return NULL;
    }
  }
  return err;
}

OP_DECLARE_READ(CONTRACT_SENSOR, OP_VALUE) {
  return sys_sensor_answer(c->reading, CHANNELS, c->id, args->channel, value);
}

/** @brief The chip as after its supply came, its calibration read again. */
static err_h restart(bme280_t* c) {
  const uint8_t word = RESET_WORD;
  ERR_TRY(sys_i2c_reg_write(&c->i2c, REG_RESET, &word, 1));
  board_time_delay_ms(STARTUP_MS);
  memset(c->reading, 0, sizeof(c->reading));
  c->asked = false;
  return read_calibration(c);
}

OP_DECLARE_WRITE(CONTRACT_SYS_DEVICE, OP_RESET) {
  return restart(c);
}

/** @brief It drives nothing. The chip sleeps between two measurements anyway. */
static err_h suspend(bme280_t* c) {
  const uint8_t sleep = SLEEP;
  c->asked = false;
  return sys_i2c_reg_write(&c->i2c, REG_CTRL_MEAS, &sleep, 1);
}

static err_h resume(bme280_t* c) {
  (void)c;
  return NULL;
}

static err_h create(uint8_t id, bme280_t* c, const bme280_cfg_t* cfg) {
  ERR_CHECK_RANGE(cfg->i2c_addr, 0x76, 0x77);
  ERR_CHECK_RANGE(cfg->period_ms, 100, 60000);
  c->id = id;
  c->period_ms = cfg->period_ms;
  ERR_TRY(sys_i2c_dev_attach(id, &c->i2c, cfg->i2c_bus, cfg->i2c_addr, I2C_SPEED_HZ));
  uint8_t chip = 0;
  ERR_TRY(sys_i2c_reg_read(&c->i2c, REG_ID, &chip, 1));
  ERR_CHECK(chip == CHIP_ID, ERR_SENSOR_WRONG_CHIP, .id = id, .got = chip, .want = CHIP_ID);
  ERR_TRY(restart(c));
  ERR_TRY(sys_device_timer_init(id, &c->timer, OWN_BME280_OP_TICK));
  sys_device_timer_start(&c->timer, MEASURE_MS);
  return NULL;
}

static const sys_device_op_t k_ops[] = {
    OP_ENTRY_W(CONTRACT_SYS_DEVICE, OP_RESET),
    OP_ENTRY_R(CONTRACT_SENSOR, OP_VALUE),
    OP_ENTRY_W(OWN_BME280, OP_TICK),
};

SYS_DEVICE_TYPE_DEFINE(BME280, bme280_cfg_t, create, suspend, resume, k_ops)
