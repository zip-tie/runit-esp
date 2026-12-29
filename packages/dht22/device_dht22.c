/**
 * @file device_dht22.c
 * @brief DHT22 (AM2302): temperature and humidity on one wire (device_dht22.md). The frame and its times: Aosong, AM2302, 6,
 * "Operating specifications".
 */
#include "runit_package.h"

SYS_DEVICE_TYPE_DECLARE(DHT22, 0x0053)

/* LOCAL: the timer's step. */
#define OWN_DHT22_OPERATIONS(X, P) \
  X(P, OP_TICK, 0x00, cmd_none_t, cmd_none_t, SYS_DEVICE_OP_LOCAL)
SYS_DEVICE_OWN_DECLARE(OWN_DHT22)

/** @brief CREATE's struct (wire format), as in the descriptor. */
typedef struct __attribute__((packed)) {
  sys_io_pin_t pin;    /**< The sensor's data line: a pin of the ESP */
  uint16_t period_ms;  /**< How often it measures */
} dht22_cfg_t;

enum { CH_TEMPERATURE, CH_HUMIDITY, CHANNELS };

#define BYTES 5u           // humidity, temperature, their sum
#define BITS  (8u * BYTES)
#define FALLS (BITS + 3u)  // the start's, the answer's, one before each bit, the one after the last

typedef struct {
  uint8_t id;
  sys_io_claim_t line;
  sys_device_timer_t timer;
  uint16_t period_ms;
  bool asked;  /**< The next step reads what came */
  sys_io_edges_t falls;
  uint32_t fall_us[FALLS];
  sys_sensor_reading_t reading[CHANNELS];
} dht22_t;
#define SYS_DEVICE_CTX dht22_t

#define START_US      1100u  // at least 1 ms
#define PAUSE_US      1500u  // the wire high this long is the end of the frame: longer than any level of the frame: START_US is one
#define FRAME_MS      10u    // 40 bits of at most 120 us and the answer: under 6 ms
#define FIRST_MS      1000u  // nothing is asked in the first second after the supply came
#define ONE_FROM_US   98u    // from fall to fall: 50 low and 26 to 28 high is a 0, 50 and 70 a 1

/** @brief Asks for a frame: the wire low, then the sensor's answer; when the wire fell is noted from here on. */
static err_h ask(dht22_t* c) {
  c->falls = (sys_io_edges_t){.us = c->fall_us, .max = FALLS, .mode = SYS_IO_INTR_MODE_FALLING_EDGE, .frame_us = PAUSE_US};
  ERR_TRY(sys_io_claim_edges(&c->line, &c->falls));
  return sys_io_claim_pulse(&c->line, false, START_US, 0, NULL);
}

static void set_state(dht22_t* c, uint8_t state) {
  for (size_t i = 0; i < CHANNELS; i++) {
    c->reading[i].state = state;
  }
}

/** @brief The frame that came: a bit is the time between two falls. */
static void take(dht22_t* c) {
  uint8_t frame[BYTES] = {0};
  if (c->falls.count < FALLS) {
    set_state(c, c->falls.count <= 1 ? SYS_SENSOR_NO_ANSWER : SYS_SENSOR_BAD_DATA);  // 1: only our own
    return;
  }
  for (size_t bit = 0; bit < BITS; bit++) {
    const uint32_t took = c->fall_us[bit + 3u] - c->fall_us[bit + 2u];
    frame[bit / 8u] = (uint8_t)(frame[bit / 8u] << 1 | (took >= ONE_FROM_US ? 1u : 0u));
  }
  if ((uint8_t)(frame[0] + frame[1] + frame[2] + frame[3]) != frame[4]) {
    set_state(c, SYS_SENSOR_BAD_DATA);
    return;
  }
  const int32_t tenths = (frame[2] & 0x7F) << 8 | frame[3];  // the highest bit is the sign
  c->reading[CH_HUMIDITY].value = (frame[0] << 8 | frame[1]) * 100;
  c->reading[CH_TEMPERATURE].value = (frame[2] & 0x80 ? -tenths : tenths) * 100;
  set_state(c, SYS_SENSOR_OK);
}

/** @brief The timer's step: asks, and a moment later takes the answer. */
OP_DECLARE_WRITE(OWN_DHT22, OP_TICK) {
  c->asked = !c->asked;
  sys_device_timer_start(&c->timer, c->asked ? FRAME_MS : c->period_ms - FRAME_MS);
  if (c->asked) {
    return ask(c);
  }
  ERR_TRY(sys_io_claim_edges(&c->line, NULL));
  take(c);
  return NULL;
}

OP_DECLARE_READ(CONTRACT_SENSOR, OP_VALUE) {
  return sys_sensor_answer(c->reading, CHANNELS, c->id, args->channel, value);
}

/** @brief Forgets the readings. */
OP_DECLARE_WRITE(CONTRACT_SYS_DEVICE, OP_RESET) {
  set_state(c, SYS_SENSOR_NOT_YET);
  return NULL;
}

/** @brief It drives nothing: the steps stop by themselves, the last readings stay. */
static err_h suspend(dht22_t* c) {
  c->asked = false;
  return sys_io_claim_edges(&c->line, NULL);
}

static err_h resume(dht22_t* c) {
  (void)c;
  return NULL;
}

static err_h create(uint8_t id, dht22_t* c, const dht22_cfg_t* cfg) {
  ERR_CHECK_RANGE(cfg->period_ms, 2000, 60000);
  c->id = id;
  c->period_ms = cfg->period_ms;
  ERR_TRY(sys_io_claim_timed(id, &c->line, cfg->pin, SYS_IO_MODE_OUTPUT_OPEN_DRAIN_PULLUP, true));
  ERR_TRY(sys_device_timer_init(id, &c->timer, OWN_DHT22_OP_TICK));
  sys_device_timer_start(&c->timer, FIRST_MS);
  return NULL;
}

static const sys_device_op_t k_ops[] = {
    OP_ENTRY_W(CONTRACT_SYS_DEVICE, OP_RESET),
    OP_ENTRY_R(CONTRACT_SENSOR, OP_VALUE),
    OP_ENTRY_W(OWN_DHT22, OP_TICK),
};

SYS_DEVICE_TYPE_DEFINE(DHT22, dht22_cfg_t, create, suspend, resume, k_ops)
