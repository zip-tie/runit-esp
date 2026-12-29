/**
 * @file device_ds18b20.c
 * @brief DS18B20: up to eight temperature sensors on one wire (device_ds18b20.md). Commands, scratchpad and times: Maxim, DS18B20,
 * "ROM function commands", "Memory", "AC electrical characteristics".
 */
#include "runit_package.h"

SYS_DEVICE_TYPE_DECLARE(DS18B20, 0x0052)

/* LOCAL: the timer's step. */
#define OWN_DS18B20_OPERATIONS(X, P) \
  X(P, OP_TICK, 0x00, cmd_none_t, cmd_none_t, SYS_DEVICE_OP_LOCAL)
SYS_DEVICE_OWN_DECLARE(OWN_DS18B20)

/** @brief CREATE's struct (wire format), as in the descriptor. */
typedef struct __attribute__((packed)) {
  sys_io_pin_t pin;    /**< The wire: a pin of the ESP */
  uint8_t count;       /**< How many sensors there are on it */
  uint16_t period_ms;  /**< How often they measure */
} ds18b20_cfg_t;

#define SENSORS_MAX 8u

typedef struct {
  uint8_t id;
  sys_io_claim_t bus;
  sys_device_timer_t timer;
  uint8_t count;  /**< Of the settings */
  uint8_t found;  /**< On the wire, at most `count` */
  uint8_t next;   /**< The sensor the next step reads; `found`: the next step starts a measurement */
  uint16_t period_ms;
  uint8_t rom[SENSORS_MAX][SYS_IO_ONEWIRE_ROM];  /**< By address, so a sensor keeps its channel */
  sys_sensor_reading_t reading[SENSORS_MAX];
} ds18b20_t;
#define SYS_DEVICE_CTX ds18b20_t

#define FAMILY          0x28u
#define MATCH_ROM       0x55u
#define SKIP_ROM        0xCCu
#define CONVERT_T       0x44u
#define READ_SCRATCHPAD 0xBEu
#define SCRATCHPAD      9u    // with its check sum
#define CONVERT_MS      750u  // 12 bits
#define READ_EVERY_MS   20u   // a sensor takes 15 ms on the wire: one a step
#define UNITS_PER_BIT   62    // 0.0625 degrees: 62.5 thousandths

/** @brief Looks for the sensors; another chip on the wire is left alone. A channel with no sensor has no answer. */
static err_h find(ds18b20_t* c) {
  uint8_t rom[SENSORS_MAX][SYS_IO_ONEWIRE_ROM];
  size_t chips = 0;
  c->found = 0;
  ERR_TRY(sys_io_onewire_search(&c->bus, rom, SENSORS_MAX, &chips));
  for (size_t i = 0; i < chips && c->found < c->count; i++) {
    if (rom[i][0] == FAMILY) {
      memcpy(c->rom[c->found++], rom[i], SYS_IO_ONEWIRE_ROM);
    }
  }
  for (size_t i = c->found; i < c->count; i++) {
    c->reading[i].state = SYS_SENSOR_NO_ANSWER;  // the settings say there are more
  }
  c->next = c->found;
  return NULL;
}

/** @brief All of them measure at once. With nobody there the readings are gone, and the next step looks for sensors again. */
static err_h start(ds18b20_t* c) {
  const uint8_t command[] = {SKIP_ROM, CONVERT_T};
  bool present = false;
  if (c->found == 0) {
    ERR_TRY(find(c));
  }
  if (c->found == 0) {
    return NULL;
  }
  ERR_TRY(sys_io_onewire_reset(&c->bus, &present));
  if (!present) {
    return find(c);  // they have just gone
  }
  c->next = 0;
  return sys_io_onewire_write(&c->bus, command, sizeof(command));
}

