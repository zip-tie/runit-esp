/**
 * @file device_dht11.c
 * @brief DHT11: temperature and humidity on one wire (device_dht11.md). The frame and its times: Aosong, DHT11 V1.3, 7, "Serial
 * communication", and its table 10.
 */
#include "runit_package.h"

SYS_DEVICE_TYPE_DECLARE(DHT11, 0x0056)

/* LOCAL: the timer's step. */
#define OWN_DHT11_OPERATIONS(X, P) \
  X(P, OP_TICK, 0x00, cmd_none_t, cmd_none_t, SYS_DEVICE_OP_LOCAL)
SYS_DEVICE_OWN_DECLARE(OWN_DHT11)

/** @brief CREATE's struct (wire format), as in the descriptor. */
typedef struct __attribute__((packed)) {
  sys_io_pin_t pin;    /**< The sensor's data line: a pin of the ESP */
  uint16_t period_ms;  /**< How often it measures */
} dht11_cfg_t;

enum { CH_TEMPERATURE, CH_HUMIDITY, CHANNELS };

/** @brief What the next step does. */
typedef enum { STEP_WAKE, STEP_ASK, STEP_TAKE } dht11_step_e;

#define BYTES     5u           // humidity and its tenths, temperature and its tenths, their sum
#define BITS      (8u * BYTES)
#define BIT_FALLS (BITS + 1u)  // one before each bit, the one after the last
#define FALLS     (BIT_FALLS + 2u)  // the answer's too, and one that letting the wire go may make

typedef struct {
  uint8_t id;
  sys_io_claim_t line;
  sys_device_timer_t timer;
  uint16_t period_ms;
  dht11_step_e step;
  sys_io_edges_t falls;
  uint32_t fall_us[FALLS];
  sys_sensor_reading_t reading[CHANNELS];
} dht11_t;
#define SYS_DEVICE_CTX dht11_t

#define WAKE_MS       20u    // the wire low: 18 to 30 ms
#define LET_GO_US     10u    // the end of it, exact
#define PAUSE_US      300u  // the wire high this long is the end of the frame: longer than any level of the frame
#define FRAME_MS      10u    // 40 bits of at most 132 us and the answer: under 6 ms
#define FIRST_MS      1000u  // nothing is asked in the first second after the supply came
#define ONE_FROM_US   100u   // from fall to fall: 54 low and 23 to 27 high is a 0, 54 and 68 to 74 a 1

/** @brief Lets the wire go, which is low since the last step: the sensor answers. When the wire fell is noted from here on. */
static err_h ask(dht11_t* c) {
  c->falls = (sys_io_edges_t){.us = c->fall_us, .max = FALLS, .mode = SYS_IO_INTR_MODE_FALLING_EDGE, .frame_us = PAUSE_US};
  ERR_TRY(sys_io_claim_edges(&c->line, &c->falls));
  return sys_io_claim_pulse(&c->line, false, LET_GO_US, 0, NULL);
}

static void set_state(dht11_t* c, sys_sensor_state_e state) {
  for (size_t i = 0; i < CHANNELS; i++) {
    c->reading[i].state = state;
  }
}

/** @brief The frame that came: a bit is the time between two falls, and the bits are the last ones. */
static void take(dht11_t* c) {
  uint8_t frame[BYTES] = {0};
  const size_t count = c->falls.count;
  if (count < BIT_FALLS + 1u) {
    set_state(c, count <= 1 ? SYS_SENSOR_NO_ANSWER : SYS_SENSOR_BAD_DATA);  // 1: only our own
    return;
  }
  const uint32_t* fall_us = &c->fall_us[count - BIT_FALLS];
  for (size_t bit = 0; bit < BITS; bit++) {
    const uint32_t took = fall_us[bit + 1u] - fall_us[bit];
    frame[bit / 8u] = (uint8_t)(frame[bit / 8u] << 1 | (took >= ONE_FROM_US ? 1u : 0u));
  }
  if ((uint8_t)(frame[0] + frame[1] + frame[2] + frame[3]) != frame[4]) {
    set_state(c, SYS_SENSOR_BAD_DATA);
    return;
  }
  const int32_t mC = frame[2] * 1000 + (frame[3] & 0x7F) * 100;  // the highest bit of the tenths is the sign
  c->reading[CH_HUMIDITY].value = frame[0] * 1000 + frame[1] * 100;
  c->reading[CH_TEMPERATURE].value = frame[3] & 0x80 ? -mC : mC;
  set_state(c, SYS_SENSOR_OK);
}

/** @brief The timer's step: pulls the wire low, later lets it go, and a moment after that takes the answer. */
OP_DECLARE_WRITE(OWN_DHT11, OP_TICK) {
  switch (c->step) {
    case STEP_WAKE:
      c->step = STEP_ASK;
      sys_device_timer_start(&c->timer, WAKE_MS);
      return sys_io_claim_drive(&c->line, false);
    case STEP_ASK:
      c->step = STEP_TAKE;
      sys_device_timer_start(&c->timer, FRAME_MS);
      return ask(c);
    default:
      c->step = STEP_WAKE;
      sys_device_timer_start(&c->timer, c->period_ms - WAKE_MS - FRAME_MS);
      ERR_TRY(sys_io_claim_edges(&c->line, NULL));
      take(c);
      return NULL;
  }
}

OP_DECLARE_READ(CONTRACT_SENSOR, OP_VALUE) {
  return sys_sensor_answer(c->reading, CHANNELS, c->id, args->channel, value);
}

/** @brief Forgets the readings. */
OP_DECLARE_WRITE(CONTRACT_SYS_DEVICE, OP_RESET) {
  set_state(c, SYS_SENSOR_NOT_YET);
  return NULL;
}

/** @brief The wire is let go. The steps stop by themselves, the last readings stay. */
static err_h suspend(dht11_t* c) {
  c->step = STEP_WAKE;
  err_h err = sys_io_claim_edges(&c->line, NULL);
  ERR_KEEP_FIRST(err, sys_io_claim_drive(&c->line, true));
  return err;
}

/** @brief The next question comes after a whole period: the sensor may have been asked just before. */
static err_h resume(dht11_t* c) {
  sys_device_timer_start(&c->timer, c->period_ms);
  return NULL;
}

static err_h create(uint8_t id, dht11_t* c, const dht11_cfg_t* cfg) {
  ERR_CHECK_RANGE(cfg->period_ms, 2000, 60000);
  c->id = id;
  c->period_ms = cfg->period_ms;
  ERR_TRY(sys_io_claim_timed(id, &c->line, cfg->pin, SYS_IO_MODE_OUTPUT_OPEN_DRAIN_PULLUP, true));
  ERR_TRY(sys_device_timer_init(id, &c->timer, OWN_DHT11_OP_TICK));
  sys_device_timer_start(&c->timer, FIRST_MS);
  return NULL;
}

static const sys_device_op_t k_ops[] = {
    OP_ENTRY_W(CONTRACT_SYS_DEVICE, OP_RESET),
    OP_ENTRY_R(CONTRACT_SENSOR, OP_VALUE),
    OP_ENTRY_W(OWN_DHT11, OP_TICK),
};

SYS_DEVICE_TYPE_DEFINE(DHT11, dht11_cfg_t, create, suspend, resume, k_ops)
