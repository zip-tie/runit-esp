/**
 * @file device_hcsr04.c
 * @brief HC-SR04: a distance by ultrasound, two pins (device_hcsr04.md). The times: Elecfreaks, HC-SR04, "Timing diagram".
 */
#include "runit_package.h"

SYS_DEVICE_TYPE_DECLARE(HCSR04, 0x0054)

/* LOCAL: the timer's step. */
#define OWN_HCSR04_OPERATIONS(X, P) \
  X(P, OP_TICK, 0x00, cmd_none_t, cmd_none_t, SYS_DEVICE_OP_LOCAL)
SYS_DEVICE_OWN_DECLARE(OWN_HCSR04)

/** @brief CREATE's struct (wire format), as in the descriptor. */
typedef struct __attribute__((packed)) {
  sys_io_pin_t trig_pin;   /**< To the module's TRIG */
  sys_io_pin_t echo_pin;   /**< From the module's ECHO, over a divider: it is a 5 V signal */
  uint16_t period_ms;  /**< How often it measures */
} hcsr04_cfg_t;

typedef struct {
  uint8_t id;
  sys_io_claim_t trig, echo;
  sys_device_timer_t timer;
  bool asked;
  sys_io_edges_t edges;
  uint32_t edge_us[2];  /**< The echo's rise and fall */
  sys_sensor_reading_t reading;
} hcsr04_t;
#define SYS_DEVICE_CTX hcsr04_t

#define TRIGGER_US 10u
#define US_PER_CM  58u   // there and back
#define FAR_CM     400u  // its range

/** @brief The echo of the last ping: its length is the way there and back. */
static void take(hcsr04_t* c) {
  if (c->edges.count == 0) {
    c->reading.state = SYS_SENSOR_NO_ANSWER;
    return;
  }
  const uint32_t took_us = c->edge_us[1] - c->edge_us[0];
  if (c->edges.count == 1 || took_us > FAR_CM * US_PER_CM) {
    c->reading.state = SYS_SENSOR_OUT_OF_RANGE;  // nothing sent the sound back
    return;
  }
  c->reading = (sys_sensor_reading_t){.value = (int32_t)(took_us * SYS_SENSOR_SCALE / US_PER_CM), .state = SYS_SENSOR_OK};
}

/** @brief The timer's step: takes the last echo and sends the next ping. */
OP_DECLARE_WRITE(OWN_HCSR04, OP_TICK) {
  if (c->asked) {
    ERR_TRY(sys_io_claim_edges(&c->echo, NULL));
    take(c);
  }
  c->edges = (sys_io_edges_t){.us = c->edge_us, .max = 2, .mode = SYS_IO_INTR_MODE_BOTH_EDGES};
  ERR_TRY(sys_io_claim_edges(&c->echo, &c->edges));
  c->asked = true;
  return sys_io_claim_pulse(&c->trig, true, TRIGGER_US, 0, NULL);
}

OP_DECLARE_READ(CONTRACT_SENSOR, OP_VALUE) {
  return sys_sensor_answer(&c->reading, 1, c->id, args->channel, value);
}

/** @brief Forgets the reading. */
OP_DECLARE_WRITE(CONTRACT_SYS_DEVICE, OP_RESET) {
  c->reading.state = SYS_SENSOR_NOT_YET;
  return NULL;
}

/** @brief No more pings: the steps stop by themselves, the last reading stays. */
static err_h suspend(hcsr04_t* c) {
  c->asked = false;
  return sys_io_claim_edges(&c->echo, NULL);
}

static err_h resume(hcsr04_t* c) {
  (void)c;
  return NULL;
}

static err_h create(uint8_t id, hcsr04_t* c, const hcsr04_cfg_t* cfg) {
  ERR_CHECK_RANGE(cfg->period_ms, 60, 60000);
  c->id = id;
  ERR_TRY(sys_io_claim_timed(id, &c->trig, cfg->trig_pin, SYS_IO_MODE_OUTPUT_PUSH_PULL, false));
  ERR_TRY(sys_io_claim(id, &c->echo, cfg->echo_pin, SYS_IO_MODE_INPUT, 0, 0));
  ERR_TRY(sys_device_timer_init(id, &c->timer, OWN_HCSR04_OP_TICK));
  sys_device_timer_start(&c->timer, cfg->period_ms);
  return NULL;
}

static const sys_device_op_t k_ops[] = {
    OP_ENTRY_W(CONTRACT_SYS_DEVICE, OP_RESET),
    OP_ENTRY_R(CONTRACT_SENSOR, OP_VALUE),
    OP_ENTRY_W(OWN_HCSR04, OP_TICK),
};

SYS_DEVICE_TYPE_DEFINE(HCSR04, hcsr04_cfg_t, create, suspend, resume, k_ops)
