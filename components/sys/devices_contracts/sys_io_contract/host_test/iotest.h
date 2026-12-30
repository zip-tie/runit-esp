/**
 * @file iotest.h
 * @brief What the sys_io_contract suite uses: the sys_device suite's devtest.h (its error sink, helpers and teardown:
 *        this suite builds with that suite's support files), tgpio, a device with pins (tgpio.c, and tfixed, the
 *        same without MODE, RESET and FAST_DRIVE), and tuser, a device that claims a pin in its create() (tuser.c).
 */
#pragma once

#include "../../../sys_device/host_test/devtest.h"
#include "sys_device_event_contract.h"
#include "sys_io_contract.h"
#include "sys_io_driver.h"

/* ---- tgpio and tfixed: devices with pins ------------------------------------------------------------------------ */

#define TGPIO_TYPE_ID  0x7F41u
#define TFIXED_TYPE_ID 0x7F42u
#define TUSER_TYPE_ID  0x7F43u

/** @brief A tgpio pin's mode before any MODE: not set up. */
#define TGPIO_UNSET 0xFFu

/** @brief tgpio's create struct: its pins, the ones that refuse a pull-up, the ones whose reads and RESET fail
 *         (ERR_T_LOW{a = pin}), and the ones whose LEVEL answers one byte short. */
typedef struct __attribute__((packed)) {
  uint8_t count;
  uint8_t no_pullup;    /**< Bit n: pin n (0..7) */
  uint8_t failing;      /**< Bit n: pin n (0..7) */
  uint8_t short_level;  /**< Bit n: pin n (0..7) */
} tgpio_cfg_t;

/** @brief A tgpio pin's state, as a test sets and reads it. */
typedef struct {
  sys_io_mode_e mode;  /**< TGPIO_UNSET */
  uint8_t level;
  uint8_t intr;        /**< sys_io_intr_mode_e of the last INTR */
  int32_t mV;          /**< What VOLTAGE reads, and what it wrote */
  uint32_t duty;       /**< The last PWM_DUTY */
} tgpio_pin_t;

/** @brief The pins of every tgpio by device ID (8 a device is enough for the tests). */
extern tgpio_pin_t tgpio_pins[SYS_DEVICE_COUNT][8];
/** @brief The writes the tgpios took, in order: "<op><dev>.<pin>[=v] " (M mode, L level, D duty, V voltage, R reset,
 *         I intr, K lock, U unlock). */
extern char tgpio_trace[512];
/** @brief LEVEL writes fail (ERR_T_LOW{a = pin}) and change nothing. */
extern bool tgpio_fail_level;
/** @brief VOLTAGE reads fail (ERR_T_LOW{a = pin}). */
extern bool tgpio_fail_voltage;
/** @brief What FAST_DRIVE answers; set_low NULL when tgpio_fast_half. */
extern bool tgpio_fast_half;
/** @brief The part on a tgpio's pin: takes a PULSE, gives the level it answers. NULL: high, as with a pull-up and nobody there. */
extern bool (*tgpio_pulse)(uint8_t pin, const io_pulse_args_t* pulse);
/** @brief Where the edges of each pin go (EDGES); NULL: nowhere. The part writes them. */
extern sys_io_edges_t* tgpio_edges[8];
void tgpio_fast_low(void* ctx);
void tgpio_fast_high(void* ctx);

/** @brief Creates tgpio (or tfixed) `id`, asserting it worked. */
static inline void mk_gpio(uint8_t id, uint16_t type, tgpio_cfg_t cfg) {
  TEST_ASSERT_NULL(create_raw(id, type, 0, &cfg, sizeof cfg));
}

/** @brief A pin. */
static inline sys_io_pin_t pin_of(uint8_t device, uint8_t pin) {
  return (sys_io_pin_t){.device = device, .pin = pin};
}

/* ---- tuser: a device that claims a pin ------------------------------------------------------------------------- */

/** @brief Which claim tuser's create() makes. */
enum { TU_CLAIM, TU_OUTPUT, TU_INPUT, TU_PERIPHERAL, TU_TIMED };