/** @brief Reads one sensor: 16 bits, two's complement, 0.0625 degrees each. */
static err_h read_one(ds18b20_t* c, uint8_t sensor) {
  uint8_t command[1 + SYS_IO_ONEWIRE_ROM + 1] = {MATCH_ROM};
  uint8_t pad[SCRATCHPAD];
  bool present = false;
  sys_sensor_reading_t* reading = &c->reading[sensor];
  memcpy(command + 1, c->rom[sensor], SYS_IO_ONEWIRE_ROM);
  command[1 + SYS_IO_ONEWIRE_ROM] = READ_SCRATCHPAD;
  ERR_TRY(sys_io_onewire_reset(&c->bus, &present));
  ERR_TRY(sys_io_onewire_write(&c->bus, command, sizeof(command)));
  ERR_TRY(sys_io_onewire_read(&c->bus, pad, sizeof(pad)));
  if (sys_io_onewire_crc8(pad, sizeof(pad)) != 0) {
    // Nobody pulls the wire down: every bit is 1.
    reading->state = pad[0] == 0xFF && pad[SCRATCHPAD - 1u] == 0xFF ? SYS_SENSOR_NO_ANSWER : SYS_SENSOR_BAD_DATA;
    return NULL;
  }
  const int32_t raw = (int16_t)(pad[0] | pad[1] << 8);
  *reading = (sys_sensor_reading_t){.value = raw * UNITS_PER_BIT + raw / 2, .state = SYS_SENSOR_OK};
  return NULL;
}

/** @brief The timer's step: starts a measurement, waits for it, reads the sensors one by one, rests until the next one. */
OP_DECLARE_WRITE(OWN_DS18B20, OP_TICK) {
  if (c->next < c->found) {
    const uint8_t sensor = c->next++;
    const uint32_t spent = CONVERT_MS + (uint32_t)c->found * READ_EVERY_MS;
    const uint32_t rest = c->period_ms > spent + READ_EVERY_MS ? c->period_ms - spent : READ_EVERY_MS;
    sys_device_timer_start(&c->timer, c->next < c->found ? READ_EVERY_MS : rest);
    return read_one(c, sensor);
  }
  sys_device_timer_start(&c->timer, c->found != 0 ? CONVERT_MS : c->period_ms);
  return start(c);
}

OP_DECLARE_READ(CONTRACT_SENSOR, OP_VALUE) {
  return sys_sensor_answer(c->reading, c->count, c->id, args->channel, value);
}

/** @brief Looks for the sensors again and forgets the readings. */
OP_DECLARE_WRITE(CONTRACT_SYS_DEVICE, OP_RESET) {
  memset(c->reading, 0, sizeof(c->reading));
  return find(c);
}

/** @brief It drives nothing: the steps stop by themselves, the last readings stay. */
static err_h suspend(ds18b20_t* c) {
  c->next = c->found;  // what was being measured is old by the time it goes on
  return NULL;
}

static err_h resume(ds18b20_t* c) {
  (void)c;
  return NULL;
}

static err_h create(uint8_t id, ds18b20_t* c, const ds18b20_cfg_t* cfg) {
  ERR_CHECK_RANGE(cfg->count, 1, SENSORS_MAX);
  ERR_CHECK_RANGE(cfg->period_ms, 1000, 60000);
  c->id = id;
  c->count = cfg->count;
  c->period_ms = cfg->period_ms;
  ERR_TRY(sys_io_claim_timed(id, &c->bus, cfg->pin, SYS_IO_MODE_OUTPUT_OPEN_DRAIN_PULLUP, true));
  ERR_TRY(find(c));
  ERR_CHECK(c->found != 0, ERR_SENSOR_NO_ANSWER, .id = id);
  ERR_TRY(sys_device_timer_init(id, &c->timer, OWN_DS18B20_OP_TICK));
  sys_device_timer_start(&c->timer, READ_EVERY_MS);
  return NULL;
}

static const sys_device_op_t k_ops[] = {
    OP_ENTRY_W(CONTRACT_SYS_DEVICE, OP_RESET),
    OP_ENTRY_R(CONTRACT_SENSOR, OP_VALUE),
    OP_ENTRY_W(OWN_DS18B20, OP_TICK),
};

SYS_DEVICE_TYPE_DEFINE(DS18B20, ds18b20_cfg_t, create, suspend, resume, k_ops)