/** @brief tuser's create struct: the claim, its pin, its mode / level / interrupt mode, its event and op, whether it
 *         keeps the pin, and whether create() then fails. */
typedef struct __attribute__((packed)) {
  uint8_t kind;
  sys_io_pin_t pin;
  uint8_t arg;
  uint32_t event;
  uint16_t op;
  uint8_t keep;
  uint8_t fail;
} tuser_cfg_t;

/** @brief tuser's own ops: the pin's event, a drive of the pin, its fast drive, and its edges to `tuser_edges`. */
#define OWN_TU_OPERATIONS(X, P)                                                              \
  X(P, OP_EDGE,  0x00, cmd_none_t, sys_event_t, SYS_DEVICE_OP_ALWAYS | SYS_DEVICE_OP_TAIL)  \
  X(P, OP_DRIVE, 0x01, cmd_none_t, tc_byte_t,   0)                                          \
  X(P, OP_FAST,  0x02, cmd_none_t, cmd_none_t,  0)                                          \
  X(P, OP_EDGES, 0x03, cmd_none_t, cmd_none_t,  0)
SYS_DEVICE_OWN_DECLARE(OWN_TU)

/** @brief What a tuser saw: its claim after create(), the events its EDGE got, its last fast drive. */
typedef struct {
  sys_io_claim_t claim;      /**< The claim as create() left it */
  uint32_t edges;            /**< Events EDGE got */
  uint32_t edge_tag;         /**< The last one's tag */
  uint16_t edge_channel;     /**< Its channel */
  int32_t edge_value;        /**< Its payload */
  bool fast;                 /**< What the last FAST's sys_io_claim_fast_drive gave */
  io_fast_drive_t fast_out;  /**< And its answer */
} tuser_seen_t;

extern tuser_seen_t tuser_seen[SYS_DEVICE_COUNT];
/** @brief Where tuser's EDGES has its pin's edges noted. */
extern sys_io_edges_t* tuser_edges;

/** @brief Creates tuser `id`. */
static inline err_h create_user(uint8_t id, tuser_cfg_t cfg) {
  return create_raw(id, TUSER_TYPE_ID, 0, &cfg, sizeof cfg);
}

/** @brief A tuser create struct. */
static inline tuser_cfg_t ucfg(uint8_t kind, sys_io_pin_t pin, uint8_t arg, uint32_t event, uint16_t op) {
  return (tuser_cfg_t){.kind = kind, .pin = pin, .arg = arg, .event = event, .op = op};
}

/** @brief The locked mask of device `id` (LOCKED). */
static inline uint64_t locked_of(uint8_t id) {
  uint64_t mask = 0;
  TEST_ASSERT_NULL(SYS_DEVICE_GET(id, CONTRACT_IO, OP_LOCKED, &mask));
  return mask;
}

/** @brief Clears the tgpio pins and trace and what the tusers saw. */
static inline void io_reset(void) {
  for (uint32_t d = 0; d < SYS_DEVICE_COUNT; d++) {
    for (uint32_t p = 0; p < 8; p++) {
      tgpio_pins[d][p] = (tgpio_pin_t){.mode = TGPIO_UNSET};
    }
  }
  memset(tuser_seen, 0, sizeof tuser_seen);
  tgpio_trace[0] = '\0';
  tgpio_fast_half = false;
  tgpio_pulse = NULL;
  memset(tgpio_edges, 0, sizeof tgpio_edges);
  tuser_edges = NULL;
  tgpio_fail_level = false;
  tgpio_fail_voltage = false;
}

/** @brief Gives the first error of `tag` in `e`'s chain (still owned by `e`), failing when it isn't there. */
static inline err_h find_tag(err_h e, uint32_t tag) {
  for (uint32_t i = 0; e != NULL && i < ERR_CHAIN_MAX; i++, e = err_cause(e)) {
    if (err_tag(e) == tag) {
      return e;
    }
  }
  TEST_FAIL_MESSAGE("tag not in the chain");
  return NULL;
}
